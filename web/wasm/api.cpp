// C API exported to JavaScript by the WebAssembly build. Two instances of the
// same module run in the browser: one on the AudioWorklet thread (makes the
// sound) and one on the page (the UI's model: formatting, patches,
// validation). Strings cross the boundary as NUL-terminated UTF-8; returned
// strings stay valid until the next call that returns a string.
#include <synthkit/engine.h>
#include <synthkit/multi.h>
#include <synthkit/pack.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#define SK_EXPORT(name) extern "C" __attribute__((export_name(#name)))

extern "C" __attribute__((import_module("env"), import_name("sk_log"))) void js_log(const char* msg, int len);

namespace {

// A synth with features.multi runs as a Multi (API.md §5b), even for one
// part: a multi of one part sounds like the engine. gEngine is the *selected*
// part, which every single-engine export below works on, so the page edits
// one part at a time. Without the feature, gEngine is the engine itself.
std::unique_ptr<sk::Engine> gOwned;
std::unique_ptr<sk::Multi> gMulti;
sk::Engine* gEngine = nullptr;
int gPart = 0;
std::string gStr;
std::vector<sk::MidiEvent> gEvents;
std::vector<float> gL, gR;
std::vector<float> gClickL, gClickR;   // the metronome apart from the sound (sk_separate_click)
bool gClickApart = false;
float gStats[8] = {};
float gPartPeaks[sk::kMaxParts] = {};
uint8_t gKeyParts[128] = {};
// Mod meters, sized once in sk_init so reading them on the audio thread doesn't allocate.
std::vector<float> gMeters;
std::size_t gMeterSources = 0, gMeterParams = 0;
// Messages to the page, drained after each block from every part:
// [part, index, count, v0..v3] each.
constexpr int kMsgBatch = 64, kMsgStride = 7;
float gMsgOut[kMsgBatch * kMsgStride] = {};

const char* ret(std::string s) {
  gStr = std::move(s);
  return gStr.c_str();
}

void onError(const char* msg) { js_log(msg, static_cast<int>(std::strlen(msg))); }

sk::Json specJson(const sk::ParamSpec& s) {
  sk::Json j = sk::Json::object();
  j["id"] = s.id;
  j["name"] = s.name;
  j["unit"] = s.unit;
  j["group"] = s.group;
  const char* types[] = {"float", "int", "choice", "toggle"};
  j["type"] = types[static_cast<int>(s.type)];
  j["min"] = s.min;
  j["max"] = s.max;
  j["def"] = s.def;
  j["step"] = s.step;
  const char* curves[] = {"linear", "log", "exp"};
  j["curve"] = curves[static_cast<int>(s.curve)];
  if (!s.choices.empty()) j["choices"] = sk::Json(s.choices);
  j["modulatable"] = s.modulatable;
  j["hidden"] = s.hidden;
  j["kit"] = s.kit;
  if (!s.controllers.empty()) {
    sk::Json cs = sk::Json::array();
    for (auto& c : s.controllers) {
      sk::Json cj = sk::Json::object();
      cj["cc"] = c.cc;
      cj["lo"] = c.lo;
      cj["hi"] = c.hi;
      cs.push(cj);
    }
    j["controllers"] = cs;
  }
  return j;
}

}  // namespace

SK_EXPORT(sk_init) int sk_init() {
  if (gEngine) return 1;
  sk::setErrorHandler(onError);
  gOwned = sk::makeEngine();
  if (gOwned->info().features.multi) {
    gOwned.reset();
    gMulti = sk::makeMulti();
    gEngine = &gMulti->part(0);
  } else {
    gEngine = gOwned.get();
  }
  gEvents.reserve(1024);
  gMeterSources = gEngine->modSources().size();
  gMeterParams = static_cast<std::size_t>(gEngine->params().size());
  gMeters.assign(gMeterSources + gMeterParams + static_cast<std::size_t>(gEngine->shapeCount()) * 2 + static_cast<std::size_t>(gEngine->seqLaneCount()) * 4, 0.f);
  return 1;
}

