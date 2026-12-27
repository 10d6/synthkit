#include "Processor.h"

#include "Editor.h"

#include <cmath>
#include <cstring>

namespace skplugin {

namespace {

// Strings cross between sk::Json and juce::var as JSON text.
sk::Json toSk(const juce::var& v) {
  sk::Json j;
  sk::Json::tryParse(juce::JSON::toString(v, true).toStdString(), j);
  return j;
}

juce::var toJuce(const sk::Json& j) { return juce::JSON::parse(juce::String::fromUTF8(j.dump(0).c_str())); }

constexpr const char* kStateFormat = "synthkit-plugin-state";

}  // namespace

// ---- Parameter ------------------------------------------------------------------

static juce::AudioProcessorParameterWithIDAttributes attributesFor(const sk::ParamSpec& s) {
  return juce::AudioProcessorParameterWithIDAttributes()
      .withLabel(juce::String::fromUTF8(s.unit.c_str()))
      .withAutomatable(!s.hidden);
}

// Part 1 keeps the synth's own IDs (so a project made before the multi still
// finds its automation); the others are prefixed.
static juce::String partPrefix(int part, const char* sep) { return part > 0 ? "p" + juce::String(part + 1) + sep : juce::String(); }

Parameter::Parameter(sk::ParamStore& store, int index, int part)
    : juce::AudioProcessorParameterWithID(
          juce::ParameterID{partPrefix(part, ".") + juce::String::fromUTF8(store.spec(index).id.c_str()), 1},
          (part > 0 ? "P" + juce::String(part + 1) + " " : juce::String()) + juce::String::fromUTF8(store.spec(index).name.c_str()),
          attributesFor(store.spec(index))),
      store_(store),
      index_(index),
      part_(part) {}

float Parameter::getValue() const { return static_cast<float>(store_.getNorm(index_)); }
void Parameter::setValue(float norm) { store_.setNorm(index_, juce::jlimit(0.f, 1.f, norm)); }
float Parameter::getDefaultValue() const { return static_cast<float>(spec().toNorm(spec().def)); }

juce::String Parameter::getText(float norm, int maxLen) const {
  auto text = juce::String::fromUTF8(spec().format(spec().fromNorm(norm)).c_str());
  return maxLen > 0 ? text.substring(0, maxLen) : text;
}

float Parameter::getValueForText(const juce::String& text) const {
  double v = 0;
  if (spec().parse(text.toStdString(), v)) return static_cast<float>(spec().toNorm(v));
  return getValue();
}

int Parameter::getNumSteps() const {
  const auto& s = spec();
  if (s.type == sk::ParamType::Float) return AudioProcessorParameter::getNumSteps();
  double step = s.step > 0 ? s.step : 1;
  return std::max(2, static_cast<int>(std::lround((s.max - s.min) / step)) + 1);
}

bool Parameter::isDiscrete() const { return spec().type != sk::ParamType::Float; }
bool Parameter::isBoolean() const { return spec().type == sk::ParamType::Toggle; }

juce::StringArray Parameter::getAllValueStrings() const {
  juce::StringArray out;
  for (const auto& c : spec().choices) out.add(juce::String::fromUTF8(c.c_str()));
  return out;
}

// ---- MixParameter -----------------------------------------------------------------

namespace {
const char* const kMixIds[] = {"mute", "solo", "send", "on", "space", "level", "decay", "size", "damping", "level", "pan", "tune",
                               "on", "hp", "hp.slope", "lp", "lp.slope", "freq", "gain", "q"};
const char* const kMixNames[] = {"Mute", "Solo", "Send", "On", "Space", "Level", "Decay", "Size", "Damping", "Level", "Pan", "Tune",
                                 "On", "High-pass", "High-pass Slope", "Low-pass", "Low-pass Slope", "Freq", "Gain", "Q"};
// The multi's EQ bands, as named in its parameters (the same as a synth's EQ: API.md §8c).
const char* const kEqBandIds[] = {"low", "mid", "high"};
const char* const kEqBandNames[] = {"Low", "Mid", "High"};
// Log ranges: x = lo * (hi / lo)^n.
double logFrom(float n, double lo, double hi) { return lo * std::pow(hi / lo, static_cast<double>(n)); }
float logTo(double v, double lo, double hi) { return static_cast<float>(juce::jlimit(0.0, 1.0, std::log(std::max(v, lo) / lo) / std::log(hi / lo))); }
juce::String hzText(double v) { return v >= 1000 ? juce::String(v / 1000, v >= 10000 ? 1 : 2) + " kHz" : juce::String(juce::roundToInt(v)) + " Hz"; }
double hzFromText(const juce::String& t) { return t.getDoubleValue() * (t.containsIgnoreCase("k") ? 1000.0 : 1.0); }
constexpr double kSendOff = -40;   // a send or bus level at the bottom is off (-120 in the layout)
constexpr double kMasterOff = -60;  // the master level at the bottom is off

juce::String mixId(int part, MixParameter::Kind k) {
  if (part <= MixParameter::kEqBand0) return juce::String("mix.eq.") + kEqBandIds[MixParameter::kEqBand0 - part] + "." + kMixIds[k];
  if (part == MixParameter::kEq) return juce::String("mix.eq.") + kMixIds[k];
  if (part == MixParameter::kMaster) return juce::String("mix.master.") + kMixIds[k];
  return part < 0 ? juce::String("mix.bus.") + kMixIds[k] : "mix.p" + juce::String(part + 1) + "." + kMixIds[k];
}
juce::String mixName(int part, MixParameter::Kind k) {
  if (part <= MixParameter::kEqBand0) return juce::String("Master EQ ") + kEqBandNames[MixParameter::kEqBand0 - part] + " " + kMixNames[k];
  if (part == MixParameter::kEq) return juce::String("Master EQ ") + kMixNames[k];
  if (part == MixParameter::kMaster) return juce::String("Master ") + kMixNames[k];
  return part < 0 ? juce::String("Room ") + kMixNames[k] : "P" + juce::String(part + 1) + " " + kMixNames[k];
}
}  // namespace

MixParameter::MixParameter(int part, Kind kind)
    : juce::AudioProcessorParameterWithID(juce::ParameterID{mixId(part, kind), 1}, mixName(part, kind)),
      part_(part),
      kind_(kind) {
  norm_.store(getDefaultValue());
}

// Real values to and from the host's 0…1.
float MixParameter::toNorm(double v) const {
  switch (kind_) {
    case Send: case BusLevel: return static_cast<float>(juce::jlimit(0.0, 1.0, (std::max(v, kSendOff) - kSendOff) / (6 - kSendOff)));
    case BusSpace: return static_cast<float>(juce::jlimit(0.0, 1.0, v / (sk::dsp::kReverbSpaceCount - 1)));
    case BusDecay: return static_cast<float>(juce::jlimit(0.0, 1.0, std::log(v / 0.25) / std::log(16.0)));
    case BusSize: return static_cast<float>(juce::jlimit(0.0, 1.0, std::log(v / 0.5) / std::log(4.0)));
    case BusDamping: return static_cast<float>(juce::jlimit(0.0, 1.0, v / 100));
    case MasterLevel: return static_cast<float>(juce::jlimit(0.0, 1.0, (std::max(v, kMasterOff) - kMasterOff) / (12 - kMasterOff)));
    case MasterPan: return static_cast<float>(juce::jlimit(0.0, 1.0, (v + 1) / 2));
    case MasterTune: return static_cast<float>(juce::jlimit(0.0, 1.0, (v + 100) / 200));
    case EqHp: return logTo(v, sk::dsp::kEqLowCutOff, 5000);
    case EqLp: return logTo(v, 100, sk::dsp::kEqHighCutOff);
    case EqHpSlope: case EqLpSlope: return static_cast<float>(juce::jlimit(0.0, 1.0, v / (sk::dsp::kEqSlopes - 1)));
    case EqBandFreq: return logTo(v, 20, 20000);
    case EqBandGain: return static_cast<float>(juce::jlimit(0.0, 1.0, (v + sk::dsp::kEqMaxGainDb) / (2 * sk::dsp::kEqMaxGainDb)));
    case EqBandQ: return logTo(v, 0.3, 12);
    default: return v >= 0.5 ? 1.f : 0.f;
  }
}
double MixParameter::fromNorm(float n) const {
  n = juce::jlimit(0.f, 1.f, n);
  switch (kind_) {
    case Send: case BusLevel: { const double db = kSendOff + n * (6 - kSendOff); return db <= kSendOff + 1e-6 ? -120.0 : db; }
    case BusSpace: return std::round(n * (sk::dsp::kReverbSpaceCount - 1));
    case BusDecay: return 0.25 * std::pow(16.0, n);
    case BusSize: return 0.5 * std::pow(4.0, n);
    case BusDamping: return n * 100.0;
    case MasterLevel: { const double db = kMasterOff + n * (12 - kMasterOff); return db <= kMasterOff + 1e-6 ? -120.0 : db; }
    case MasterPan: return n * 2.0 - 1.0;
    case MasterTune: return n * 200.0 - 100.0;
    case EqHp: return logFrom(n, sk::dsp::kEqLowCutOff, 5000);
    case EqLp: return logFrom(n, 100, sk::dsp::kEqHighCutOff);
    case EqHpSlope: case EqLpSlope: return std::round(n * (sk::dsp::kEqSlopes - 1));
    case EqBandFreq: return logFrom(n, 20, 20000);
    case EqBandGain: return std::round((n * 2 - 1) * sk::dsp::kEqMaxGainDb * 10) / 10;   // in 0.1 dB, so 0 is exactly 0
    case EqBandQ: return logFrom(n, 0.3, 12);
    default: return n >= 0.5f ? 1 : 0;
  }
}

float MixParameter::getDefaultValue() const {
  const sk::BusSettings b;
  switch (kind_) {
    case Send: return toNorm(sk::PartSettings{}.sendDb);
    case BusSpace: return toNorm(b.space);
    case BusLevel: return toNorm(b.levelDb);
    case BusDecay: return toNorm(b.decay);
    case BusSize: return toNorm(b.size);
    case BusDamping: return toNorm(b.damping);
    case MasterLevel: case MasterPan: case MasterTune: return toNorm(0);
    case EqHp: case EqLp: case EqHpSlope: case EqLpSlope: case EqBandFreq: case EqBandGain: case EqBandQ: {
      sk::MultiLayout l;
      return fromLayout(l);
    }
    default: return 0;
  }
}

int MixParameter::getNumSteps() const {
  if (isBoolean()) return 2;
  if (kind_ == BusSpace) return sk::dsp::kReverbSpaceCount;
  if (kind_ == EqHpSlope || kind_ == EqLpSlope) return sk::dsp::kEqSlopes;
  return AudioProcessorParameter::getNumSteps();
}
bool MixParameter::isDiscrete() const { return isBoolean() || kind_ == BusSpace || kind_ == EqHpSlope || kind_ == EqLpSlope; }

juce::StringArray MixParameter::getAllValueStrings() const {
  juce::StringArray out;
  if (kind_ == BusSpace)
    for (int i = 0; i < sk::dsp::kReverbSpaceCount; ++i) out.add(sk::dsp::kReverbSpaces[i].name);
  if (kind_ == EqHpSlope || kind_ == EqLpSlope)
    for (int i = 0; i < sk::dsp::kEqSlopes; ++i) out.add(sk::dsp::kEqSlopeNames[i]);
  return out;
}

juce::String MixParameter::getText(float norm, int) const {
  const double v = fromNorm(norm);
  switch (kind_) {
    case Send: case BusLevel: return v <= -120 ? juce::String("Off") : juce::String(v, 1) + " dB";
    case BusSpace: return sk::dsp::kReverbSpaces[juce::jlimit(0, sk::dsp::kReverbSpaceCount - 1, static_cast<int>(v))].name;
    case BusDecay: case BusSize: return juce::String(juce::roundToInt(v * 100)) + " %";
    case BusDamping: return juce::String(juce::roundToInt(v)) + " %";
    case MasterLevel: return v <= -120 ? juce::String("Off") : juce::String(v, 1) + " dB";
    case MasterPan: { const int p = juce::roundToInt(v * 100); return p == 0 ? juce::String("C") : (p < 0 ? "L" : "R") + juce::String(std::abs(p)); }
    case MasterTune: return juce::String(juce::roundToInt(v)) + " ct";
    case EqHp: return v <= sk::dsp::kEqLowCutOff + 1e-3 ? juce::String("Off") : hzText(v);
    case EqLp: return v >= sk::dsp::kEqHighCutOff - 1e-1 ? juce::String("Off") : hzText(v);
    case EqHpSlope: case EqLpSlope: return sk::dsp::kEqSlopeNames[juce::jlimit(0, sk::dsp::kEqSlopes - 1, static_cast<int>(v))];
    case EqBandFreq: return hzText(v);
    case EqBandGain: return (v > 0 ? "+" : "") + juce::String(v, 1) + " dB";
    case EqBandQ: return juce::String(v, 2);
    default: return norm >= 0.5f ? "On" : "Off";
  }
}

float MixParameter::getValueForText(const juce::String& text) const {
  const juce::String t = text.trim().toLowerCase();
  switch (kind_) {
    case Send: case BusLevel: return t.startsWith("off") ? 0.f : toNorm(t.getDoubleValue());
    case BusSpace:
      for (int i = 0; i < sk::dsp::kReverbSpaceCount; ++i)
        if (t == juce::String(sk::dsp::kReverbSpaces[i].name).toLowerCase()) return toNorm(i);
      return toNorm(t.getIntValue());
    case BusDecay: case BusSize: return toNorm(t.getDoubleValue() / 100);
    case BusDamping: return toNorm(t.getDoubleValue());
    case MasterLevel: return t.startsWith("off") ? 0.f : toNorm(t.getDoubleValue());
    case MasterPan:
      if (t == "c") return toNorm(0);
      return toNorm((t.startsWith("l") ? -1.0 : 1.0) * t.trimCharactersAtStart("lr").getDoubleValue() / 100);
    case MasterTune: return toNorm(t.getDoubleValue());
    case EqHp: return t.startsWith("off") ? 0.f : toNorm(hzFromText(t));
    case EqLp: return t.startsWith("off") ? 1.f : toNorm(hzFromText(t));
    case EqHpSlope: case EqLpSlope:
      for (int i = 0; i < sk::dsp::kEqSlopes; ++i)
        if (t.getIntValue() == 12 << i) return toNorm(i);
      return toNorm(1);
    case EqBandFreq: return toNorm(hzFromText(t));
    case EqBandGain: case EqBandQ: return toNorm(t.getDoubleValue());
    default: return t.startsWith("on") || t.getIntValue() > 0 ? 1.f : 0.f;
  }
}

float MixParameter::fromLayout(const sk::MultiLayout& l) const {
  const sk::PartSettings& s = l.part[static_cast<std::size_t>(juce::jlimit(0, sk::kMaxParts - 1, part_))];
  const sk::BusSettings& b = l.bus;
  switch (kind_) {
    case Mute: return s.mute ? 1.f : 0.f;
    case Solo: return s.solo ? 1.f : 0.f;
    case Send: return toNorm(s.sendDb);
    case BusOn: return b.on ? 1.f : 0.f;
    case BusSpace: return toNorm(b.space);
    case BusLevel: return toNorm(b.levelDb);
    case BusDecay: return toNorm(b.decay);
    case BusSize: return toNorm(b.size);
    case BusDamping: return toNorm(b.damping);
    case MasterLevel: return toNorm(l.master.levelDb);
    case MasterPan: return toNorm(l.master.pan);
    case MasterTune: return toNorm(l.master.tuneCents);
    case EqOn: return l.eq.on ? 1.f : 0.f;
    case EqHp: return toNorm(l.eq.eq.lowCutHz);
    case EqHpSlope: return toNorm(l.eq.eq.lowCutSlope);
    case EqLp: return toNorm(l.eq.eq.highCutHz);
    case EqLpSlope: return toNorm(l.eq.eq.highCutSlope);
    case EqBandFreq: return toNorm(l.eq.eq.band[band()].freqHz);
    case EqBandGain: return toNorm(l.eq.eq.band[band()].gainDb);
    case EqBandQ: return toNorm(l.eq.eq.band[band()].q);
    default: return 0;
  }
}

void MixParameter::toLayout(float norm, sk::MultiLayout& l) const {
  sk::PartSettings& s = l.part[static_cast<std::size_t>(juce::jlimit(0, sk::kMaxParts - 1, part_))];
  sk::BusSettings& b = l.bus;
  const double v = fromNorm(norm);
  switch (kind_) {
    case Mute: s.mute = norm >= 0.5f; break;
    case Solo: s.solo = norm >= 0.5f; break;
    case Send: s.sendDb = static_cast<float>(v); break;
    case BusOn: b.on = norm >= 0.5f; break;
    case BusSpace: b.space = static_cast<int>(v); break;
    case BusLevel: b.levelDb = static_cast<float>(v); break;
    case BusDecay: b.decay = static_cast<float>(v); break;
    case BusSize: b.size = static_cast<float>(v); break;
    case BusDamping: b.damping = static_cast<float>(v); break;
    case MasterLevel: l.master.levelDb = static_cast<float>(v); break;
    case MasterPan: l.master.pan = static_cast<float>(v); break;
    case MasterTune: l.master.tuneCents = static_cast<float>(v); break;
    case EqOn: l.eq.on = norm >= 0.5f; break;
    case EqHp: l.eq.eq.lowCutHz = static_cast<float>(v); break;
    case EqHpSlope: l.eq.eq.lowCutSlope = static_cast<int>(v); break;
    case EqLp: l.eq.eq.highCutHz = static_cast<float>(v); break;
    case EqLpSlope: l.eq.eq.highCutSlope = static_cast<int>(v); break;
    case EqBandFreq: l.eq.eq.band[band()].freqHz = static_cast<float>(v); break;
    case EqBandGain: l.eq.eq.band[band()].gainDb = static_cast<float>(v); break;
    case EqBandQ: l.eq.eq.band[band()].q = static_cast<float>(v); break;
    default: break;
  }
}

// ---- LinkParameter -----------------------------------------------------------------

LinkParameter::LinkParameter(const sk::ParamSpec& spec, int link)
    : juce::AudioProcessorParameterWithID(juce::ParameterID{"mix.link." + juce::String::fromUTF8(spec.id.c_str()), 1},
                                          "Linked " + juce::String::fromUTF8(spec.name.c_str()),
                                          juce::AudioProcessorParameterWithIDAttributes().withLabel(juce::String::fromUTF8(spec.unit.c_str()))),
      spec_(spec),
      link_(link) {
  norm_.store(getDefaultValue());
}

void LinkParameter::setValue(float norm) {
  norm = juce::jlimit(0.f, 1.f, norm);
  norm_.store(norm, std::memory_order_relaxed);
  if (onSet) onSet(link_, spec_.fromNorm(norm));
}

juce::String LinkParameter::getText(float norm, int maxLen) const {
  auto text = juce::String::fromUTF8(spec_.format(spec_.fromNorm(norm)).c_str());
  return maxLen > 0 ? text.substring(0, maxLen) : text;
}

float LinkParameter::getValueForText(const juce::String& text) const {
  double v = 0;
  if (spec_.parse(text.toStdString(), v)) return static_cast<float>(spec_.toNorm(v));
  return getValue();
}

int LinkParameter::getNumSteps() const {
  if (spec_.type == sk::ParamType::Float) return AudioProcessorParameter::getNumSteps();
  const double step = spec_.step > 0 ? spec_.step : 1;
  return std::max(2, static_cast<int>(std::lround((spec_.max - spec_.min) / step)) + 1);
}

juce::StringArray LinkParameter::getAllValueStrings() const {
  juce::StringArray out;
  for (const auto& c : spec_.choices) out.add(juce::String::fromUTF8(c.c_str()));
  return out;
}

// ---- Processor ------------------------------------------------------------------

Processor::Processor()
    : AudioProcessor(BusesProperties().withOutput("Output", juce::AudioChannelSet::stereo(), true)) {
  owned_ = sk::makeEngine();
  if (owned_->info().features.multi) {
    multi_ = sk::makeMulti();
    owned_.reset();
  }
  const int parts = partCount();
  perPart_ = engine(0).params().size();
  inGesture_ = std::vector<std::atomic<bool>>(static_cast<std::size_t>(perPart_ * parts));
  // Part-major, so a plain synth's list (and part 1 of a multi) is exactly the engine's.
  for (int part = 0; part < parts; ++part) {
    auto& store = engine(part).params();
    for (int i = 0; i < store.size(); ++i) {
      auto* p = new Parameter(store, i, part);
      params_.push_back(p);
      addParameter(p);
    }
  }
  if (multi_) {
    // Mute and solo per part first (as before the bus, so their places don't
    // move), then each part's send, then the shared bus (API.md §5b).
    auto add = [&](int part, MixParameter::Kind k) {
      auto* m = new MixParameter(part, k);
      mix_.push_back(m);
      addParameter(m);
    };
    for (int part = 0; part < parts; ++part)
      for (auto k : {MixParameter::Mute, MixParameter::Solo}) add(part, k);
    for (int part = 0; part < parts; ++part) add(part, MixParameter::Send);
    for (auto k : {MixParameter::BusOn, MixParameter::BusSpace, MixParameter::BusLevel, MixParameter::BusDecay, MixParameter::BusSize, MixParameter::BusDamping})
      add(-1, k);
    for (auto k : {MixParameter::MasterLevel, MixParameter::MasterPan, MixParameter::MasterTune}) add(MixParameter::kMaster, k);
    // The multi's EQ last, so every parameter before it keeps its place.
    for (auto k : {MixParameter::EqOn, MixParameter::EqHp, MixParameter::EqHpSlope, MixParameter::EqLp, MixParameter::EqLpSlope}) add(MixParameter::kEq, k);
    for (int b = 0; b < sk::dsp::kEqBands; ++b)
      for (auto k : {MixParameter::EqBandFreq, MixParameter::EqBandGain, MixParameter::EqBandQ}) add(MixParameter::kEqBand0 - b, k);
    mixAgreed_.assign(mix_.size(), 0.f);
    // Linked controls' shared values (API.md §5b) after everything else.
    for (int k = 0; k < multi_->linkCount(); ++k) {
      auto* lp = new LinkParameter(engine(0).params().spec(multi_->linkParam(k)), k);
      lp->onSet = [this](int link, double value) {
        const uint32_t follow = linkFollow_[static_cast<std::size_t>(link)].load(std::memory_order_relaxed);
        const int index = multi_->linkParam(link);
        for (int p = 0; p < partCount(); ++p)
          if ((follow >> p) & 1u) engine(p).params().set(index, value);
      };
      links_.push_back(lp);
      addParameter(lp);
    }
    linkAgreed_.assign(links_.size(), 0.f);
  }
  events_.reserve(4096);
  uiState_ = juce::var(new juce::DynamicObject());
  startTimerHz(30);

  // A new instance starts on the Init preset, like the browser page does:
  // presets/init.json, else the first init.json in a category folder.
  int count = 0;
  const sk::EmbeddedPreset* presets = sk::embeddedPresets(count);
  int init = -1;
  for (int i = 0; i < count; ++i) {
    const juce::String path(presets[i].path);
    if (path == "presets/init.json") { init = i; break; }
    if (init < 0 && (path == "init.json" || path.endsWith("/init.json"))) init = i;
  }
  if (init >= 0) {
    sk::Json patch;
    if (sk::Json::tryParse(presets[init].json, patch)) engine(0).loadPatch(patch);
  }
  seedMix();
}

Processor::~Processor() { stopTimer(); }

void Processor::timerCallback() {
  std::vector<bool> seen(params_.size(), false);
  for (int part = 0; part < partCount(); ++part) {
    int index = 0;
    while (engine(part).takeParamChange(index)) {
      if (index < 0 || index >= perPart_) continue;
      const auto k = slot(part, index);
      if (seen[k]) continue;
      seen[k] = true;
      auto* p = params_[k];
      const bool wrap = !inGesture_[k].load();
      if (wrap) p->beginChangeGesture();
      p->sendValueChangedMessageToListeners(p->getValue());
      if (wrap) p->endChangeGesture();
    }
  }
  syncMix();
}

// The host's mix parameters (mute, solo, send, the bus) and the layout are two copies of one thing;
// whichever moved since they last agreed wins.
void Processor::syncMix() {
  if (!multi_) return;
  std::lock_guard<std::mutex> g(engineMutex_);
  // The host's moves first (they win), then the window's.
  if (pullHostMixLocked()) notifyLinkedParams();
  const auto lay = multi_->layout();
  for (std::size_t k = 0; k < mix_.size(); ++k) {
    auto* m = mix_[k];
    const float now = m->fromLayout(lay);
    if (std::fabs(m->getValue() - mixAgreed_[k]) <= 1e-6f && std::fabs(now - mixAgreed_[k]) > 1e-4f) {
      m->beginChangeGesture();
      m->setValue(now);
      m->sendValueChangedMessageToListeners(m->getValue());
      m->endChangeGesture();
      mixAgreed_[k] = m->getValue();
    }
  }
  for (std::size_t k = 0; k < links_.size(); ++k) {
    auto* lp = links_[k];
    const float now = static_cast<float>(lp->spec().toNorm(lay.links.value[k]));
    if (std::fabs(lp->getValue() - linkAgreed_[k]) <= 1e-6f && std::fabs(now - linkAgreed_[k]) > 1e-6f) {
      lp->beginChangeGesture();
      lp->seed(now);
      lp->sendValueChangedMessageToListeners(lp->getValue());
      lp->endChangeGesture();
      linkAgreed_[k] = lp->getValue();
    }
  }
  refreshLinksLocked();
}

void Processor::refreshLinksLocked() {
  const auto& lay = multi_->layout();
  for (std::size_t k = 0; k < links_.size(); ++k) {
    uint32_t follow = 0;
    if (lay.links.on && ((lay.links.active >> k) & 1u))
      for (int p = 0; p < std::min(lay.parts, partCount()); ++p)
        if (!((lay.part[static_cast<std::size_t>(p)].unlinked >> k) & 1u)) follow |= 1u << p;
    linkFollow_[k].store(follow, std::memory_order_relaxed);
  }
}

void Processor::notifyLinkedParams() {
  if (!multi_) return;
  for (int k = 0; k < multi_->linkCount(); ++k)
    for (int p = 0; p < partCount(); ++p) {
      auto* prm = params_[slot(p, multi_->linkParam(k))];
      prm->sendValueChangedMessageToListeners(prm->getValue());
    }
}

bool Processor::pullHostMixLocked() {
  auto lay = multi_->layout();
  bool fromHost = false;
  for (std::size_t k = 0; k < mix_.size(); ++k) {
    const float host = mix_[k]->getValue();
    if (std::fabs(host - mixAgreed_[k]) > 1e-6f) {
      mix_[k]->toLayout(host, lay);
      mixAgreed_[k] = host;
      fromHost = true;
    }
  }
  for (std::size_t k = 0; k < links_.size(); ++k) {
    const float host = links_[k]->getValue();
    if (std::fabs(host - linkAgreed_[k]) > 1e-6f) {
      lay.links.value[k] = links_[k]->spec().fromNorm(host);
      linkAgreed_[k] = host;
      fromHost = true;
    }
  }
  if (fromHost) {
    multi_->setLayout(lay);
    layoutSerial_.fetch_add(1);
  }
  return fromHost;
}

void Processor::seedMix() {
  if (!multi_) return;
  std::lock_guard<std::mutex> g(engineMutex_);
  seedMixLocked();
}

void Processor::seedMixLocked() {
  const auto& lay = multi_->layout();
  for (std::size_t k = 0; k < mix_.size(); ++k) {
    mix_[k]->setValue(mix_[k]->fromLayout(lay));
    mixAgreed_[k] = mix_[k]->getValue();
  }
  for (std::size_t k = 0; k < links_.size(); ++k) {
    links_[k]->seed(static_cast<float>(links_[k]->spec().toNorm(lay.links.value[k])));
    linkAgreed_[k] = links_[k]->getValue();
  }
  refreshLinksLocked();
}

sk::Json Processor::unusedMixLocked() const {
  const auto& lay = multi_->layout();
  sk::Json slots = sk::Json::array();
  for (int p = lay.parts; p < sk::kMaxParts; ++p) {
    const sk::PartSettings& s = lay.part[static_cast<std::size_t>(p)];
    if (!s.mute && !s.solo && s.sendDb == 0.f) continue;
    sk::Json o = sk::Json::object();
    o["part"] = p;
    if (s.mute) o["mute"] = true;
    if (s.solo) o["solo"] = true;
    if (s.sendDb != 0.f) o["send"] = s.sendDb;
    slots.push(o);
  }
  return slots;
}

void Processor::applyUnusedMixLocked(const sk::Json& slots) {
  auto lay = multi_->layout();
  bool any = false;
  for (const auto& o : slots.items()) {
    const int p = static_cast<int>(o["part"].number(-1));
    if (p < lay.parts || p >= sk::kMaxParts) continue;   // a part in use has its own, in the multi
    sk::PartSettings& s = lay.part[static_cast<std::size_t>(p)];
    s.mute = o["mute"].boolean(false);
    s.solo = o["solo"].boolean(false);
    s.sendDb = static_cast<float>(o["send"].number(0));
    any = true;
  }
  if (any) multi_->setLayout(lay);
}

const juce::String Processor::getName() const {
  return juce::String::fromUTF8((multi_ ? multi_->info() : owned_->info()).name.c_str());
}

bool Processor::isBusesLayoutSupported(const BusesLayout& layouts) const {
  if (layouts.inputBuses.size() > 0 && !layouts.getMainInputChannelSet().isDisabled()) return false;
  const auto out = layouts.getMainOutputChannelSet();
  return out == juce::AudioChannelSet::stereo() || out == juce::AudioChannelSet::mono();
}

void Processor::prepareToPlay(double sampleRate, int maxBlock) {
  if (multi_) multi_->prepare(sampleRate, std::max(32, maxBlock));
  else owned_->prepare(sampleRate, std::max(32, maxBlock));
}

void Processor::releaseResources() {
  if (multi_) multi_->releaseResources();
  else owned_->releaseResources();
}

void Processor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) {
  juce::ScopedNoDenormals noDenormals;
  const int n = buffer.getNumSamples();
  if (n <= 0) return;

  // Events: the window's keyboard first (at the block start), then the host's.
  events_.clear();
  {
    const auto scope = uiFifo_.read(uiFifo_.getNumReady());
    auto take = [&](int start, int count) {
      for (int k = start; k < start + count; ++k) {
        sk::MidiEvent e;
        if (events_.size() < events_.capacity() && sk::MidiEvent::fromBytes(uiMidi_[static_cast<std::size_t>(k)].data(), 3, 0, e))
          events_.push_back(e);
      }
    };
    take(scope.startIndex1, scope.blockSize1);
    take(scope.startIndex2, scope.blockSize2);
  }
  for (const auto meta : midi) {
    if (events_.size() >= events_.capacity()) break;
    sk::MidiEvent e;
    const int pos = juce::jlimit(0, n - 1, meta.samplePosition);
    if (sk::MidiEvent::fromBytes(meta.data, meta.numBytes, pos, e)) events_.push_back(e);
  }
  midi.clear();

  sk::HostTransport t;
  if (auto* head = getPlayHead()) {
    if (auto pos = head->getPosition()) {
      if (auto bpm = pos->getBpm()) {
        t.valid = true;
        t.source = sk::TempoSource::Daw;
        t.bpm = *bpm;
        t.playing = pos->getIsPlaying();
        if (auto sig = pos->getTimeSignature()) {
          t.timeSigNum = sig->numerator;
          t.timeSigDen = sig->denominator;
        }
        if (auto ppq = pos->getPpqPosition()) t.beat = *ppq;
        else t.playing = false;  // no position to follow: run the kit's own clock
        const double bpb = t.timeSigNum * 4.0 / std::max(1, t.timeSigDen);
        if (auto bar = pos->getPpqPositionOfLastBarStart()) t.barStart = *bar;
        else t.barStart = std::floor(t.beat / bpb + 1e-9) * bpb;
      }
    }
  }

  const int nOut = std::min(2, buffer.getNumChannels());
  float* outs[2] = {buffer.getWritePointer(0), nOut > 1 ? buffer.getWritePointer(1) : nullptr};
  for (int c = nOut; c < buffer.getNumChannels(); ++c) buffer.clear(c, 0, n);
  if (nOut == 0) return;
  if (multi_) multi_->process(outs, nOut, n, events_.data(), static_cast<int>(events_.size()), t);
  else owned_->process(outs, nOut, n, events_.data(), static_cast<int>(events_.size()), t);

  // Meters for the window.
  float peak = peak_.load(std::memory_order_relaxed);
  int sp = scopePos_.load(std::memory_order_relaxed);
  const float* l = outs[0];
  for (int i = 0; i < n; ++i) {
    peak = std::max(peak, std::fabs(l[i]));
    scope_[static_cast<std::size_t>(sp)].store(l[i], std::memory_order_relaxed);
    sp = (sp + 1) % kScopeSize;
  }
  scopePos_.store(sp, std::memory_order_release);
  peak_.store(peak, std::memory_order_relaxed);
  const auto& tr = engine(0).transport();
  beat_.store(tr.beat, std::memory_order_relaxed);
  bpm_.store(tr.bpm, std::memory_order_relaxed);
  playing_.store(tr.playing, std::memory_order_relaxed);
  num_.store(tr.timeSigNum, std::memory_order_relaxed);
  den_.store(tr.timeSigDen, std::memory_order_relaxed);
}