SK_EXPORT(sk_alloc) void* sk_alloc(int n) { return std::malloc(static_cast<std::size_t>(n > 0 ? n : 1)); }
SK_EXPORT(sk_free) void sk_free(void* p) { std::free(p); }

// The sample pack (API.md §5c): room for it, which the caller fills before
// sk_prepare. Once, for the copy that makes the sound. Null: no memory.
SK_EXPORT(sk_pack_alloc) void* sk_pack_alloc(int n) {
  if (n <= 0 || !sk::pack().empty()) return nullptr;
  void* p = std::aligned_alloc(16, (static_cast<std::size_t>(n) + 15) & ~std::size_t{15});
  if (p) sk::setPack({static_cast<const unsigned char*>(p), static_cast<std::size_t>(n)});
  return p;
}

// Everything the UI needs to build itself: synth identity, parameter specs,
// factory presets and custom-state ids.
SK_EXPORT(sk_info) const char* sk_info() {
  const auto& info = gEngine->info();
  sk::Json j = sk::Json::object();
  sk::Json s = sk::Json::object();
  s["id"] = info.id;
  s["name"] = info.name;
  s["vendor"] = info.vendor;
  s["version"] = info.version;
  s["voices"] = info.features.voices;
  s["voiceModes"] = sk::Json(info.features.voiceModes);
  s["standardEnvelopes"] = info.features.standardEnvelopes;
  s["ampEnv"] = info.features.ampEnv;
  s["arp"] = info.features.arp;
  s["multi"] = info.features.multi;
  s["tuning"] = info.features.tuning;
  s["scale"] = !info.features.scale ? "none" : info.features.scaleFull ? "full" : "simple";
  s["maxParts"] = gMulti ? gMulti->maxParts() : 1;
  s["tempoInPatch"] = info.features.tempoInPatch;
  s["fxBypass"] = info.features.fxBypass;
  {
    sk::Json snd = sk::Json::array();
    for (const char* name : sk::kMetronomeSounds) snd.push(sk::Json(std::string(name)));
    s["metronomeSounds"] = snd;   // the metronome (API.md §7): the page's sound menu
  }
  s["categories"] = sk::Json(info.categories);
  // Keyswitches (API.md §4) and the zone a voice gets in a multi (§5b), for the
  // keyboard, the zone editor and Add voice.
  if (info.keyswitches.lo >= 0) {
    sk::Json ks = sk::Json::object();
    ks["lo"] = info.keyswitches.lo;
    ks["hi"] = info.keyswitches.hi;
    sk::Json names = sk::Json::object();
    for (const auto& [key, name] : info.keyswitches.names) names[std::to_string(key)] = name;
    ks["names"] = names;
    s["keyswitches"] = ks;
  }
  if (info.defaultZone.isObject()) s["defaultZone"] = info.defaultZone;
  // Linked controls (API.md §5b): the ones a multi can link, and those on the
  // Linked bar when linking is first turned on.
  if (!info.links.params.empty()) {
    sk::Json ln = sk::Json::object();
    ln["params"] = sk::Json(info.links.params);
    ln["default"] = sk::Json(info.links.defaults);
    s["links"] = ln;
  }
  j["synth"] = s;
  sk::Json params = sk::Json::array();
  auto& ps = gEngine->params();
  for (int i = 0; i < ps.size(); ++i) params.push(specJson(ps.spec(i)));
  j["params"] = params;
  sk::Json presets = sk::Json::array();
  int n = 0;
  const sk::EmbeddedPreset* p = sk::embeddedPresets(n);
  for (int i = 0; i < n; ++i) {
    sk::Json pj;
    std::string err;
    sk::Json entry = sk::Json::object();
    entry["path"] = p[i].path;
    if (sk::Json::tryParse(p[i].json, pj, &err)) entry["patch"] = pj;
    else entry["error"] = err;
    presets.push(entry);
  }
  j["presets"] = presets;
  sk::Json multis = sk::Json::array();
  const sk::EmbeddedPreset* mp = sk::embeddedMultis(n);
  for (int i = 0; i < n; ++i) {
    sk::Json mj;
    std::string err;
    sk::Json entry = sk::Json::object();
    entry["path"] = mp[i].path;
    if (sk::Json::tryParse(mp[i].json, mj, &err)) entry["multi"] = mj;
    else entry["error"] = err;
    multis.push(entry);
  }
  j["multis"] = multis;
  // The scale library (API.md §4c), as patches store scales; what this synth offers.
  sk::Json scales = sk::Json::array();
  for (const auto& sc : sk::scaleLibrary()) {
    const auto& only = gEngine->info().scales;
    if (only.empty() || std::find(only.begin(), only.end(), sc.name) != only.end() || std::find(only.begin(), only.end(), sc.group) != only.end())
      scales.push(sk::scaleToJson(sc)["scale"]);
  }
  j["scales"] = scales;
  // The shared bus's spaces (API.md §5b, §8b), in kReverbSpaces order.
  sk::Json spaces = sk::Json::array();
  for (int i = 0; i < sk::dsp::kReverbSpaceCount; ++i) spaces.push(sk::dsp::kReverbSpaces[i].name);
  j["spaces"] = spaces;
  j["custom"] = sk::Json(gEngine->customIds());
  j["messages"] = sk::Json(gEngine->messageIds());
  sk::Json mod = sk::Json::object();
  sk::Json srcs = sk::Json::array();
  for (const auto& d : gEngine->modSources()) {
    sk::Json sj = sk::Json::object();
    sj["id"] = d.id;
    sj["name"] = d.name;
    sj["perVoice"] = d.perVoice;
    sj["bipolar"] = d.bipolar;
    srcs.push(sj);
  }
  mod["sources"] = srcs;
  mod["slots"] = gEngine->modSlots();
  mod["lfos"] = gEngine->lfoCount();
  mod["shapes"] = gEngine->shapeCount();
  mod["lanes"] = gEngine->seqLaneCount();
  j["mod"] = mod;
  return ret(j.dump(0));
}

SK_EXPORT(sk_prepare) void sk_prepare(double sampleRate, int maxBlock) {
  gL.assign(static_cast<std::size_t>(maxBlock), 0.f);
  gR.assign(static_cast<std::size_t>(maxBlock), 0.f);
  gClickL.assign(static_cast<std::size_t>(maxBlock), 0.f);
  gClickR.assign(static_cast<std::size_t>(maxBlock), 0.f);
  float* cl = gClickApart ? gClickL.data() : nullptr;
  float* cr = gClickApart ? gClickR.data() : nullptr;
  if (gMulti) gMulti->setClickOutput(cl, cr);
  else gEngine->setClickOutput(cl, cr);
  if (gMulti) gMulti->prepare(sampleRate, maxBlock);
  else gEngine->prepare(sampleRate, maxBlock);
}
SK_EXPORT(sk_left) float* sk_left() { return gL.data(); }
SK_EXPORT(sk_right) float* sk_right() { return gR.data(); }

SK_EXPORT(sk_midi) void sk_midi(int sample, int status, int d1, int d2) {
  if (gEvents.size() >= gEvents.capacity()) return;
  uint8_t b[3] = {static_cast<uint8_t>(status), static_cast<uint8_t>(d1), static_cast<uint8_t>(d2)};
  sk::MidiEvent e;
  if (sk::MidiEvent::fromBytes(b, 3, sample, e)) gEvents.push_back(e);
}

// source: 0 the page's tempo controls, 1 MIDI clock (API.md §7).
SK_EXPORT(sk_process) void sk_process(int frames, double bpm, int playing, double beat, int num, int den, int source) {
  sk::HostTransport t;
  t.valid = true;
  t.source = source == 1 ? sk::TempoSource::MidiClock : sk::TempoSource::Browser;
  t.bpm = bpm;
  t.playing = playing != 0;
  t.beat = beat;
  t.timeSigNum = num;
  t.timeSigDen = den;
  double bpb = num * 4.0 / (den > 0 ? den : 4);
  t.barStart = std::floor(beat / bpb + 1e-9) * bpb;
  float* outs[2] = {gL.data(), gR.data()};
  int n = frames < static_cast<int>(gL.size()) ? frames : static_cast<int>(gL.size());
  if (gMulti) gMulti->process(outs, 2, n, gEvents.data(), static_cast<int>(gEvents.size()), t);
  else gEngine->process(outs, 2, n, gEvents.data(), static_cast<int>(gEvents.size()), t);
  gEvents.clear();
}