juce::AudioProcessorEditor* Processor::createEditor() { return makeEditor(*this); }

// ---- state ----------------------------------------------------------------------

void Processor::getStateInformation(juce::MemoryBlock& dest) {
  sk::Json state = sk::Json::object();
  state["format"] = kStateFormat;
  {
    std::lock_guard<std::mutex> g(engineMutex_);
    // Version 2 holds a whole multi; a synth without one still writes 1.
    state["version"] = multi_ ? 2 : 1;
    if (multi_) {
      // A host's move that the timer hasn't applied yet is saved too.
      pullHostMixLocked();
      state["multi"] = multi_->save();
      sk::Json unused = unusedMixLocked();
      if (unused.size() > 0) state["unusedMix"] = unused;
    } else {
      state["patch"] = owned_->savePatch();
    }
  }
  state["ui"] = toSk(uiState());
  const std::string text = state.dump(2);
  dest.replaceAll(text.data(), text.size());
}

void Processor::setStateInformation(const void* data, int size) {
  if (data == nullptr || size <= 0) return;
  sk::Json state;
  if (!sk::Json::tryParse(std::string(static_cast<const char*>(data), static_cast<std::size_t>(size)), state)) return;
  // Our own wrapper, or a bare patch or multi (e.g. a preset file dropped in by hand).
  const bool wrapped = state.isObject() && state.contains("format") && state["format"].isString() &&
                       state["format"].string() == kStateFormat;
  const bool bareMulti = !wrapped && state.isObject() && state.contains("format") && state["format"].isString() &&
                         state["format"].string() == "sk.multi";
  {
    std::lock_guard<std::mutex> g(engineMutex_);
    if (multi_) {
      if (wrapped && state.contains("multi")) multi_->load(state["multi"]);
      else if (bareMulti) multi_->load(state);
      else {
        // A single patch (version 1, from before the multi): part 1, alone.
        sk::Json one;
        if (sk::Json::tryParse(R"({"format":"sk.multi","version":1,"parts":[{"patch":)" + (wrapped ? state["patch"] : state).dump(0) + "}]}", one))
          multi_->load(one);
      }
      if (wrapped && state["unusedMix"].isArray()) applyUnusedMixLocked(state["unusedMix"]);
      // In the same lock as the load: the timer's syncMix can't come between
      // and push the host's old values into the new layout.
      seedMixLocked();
    } else if (!bareMulti && !(wrapped && !state.contains("patch"))) {
      owned_->loadPatch(wrapped ? state["patch"] : state);
    }
  }
  setUiState(wrapped && state.contains("ui") ? toJuce(state["ui"]) : juce::var(new juce::DynamicObject()));
  notifyAllParams();
  layoutSerial_.fetch_add(1);
  stateSerial_.fetch_add(1);
}