SK_EXPORT(sk_param_count) int sk_param_count() { return gEngine->params().size(); }
SK_EXPORT(sk_set_param) void sk_set_param(int i, double v) { gEngine->params().set(i, v); }
SK_EXPORT(sk_get_param) double sk_get_param(int i) { return gEngine->params().get(i); }
SK_EXPORT(sk_to_norm) double sk_to_norm(int i, double v) { return gEngine->params().spec(i).toNorm(v); }
SK_EXPORT(sk_from_norm) double sk_from_norm(int i, double n) { return gEngine->params().spec(i).fromNorm(n); }
SK_EXPORT(sk_clamp) double sk_clamp(int i, double v) { return gEngine->params().spec(i).clamp(v); }
SK_EXPORT(sk_format) const char* sk_format(int i, double v) { return ret(gEngine->params().spec(i).format(v)); }
SK_EXPORT(sk_parse) double sk_parse(int i, const char* text) {
  double v;
  return gEngine->params().spec(i).parse(text, v) ? v : NAN;
}

// Returns {"ok":…, "error":…, "warnings":[…]}.
SK_EXPORT(sk_load_patch) const char* sk_load_patch(const char* text) {
  sk::Json r = sk::Json::object();
  sk::Json patch;
  std::string err;
  if (!sk::Json::tryParse(text, patch, &err)) {
    r["ok"] = false;
    r["error"] = err;
    return ret(r.dump(0));
  }
  auto res = gEngine->loadPatch(patch);
  if (res.ok && gMulti) gMulti->applyLinks(gPart);   // a linked control keeps its shared value (API.md §5b)
  r["ok"] = res.ok;
  if (!res.ok) r["error"] = res.error;
  r["warnings"] = sk::Json(res.warnings);
  return ret(r.dump(0));
}

SK_EXPORT(sk_save_patch) const char* sk_save_patch() { return ret(gEngine->savePatch().dump(2)); }

SK_EXPORT(sk_set_name) void sk_set_name(const char* name) { gEngine->patchMeta().name = name; }
SK_EXPORT(sk_set_category) void sk_set_category(const char* category) { gEngine->patchMeta().category = category; }

SK_EXPORT(sk_get_custom) const char* sk_get_custom(const char* id) { return ret(gEngine->customState(id).dump(0)); }
SK_EXPORT(sk_set_custom) int sk_set_custom(const char* id, const char* json) {
  sk::Json v;
  if (!sk::Json::tryParse(json, v)) return 0;
  return gEngine->setCustomState(id, v) ? 1 : 0;
}

// [activeVoices, limiterReductionDb, peakBeforeLimiterDb, droppedEvents, steals]
SK_EXPORT(sk_stats) float* sk_stats() {
  auto s = gMulti ? gMulti->takeStats() : gEngine->takeStats();
  gStats[0] = static_cast<float>(s.activeVoices);
  gStats[1] = s.limiterReductionDb;
  gStats[2] = s.peakBeforeLimiterDb;
  gStats[3] = static_cast<float>(s.droppedEvents);
  gStats[4] = static_cast<float>(s.steals);
  return gStats;
}

// Each part's loudest sample since the last call (linear; API.md §5b), kMaxParts
// values; zeros without a multi.
SK_EXPORT(sk_part_peaks) float* sk_part_peaks() {
  if (gMulti) gMulti->takePartPeaks(gPartPeaks, sk::kMaxParts);
  return gPartPeaks;
}

// Which parts play each key that's down (Multi::keyParts), 128 bytes; zeros
// without a multi.
SK_EXPORT(sk_key_parts) uint8_t* sk_key_parts() {
  if (gMulti) gMulti->keyParts(gKeyParts);
  return gKeyParts;
}

SK_EXPORT(sk_get_mod) const char* sk_get_mod() { return ret(gEngine->modMatrix().dump(0)); }
SK_EXPORT(sk_set_mod) const char* sk_set_mod(const char* json) {
  sk::Json v;
  if (!sk::Json::tryParse(json, v)) return ret("[\"not valid JSON\"]");
  return ret(sk::Json(gEngine->setModMatrix(v)).dump(0));
}
SK_EXPORT(sk_arp_generate) const char* sk_arp_generate(const char* json) {
  sk::Json v;
  if (!sk::Json::tryParse(json ? json : "{}", v)) v = sk::Json::object();
  return ret(sk::arpGeneratePattern(v).dump(0));
}
SK_EXPORT(sk_get_shapes) const char* sk_get_shapes() { return ret(gEngine->shapes().dump(0)); }
SK_EXPORT(sk_set_shapes) const char* sk_set_shapes(const char* json) {
  sk::Json v;
  if (!sk::Json::tryParse(json, v)) return ret("[\"not valid JSON\"]");
  return ret(sk::Json(gEngine->setShapes(v)).dump(0));
}

// Mod meters: [sources…, params… (NaN = unmodulated), (phase, value) per shape,
// position per sequencer lane, key per lane, notes down, their pitch offsets].
SK_EXPORT(sk_mod_meters) float* sk_mod_meters() {
  gEngine->readModMeters(gMeters.data(), gMeters.data() + gMeterSources, gMeters.data() + gMeterSources + gMeterParams);
  float* seq = gMeters.data() + gMeterSources + gMeterParams + static_cast<std::size_t>(gEngine->shapeCount()) * 2;
  const int lanes = gEngine->seqLaneCount();
  gEngine->readSeqPositions(seq);
  gEngine->readSeqNotes(seq + lanes, seq + 2 * lanes, seq + 3 * lanes);
  return gMeters.data();
}
SK_EXPORT(sk_mod_meter_count) int sk_mod_meter_count() { return static_cast<int>(gMeters.size()); }

// A message from the page (API.md §9b), delivered at the next block.
SK_EXPORT(sk_message) int sk_message(int index, int count, double a, double b, double c, double d) {
  const float v[4] = {static_cast<float>(a), static_cast<float>(b), static_cast<float>(c), static_cast<float>(d)};
  return gEngine->sendMessage(index, v, count) ? 1 : 0;
}
// A message for one part, or (part -1) every part in use (API.md §9b). Returns
// how many parts took it (a full queue drops it).
SK_EXPORT(sk_message_to) int sk_message_to(int part, int index, int count, double a, double b, double c, double d) {
  const float v[4] = {static_cast<float>(a), static_cast<float>(b), static_cast<float>(c), static_cast<float>(d)};
  if (!gMulti) return gEngine->sendMessage(index, v, count) ? 1 : 0;
  if (part >= 0) return gMulti->part(std::min(part, gMulti->maxParts() - 1)).sendMessage(index, v, count) ? 1 : 0;
  int n = 0;
  for (int p = 0; p < gMulti->layout().parts; ++p) n += gMulti->part(p).sendMessage(index, v, count) ? 1 : 0;
  return n;
}
// Messages every part posted since the last call (so none fills up while
// another is selected): returns how many, laid out in sk_message_buffer() as
// [part, index, count, v0, v1, v2, v3] each.
SK_EXPORT(sk_take_messages) int sk_take_messages() {
  int n = 0;
  sk::Message m;
  const int parts = gMulti ? gMulti->maxParts() : 1;
  for (int p = 0; p < parts; ++p) {
    sk::Engine& e = gMulti ? gMulti->part(p) : *gEngine;
    while (n < kMsgBatch && e.takeMessage(m)) {
      float* o = gMsgOut + n * kMsgStride;
      o[0] = static_cast<float>(p);
      o[1] = static_cast<float>(m.id.index);
      o[2] = static_cast<float>(m.count);
      for (int i = 0; i < 4; ++i) o[3 + i] = m.values[static_cast<std::size_t>(i)];
      ++n;
    }
  }
  return n;
}
// Recording automation (API.md §4b), on the selected part.
SK_EXPORT(sk_auto_arm) void sk_auto_arm(int layer, float low, float mid, float high, float modLow, float step) {
  sk::AutomationArm a;
  a.layer = layer; a.low = low; a.mid = mid; a.high = high; a.modLow = modLow; a.step = step;
  gEngine->armAutomation(a);
}
SK_EXPORT(sk_auto_touch) void sk_auto_touch(float v, int down) { if (down) gEngine->touchAutomation(v); else gEngine->releaseAutomation(); }
SK_EXPORT(sk_auto_written) void sk_auto_written() { gEngine->automationWritten(); }
// Every part's moves since the last call: how many, laid out in
// sk_auto_moves_buffer() as [part, kind (0 start, 1 move, 2 end), layer, pattern, step, value] each.
static float gMoves[64 * 6];
SK_EXPORT(sk_auto_moves) int sk_auto_moves() {
  int n = 0;
  sk::AutomationMove m;
  for (int p = 0; p < (gMulti ? gMulti->maxParts() : 1); ++p) {
    sk::Engine& e = gMulti ? gMulti->part(p) : *gEngine;
    while (n < 64 && e.takeAutomationMove(m)) {
      float* o = gMoves + n++ * 6;
      o[0] = static_cast<float>(p); o[1] = static_cast<float>(m.kind); o[2] = static_cast<float>(m.layer);
      o[3] = static_cast<float>(m.pattern); o[4] = m.step; o[5] = m.value;
    }
  }
  return n;
}
SK_EXPORT(sk_auto_moves_buffer) float* sk_auto_moves_buffer() { return gMoves; }
SK_EXPORT(sk_message_buffer) float* sk_message_buffer() { return gMsgOut; }