juce::var Processor::uiState() const {
  std::lock_guard<std::mutex> g(uiStateMutex_);
  return uiState_;
}

void Processor::setUiState(const juce::var& ui) {
  std::lock_guard<std::mutex> g(uiStateMutex_);
  uiState_ = ui.isObject() ? ui : juce::var(new juce::DynamicObject());
}

// ---- from the window --------------------------------------------------------------

void Processor::setParamFromUi(int part, int index, double value) {
  if (part < 0 || part >= partCount() || index < 0 || index >= perPart_) return;
  auto& store = engine(part).params();
  store.set(index, value);
  const auto k = slot(part, index);
  auto* p = params_[k];
  const bool wrap = !inGesture_[k].load();
  if (wrap) p->beginChangeGesture();
  p->sendValueChangedMessageToListeners(static_cast<float>(store.getNorm(index)));
  if (wrap) p->endChangeGesture();
}

void Processor::gesture(int part, int index, bool starting) {
  if (part < 0 || part >= partCount() || index < 0 || index >= perPart_) return;
  const auto k = slot(part, index);
  auto& flag = inGesture_[k];
  if (flag.exchange(starting) == starting) return;
  if (starting) params_[k]->beginChangeGesture();
  else params_[k]->endChangeGesture();
}

sk::LoadResult Processor::loadPatchFromUi(int part, const sk::Json& patch) {
  sk::LoadResult r;
  if (part < 0 || part >= partCount()) { r.ok = false; r.error = "no such part"; return r; }
  {
    std::lock_guard<std::mutex> g(engineMutex_);
    r = engine(part).loadPatch(patch);
    if (r.ok && multi_) multi_->applyLinks(part);   // linked controls keep their shared values (API.md §5b)
  }
  if (r.ok) notifyAllParams();
  return r;
}