// Parameters the engine moved (mapped MIDI controllers, ctx.setParam): up to
// kChangeBatch indices into sk_param_change_buffer(); the page reads their
// values with sk_get_param.
constexpr int kChangeBatch = 256;
static int gChangeOut[kChangeBatch];
SK_EXPORT(sk_take_param_changes) int sk_take_param_changes() {
  int n = 0, i = 0;
  const int parts = gMulti ? gMulti->maxParts() : 1;
  for (int p = 0; p < parts; ++p) {
    sk::Engine& e = gMulti ? gMulti->part(p) : *gEngine;
    while (n < kChangeBatch && e.takeParamChange(i)) gChangeOut[n++] = (p << 20) | i;   // part 0 is the plain index
  }
  return n;
}
SK_EXPORT(sk_param_change_buffer) int* sk_param_change_buffer() { return gChangeOut; }

// The patch's tempo (features.tempoInPatch): "" when it has none.
SK_EXPORT(sk_patch_tempo) const char* sk_patch_tempo() {
  double bpm;
  int num, den;
  if (!gEngine->patchTempo(bpm, num, den)) return ret(std::string());
  sk::Json t = sk::Json::object();
  t["bpm"] = bpm;
  t["num"] = num;
  t["den"] = den;
  return ret(t.dump(0));
}
SK_EXPORT(sk_set_patch_tempo) void sk_set_patch_tempo(double bpm, int num, int den) { gEngine->setPatchTempo(bpm, num, den); }

SK_EXPORT(sk_all_notes_off) void sk_all_notes_off() { if (gMulti) gMulti->allNotesOff(); else gEngine->allNotesOff(); }
SK_EXPORT(sk_panic) void sk_panic() { if (gMulti) gMulti->panic(); else gEngine->panic(); }
// The A/B bypass (API.md §8): every effect off while listening; not saved.
SK_EXPORT(sk_set_fx_bypass) void sk_set_fx_bypass(int on) { if (gMulti) gMulti->setFxBypass(on != 0); else gEngine->setFxBypass(on != 0); }
// The metronome (API.md §7), on whatever makes the output: the Multi, else the engine.
SK_EXPORT(sk_set_metronome) void sk_set_metronome(int on, int sound, float volumeDb, int accent) {
  sk::MetronomeSettings m;
  m.on = on != 0;
  m.sound = sound;
  m.volumeDb = volumeDb;
  m.accent = accent != 0;
  if (gMulti) gMulti->setMetronome(m);
  else gEngine->setMetronome(m);
}

// The metronome's click in sk_click_left/right instead of the output, so a
// recording can leave it out (the page's Record). Before sk_prepare.
SK_EXPORT(sk_separate_click) void sk_separate_click(int on) { gClickApart = on != 0; }
SK_EXPORT(sk_click_left) float* sk_click_left() { return gClickL.data(); }
SK_EXPORT(sk_click_right) float* sk_click_right() { return gClickR.data(); }

// Diagnostics (API.md §10a): the engine's recent events and counts, as JSON.
// A Multi's is {"parts": [...]}; a plain engine's is put in the same form.
SK_EXPORT(sk_diagnostics) const char* sk_diagnostics() {
  if (gMulti) return ret(gMulti->diagnostics().dump(0));
  sk::Json d = gEngine->diagnostics();
  d["part"] = 1;
  sk::Json parts = sk::Json::array();
  parts.push(std::move(d));
  sk::Json j = sk::Json::object();
  j["parts"] = std::move(parts);
  return ret(j.dump(0));
}

// ---- Multis (API.md §5b) -------------------------------------------------------------

// The part the single-engine exports act on (0 for a synth without multis).
SK_EXPORT(sk_select_part) int sk_select_part(int part) {
  if (!gMulti) return 0;
  gPart = part < 0 ? 0 : (part >= gMulti->maxParts() ? gMulti->maxParts() - 1 : part);
  gEngine = &gMulti->part(gPart);
  return gPart;
}
SK_EXPORT(sk_get_part) int sk_get_part() { return gPart; }
// A parameter of any part, for values the engine moved.
SK_EXPORT(sk_get_param_of) double sk_get_param_of(int part, int i) {
  return gMulti ? gMulti->part(part).params().get(i) : gEngine->params().get(i);
}

// A part's mod matrix routes (the Linked bar shows which voices modulate a linked control).
SK_EXPORT(sk_get_mod_of) const char* sk_get_mod_of(int part) {
  if (!gMulti || part < 0 || part >= gMulti->maxParts()) return ret(gEngine->modMatrix().dump(0));
  return ret(gMulti->part(part).modMatrix().dump(0));
}

// The layout as JSON: {"parts":[{level, pan, mute, solo}…], "zones":[…]}.
SK_EXPORT(sk_multi_layout) const char* sk_multi_layout() {
  return ret(gMulti ? gMulti->layoutJson().dump(0) : std::string("{}"));
}
// Sets it; returns the warnings (what was dropped) as a JSON array.
SK_EXPORT(sk_set_multi_layout) const char* sk_set_multi_layout(const char* json) {
  sk::Json v;
  if (!gMulti || !sk::Json::tryParse(json, v)) return ret("[\"not valid JSON\"]");
  return ret(sk::Json(gMulti->setLayoutJson(v)).dump(0));
}
// Each part in use: {"name", "category"}, for the parts strip.
SK_EXPORT(sk_part_names) const char* sk_part_names() {
  sk::Json a = sk::Json::array();
  if (gMulti) {
    for (int p = 0; p < gMulti->maxParts(); ++p) {
      sk::Json o = sk::Json::object();
      o["name"] = gMulti->part(p).patchMeta().name;
      o["category"] = gMulti->part(p).patchMeta().category;
      a.push(o);
    }
  }
  return ret(a.dump(0));
}
// The whole multi as JSON (patches and layout), and loading one. Returns
// {"ok", "error", "warnings"} like sk_load_patch.
SK_EXPORT(sk_multi_save) const char* sk_multi_save(const char* name) {
  return ret(gMulti ? gMulti->save(name ? name : "").dump(2) : std::string("{}"));
}
SK_EXPORT(sk_multi_load) const char* sk_multi_load(const char* text) {
  sk::Json r = sk::Json::object();
  sk::Json multi;
  std::string err;
  if (!gMulti) { r["ok"] = false; r["error"] = "this synth has no multis"; return ret(r.dump(0)); }
  if (!sk::Json::tryParse(text, multi, &err)) { r["ok"] = false; r["error"] = err; return ret(r.dump(0)); }
  auto res = gMulti->load(multi);
  r["ok"] = res.ok;
  if (!res.ok) r["error"] = res.error;
  r["warnings"] = sk::Json(res.warnings);
  return ret(r.dump(0));
}