void Processor::setLayoutFromUi(const sk::Json& layout) {
  if (!multi_) return;
  {
    std::lock_guard<std::mutex> g(engineMutex_);
    multi_->setLayoutJson(layout);
    refreshLinksLocked();
  }
  // The host's mute/solo follow on the next tick (syncMix); its view of the
  // parts' linked parameters now.
  notifyLinkedParams();
}

sk::LoadResult Processor::loadMultiFromUi(const sk::Json& multi) {
  sk::LoadResult r;
  if (!multi_) { r.ok = false; r.error = "this synth has no multi"; return r; }
  {
    std::lock_guard<std::mutex> g(engineMutex_);
    r = multi_->load(multi);
  }
  if (r.ok) { seedMix(); notifyAllParams(); }
  return r;
}

sk::Json Processor::multiJson() {
  std::lock_guard<std::mutex> g(engineMutex_);
  return multi_->save();
}

sk::Json Processor::layoutJson() {
  std::lock_guard<std::mutex> g(engineMutex_);
  return multi_->layoutJson();
}

void Processor::notifyAllParams() {
  for (auto* p : params_) p->sendValueChangedMessageToListeners(p->getValue());
  for (auto* m : mix_) m->sendValueChangedMessageToListeners(m->getValue());
  for (auto* l : links_) l->sendValueChangedMessageToListeners(l->getValue());
  updateHostDisplay(ChangeDetails().withNonParameterStateChanged(true));
}

void Processor::queueUiMidi(uint8_t status, uint8_t d1, uint8_t d2) {
  const auto scope = uiFifo_.write(1);
  if (scope.blockSize1 > 0) uiMidi_[static_cast<std::size_t>(scope.startIndex1)] = {status, d1, d2};
  else if (scope.blockSize2 > 0) uiMidi_[static_cast<std::size_t>(scope.startIndex2)] = {status, d1, d2};
}

MeterSnapshot Processor::meters() {
  MeterSnapshot m;
  auto stats = multi_ ? multi_->takeStats() : owned_->takeStats();
  m.voices = stats.activeVoices;
  m.limiterDb = stats.limiterReductionDb;
  m.clip = stats.peakBeforeLimiterDb > 0;
  if (multi_) {
    multi_->takePartPeaks(m.parts.data(), sk::kMaxParts);
    multi_->keyParts(m.keys.data());
  }
  m.peak = peak_.exchange(0);
  m.beat = beat_.load();
  m.bpm = bpm_.load();
  m.playing = playing_.load();
  m.num = num_.load();
  m.den = den_.load();
  return m;
}

void Processor::readScope(float* dest, int n) const {
  n = std::min(n, kScopeSize);
  const int end = scopePos_.load(std::memory_order_acquire);
  for (int i = 0; i < n; ++i) {
    const int k = ((end - n + i) % kScopeSize + kScopeSize) % kScopeSize;
    dest[i] = scope_[static_cast<std::size_t>(k)].load(std::memory_order_relaxed);
  }
}

}  // namespace skplugin

// JUCE's entry point.
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new skplugin::Processor(); }
