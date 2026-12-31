#include "synthkit/engine.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

#include "synthkit/error.h"
#include "synthkit/multi.h"   // counterStep

#include "arp.h"
#include "eventlog.h"
#include "metronome.h"
#include "autoplay.h"
#include "seq.h"
#include "modulation.h"
#include <unordered_set>

#if defined(__SSE__) || defined(_M_X64) || defined(_M_IX86)
#include <xmmintrin.h>
#define SK_HAVE_SSE 1
#endif

namespace sk {

// ============================================================== helpers

namespace {

class ScopedNoDenormals {
 public:
  ScopedNoDenormals() {
#if defined(SK_HAVE_SSE)
    saved_ = _mm_getcsr();
    _mm_setcsr(saved_ | 0x8040);  // FTZ | DAZ
#elif defined(__aarch64__) && (defined(__GNUC__) || defined(__clang__))
    uint64_t fpcr;
    __asm__ __volatile__("mrs %0, fpcr" : "=r"(fpcr));
    saved_ = fpcr;
    fpcr |= (1ull << 24);  // FZ
    __asm__ __volatile__("msr fpcr, %0" : : "r"(fpcr));
#endif
  }
  ~ScopedNoDenormals() {
#if defined(SK_HAVE_SSE)
    _mm_setcsr(static_cast<unsigned>(saved_));
#elif defined(__aarch64__) && (defined(__GNUC__) || defined(__clang__))
    uint64_t v = saved_;
    __asm__ __volatile__("msr fpcr, %0" : : "r"(v));
#endif
  }

 private:
  [[maybe_unused]] uint64_t saved_ = 0;
};

bool validCode(const std::string& c) {
  if (c.size() != 4) return false;
  for (unsigned char ch : c) if (ch < 32 || ch > 126) return false;
  return true;
}

std::string capitalize(std::string s) {
  if (!s.empty()) s[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
  return s;
}

void atomicMax(std::atomic<float>& a, float v) {
  float cur = a.load(std::memory_order_relaxed);
  while (v > cur && !a.compare_exchange_weak(cur, v, std::memory_order_relaxed)) {}
}

}  // namespace

// ============================================================== Division

bool Division::parse(std::string_view text, Division& out) {
  std::string t;
  for (char c : text) if (c != ' ') t += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  if (t.empty()) return false;
  auto bars = t.find("bar");
  if (bars != std::string::npos) {
    std::string n = t.substr(0, bars);
    double v = n.empty() ? 1.0 : std::atof(n.c_str());
    if (v <= 0) return false;
    out = Division(v, true);
    return true;
  }
  bool triplet = false, dotted = false;
  if (t.back() == 't') { triplet = true; t.pop_back(); }
  else if (t.back() == '.') { dotted = true; t.pop_back(); }
  auto slash = t.find('/');
  if (slash == std::string::npos) return false;
  double num = std::atof(t.substr(0, slash).c_str());
  double den = std::atof(t.substr(slash + 1).c_str());
  if (num <= 0 || den <= 0) return false;
  Division d(4.0 * num / den);
  if (triplet) d = d.triplet();
  if (dotted) d = d.dotted();
  out = d;
  return true;
}

const char* tempoSourceName(TempoSource s) {
  switch (s) {
    case TempoSource::Daw: return "daw";
    case TempoSource::Browser: return "browser";
    case TempoSource::MidiClock: return "midiClock";
    case TempoSource::Offline: return "offline";
    case TempoSource::Own: return "own";
  }
  return "own";
}

std::string Division::name() const {
  if (bar) {
    double r = std::round(beats);
    std::string n = std::fabs(beats - r) < 1e-9 ? std::to_string(static_cast<long long>(r)) : std::to_string(beats);
    return n + (beats == 1 ? " bar" : " bars");
  }
  for (int den : {1, 2, 4, 8, 16, 32, 64}) {
    double plain = 4.0 / den;
    for (int num = 1; num <= 16; ++num) {
      double b = plain * num;
      std::string base = std::to_string(num) + "/" + std::to_string(den);
      if (std::fabs(beats - b) < 1e-9) return base;
      if (num == 1 && std::fabs(beats - b * 2.0 / 3.0) < 1e-9) return base + "T";
      if (num == 1 && std::fabs(beats - b * 1.5) < 1e-9) return base + ".";
    }
  }
  return std::to_string(beats) + " beats";
}

// ============================================================== SynthInfo

// A zone as synth.json's "defaultZone" or a preset's "zone" gives it
// (API.md §5b): "key" [lo, hi] required, "vel", "keyFade", "velFade" optional.
bool validZone(const Json& z, std::string& why) {
  auto pair = [&](const char* name, int min, int max, bool ordered) {
    const Json& a = z[name];
    if (!a.isArray() || a.size() != 2 || !a[0].isNumber() || !a[1].isNumber()) { why = std::string("\"") + name + "\" must be two numbers"; return false; }
    const double x = a[0].number(), y = a[1].number();
    if (x < min || x > max || y < min || y > max || (ordered && x > y)) {
      why = std::string("\"") + name + "\" must be " + (ordered ? "lo ≤ hi, " : "") + std::to_string(min) + "…" + std::to_string(max);
      return false;
    }
    return true;
  };
  if (!z.isObject()) { why = "must be an object"; return false; }
  if (!pair("key", 0, 127, true)) return false;
  if (z.contains("vel") && !pair("vel", 1, 127, true)) return false;
  if (z.contains("keyFade") && !pair("keyFade", 0, 127, false)) return false;
  if (z.contains("velFade") && !pair("velFade", 0, 127, false)) return false;
  return true;
}

SynthInfo SynthInfo::fromJson(const Json& j) {
  SynthInfo s;
  s.id = j["id"].string();
  s.name = j["name"].string(s.id);
  s.vendor = j["vendor"].string("");
  s.version = j["version"].string("0.0.0");
  s.pluginCode = j["pluginCode"].string("");
  s.vendorCode = j["vendorCode"].string("");
  s.patchVersion = static_cast<int>(j["patchVersion"].number(1));
  if (s.id.empty()) fail("synth.json: \"id\" is required");
  for (char c : s.id)
    if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_'))
      fail("synth.json: \"id\" may only use letters, digits, - and _");
  if (!s.pluginCode.empty() && !validCode(s.pluginCode))
    fail("synth.json: \"pluginCode\" must be exactly 4 characters");
  if (!s.vendorCode.empty() && !validCode(s.vendorCode))
    fail("synth.json: \"vendorCode\" must be exactly 4 characters");

  for (auto& c : j["categories"].items()) {
    std::string v = c.string();
    if (v.empty()) fail("synth.json: \"categories\" entries must be non-empty strings");
    if (std::find(s.categories.begin(), s.categories.end(), v) != s.categories.end())
      fail("synth.json: category \"" + v + "\" is listed twice");
    s.categories.push_back(v);
  }

  // Keyswitches (API.md §4): {"lo", "hi", "names": {"24": "C string", …}}.
  if (j.contains("keyswitches")) {
    const Json& k = j["keyswitches"];
    if (!k.isObject() || !k["lo"].isNumber() || !k["hi"].isNumber())
      fail("synth.json: \"keyswitches\" needs \"lo\" and \"hi\" (MIDI notes)");
    const int lo = static_cast<int>(k["lo"].number()), hi = static_cast<int>(k["hi"].number());
    if (lo < 0 || hi > 127 || lo > hi) fail("synth.json: \"keyswitches\" must be a range of MIDI notes, lo ≤ hi, 0…127");
    s.keyswitches.lo = lo;
    s.keyswitches.hi = hi;
    if (k.contains("names")) {
      if (!k["names"].isObject()) fail("synth.json: \"keyswitches\".\"names\" must be an object of key → name");
      for (const auto& [key, label] : k["names"].members()) {
        char* end = nullptr;
        const long n = std::strtol(key.c_str(), &end, 10);
        if (key.empty() || *end || n < lo || n > hi)
          fail("synth.json: keyswitch name for \"" + key + "\": the key must be a MIDI note in " + std::to_string(lo) + "…" + std::to_string(hi));
        s.keyswitches.names.emplace_back(static_cast<int>(n), label.string(""));
      }
      std::sort(s.keyswitches.names.begin(), s.keyswitches.names.end());
    }
  }
  // The zone a voice gets when it's added to a multi (API.md §5b).
  if (j.contains("defaultZone")) {
    const Json& z = j["defaultZone"];
    std::string why;
    if (!validZone(z, why)) fail("synth.json: \"defaultZone\" " + why);
    s.defaultZone = z;
  }

  // Linked controls (API.md §5b): {"params": [ids], "default": [ids]}. The
  // IDs are checked against the parameters when a Multi is made.
  if (j.contains("links")) {
    const Json& l = j["links"];
    if (!l.isObject() || !l["params"].isArray())
      fail("synth.json: \"links\" needs \"params\", a list of parameter IDs");
    for (const auto& id : l["params"].items()) {
      const std::string v = id.string();
      if (v.empty()) fail("synth.json: \"links\".\"params\" entries must be parameter IDs");
      if (std::find(s.links.params.begin(), s.links.params.end(), v) != s.links.params.end())
        fail("synth.json: \"links\" lists \"" + v + "\" twice");
      s.links.params.push_back(v);
    }
    if (s.links.params.size() > 64) fail("synth.json: \"links\" can list at most 64 parameters");
    if (l.contains("default") && !l["default"].isArray()) fail("synth.json: \"links\".\"default\" must be a list of parameter IDs");
    for (const auto& id : l["default"].items()) {
      const std::string v = id.string();
      if (std::find(s.links.params.begin(), s.links.params.end(), v) == s.links.params.end())
        fail("synth.json: \"links\".\"default\" has \"" + v + "\", which isn't in \"links\".\"params\"");
      if (std::find(s.links.defaults.begin(), s.links.defaults.end(), v) == s.links.defaults.end()) s.links.defaults.push_back(v);
    }
  }

  const Json& f = j["features"];
  auto& o = s.features;
  o.voices = std::clamp(static_cast<int>(f["voices"].number(o.voices)), 1, 128);
  if (f["voiceModes"].isArray()) {
    o.voiceModes.clear();
    for (auto& m : f["voiceModes"].items()) {
      std::string v = m.string();
      if (v != "poly" && v != "mono" && v != "legato")
        fail("synth.json: unknown voice mode \"" + v + "\"");
      o.voiceModes.push_back(v);
    }
    if (o.voiceModes.empty()) o.voiceModes = {"poly"};
  }
  o.unison = f["unison"].boolean(o.unison);
  o.standardEnvelopes = std::clamp(static_cast<int>(f["standardEnvelopes"].number(o.standardEnvelopes)), 0, 8);
  o.ampEnv = f["ampEnv"].boolean(o.standardEnvelopes > 0) && o.standardEnvelopes > 0;
  o.standardLfos = std::clamp(static_cast<int>(f["standardLfos"].number(0)), 0, 8);
  o.modSlots = std::clamp(static_cast<int>(f["modSlots"].number(0)), 0, 64);
  o.shapes = std::clamp(static_cast<int>(f["shapes"].number(0)), 0, 32);
  o.eventQueue = std::clamp(static_cast<int>(f["eventQueue"].number(o.eventQueue)), 16, 8192);
  o.tempoInPatch = f["tempoInPatch"].boolean(false);
  o.fxBypass = f["fxBypass"].boolean(false);
  o.arp = f["arp"].boolean(false);
  o.multi = f["multi"].boolean(false);
  // The kit's key settings (API.md §4): on unless a synth turns them off.
  o.transpose = f["transpose"].boolean(true);
  o.tuning = f["tuning"].boolean(true);
  o.scale = o.tuning && f["scale"].boolean(true);
  if (f["scale"].isString()) {
    const std::string v = f["scale"].string();
    if (v != "none" && v != "simple" && v != "full") fail("synth.json: features \"scale\" must be \"none\", \"simple\" or \"full\"");
    o.scale = o.tuning && v != "none";
    o.scaleFull = o.scale && v == "full";
  }
  for (auto& w : j["scales"].items()) {
    const std::string name = w.string();
    bool known = false;
    for (auto& sc : scaleLibrary()) known |= sc.name == name || sc.group == name;
    if (!known) fail("synth.json: \"scales\" has \"" + name + "\", which is no scale or group in the library (API.md §4c)");
    s.scales.push_back(name);
  }
  o.interval = f["interval"].boolean(true);
  o.counter = f["counter"].boolean(true);
  o.echo = f["echo"].boolean(true);
  o.sustainPedal = f["sustainPedal"].boolean(true);
  if (!s.links.params.empty() && !o.multi) fail("synth.json: \"links\" needs features.multi");
  return s;
}

// ============================================================== Core

namespace detail {

// The patch's scales (API.md §4c), as custom state "sk.scale": {"slots": [A, B, C, D]}.
struct ScaleBank { std::array<ScaleSetting, kScaleSlots> slot; };

static void saveScales(const ScaleBank& b, Json& j) {
  int n = kScaleSlots;
  while (n > 0 && !b.slot[static_cast<std::size_t>(n - 1)].on) --n;
  Json a = Json::array();
  for (int i = 0; i < n; ++i) a.push(scaleToJson(b.slot[static_cast<std::size_t>(i)]));
  j["slots"] = a;
}
static void loadScales(const Json& j, ScaleBank& b) {
  b = ScaleBank{};
  for (int i = 0; i < kScaleSlots; ++i) scaleFromJson(j["slots"][i], b.slot[static_cast<std::size_t>(i)]);
}

struct Scheduled {
  Beats beat = 0;
  MidiEvent e;
  uint32_t tag = 0;
  uint64_t seq = 0;
  bool used = false;
};

struct Slot {
  std::unique_ptr<Voice> voice;
  VoicePool::State state = VoicePool::State::Free;
  int note = -1, channel = 0;
  float vel = 0;
  float noteGain = 1, noteGainPrev = 1;       // MidiEvent::gain; the previous block's value, to ramp a change (legato)
  uint64_t age = 0, serial = 0;
  bool sustained = false, legato = false, mono = false;
  bool sos = false;                           // caught by the sostenuto pedal: key-ups are held until it lifts
  double basePitch = 60, glidePitch = 60, glideRate = 0;  // semitones, per sample
  int uniIndex = 0, uniCount = 1;
  std::vector<dsp::Adsr> envs;
  std::vector<std::array<float, kControlBlock>> envBuf;
  float fade = 1, fadeStep = 0;
  float level = 0;
  int quietSamples = 0;
  float polyAT = 0;
  float relVel = 0;                           // key-up velocity (0 while the key is down)
  bool pedalDamp = false;                     // released under a half-down pedal
  dsp::Rng rng;
  Beats startBeat = 0;
  ModVoice mv;
  bool arp = false;                           // played by the arpeggiator or sequencer
  int arpLane = -1;                           // the sequencer's lane (-1: the arpeggiator)
  float keyOn = -1;                           // the sequencer's Key sound switch, faded (-1: not started)
  AutoPlay::Voice automation;                 // where it is along the automation curves
  float modwheel = 0, bend = 0;               // the wheels as it has them (a curve can stand in)
  float panL = -1, panR = -1;                 // its own pan (voicePan), at the last block's end (-1: not started)
  AutoValues autoValues;                      // and what that makes of its parameters
  bool played = false;                        // started by a key from outside (MidiEvent::input), not arp or synth
  dsp::Adsr arpEnv;                           // its note envelope
  std::array<float, kControlBlock> arpBuf{};
  // Crossfade (arp.envMode): an equal-power fade in, and out on release.
  int xfStage = 0;                            // 0 done, 1 in, 2 held, 3 out
  float xfPos = 0, xfInc = 1, xfFrom = 0, xfAmp = 0;
};

enum Mode { Poly = 0, Mono = 1, Legato = 2 };

// sk.echo's times, after Off: beats, or bars (of the time signature).
struct EchoTime { const char* name; double beats; bool bars; };
constexpr EchoTime kEchoTimes[] = {
    {"1/32", 0.125, false}, {"1/16T", 1.0 / 6.0, false}, {"1/16", 0.25, false}, {"1/8T", 1.0 / 3.0, false}, {"1/16.", 0.375, false},
    {"1/8", 0.5, false},    {"1/4T", 2.0 / 3.0, false},  {"1/8.", 0.75, false}, {"1/4", 1.0, false},        {"1/2T", 4.0 / 3.0, false},
    {"1/4.", 1.5, false},   {"1/2", 2.0, false},         {"1/2.", 3.0, false},  {"1 bar", 1.0, true},       {"2 bars", 2.0, true}};
constexpr int kEchoTimeCount = static_cast<int>(sizeof(kEchoTimes) / sizeof(kEchoTimes[0]));

struct Core {
  std::unique_ptr<Synth> synth;
  SynthInfo info;
  AudioEpoch epoch;
  std::unique_ptr<ParamStore> store;
  std::vector<std::unique_ptr<CustomSlotBase>> customs;

  int pMaster = -1, pVoiceMode = -1, pGlide = -1, pBend = -1, pUnison = -1, pUniDetune = -1, pUniSpread = -1, pA4 = -1;
  int pPan = -1, pTranspose = -1, pScaleSlot = -1, pScaleLock = -1, pScaleDepth = -1, pInterval = -1, pCounter = -1;
  // sk.counter: the line played against the keys so far (counterStep).
  CounterState counter;
  std::atomic<bool> fxBypass{false};       // the A/B bypass (setFxBypass)
  // The scale being played (API.md §4c): the patch's own, else a Multi's
  // (setMultiScale), else piano tuning. Chosen at each block's start.
  const CustomSlot<ScaleBank>* scaleBank = nullptr;
  const Scale* multiScale = nullptr;
  int multiRoot = 0;
  bool multiLock = false;
  const Scale* scale = &pianoScale();
  int scaleRoot = 0;
  bool scaleLock = false;
  double scaleDepth = 1;
  void chooseScale() {
    scale = &pianoScale(); scaleRoot = 0; scaleLock = false; scaleDepth = 1;
    if (!info.features.tuning) return;
    if (scaleBank) {
      const ScaleSetting& own = scaleBank->read().slot[static_cast<std::size_t>(std::clamp(stepped(pScaleSlot), 0, kScaleSlots - 1))];
      if (own.on) {
        scale = &own.scale;
        scaleRoot = own.root;
        scaleLock = stepped(pScaleLock) > 0;
        scaleDepth = std::clamp(static_cast<double>(store->get(pScaleDepth)) / 100.0, 0.0, 1.0);
        return;
      }
    }
    if (multiScale) { scale = multiScale; scaleRoot = multiRoot; scaleLock = multiLock; }
  }
  // Whether that scale puts any of its notes, or its repeat, off the piano's pitch.
  bool retuned() const {
    if (scale->n <= 0 || (scale->pianoLayout() && scaleDepth <= 0)) return false;
    auto off = [](double cents, int key) { return std::fabs(cents - 100.0 * key) > 0.01; };
    if (off(scale->period, scale->keys)) return true;
    for (int i = 0; i < scale->n; ++i)
      if (off(scale->cents[static_cast<std::size_t>(i)], scale->key[static_cast<std::size_t>(i)])) return true;
    return false;
  }
  // A note's exact pitch, unless it has one for the note it is now.
  void givePitch(MidiEvent& e) const {
    if (e.pitchNote == e.note) return;
    e.setPitch(e.keyswitch ? static_cast<double>(e.note) : scalePitch(*scale, scaleRoot, e.note, scaleDepth));
  }
  // Echo (sk.echo…, API.md §4): the patch's keys again, later, after the
  // transpose, scale and interval and before the synth and the arpeggiator.
  int pEcho = -1, pEchoRepeats = -1, pEchoDecay = -1, pEchoDry = -1, pEchoClimb = -1;
  static constexpr int kEchoMax = 8;            // repeats
  static constexpr int kEchoQueue = 1024;       // scheduled notes
  struct EchoEv { uint64_t at; MidiEvent e; uint32_t id; };
  // A key held while its echoes are under way: the notes it started and
  // when, so its note-off ends each one as long after as it began.
  struct EchoKey { bool on = false; uint8_t count = 0; std::array<int8_t, kEchoMax + 1> notes{}; std::array<uint32_t, kEchoMax + 1> ids{}; std::array<uint64_t, kEchoMax + 1> delay{}; };
  std::vector<EchoEv> echoQ;   // (this and the three below get their sizes in makeVoices)
  int echoCount = 0, echoReserved = 0, echoHeld = 0;   // queued; note-offs promised to held keys; held keys
  std::vector<EchoKey> echoKeys;
  std::vector<uint32_t> echoOwner;   // which note started the sound on a note (0: none)
  uint32_t echoGen = 0;
  std::vector<MidiEvent> echoTmp;
  std::vector<EchoEv> echoDue;
  uint32_t echoId() { if (++echoGen == 0) ++echoGen; return echoGen; }
  // The patch's transpose and scale (sk.transpose, sk.scaleSlot…),
  // applied to keys as they arrive. Each key remembers the note it started,
  // so its note-off finds it whatever the settings are by then, and a note
  // two keys share (a scale sends both to it) stops with the last of them.
  std::vector<int8_t> keyNote = std::vector<int8_t>(16 * 128, -1);
  std::vector<uint8_t> noteKeys = std::vector<uint8_t>(16 * 128, 0);
  // A key struck again while down (as a sequencer can), each press with its
  // own note-off: how many presses of each key are down, and how many
  // note-ons each note has had without a note-off, so the last key to let a
  // note go closes every one of them.
  std::vector<uint8_t> keyPresses = std::vector<uint8_t>(16 * 128, 0);
  std::vector<uint8_t> noteOpen = std::vector<uint8_t>(16 * 128, 0);
  struct EnvP { int a, d, s, r, vel, relVel; };
  int pHalfPedal = -1;
  std::vector<EnvP> envP;
  std::vector<Mode> modes;  // index of voiceMode param -> Mode

  double sr = 48000;
  int maxBlock = 512;
  bool prepared = false;

  std::vector<Slot> slots;
  std::vector<dsp::Smoother> smoothers;
  std::vector<float> values, prev, lastTarget;
  std::vector<char> smoothed;
  std::array<float, kControlBlock> scratchL{}, scratchR{};
  std::vector<float> mixL, mixR;
  // The shared effects bus (API.md §5b): what the Multi says, and this block's send.
  BusInfo bus;
  double tuneOffset = 0;     // semitones: a Multi's master tuning
  std::vector<float> sendL, sendR;
  std::array<float, kControlBlock> sendScratchL{}, sendScratchR{};
  bool sendOut = false;      // this block writes a send (a Multi asked, and bus.shared)
  bool sendTouched = false;  // the synth called ctx.send() in this control block

  float modwheel = 0, aftertouch = 0, bend = 0, bendTarget = 0;
  float globalModwheel = 0;   // as a curve standing in for it has it
  float ccs[128] = {};
  bool sustain = false;   // pedal fully down: key-ups are held
  bool sostenuto = false; // CC 66 down: the notes it caught are held (Slot::sos)
  float pedal = 0;        // pedal depth 0…1 after the half-pedal mapping
  int held[128] = {};
  int heldCount = 0;
  int mode = Poly;
  uint64_t ageCounter = 0, serialCounter = 0, eventSerial = 0;

  Transport transport;
  Beats clock = 0;
  bool clockStarted = false;
  bool lastPlaying = false;

  std::vector<MidiEvent> inEv, outEv;
  int inCount = 0, outCount = 0;
  std::vector<Scheduled> queue;
  uint64_t seq = 0;
  int frames = 0;
  Beats blockStart = 0, blockEnd = 0;
  double spb = 24000;  // samples per beat

  std::atomic<int> reqAllOff{0}, reqPanic{0};

  // MIDI controllers mapped to parameters (ParamDef::cc): one route each.
  struct CcRoute { int cc, param; double nlo, nhi; };
  std::vector<CcRoute> ccRoutes;
  // This block's mapped-controller moves, applied at their own sample.
  struct ParamMove { int sample, param; double value; };
  std::vector<ParamMove> ccMoves;
  int ccMoveCount = 0;
  // Parameters moved on the audio thread, for the adapters (single producer,
  // single consumer; a full ring drops, and the page still follows through
  // the store's generation).
  static constexpr int kChangeRing = 512;
  std::array<std::atomic<int>, kChangeRing> changeRing{};
  std::atomic<int> changeHead{0}, changeTail{0};

  // The patch's tempo (features.tempoInPatch).
  std::atomic<bool> tempoSet{false};
  std::atomic<double> tempoBpm{120};
  std::atomic<int> tempoNum{4}, tempoDen{4};
  std::atomic<float> statPeak{0}, statLimDb{0};
  std::atomic<int> statDropped{0}, statSteals{0}, statActive{0}, statMsgDropped{0};

  // Diagnostics (API.md §10a): the events this engine was given, and counts of
  // what it did about the ones that can't be right. Read by diagnostics().
  EventLog log;
  uint64_t samplesDone = 0;                      // audio thread: samples since prepare
  std::atomic<uint32_t> samplesNow{0};           // the same, for other threads (low 32 bits)
  std::atomic<uint32_t> nNoteOns{0}, nNoteOffs{0}, nRepress{0}, nDoubled{0}, nUnmatched{0};
  // A second note-on of a held key within this is the same press arriving
  // twice (a keyboard the browser sees as two MIDI inputs), not a re-press.
  static constexpr double kDoubledSec = 0.03;

  std::vector<std::string> messageIds;
  // The synth's own diagnostics findings (ctx.diag, API.md §10a): names, and how often each was logged.
  std::vector<std::string> diagIds;
  std::array<std::atomic<uint32_t>, MessageBuilder::kMaxDiags> nDiag{};
  uint64_t diagAt = 0;   // when a finding logged now happened: the block's start, or the sub-block's in processGlobal
  void diag(DiagId id, int note, float value, int channel) {
    if (!id.valid() || id.index >= static_cast<int>(diagIds.size())) return;
    nDiag[static_cast<std::size_t>(id.index)].fetch_add(1, std::memory_order_relaxed);
    log.recordSynth(id.index, std::clamp(channel, 0, 15), std::clamp(note, 0, 127), value, diagAt);
  }
  detail::MessageRing msgFromPage, msgToPage;
  std::array<Message, detail::MessageRing::kSize> msgIn{};
  int msgCount = 0;

  dsp::Limiter limiter;
  std::atomic<bool> limiterOn{true};
  // The metronome (API.md §7): off unless an adapter turns it on for this engine.
  Metronome metronome;
  std::vector<float> clickL, clickR;
  float* clickOutL = nullptr;   // setClickOutput: the click apart from the sound
  float* clickOutR = nullptr;
  std::atomic<bool> ksMark{true};   // mark keyswitch keys as they come in (a Multi's router does it instead)
  std::vector<MidiEvent> ksEv;      // keyswitches set aside while the arpeggiator runs
  bool isKeyswitch(const MidiEvent& e) const {
    return (e.type == MidiEvent::Type::NoteOn || e.type == MidiEvent::Type::NoteOff || e.type == MidiEvent::Type::PolyPressure) &&
           info.keyswitches.has(e.note);
  }
  PatchMeta meta;
  Json extra = Json::object();  // patch sections we don't own yet (mod, shapes)

  VoicePool pool;
  EventContext ectx;
  VoiceContext vctx;
  GlobalContext gctx;

  Modulation mod;
  Arp arp;
  Seq sequencer;
  AutoPlay curves{arp, sequencer};
  bool hasArp = false;
  std::vector<MidiEvent> arpEv;
  // For the page: each lane's place in its pattern and its key, and the
  // sequence's notes now down, with how far Pitch offset moves each.
  std::array<std::atomic<float>, Seq::kLanes> seqPos{}, seqKey{}, seqNote{}, seqBend{};
  std::vector<float> arpVals;                 // parameter values the arp/sequencer see this block
  int pPitch = -1, pLevel = -1;
  float panOut = 0;   // sk.pan at the output, as of the last control block (sub)
  const float* gvals = nullptr;   // globally modulated values this block
  const float* gprev = nullptr;
  bool anyHeld = false;
  std::vector<ModVoice*> heldScratch;

  Core(std::unique_ptr<Synth> s, SynthInfo i) : synth(std::move(s)), info(std::move(i)) {
    pool.core_ = this;
    ectx.core_ = this;
    vctx.core_ = this;
    gctx.core_ = this;
    buildParams();
    ModSourceBuilder mb;
    synth->defineModSources(mb);
    mod.init(*store, info, mb.take(), &epoch);
    pPitch = mod.pitchParam();
    pLevel = mod.levelParam();
    MessageBuilder msb;
    synth->defineMessages(msb);
    messageIds = msb.take();
    diagIds = msb.takeDiags();
    {
      const char* ok = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-_";
      std::unordered_set<std::string> seen;
      for (auto& m : messageIds) {
        if (m.empty() || m.find_first_not_of(ok) != std::string::npos)
          fail("message id '" + m + "' must use letters, digits, '.', '-' and '_'");
        if (!seen.insert(m).second) fail("duplicate message id '" + m + "'");
      }
      // Diagnostics findings (API.md §10a): their names are report kinds, so
      // none may be one of the kit's.
      seen.clear();
      if (diagIds.size() > static_cast<std::size_t>(MessageBuilder::kMaxDiags))
        fail("at most " + std::to_string(MessageBuilder::kMaxDiags) + " diagnostics findings (b.diag)");
      for (auto& d : diagIds) {
        if (d.empty() || d.find_first_not_of(ok) != std::string::npos)
          fail("diagnostics finding '" + d + "' must use letters, digits, '.', '-' and '_'");
        if (!seen.insert(d).second) fail("duplicate diagnostics finding '" + d + "'");
        for (int k = 1; k <= static_cast<int>(LogKind::Synth); ++k)
          if (d == logKindName(static_cast<LogKind>(k))) fail("diagnostics finding '" + d + "' is one of the kit's own (" + d + "); choose another name");
      }
    }
    CustomBuilder cb(&epoch);
    synth->defineCustom(cb);
    customs = cb.take();
    if (hasArp) {
      // The arpeggiator's patterns travel like custom state (patch "custom"
      // under "sk.arp"), so the page and the plugin edit them the same way.
      auto slot = std::make_unique<CustomSlot<ArpBank>>("sk.arp", CustomIO<ArpBank>{arpSaveAll, [this](const Json& j, ArpBank& b) { arpLoadAll(j, b, *store); }, arpDefaultBank()}, &epoch);
      arp.setBank(slot.get());
      const auto* arpSlot = slot.get();
      customs.push_back(std::move(slot));
      // The sequencer's patterns: rows are intervals from each key.
      auto seqSlot = std::make_unique<CustomSlot<ArpBank>>("sk.seq", CustomIO<ArpBank>{arpSaveAll, [this](const Json& j, ArpBank& b) { arpLoadAll(j, b, *store); }, arpDefaultSeqBank()}, &epoch);
      sequencer.setBank(seqSlot.get());
      curves.setBanks(arpSlot, seqSlot.get());
      customs.push_back(std::move(seqSlot));
    }
    if (info.features.scale) {
      auto slot = std::make_unique<CustomSlot<ScaleBank>>("sk.scale", CustomIO<ScaleBank>{saveScales, loadScales, ScaleBank{}}, &epoch);
      scaleBank = slot.get();
      customs.push_back(std::move(slot));
    }
    std::unordered_set<std::string> ids;
    for (auto& c : customs)
      if (!ids.insert(c->id()).second) fail("duplicate custom state id '" + c->id() + "'");
  }

  // The voices, the event queue and Echo's buffers, on the first prepare: an engine that never plays (a multi's
  // part not in use, the page's own copy of the synth) has its parameters, patch and state without
  // their memory.
  void makeVoices() {
    if (!slots.empty()) return;
    queue.resize(static_cast<std::size_t>(info.features.eventQueue));
    echoQ.resize(kEchoQueue);
    echoDue.resize(kEchoQueue);
    echoKeys.resize(16 * 128);
    echoOwner.resize(16 * 128, 0);
    int nSlots = info.features.voices * 2;  // spares give stolen voices room to fade
    slots.resize(static_cast<std::size_t>(nSlots));
    for (auto& sl : slots) {
      sl.voice = synth->makeVoice();
      if (!sl.voice) fail("makeVoice() returned null");
      sl.voice->rng_ = &sl.rng;
      sl.envs.resize(static_cast<std::size_t>(info.features.standardEnvelopes));
      sl.envBuf.resize(sl.envs.size());
    }
    heldScratch.reserve(slots.size());
  }

  void buildParams() {
    ParamBuilder b;
    synth->defineParams(b);
    auto& f = info.features;
    pMaster = b.count(); b.addKit("master").name("Master").range(-60, 6).def(0).unit("dB").group("Master");
    if (f.voiceModes.size() > 1) {
      std::vector<std::string> names;
      for (auto& m : f.voiceModes) {
        names.push_back(capitalize(m));
        modes.push_back(m == "mono" ? Mono : m == "legato" ? Legato : Poly);
      }
      pVoiceMode = b.count(); b.addKit("voiceMode").name("Voice Mode").choices(names).group("Voices");
    } else {
      modes.push_back(f.voiceModes[0] == "mono" ? Mono : f.voiceModes[0] == "legato" ? Legato : Poly);
    }
    bool anyMono = false;
    for (Mode m : modes) anyMono |= m != Poly;
    if (anyMono) { pGlide = b.count(); b.addKit("glide").name("Glide").range(0, 5).exp(3).def(0).unit("s").group("Voices"); }
    pBend = b.count(); b.addKit("bendRange").name("Bend Range").range(0, 24).integer().def(2).unit("st").group("Voices");
    if (f.unison) {
      pUnison = b.count(); b.addKit("unison").name("Unison").range(1, 8).integer().def(1).group("Voices");
      pUniDetune = b.count(); b.addKit("unisonDetune").name("Unison Detune").range(0, 100).def(12).unit("ct").group("Voices");
      pUniSpread = b.count(); b.addKit("unisonSpread").name("Unison Spread").range(0, 1).def(0.5).group("Voices");
    }
    pA4 = b.count(); b.addKit("sk.a4").name("A4 Tuning").range(400, 480).def(440).unit("Hz").modulatable().group("Tuning");
    pPan = b.count(); b.addKit("sk.pan").name("Pan").range(-1, 1).def(0).modulatable().group("Master");
    if (f.transpose) { pTranspose = b.count(); b.addKit("sk.transpose").name("Transpose").range(-48, 48).integer().def(0).unit("st").group("Tuning"); }
    if (f.scale) {
      pScaleSlot = b.count(); b.addKit("sk.scaleSlot").name("Scale").choices({"A", "B", "C", "D"}).group("Tuning");
      pScaleLock = b.count(); b.addKit("sk.scaleLock").name("Lock Keys to Scale").toggle().def(1).group("Tuning");
      pScaleDepth = b.count(); b.addKit("sk.scaleDepth").name("Scale Depth").range(0, 100).def(100).unit("%").smoothing(0).group("Tuning");   // read as each note starts
    }
    if (f.interval) { pInterval = b.count(); b.addKit("sk.interval").name("Interval").range(-14, 14).integer().def(0).unit("steps").group("Tuning"); }
    if (f.counter) { pCounter = b.count(); b.addKit("sk.counter").name("Counter").choices({"Off", "Above", "Below", "Melody"}).group("Tuning"); }
    if (f.echo) {
      std::vector<std::string> times{"Off"};
      for (const auto& t : kEchoTimes) times.emplace_back(t.name);
      pEcho = b.count(); b.addKit("sk.echo").name("Echo").choices(times).group("Echo");
      pEchoRepeats = b.count(); b.addKit("sk.echoRepeats").name("Echo Repeats").range(1, kEchoMax).integer().def(1).group("Echo");
      pEchoDecay = b.count(); b.addKit("sk.echoDecay").name("Echo Decay").range(-24, 0).def(-6).unit("dB").smoothing(0).group("Echo");   // read as each key starts
      pEchoDry = b.count(); b.addKit("sk.echoDry").name("Echo Dry").toggle().def(0).group("Echo");
      // Climb moves each echo by the Interval: only with one.
      if (f.interval) { pEchoClimb = b.count(); b.addKit("sk.echoClimb").name("Echo Climb").toggle().def(0).group("Echo"); }
    }
    for (int e = 1; e <= f.standardEnvelopes; ++e) {
      std::string p = "env" + std::to_string(e) + ".";
      std::string n = "Env " + std::to_string(e) + " ";
      std::string g = "Envelope " + std::to_string(e);
      bool amp = e == 1 && f.ampEnv;
      EnvP ep{};
      ep.a = b.count(); b.addKit(p + "attack").name(n + "Attack").range(0.0005, 10).log().def(amp ? 0.005 : 0.01).unit("s").group(g);
      ep.d = b.count(); b.addKit(p + "decay").name(n + "Decay").range(0.001, 20).log().def(amp ? 0.3 : 0.5).unit("s").group(g);
      ep.s = b.count(); b.addKit(p + "sustain").name(n + "Sustain").range(0, 1).def(amp ? 0.8 : 0.3).group(g);
      ep.r = b.count(); b.addKit(p + "release").name(n + "Release").range(0.002, 20).log().def(amp ? 0.25 : 0.4).unit("s").group(g);
      ep.vel = b.count(); b.addKit(p + "velocity").name(n + "Velocity").range(0, 1).def(amp ? 0.5 : 0).group(g);
      ep.relVel = b.count(); b.addKit(p + "relVel").name(n + "Release Velocity").range(-1, 1).def(0).group(g);
      envP.push_back(ep);
    }
    pHalfPedal = b.count(); b.addKit("sk.halfPedal").name("Half Pedal").toggle().def(1).group("Voices");
    hasArp = f.arp;
    if (hasArp) {
      // With the arpeggiator, "arp." IDs are the kit's.
      for (int i = 0; i < b.count(); ++i) {
        const std::string& id = b.idAt(i);
        if (id.rfind("arp.", 0) == 0) fail("parameter id '" + id + "' is reserved by synthkit when features.arp is on");
      }
      arp.addParams(b);
    }
    mod.addKitParams(b, info);
    store = std::make_unique<ParamStore>(b.finish());
    for (int i = 0; i < store->size(); ++i)
      for (auto& c : store->spec(i).controllers)
        ccRoutes.push_back({c.cc, i, store->spec(i).toNorm(c.lo), store->spec(i).toNorm(c.hi)});
  }

  // A parameter moved on the audio thread (a mapped controller, or the synth's
  // ctx.setParam): in effect at once, and queued for the host and the page.
  void moveParam(int i, double v) {
    if (i < 0 || i >= store->size()) return;
    const float before = store->get(i);
    store->set(i, v);
    if (store->get(i) == before) return;
    if (prepared && !smoothed[static_cast<std::size_t>(i)]) values[static_cast<std::size_t>(i)] = store->get(i);
    const int head = changeHead.load(std::memory_order_relaxed), next = (head + 1) % kChangeRing;
    if (next == changeTail.load(std::memory_order_acquire)) return;
    changeRing[static_cast<std::size_t>(head)].store(i, std::memory_order_relaxed);
    changeHead.store(next, std::memory_order_release);
  }

  // ------------------------------------------------------------ prepare

  void prepare(double rate, int block) {
    sr = rate > 0 ? rate : 48000;
    log.clear();
    for (auto& k : nDiag) k.store(0, std::memory_order_relaxed);
    samplesDone = 0;
    samplesNow.store(0, std::memory_order_relaxed);
    maxBlock = std::max(block, 1);
    makeVoices();
    PrepareInfo pi{sr, maxBlock, store.get()};
    synth->prepare(pi);
    int n = store->size();
    smoothers.assign(static_cast<std::size_t>(n), {});
    values.assign(static_cast<std::size_t>(n), 0);
    prev.assign(static_cast<std::size_t>(n), 0);
    lastTarget.assign(static_cast<std::size_t>(n), 0);
    smoothed.assign(static_cast<std::size_t>(n), 0);
    for (int i = 0; i < n; ++i) {
      auto& sp = store->spec(i);
      float v = store->get(i);
      values[i] = prev[i] = lastTarget[i] = v;
      smoothed[i] = sp.smoothing() > 0;
      smoothers[i].prepare(static_cast<float>(sr), static_cast<float>(sp.smoothing()));
      smoothers[i].reset(static_cast<float>(sp.toNorm(v)));
    }
    mixL.assign(static_cast<std::size_t>(maxBlock), 0);
    clickL.assign(static_cast<std::size_t>(maxBlock), 0);
    clickR.assign(static_cast<std::size_t>(maxBlock), 0);
    metronome.prepare(sr);
    mixR.assign(static_cast<std::size_t>(maxBlock), 0);
    sendL.assign(static_cast<std::size_t>(maxBlock), 0);
    sendR.assign(static_cast<std::size_t>(maxBlock), 0);
    inEv.assign(1024, {});
    echoTmp.assign(inEv.size(), {});
    ccMoves.assign(inEv.size(), {});
    outEv.assign(static_cast<std::size_t>(1024 + info.features.eventQueue), {});
    for (auto& sl : slots) {
      sl.voice->prepare(pi);
      for (auto& e : sl.envs) e.prepare(static_cast<float>(sr));
      sl.arpEnv.prepare(static_cast<float>(sr));
      resetSlot(sl);
    }
    arp.prepare(sr, maxBlock);
    sequencer.prepare(sr, maxBlock);
    curves.prepare(sr);
    arpEv.assign(outEv.size(), {});
    ksEv.assign(outEv.size(), {});
    arpVals.assign(static_cast<std::size_t>(store->size()), 0.f);
    limiter.prepare(static_cast<float>(sr));
    mod.prepare(sr, n, values.data());
    panOut = std::clamp(values[pPan], -1.f, 1.f);
    for (auto& sl : slots) mod.prepareVoice(sl.mv);
    gvals = values.data();
    gprev = prev.data();
    mode = currentMode();
    prepared = true;
    epoch.running = true;
  }

  void checkMode() {
    int m = currentMode();
    if (m != mode) { releaseAll(true); mode = m; }
  }

  int currentMode() const {
    if (pVoiceMode < 0) return modes[0];
    int i = static_cast<int>(std::lround(store->get(pVoiceMode)));
    return modes[static_cast<std::size_t>(std::clamp(i, 0, static_cast<int>(modes.size()) - 1))];
  }

  void resetSlot(Slot& s) {
    s.state = VoicePool::State::Free;
    s.note = -1;
    s.sustained = s.mono = s.legato = s.sos = false;
    s.fade = 1;
    s.level = 0;
    s.quietSamples = 0;
    s.panL = s.panR = -1;
    s.polyAT = 0;
    s.relVel = 0;
    s.pedalDamp = false;
    for (auto& e : s.envs) e.reset();
    s.arp = false;
    s.arpLane = -1;
    s.arpEnv.reset();
    s.xfStage = 0;
    s.xfAmp = 0;
  }

  // ------------------------------------------------------------ process

  void process(float* const* outs, int nOut, int total, const MidiEvent* ev, int nEv, const HostTransport& host,
               float* const* sends = nullptr) {
    ScopedNoDenormals nd;
    epoch.blocks.fetch_add(1, std::memory_order_acq_rel);
    if (sends) for (int c = 0; c < 2; ++c) std::memset(sends[c], 0, sizeof(float) * static_cast<std::size_t>(total));
    if (clickOutL) std::memset(clickOutL, 0, sizeof(float) * static_cast<std::size_t>(total));
    if (clickOutR) std::memset(clickOutR, 0, sizeof(float) * static_cast<std::size_t>(total));
    if (!prepared) {
      for (int c = 0; c < nOut; ++c) std::memset(outs[c], 0, sizeof(float) * static_cast<std::size_t>(total));
      return;
    }
    sendOut = sends != nullptr && bus.shared;
    const bool mark = ksMark.load(std::memory_order_relaxed);
    for (int i = 0; i < nEv; ++i) {
      MidiEvent le = ev[i];
      if (mark && isKeyswitch(le)) le.keyswitch = true;
      log.record(le, samplesDone + static_cast<uint64_t>(std::max(ev[i].sample, 0)));
      if (ev[i].isNoteOn()) nNoteOns.fetch_add(1, std::memory_order_relaxed);
      else if (ev[i].isNoteOff()) nNoteOffs.fetch_add(1, std::memory_order_relaxed);
    }
    int done = 0, ei = 0;
    while (done < total) {
      int n = std::min(total - done, maxBlock);
      int first = ei;
      while (ei < nEv && ev[ei].sample < done + n) ++ei;
      block(outs, nOut, done, n, ev + first, ei - first, host);
      if (sendOut)
        for (int i = 0; i < n; ++i) {
          sends[0][done + i] = sendL[static_cast<std::size_t>(i)];
          sends[1][done + i] = sendR[static_cast<std::size_t>(i)];
        }
      done += n;
    }
    samplesDone += static_cast<uint64_t>(total);
    samplesNow.store(static_cast<uint32_t>(samplesDone), std::memory_order_relaxed);
  }

  // An idle part of a Multi: the clock moves as process() would move it.
  void advanceClock(int total, const HostTransport& host) {
    if (!prepared) return;
    for (int done = 0; done < total;) {
      int n = std::min(total - done, maxBlock);
      bool jumped = false;
      updateTransport(done, n, host, jumped);
      clock = blockEnd;
      done += n;
    }
    samplesDone += static_cast<uint64_t>(total);
    samplesNow.store(static_cast<uint32_t>(samplesDone), std::memory_order_relaxed);
  }

  // A part of a Multi coming into use: the time is what it would be had it run all along.
  void takeClock(const Core& o) {
    transport = o.transport;
    clock = o.clock;
    clockStarted = o.clockStarted;
    lastPlaying = o.lastPlaying;
    blockStart = o.blockStart;
    blockEnd = o.blockEnd;
    spb = o.spb;
    samplesDone = o.samplesDone;
    samplesNow.store(static_cast<uint32_t>(samplesDone), std::memory_order_relaxed);
  }

  void updateTransport(int offset, int n, const HostTransport& host, bool& jumped) {
    jumped = false;
    if (host.valid) {
      transport.bpm = host.bpm > 1 ? host.bpm : 120;
      transport.timeSigNum = std::max(1, host.timeSigNum);
      transport.timeSigDen = std::max(1, host.timeSigDen);
      transport.source = host.source;
    } else {
      // No tempo from anywhere: the kit's own clock, at the patch's tempo if it has one.
      transport.source = TempoSource::Own;
      if (info.features.tempoInPatch && tempoSet.load(std::memory_order_relaxed)) {
        transport.bpm = tempoBpm.load(std::memory_order_relaxed);
        transport.timeSigNum = tempoNum.load(std::memory_order_relaxed);
        transport.timeSigDen = tempoDen.load(std::memory_order_relaxed);
      }
    }
    transport.playing = host.valid && host.playing;
    spb = sr * 60.0 / transport.bpm;
    if (transport.playing) {
      Beats hb = host.beat + offset / spb;
      double tol = std::max(1e-3, 4.0 / spb);
      jumped = clockStarted && std::fabs(hb - clock) > tol;
      clock = hb;
      double bpb = transport.beatsPerBar();
      transport.barStart = host.barStart + std::floor((hb - host.barStart) / bpb + 1e-9) * bpb;
    } else {
      double bpb = transport.beatsPerBar();
      transport.barStart = std::floor(clock / bpb + 1e-9) * bpb;
    }
    clockStarted = true;
    lastPlaying = transport.playing;
    blockStart = clock;
    blockEnd = clock + n / spb;
    transport.beat = clock;
  }

  int blockOffset = 0;   // where this block starts in the host's (for diagAt)
  void block(float* const* outs, int nOut, int offset, int n, const MidiEvent* ev, int nEv, const HostTransport& host) {
    blockOffset = offset;
    frames = n;
    // The kit's All notes off and panic reach the synth's processEvents too,
    // as CC 123 and CC 120 at the block start, so a synth keeping its own
    // note state (couplers, a held phrase) can let go as well.
    int injected = 0;
    MidiEvent inject[2];
    auto channelMode = [&](int number) {
      MidiEvent e = CC{number, 0.f, 0};
      e.sample = 0;
      inject[injected++] = e;
    };
    if (reqPanic.load(std::memory_order_relaxed)) channelMode(120);
    if (reqAllOff.load(std::memory_order_relaxed)) channelMode(123);
    if (reqPanic.load(std::memory_order_relaxed)) log.record(LogKind::Panic, 0, 0, 0.f, samplesDone + static_cast<uint64_t>(offset));
    if (reqAllOff.load(std::memory_order_relaxed)) log.record(LogKind::AllNotesOff, 0, 0, 0.f, samplesDone + static_cast<uint64_t>(offset));
    if (reqPanic.exchange(0)) {
      for (auto& s : slots) resetSlot(s);
      heldCount = 0;
      sustain = false;
      sostenuto = false;
      pedal = 0;
      for (auto& q : queue) q.used = false;
      arp.reset();
      sequencer.reset();
      curves.reset();
      clearKeyMap();
      clearEcho();
    }
    if (reqAllOff.exchange(0)) {
      allNotesOff();
      clearKeyMap();
      clearEcho();
      arp.requestAllOff();
      sequencer.requestAllOff();
    }
    // Stepped params (choices, toggles, integers) apply immediately, so a
    // note at the very start of a block already sees e.g. the unison count.
    for (int i = 0; i < store->size(); ++i)
      if (!smoothed[static_cast<std::size_t>(i)]) values[static_cast<std::size_t>(i)] = store->get(i);
    checkMode();
    chooseScale();

    bool jumped;
    updateTransport(offset, n, host, jumped);

    inCount = 0;
    ccMoveCount = 0;
    for (int i = 0; i < injected; ++i) {
      inject[i].beat = blockStart;
      inEv[static_cast<std::size_t>(inCount++)] = inject[i];
    }
    for (int i = 0; i < nEv; ++i) {
      if (inCount >= static_cast<int>(inEv.size())) { statDropped.fetch_add(1); break; }
      MidiEvent e = ev[i];
      e.sample = std::clamp(e.sample < 0 ? 0 : e.sample - offset, 0, n - 1);
      e.beat = blockStart + e.sample / spb;
      e.input = true;  // a key or controller from outside; the synth's own events aren't
      if (ksMark.load(std::memory_order_relaxed) && isKeyswitch(e)) e.keyswitch = true;   // (API.md §4)
      if (!mapKey(e, n)) continue;
      inEv[static_cast<std::size_t>(inCount++)] = e;
      // Controllers mapped to parameters (ParamDef::cc) move them at the
      // CC's own sample (below), so the result doesn't depend on the host's
      // block size; the synth still sees the CC.
      if (e.type == MidiEvent::Type::CC && !(e.cc == 1 && hasArp && curves.takesWheels()))
        for (auto& r : ccRoutes)
          if (r.cc == e.cc && ccMoveCount < static_cast<int>(ccMoves.size()))
            ccMoves[static_cast<std::size_t>(ccMoveCount++)] = {e.sample, r.param, store->spec(r.param).fromNorm(r.nlo + (r.nhi - r.nlo) * e.value)};
    }

    // Echo (API.md §4): at its default (Off) with nothing under way, nothing changes.
    {
      const int et = stepped(pEcho);
      if (et > 0 || echoBusy()) runEcho(n);
    }

    for (int i = 0; i < inCount; ++i) givePitch(inEv[static_cast<std::size_t>(i)]);

    outCount = 0;
    msgCount = 0;
    while (msgCount < static_cast<int>(msgIn.size()) && msgFromPage.pop(msgIn[static_cast<std::size_t>(msgCount)])) ++msgCount;
    diagAt = samplesDone + static_cast<uint64_t>(offset);
    if (jumped) synth->onTransportJump(ectx);
    synth->processEvents(ectx);
    msgCount = 0;   // each message is seen once
    collectDue();
    // Stable insertion sort by sample (small n, no allocation).
    for (int i = 1; i < outCount; ++i) {
      MidiEvent e = outEv[static_cast<std::size_t>(i)];
      int j = i - 1;
      while (j >= 0 && outEv[static_cast<std::size_t>(j)].sample > e.sample) {
        outEv[static_cast<std::size_t>(j + 1)] = outEv[static_cast<std::size_t>(j)];
        --j;
      }
      outEv[static_cast<std::size_t>(j + 1)] = e;
    }
    if (hasArp) { runArp(n, jumped); curves.takeCommands(); }
    for (int i = 0; i < outCount; ++i) givePitch(outEv[static_cast<std::size_t>(i)]);   // the kit's and the synth's own notes

    std::fill(mixL.begin(), mixL.begin() + n, 0.f);
    std::fill(mixR.begin(), mixR.begin() + n, 0.f);
    if (sendOut) {
      std::fill(sendL.begin(), sendL.begin() + n, 0.f);
      std::fill(sendR.begin(), sendR.begin() + n, 0.f);
    }
    int pos = 0, oi = 0, mi = 0;
    while (pos < n) {
      transport.beat = blockStart + pos / spb;
      // Controller moves first, so a note on the same sample hears them.
      while (mi < ccMoveCount && ccMoves[static_cast<std::size_t>(mi)].sample <= pos) {
        auto& m = ccMoves[static_cast<std::size_t>(mi++)];
        moveParam(m.param, m.value);
      }
      const int first = oi;
      while (oi < outCount && outEv[static_cast<std::size_t>(oi)].sample <= pos) {
        const MidiEvent& e = outEv[static_cast<std::size_t>(oi++)];
        // (A bend already under way goes on to the sound until it's back at rest.)
        const bool bent = e.type == MidiEvent::Type::PitchBend && bendTarget != 0;
        if (!hasArp || bent || !curves.takeWheel(e, pos)) handle(e);
      }
      gctx.eventsBegin_ = outEv.data() + first;   // ctx.events() in processGlobal
      gctx.eventsEnd_ = outEv.data() + oi;
      int next = std::min(n, pos + kControlBlock);
      if (oi < outCount) next = std::min(next, outEv[static_cast<std::size_t>(oi)].sample);
      if (mi < ccMoveCount) next = std::min(next, ccMoves[static_cast<std::size_t>(mi)].sample);
      sub(pos, next - pos);
      pos = next;
    }
    while (mi < ccMoveCount) { auto& m = ccMoves[static_cast<std::size_t>(mi++)]; moveParam(m.param, m.value); }
    while (oi < outCount) handle(outEv[static_cast<std::size_t>(oi++)]);

    for (int i = 0; i < n; ++i) {
      if (nOut >= 2) {
        outs[0][offset + i] = mixL[static_cast<std::size_t>(i)];
        outs[1][offset + i] = mixR[static_cast<std::size_t>(i)];
      } else if (nOut == 1) {
        outs[0][offset + i] = 0.5f * (mixL[static_cast<std::size_t>(i)] + mixR[static_cast<std::size_t>(i)]);
      }
    }
    for (int c = 2; c < nOut; ++c) std::memset(outs[c] + offset, 0, sizeof(float) * static_cast<std::size_t>(n));

    clock = blockEnd;
    if (hasArp) {
      std::array<float, Seq::kLanes> at{}, key{}, note{}, moved{};
      curves.positions(at.data(), key.data(), Seq::kLanes);
      note.fill(-1.f);
      std::size_t down = 0;
      for (const Slot& s : slots) {
        if (!s.arp || s.state != VoicePool::State::Held || down >= note.size()) continue;
        note[down] = static_cast<float>(s.note);
        moved[down++] = pPitch >= 0 ? s.mv.vals[static_cast<std::size_t>(pPitch)] : 0.f;
      }
      for (std::size_t i = 0; i < at.size(); ++i) {
        seqPos[i].store(at[i], std::memory_order_relaxed);
        seqKey[i].store(key[i], std::memory_order_relaxed);
        seqNote[i].store(note[i], std::memory_order_relaxed);
        seqBend[i].store(moved[i], std::memory_order_relaxed);
      }
    }
    if (mod.enabled()) {
      // Meters follow the most recently started voice that's still sounding.
      const Slot* disp = nullptr;
      for (auto& s : slots)
        if ((s.state == VoicePool::State::Held || s.state == VoicePool::State::Released) && (!disp || s.age > disp->age)) disp = &s;
      mod.publish(disp ? &disp->mv : nullptr);
    }
    int active = 0;
    for (auto& s : slots) active += s.state == VoicePool::State::Held || s.state == VoicePool::State::Released;
    statActive.store(active);
    atomicMax(statLimDb, limiter.takeMaxReductionDb());
  }

  // The arpeggiator, between the synth's processEvents and the voices (§4b).
  void runArp(int n, bool jumped) {
    // The arpeggiator, then the sequencer; whichever arp.on doesn't select
    // passes events through (after tidying up if it was just turned off).
    int count = 0, dropped = 0;
    // The parameters as set, plus global modulation (gate, swing, evolve,
    // pattern…: decided per step, so per-voice sources count as 0).
    for (int i = 0; i < store->size(); ++i) arpVals[static_cast<std::size_t>(i)] = store->get(i);
    mod.applyGlobal(arpVals.data());
    // Keyswitches (API.md §4) aren't notes to arpeggiate or sequence: they
    // pass by, and rejoin the events after.
    int ksCount = 0, w = 0;
    for (int i = 0; i < outCount; ++i) {
      const MidiEvent& e = outEv[static_cast<std::size_t>(i)];
      if (e.keyswitch && ksCount < static_cast<int>(ksEv.size())) ksEv[static_cast<std::size_t>(ksCount++)] = e;
      else outEv[static_cast<std::size_t>(w++)] = e;
    }
    outCount = w;
    arp.setOctave(scale->octaveKeys());
    sequencer.setScale(scale, scaleRoot, scaleDepth);
    arp.process(outEv.data(), outCount, arpEv.data(), count, static_cast<int>(arpEv.size()), dropped,
                arpVals.data(), blockStart, spb, n, transport, jumped);
    outCount = 0;
    sequencer.process(arp.params(), arpEv.data(), count, outEv.data(), outCount, static_cast<int>(outEv.size()), dropped,
                arpVals.data(), blockStart, spb, n, transport, jumped);
    curves.begin(arpVals.data(), spb, n, scale, scaleRoot, scaleDepth);
    if (dropped) statDropped.fetch_add(dropped);
    for (int i = 0; i < ksCount; ++i) {
      if (outCount >= static_cast<int>(outEv.size())) { statDropped.fetch_add(1); break; }
      outEv[static_cast<std::size_t>(outCount++)] = ksEv[static_cast<std::size_t>(i)];
    }
    for (int i = 1; i < outCount; ++i) {
      MidiEvent e = outEv[static_cast<std::size_t>(i)];
      int j = i - 1;
      while (j >= 0 && outEv[static_cast<std::size_t>(j)].sample > e.sample) {
        outEv[static_cast<std::size_t>(j + 1)] = outEv[static_cast<std::size_t>(j)];
        --j;
      }
      outEv[static_cast<std::size_t>(j + 1)] = e;
    }
  }

  int arpEnvMode() const { return hasArp ? std::clamp(static_cast<int>(std::lround(store->get(arp.params().envMode))), 0, 3) : ArpEnvOff; }
  int arpType() const { return hasArp ? std::clamp(static_cast<int>(std::lround(store->get(arp.params().on))), 0, 2) : ArpTypeOff; }
  const float* arpPhrase(const Slot& s) const { return s.arpLane >= 0 ? sequencer.phrase(s.arpLane) : arp.phrase(); }

  // A crossfade's length: arp.xfade of a step at the current rate and tempo.
  void startCrossfade(Slot& s) {
    const auto& ap = arp.params();
    const float* v = gvals ? gvals : values.data();   // with global modulation
    const double samples = std::max(1.0, v[ap.xfade] / 100.0 * arpRateBeats(static_cast<int>(std::lround(v[ap.rate]))) * spb);
    s.xfInc = static_cast<float>(1.0 / samples);
    // From where it is: a retriggered voice that's still fading doesn't jump.
    s.xfPos = s.xfStage == 0 ? 0.f : std::asin(std::clamp(s.xfAmp, 0.f, 1.f)) / 1.5707963f;
    s.xfStage = 1;
  }

  void collectDue() {
    for (auto& q : queue) {
      if (!q.used) continue;
      // Sample position within this block. The tolerance absorbs rounding in
      // the running beat clock, so an event exactly on a sample lands there
      // whatever the block boundaries are (otherwise it could move by one
      // sample, or into the previous block's last sample).
      const double pos = std::floor((q.beat - blockStart) * spb + 1e-6);
      if (pos >= frames) continue;  // due in a later block
      MidiEvent e = q.e;
      e.sample = std::clamp(static_cast<int>(pos), 0, frames - 1);
      e.beat = q.beat;
      e.tag = q.tag;
      q.used = false;
      pushOut(e);
    }
  }

  void pushOut(MidiEvent e) {
    if (outCount >= static_cast<int>(outEv.size())) { statDropped.fetch_add(1); return; }
    e.sample = std::clamp(e.sample < 0 ? 0 : e.sample, 0, frames - 1);
    e.beat = blockStart + e.sample / spb;
    outEv[static_cast<std::size_t>(outCount++)] = e;
  }

  bool schedule(Beats beat, MidiEvent e, uint32_t tag) {
    e.tag = tag;
    Scheduled* slot = nullptr;
    for (auto& q : queue) if (!q.used) { slot = &q; break; }
    if (!slot && e.isNoteOff()) {
      // Never lose a note-off: evict the latest pending non-note-off instead.
      for (auto& q : queue)
        if (!q.e.isNoteOff() && (!slot || q.beat > slot->beat)) slot = &q;
    }
    if (!slot) { statDropped.fetch_add(1); return false; }
    slot->beat = beat;
    slot->e = e;
    slot->tag = tag;
    slot->seq = ++seq;
    slot->used = true;
    return true;
  }

  void cancel(uint32_t tag, bool all) {
    for (auto& q : queue) {
      if (!q.used || (!all && q.tag != tag)) continue;
      if (q.e.isNoteOff()) { MidiEvent e = q.e; e.sample = 0; pushOut(e); }
      q.used = false;
    }
  }

  // ------------------------------------------------------------ control-rate step

  void updateParams(int len) {
    int n = store->size();
    for (int i = 0; i < n; ++i) {
      prev[i] = values[i];
      float t = store->get(i);
      if (!smoothed[i]) { values[i] = t; continue; }
      auto& sm = smoothers[i];
      if (t == lastTarget[i] && sm.value() == sm.target()) continue;
      const auto& sp = store->spec(i);
      if (t != lastTarget[i]) { sm.setTarget(static_cast<float>(sp.toNorm(t))); lastTarget[i] = t; }
      float nv = sm.advance(len);
      values[i] = nv == sm.target() ? t : static_cast<float>(sp.fromNorm(nv));
    }
  }

  void sub(int pos, int len) {
    updateParams(len);
    checkMode();
    // MIDI pitch bend arrives in coarse steps; glide it over ~4 ms.
    bend = bendTarget + (bend - bendTarget) * static_cast<float>(std::exp(-len / (0.004 * sr)));
    if (std::fabs(bend - bendTarget) < 1e-5f) bend = bendTarget;

    transport.beat = blockStart + pos / spb;
    double bpb = transport.beatsPerBar();
    while (transport.beat >= transport.barStart + bpb - 1e-9) transport.barStart += bpb;

    bool heldNow = false;
    for (auto& s : slots) heldNow |= s.state == VoicePool::State::Held;
    if (anyHeld && !heldNow) mod.allKeysUp();
    anyHeld = heldNow;
    if (hasArp) curves.takeAdvance(pos, len);
    if (mod.enabled()) {
      if (hasArp) {
        if (arpType() == ArpTypeSeq) mod.setArp(sequencer.phraseAt(pos), sequencer.stepPosAt(pos));
        else mod.setArp(arp.phrase()[pos], arp.stepPosAt(pos));
        curves.global(pos, len, *store, mod.globalAuto());
      }
      // What all voices share hears the wheels as the newest key's curves have them.
      globalModwheel = mod.globalAuto().wheel(AutoWheel::Mod, modwheel);
      mod.beginBlock(values.data(), transport, 0, len, globalModwheel, mod.globalAuto().wheel(AutoWheel::Bend, bend), aftertouch, ccs,
                     hasArp && curves.movesWheel(AutoWheel::Mod), hasArp && curves.movesWheel(AutoWheel::Bend));
      gvals = mod.globalValues();
      gprev = mod.prevGlobalValues();
    } else {
      globalModwheel = modwheel;
      gvals = values.data();
      gprev = prev.data();
    }

    // The output's pan: the knob and what every voice shares. Voices add what is their own (voicePan).
    const float pan0 = panOut;
    panOut = std::clamp(mod.enabled() ? mod.sharedParam(pPan, values.data()) : values[pPan], -1.f, 1.f);

    for (auto& s : slots)
      if (s.state != VoicePool::State::Free) renderSlot(s, pos, len);

    Buffer io{mixL.data() + pos, mixR.data() + pos, len};
    gctx.values_ = gvals;
    gctx.prev_ = gprev;
    gctx.frames_ = len;
    sendTouched = false;
    diagAt = samplesDone + static_cast<uint64_t>(blockOffset + pos);
    synth->processGlobal(gctx, io);

    Ramp master{dsp::dbToGain(gprev[pMaster]), dsp::dbToGain(gvals[pMaster]), len};
    // sk.pan: a balance, as a Multi's parts had (centre leaves both sides alone).
    Ramp panL{panSide(pan0, false), panSide(panOut, false), len}, panR{panSide(pan0, true), panSide(panOut, true), len};
    float peak = 0;
    const bool limit = limiterOn.load(std::memory_order_relaxed);
    bool clicks = metronome.render(clickL.data(), clickR.data(), len, transport, spb);
    if (clickOutL && clickOutR) {   // apart from the sound (setClickOutput)
      if (clicks)
        for (int i = 0; i < len; ++i) {
          clickOutL[blockOffset + pos + i] = clickL[static_cast<std::size_t>(i)];
          clickOutR[blockOffset + pos + i] = clickR[static_cast<std::size_t>(i)];
        }
      clicks = false;
    }
    if (sendOut) {
      // The part's send (API.md §5b): the synth's own (ctx.send()) or its
      // output, through the same master and pan, so the send is post-fader.
      const float* sl = sendTouched ? sendScratchL.data() : io.left;
      const float* sr2 = sendTouched ? sendScratchR.data() : io.right;
      for (int i = 0; i < len; ++i) {
        const float g = master.at(i);
        float l = sl[i] * g * panL.at(i), r = sr2[i] * g * panR.at(i);
        sendL[static_cast<std::size_t>(pos + i)] = std::isfinite(l) ? l : 0.f;
        sendR[static_cast<std::size_t>(pos + i)] = std::isfinite(r) ? r : 0.f;
      }
    }
    for (int i = 0; i < len; ++i) {
      float g = master.at(i);
      float l = io.left[i] * g * panL.at(i), r = io.right[i] * g * panR.at(i);
      if (!std::isfinite(l)) l = 0;
      if (!std::isfinite(r)) r = 0;
      peak = std::max(peak, std::max(std::fabs(l), std::fabs(r)));
      if (clicks) {   // after the master and the level meter, before the limiter: it can't clip
        l += clickL[static_cast<std::size_t>(i)];
        r += clickR[static_cast<std::size_t>(i)];
      }
      if (limit) limiter.process(l, r);
      io.left[i] = l;
      io.right[i] = r;
    }
    atomicMax(statPeak, peak);
  }

  // The patch's transpose and scale for one incoming event (in place).
  // False: drop it (a key let go while another still holds its note). Before
  // a retrigger (a second key reaching a sounding note) it adds that note's
  // note-off to the input, so the synth sees one note, as with any re-press.
  bool mapKey(MidiEvent& e, int n) {
    if (e.keyswitch) return true;        // keyswitches are never transposed or snapped to the scale
    const bool on = e.isNoteOn(), off = e.isNoteOff();
    if (!on && !off && e.type != MidiEvent::Type::PolyPressure) return true;
    const int ch = e.channel & 15;
    const std::size_t ki = static_cast<std::size_t>(ch * 128 + (e.note & 127));
    int8_t& kn = keyNote[ki];
    uint8_t& presses = keyPresses[ki];
    auto keysOn = [&](int note) -> uint8_t& { return noteKeys[static_cast<std::size_t>(ch * 128 + (note & 127))]; };
    auto open = [&](int note) -> uint8_t& { return noteOpen[static_cast<std::size_t>(ch * 128 + (note & 127))]; };
    if (e.type == MidiEvent::Type::PolyPressure) {
      if (kn >= 0) e.note = kn;
      else e.note = mapNote(e.note);
      return true;
    }
    if (off) {
      if (kn < 0) return true;           // pressed before anything was remembered: as it is
      const int note = kn;
      uint8_t& h = keysOn(note);
      uint8_t& o = open(note);
      if (presses > 1) {
        // Another press of this key is still down: this note-off goes to its
        // note as the key's own would (either one ends a doubled press),
        // unless another key shares the note or it has had its note-offs.
        --presses;
        if (h > 1 || o == 0) return false;
        --o;
        e.note = note;
        return true;
      }
      kn = -1;
      presses = 0;
      if (h > 0) --h;
      if (h > 0 || o == 0) return false;   // another key still holds this note, or it has ended
      // The last key on it: a note-off for every note-on it still has open
      // (a key struck twice, or keys that shared it, may have left several).
      while (o > 1) pushInput(e, note, n);
      o = 0;
      e.note = note;
      return true;
    }
    const int note = counterOn() ? counterNote(e.note, strongBeat(e.beat)) : mapNote(e.note);
    if (kn >= 0) {
      // The same key again before its note-off: the engine deals with that
      // (a re-press, or the same press arriving twice), as without a map.
      if (kn == note) {
        if (presses < 255) ++presses;
        uint8_t& o = open(note);
        if (o < 255) ++o;
        e.note = note;
        return true;
      }
      // The settings changed while it was held (or the counter-voice moved):
      // let its old note go, with all its note-offs, unless another key holds it.
      const int old = kn;
      uint8_t& h = keysOn(old);
      if (h > 0) --h;
      if (h == 0) while (open(old) > 0) pushInput(e, old, n);
    }
    uint8_t& h = keysOn(note);
    if (h > 0 && open(note) > 0) pushInput(e, note, n);    // another key is sounding it: retrigger
    if (h < 255) ++h;
    uint8_t& o = open(note);
    if (o < 255) ++o;
    kn = static_cast<int8_t>(note);
    if (presses < 255) ++presses;
    e.note = note;
    return true;
  }
  // A note-off ahead of `like`, for the note given (one of its note-ons closed).
  void pushInput(const MidiEvent& like, int note, int) {
    uint8_t& o = noteOpen[static_cast<std::size_t>((like.channel & 15) * 128 + (note & 127))];
    if (o > 0) --o;
    if (inCount >= static_cast<int>(inEv.size())) { statDropped.fetch_add(1); return; }
    MidiEvent off = like;
    off.type = MidiEvent::Type::NoteOff;
    off.vel = 0;
    off.note = note;
    inEv[static_cast<std::size_t>(inCount++)] = off;
  }
  // A stepped kit setting (transpose, scale, interval, counter, echo), or 0
  // when the synth has turned that feature off.
  int stepped(int p) const { return p < 0 ? 0 : static_cast<int>(std::lround(values[static_cast<std::size_t>(p)])); }
  int mapNote(int key) const {
    // Stepped parameters: values[] already holds this block's setting.
    int note = std::clamp(key + stepped(pTranspose), 0, 127);
    if (scaleLock) note = scaleSnap(note, *scale, scaleRoot);
    // The interval, in steps of the scale being played.
    const int steps = stepped(pInterval);
    return stepInKey(note, steps);
  }
  // sk.counter: Above (1), Below (2) or Melody (3) plays a counter-voice to the keys in
  // place of the Interval.
  bool counterOn() const { return stepped(pCounter) > 0 && scale->nearPiano(); }   // (its rules are about semitones)
  // The note a key plays as the counter-voice: after the transpose and scale,
  // against that note, in the patch's scale, else the Multi's key.
  // A key on a strong beat (for sk.counter): within a 32nd note of the bar's
  // downbeat, or of its middle in an even meter (beat 3 of 4/4, the second
  // dotted quarter of 6/8), on the host's clock or the page's.
  bool strongBeat(Beats beat) const {
    const double bar = transport.beatsPerBar();
    if (!(bar > 0)) return false;
    auto near = [&](double at) {
      const double d = std::fmod(beat - at + 1000 * bar, bar);
      return d < 0.125 || d > bar - 0.125;
    };
    return near(0) || (transport.timeSigNum % 2 == 0 && near(bar / 2));
  }
  int counterNote(int key, bool strong) {
    int note = std::clamp(key + stepped(pTranspose), 0, 127);
    if (scaleLock) note = scaleSnap(note, *scale, scaleRoot);
    const auto cmode = static_cast<CounterMode>(std::clamp(stepped(pCounter), 1, 3));
    return counterStep(note, cmode, *scale, scaleRoot, counter, strong);
  }
  // `steps` along the scale being played (sk.interval).
  int stepInKey(int note, int steps) const {
    if (steps == 0) return note;
    return std::clamp(scaleStep(note, steps, *scale, scaleRoot), 0, 127);
  }

  // Echo: the keys (as mapKey left them) again, later, each a note of its own.
  // Runs while echo is on, or while echoes are still due or keys holding them.
  bool echoBusy() const { return echoHeld > 0 || echoCount > 0; }
  void clearEcho() {
    echoCount = echoReserved = echoHeld = 0;
    for (auto& k : echoKeys) k.on = false;
    std::fill(echoOwner.begin(), echoOwner.end(), 0u);
  }
  void runEcho(int n) {
    const uint64_t now = samplesDone + static_cast<uint64_t>(blockOffset);
    const int time = stepped(pEcho);
    const bool echoOn = time > 0 && time <= kEchoTimeCount;
    int m = 0;
    const int cap = static_cast<int>(echoTmp.size());
    auto push = [&](const MidiEvent& e) {
      if (m < cap) echoTmp[static_cast<std::size_t>(m++)] = e;
      else statDropped.fetch_add(1);
    };
    // A note starting: one already sounding there (an earlier echo, or the
    // same note again) is let go first, so each note-off ends its own note.
    auto start = [&](MidiEvent e, uint32_t id) {
      uint32_t& own = echoOwner[static_cast<std::size_t>((e.channel & 15) * 128 + (e.note & 127))];
      if (own != 0) {
        MidiEvent off = e;
        off.type = MidiEvent::Type::NoteOff;
        off.vel = 0;
        push(off);
      }
      own = id;
      push(e);
    };
    auto stop = [&](const MidiEvent& e, uint32_t id) {
      uint32_t& own = echoOwner[static_cast<std::size_t>((e.channel & 15) * 128 + (e.note & 127))];
      if (own != id) return;   // ended already, by a later note there
      own = 0;
      push(e);
    };
    auto later = [&](uint64_t at, const MidiEvent& e, uint32_t id) {
      if (echoCount >= kEchoQueue) { statDropped.fetch_add(1); return; }
      echoQ[static_cast<std::size_t>(echoCount++)] = {at, e, id};
    };
    // A held key's notes end: now for the one that started at once, later for each echo.
    auto release = [&](EchoKey& k, const MidiEvent& like) {
      for (int c = 0; c < k.count; ++c) {
        MidiEvent off = like;
        off.type = MidiEvent::Type::NoteOff;
        off.note = k.notes[static_cast<std::size_t>(c)];
        const uint32_t id = k.ids[static_cast<std::size_t>(c)];
        const uint64_t d = k.delay[static_cast<std::size_t>(c)];
        if (d == 0) stop(off, id);
        else { later(now + static_cast<uint64_t>(like.sample) + d, off, id); --echoReserved; }
      }
      k.on = false;
      --echoHeld;
    };
    // What's due in this block, taken out of the queue in time order (stable).
    int nDue = 0;
    auto takeDue = [&] {
      nDue = 0;
      int w = 0;
      for (int q = 0; q < echoCount; ++q) {
        const EchoEv& ev = echoQ[static_cast<std::size_t>(q)];
        if (ev.at < now + static_cast<uint64_t>(n)) {
          int j = nDue++;
          while (j > 0 && echoDue[static_cast<std::size_t>(j - 1)].at > ev.at) { echoDue[static_cast<std::size_t>(j)] = echoDue[static_cast<std::size_t>(j - 1)]; --j; }
          echoDue[static_cast<std::size_t>(j)] = ev;
        } else {
          echoQ[static_cast<std::size_t>(w++)] = ev;
        }
      }
      echoCount = w;
    };
    takeDue();
    auto fire = [&](const EchoEv& ev) {
      MidiEvent e = ev.e;
      e.sample = static_cast<int>(ev.at > now ? ev.at - now : 0);
      e.beat = blockStart + e.sample / spb;
      if (e.isNoteOn()) start(e, ev.id);
      else stop(e, ev.id);
    };
    // The block's input and the due echoes, merged by sample (input first on a tie).
    int di = 0;
    for (int i = 0; i < inCount; ++i) {
      MidiEvent e = inEv[static_cast<std::size_t>(i)];
      while (di < nDue && echoDue[static_cast<std::size_t>(di)].at < now + static_cast<uint64_t>(e.sample)) fire(echoDue[static_cast<std::size_t>(di++)]);
      if (e.type == MidiEvent::Type::CC && (e.cc == 120 || e.cc == 123)) {
        // All notes off, or all sound off: the engine lets every note go, so echoes still to come go too.
        push(e);
        clearEcho();
        nDue = di = 0;
        continue;
      }
      const bool on = e.isNoteOn(), off = e.isNoteOff();
      if ((!on && !off) || e.keyswitch) { push(e); continue; }
      EchoKey& k = echoKeys[static_cast<std::size_t>((e.channel & 15) * 128 + (e.note & 127))];
      if (off) {
        if (k.on) release(k, e);
        else push(e);   // from before echo was on
        continue;
      }
      if (k.on) release(k, e);   // pressed again before its note-off
      int reps = echoOn ? stepped(pEchoRepeats) : 0;
      reps = std::clamp(reps, 0, kEchoMax);
      // Room for every echo and, later, its note-off; else just the key.
      if (echoCount + echoReserved + 2 * reps > kEchoQueue) { reps = 0; statDropped.fetch_add(1); }
      const bool dry = reps == 0 || stepped(pEchoDry) > 0;
      const bool climb = stepped(pEchoClimb) > 0;
      const int interval = stepped(pInterval);
      const float decay = dsp::dbToGain(pEchoDecay >= 0 ? values[static_cast<std::size_t>(pEchoDecay)] : -6.f);
      double beats = echoOn ? kEchoTimes[time - 1].beats : 0;
      if (echoOn && kEchoTimes[time - 1].bars) beats *= transport.beatsPerBar();
      const uint64_t delay = static_cast<uint64_t>(std::max(1.0, std::round(beats * spb)));
      k.on = true;
      k.count = 0;
      ++echoHeld;
      float level = 1.f;
      if (dry) {
        const uint32_t id = echoId();
        start(e, id);
        k.notes[k.count] = static_cast<int8_t>(e.note);
        k.ids[k.count] = id;
        k.delay[k.count] = 0;
        ++k.count;
        level *= decay;
      }
      for (int rep = 1; rep <= reps; ++rep) {
        MidiEvent x = e;
        // Climb: each repeat another interval further than the one before.
        if (climb) x.note = stepInKey(e.note, interval * (rep - 1));
        x.gain = e.gain * level;
        level *= decay;
        const uint32_t id = echoId();
        const uint64_t d = delay * static_cast<uint64_t>(rep);
        later(now + static_cast<uint64_t>(e.sample) + d, x, id);
        ++echoReserved;
        k.notes[k.count] = static_cast<int8_t>(x.note);
        k.ids[k.count] = id;
        k.delay[k.count] = d;
        ++k.count;
      }
    }
    while (di < nDue) fire(echoDue[static_cast<std::size_t>(di++)]);
    // Echoes shorter than the block, queued just now, fall due in it too.
    takeDue();
    for (di = 0; di < nDue; ++di) fire(echoDue[static_cast<std::size_t>(di)]);
    // Back into the input, by sample (stable: a note-off ahead of its retrigger stays ahead).
    for (int i = 1; i < m; ++i) {
      MidiEvent e = echoTmp[static_cast<std::size_t>(i)];
      int j = i - 1;
      while (j >= 0 && echoTmp[static_cast<std::size_t>(j)].sample > e.sample) {
        echoTmp[static_cast<std::size_t>(j + 1)] = echoTmp[static_cast<std::size_t>(j)];
        --j;
      }
      echoTmp[static_cast<std::size_t>(j + 1)] = e;
    }
    std::copy(echoTmp.begin(), echoTmp.begin() + m, inEv.begin());
    inCount = m;
  }
  void clearKeyMap() {
    counter = CounterState{};   // a new line starts afresh
    std::fill(keyNote.begin(), keyNote.end(), int8_t{-1});
    std::fill(noteKeys.begin(), noteKeys.end(), uint8_t{0});
    std::fill(keyPresses.begin(), keyPresses.end(), uint8_t{0});
    std::fill(noteOpen.begin(), noteOpen.end(), uint8_t{0});
  }

  // How much longer (or shorter) a released note's envelopes take: the key-up
  // velocity (envN.relVel: + makes a quick key-up shorten the release, -
  // lengthen it; velocity 64 changes nothing) and a half-down pedal, which
  // stretches the release from 1x (up) towards a hold (fully down).
  float releaseScale(float relAmt, const Slot& s) const {
    float k = 1.f;
    if (relAmt != 0) k *= std::exp2(-4.f * relAmt * (s.relVel - 64.f / 127.f));
    if (s.pedalDamp) {
      float d = std::min(pedal, 0.97f);
      k *= 1.f / ((1.f - d) * (1.f - d));
    }
    return k;
  }

  // CC 64 as a pedal depth. With half pedal on, the travel between "up"
  // (below 10%) and "down" (above 85%) is a partly lifted damper; otherwise
  // the pedal is down from half way.
  float pedalDepth(float raw) const {
    if (pHalfPedal < 0 || values[pHalfPedal] < 0.5f) return raw >= 0.5f ? 1.f : 0.f;
    constexpr float lo = 0.1f, hi = 0.85f;
    return std::clamp((raw - lo) / (hi - lo), 0.f, 1.f);
  }

  // One side's gain in the balance `pan`.
  static float panSide(float pan, bool right) { return (right ? pan < 0 : pan > 0) ? std::cos(std::fabs(pan) * 1.5707963f) : 1.f; }

  // A voice whose own sources move sk.pan (velocity, key, a Per Voice LFO, its
  // automation…): the gain that takes one side from the output's pan, which
  // comes after it, to the voice's. At most +6 dB, so a part panned hard to
  // one side stays there.
  float voicePan(float pan, bool right) const {
    const float want = panSide(std::clamp(pan, -1.f, 1.f), right), out = panSide(panOut, right);
    return want == out ? 1.f : std::min(2.f, want / std::max(out, 1e-4f));
  }

  void renderSlot(Slot& s, int pos, int len) {
    using St = VoicePool::State;
    if (s.glideRate > 0) {
      double step = s.glideRate * len;
      double d = s.basePitch - s.glidePitch;
      if (std::fabs(d) <= step) { s.glidePitch = s.basePitch; s.glideRate = 0; }
      else s.glidePitch += d > 0 ? step : -step;
    }
    for (std::size_t e = 0; e < s.envs.size(); ++e) {
      auto& p = envP[e];
      float rel = values[p.r];
      if (s.state == VoicePool::State::Released) rel *= releaseScale(values[p.relVel], s);
      s.envs[e].set(values[p.a], values[p.d], values[p.s], rel);
      float velAmt = values[p.vel];
      float velScale = 1.f - velAmt + velAmt * s.vel;
      for (int i = 0; i < len; ++i) s.envBuf[e][static_cast<std::size_t>(i)] = s.envs[e].next() * velScale;
    }
    const int arpMode = s.arp ? arpEnvMode() : ArpEnvOff;
    if (s.arp && arpMode == ArpEnvCrossfade) {
      for (int i = 0; i < len; ++i) {
        float a = 0;
        if (s.xfStage == 1 || s.xfStage == 3) {
          s.xfPos = std::min(1.f, s.xfPos + s.xfInc);
          a = s.xfStage == 1 ? std::sin(1.5707963f * s.xfPos) : s.xfFrom * std::cos(1.5707963f * s.xfPos);
          if (s.xfPos >= 1.f) s.xfStage = s.xfStage == 1 ? 2 : 0;
        } else if (s.xfStage == 2) {
          a = 1.f;
        }
        s.xfAmp = a;
        s.arpBuf[static_cast<std::size_t>(i)] = a;
      }
    } else if (s.arp) {
      const auto& ap = arp.params();
      s.arpEnv.set(values[ap.a], values[ap.d], values[ap.s], values[ap.r]);
      for (int i = 0; i < len; ++i) s.arpBuf[static_cast<std::size_t>(i)] = s.arpEnv.next();
    }

    const float* vv = values.data();
    const float* vp = prev.data();
    s.modwheel = modwheel;
    s.bend = bend;
    if (mod.enabled()) {
      std::array<float, 8> envStart{};
      for (std::size_t e = 0; e < s.envs.size() && e < envStart.size(); ++e) envStart[e] = s.envBuf[e][0];
      VoiceIn in{envStart.data(), static_cast<int>(std::min<std::size_t>(s.envs.size(), envStart.size())), s.vel, s.note,
                 std::max(aftertouch, s.polyAT), s.arp ? s.arpBuf[0] : 0.f, s.relVel, &s.autoValues};
      if (hasArp) {
        curves.advance(s.automation, pos, len, s.state == St::Held);
        curves.voice(s.automation, !s.arp, s.note, s.autoValues);
        s.modwheel = s.autoValues.wheel(AutoWheel::Mod, modwheel);
        s.bend = s.autoValues.wheel(AutoWheel::Bend, bend);
      }
      in.modwheel = s.modwheel;
      in.bend = s.bend;
      mod.voiceBlock(s.mv, in, values.data(), transport, len);
      vv = s.mv.vals.data();
      vp = s.mv.prevVals.data();
    }

    std::fill(scratchL.begin(), scratchL.begin() + len, 0.f);
    std::fill(scratchR.begin(), scratchR.begin() + len, 0.f);
    Buffer buf{scratchL.data(), scratchR.data(), len};
    vctx.values_ = vv;
    vctx.prev_ = vp;
    vctx.frames_ = len;
    vctx.slot_ = &s;
    s.voice->render(vctx, buf);

    float gl = 1, gr = 1, gain = 1;
    if (s.uniCount > 1) {
      float t = 2.f * s.uniIndex / static_cast<float>(s.uniCount - 1) - 1.f;
      dsp::panGains(t * (pUniSpread >= 0 ? values[pUniSpread] : 0.f), gl, gr);
      gain = 1.f / std::sqrt(static_cast<float>(s.uniCount));
    }
    bool amp = info.features.ampEnv && !s.envs.empty();
    Ramp level{1.f, 1.f, len};
    if (pLevel >= 0) level = Ramp{vp[pLevel], vv[pLevel], len};
    // Arp notes: the note envelope on top of (or instead of) the amp
    // envelope, and the phrase envelope over everything.
    const bool replace = arpMode == ArpEnvReplace || arpMode == ArpEnvCrossfade;
    const bool useArpEnv = arpMode != ArpEnvOff;
    const float* phrase = s.arp ? arpPhrase(s) + pos : nullptr;
    // The sequencer's two levels: the keys, and the notes it adds. Each
    // voice's own (modulated) value, ramped across the block.
    Ramp seqGain{1.f, 1.f, len};
    if (arpType() == ArpTypeSeq) {
      const int p = s.arp ? arp.params().seqLevel : arp.params().keyLevel;
      auto g = [](float db) { return db <= -59.9f ? 0.f : std::pow(10.f, db / 20.f); };
      seqGain = Ramp{g(vp[p]), g(vv[p]), len};
    }
    // Key sound off: the held key is silent but still runs its sequence.
    // Switched while it's held, it fades over about 10 ms.
    Ramp keyOn{1.f, 1.f, len};
    if (hasArp && !s.arp) {
      const float to = arpType() == ArpTypeSeq && store->get(arp.params().keyOn) < 0.5 ? 0.f : 1.f;
      const float from = s.keyOn < 0 ? to : s.keyOn, most = len / static_cast<float>(0.010 * sr);
      s.keyOn = from + std::clamp(to - from, -most, most);
      keyOn = Ramp{from, s.keyOn, len};
    }
    Ramp panL{1.f, 1.f, len}, panR{1.f, 1.f, len};
    if (mod.enabled()) {
      const float toL = voicePan(vv[pPan], false), toR = voicePan(vv[pPan], true);
      panL = Ramp{s.panL < 0 ? toL : s.panL, toL, len};
      panR = Ramp{s.panR < 0 ? toR : s.panR, toR, len};
      s.panL = toL;
      s.panR = toR;
    }
    float peak = 0;
    Ramp noteGain{s.noteGainPrev, s.noteGain, len};
    s.noteGainPrev = s.noteGain;
    // The sequencer's level, key sound and the voice's own pan are 1 throughout unless they're in use:
    // then they stay out of the loop, which every voice runs for every sample (the result is the same).
    auto mix = [&]<bool plain>() {
      for (int i = 0; i < len; ++i) {
        const auto si = static_cast<std::size_t>(i);
        float env = amp && !replace ? s.envBuf[0][si] : 1.f;
        if (useArpEnv) env *= s.arpBuf[si];
        if (phrase) env *= phrase[i];
        float g = gain * level.at(i);
        if constexpr (!plain) g = g * seqGain.at(i) * keyOn.at(i);
        g = g * noteGain.at(i) * env;
        if (s.state == St::Fading) { s.fade = std::max(0.f, s.fade - s.fadeStep); g *= s.fade; }
        float l = scratchL[static_cast<std::size_t>(i)] * g * gl;
        float r = scratchR[static_cast<std::size_t>(i)] * g * gr;
        if constexpr (!plain) {
          l *= panL.at(i);
          r *= panR.at(i);
        }
        mixL[static_cast<std::size_t>(pos + i)] += l;
        mixR[static_cast<std::size_t>(pos + i)] += r;
        peak = std::max(peak, std::max(std::fabs(l), std::fabs(r)));
      }
    };
    auto unity = [](const Ramp& r) { return r.from == 1.f && r.to == 1.f; };
    if (unity(seqGain) && unity(keyOn) && unity(panL) && unity(panR)) mix.template operator()<true>();
    else mix.template operator()<false>();
    s.level = std::max(peak, s.level * 0.9f);

    bool done = false;
    if (s.state == St::Fading && s.fade <= 0) done = true;
    if (amp && !replace && s.envs[0].idle()) done = true;
    if (useArpEnv && arpMode != ArpEnvCrossfade && s.arpEnv.idle()) done = true;
    if (arpMode == ArpEnvCrossfade && s.xfStage == 0) done = true;
    if (!s.voice->active()) done = true;
    if (s.state == St::Released) {
      // Released voices with no amp envelope end once they've gone quiet.
      s.quietSamples = peak < 1e-5f ? s.quietSamples + len : 0;
      if (s.quietSamples > static_cast<int>(0.05 * sr)) done = true;
    }
    if (done) resetSlot(s);
  }

  // ------------------------------------------------------------ voice handling

  int uniCount() const { return pUnison >= 0 ? std::clamp(static_cast<int>(std::lround(values[pUnison])), 1, 8) : 1; }

  double tune(const MidiEvent& e, uint64_t serial) {
    dsp::Rng r(dsp::hashSeed(serial, static_cast<uint64_t>(e.note), 0x7u));
    NoteContext nc{e.note, e.pitch, e.vel, e.channel, r, transport, gvals};
    const double t = e.pitch + synth->tune(nc);
    return std::isfinite(t) ? std::clamp(t, -24.0, 160.0) : e.pitch;
  }

  void startSlot(int idx, const MidiEvent& e, double tuned, uint64_t serial, int u, int uc, bool mono, double glideFrom, bool first = false) {
    auto& s = slots[static_cast<std::size_t>(idx)];
    bool sounding = s.state != VoicePool::State::Free;
    if (s.state == VoicePool::State::Fading) resetSlot(s);  // hard steal
    s.state = VoicePool::State::Held;
    s.note = e.note;
    s.channel = e.channel;
    s.vel = e.vel;
    s.noteGain = s.noteGainPrev = e.gain;
    s.age = ++ageCounter;
    s.serial = serial;
    s.sustained = false;
    s.sos = false;
    s.legato = false;
    s.mono = mono;
    s.basePitch = tuned;
    setGlide(s, glideFrom);
    s.uniIndex = u;
    s.uniCount = uc;
    s.fade = 1;
    s.level = 1;  // treat new voices as loud until they've rendered, so the
                  // next unison layer or chord note can't steal them
    s.quietSamples = 0;
    s.polyAT = 0;
    s.relVel = 0;
    s.pedalDamp = false;
    s.startBeat = e.beat;
    s.rng.seed(dsp::hashSeed(serial, static_cast<uint64_t>(u), 0x51u));
    for (auto& env : s.envs) env.gate(true);
    s.arp = e.arp;
    s.arpLane = e.arpLane;
    s.keyOn = -1;
    startAutomation(s, e.sample);
    s.played = e.input && !e.arp && e.arpLane < 0;
    if (e.arp) { s.arpEnv.gate(true); startCrossfade(s); }
    else s.arpEnv.reset();
    if (mod.enabled()) mod.noteOn(s.mv, e.note, e.vel, transport, serial * 16 + static_cast<uint64_t>(u), first && u == 0);
    StartInfo si;
    si.sounding = sounding;
    si.arp = e.arp;
    si.pitch = s.basePitch;
    s.voice->start(NoteOn{e.note, e.vel, e.channel}, si);
  }

  // Which of the sequencer's lanes a voice's automation follows: the one that
  // played it or, for a key, the one it started.
  void startAutomation(Slot& s, int sample) {
    s.modwheel = modwheel;
    s.bend = bend;
    if (!hasArp) return;
    if (s.arp) s.automation = s.arpLane >= 0 ? curves.start(ArpTypeSeq, s.arpLane, sample) : curves.start(ArpTypeArp, 0, sample);
    else s.automation = arpType() == ArpTypeSeq ? curves.start(ArpTypeSeq, sequencer.laneOf(s.note, s.channel), sample) : AutoPlay::Voice{};
    // Voice::start may ask where the wheels are.
    AutoValues v;
    if (mod.enabled()) curves.voice(s.automation, !s.arp, s.note, v);
    s.modwheel = v.wheel(AutoWheel::Mod, modwheel);
    s.bend = v.wheel(AutoWheel::Bend, bend);
  }

  void setGlide(Slot& s, double from) {
    double gt = pGlide >= 0 ? values[pGlide] : 0;
    if (gt > 0.0005 && std::isfinite(from) && from != s.basePitch) {
      s.glidePitch = from;
      s.glideRate = std::fabs(s.basePitch - from) / (gt * sr);
    } else {
      s.glidePitch = s.basePitch;
      s.glideRate = 0;
    }
  }

  void releaseSlot(Slot& s, bool ignorePedal = false) {
    if (s.state != VoicePool::State::Held) return;
    if ((sustain || (sostenuto && s.sos)) && !ignorePedal) { s.sustained = true; return; }
    s.state = VoicePool::State::Released;
    s.sustained = false;
    s.pedalDamp = pedal > 0 && !ignorePedal;   // a half-down pedal lets it fade slowly
    if (s.relVel <= 0) s.relVel = 64.f / 127.f;  // released without a key-up (all notes off): MIDI's "none"
    for (auto& env : s.envs) env.gate(false);
    s.arpEnv.gate(false);
    if (s.xfStage == 1 || s.xfStage == 2) { s.xfStage = 3; s.xfFrom = s.xfAmp; s.xfPos = 0; }
    if (mod.enabled()) mod.noteOff(s.mv);
    s.voice->release();
  }

  void releaseAll(bool ignorePedal) {
    bool p = sustain;
    if (ignorePedal) sustain = false;
    for (auto& s : slots) {
      if (s.state == VoicePool::State::Held) { s.sustained = false; releaseSlot(s, ignorePedal); }
    }
    sustain = p && !ignorePedal;
    heldCount = 0;
  }

  void allNotesOff() {
    releaseAll(true);
    sustain = false;
    sostenuto = false;
    for (auto& s : slots) s.sos = false;
    pedal = 0;
  }

  void handle(const MidiEvent& e) {
    using T = MidiEvent::Type;
    if (e.isNoteOn()) { noteOn(e); return; }
    if (e.isNoteOff()) { noteOff(e); return; }
    switch (e.type) {
      case T::CC: {
        ccs[std::clamp(e.cc, 0, 127)] = e.value;
        if (e.cc == 1) modwheel = e.value;
        else if (e.cc == 64) setPedal(e.value);
        else if (e.cc == 66) setSostenuto(e.value >= 0.5f);
        else if (e.cc == 120) { for (auto& s : slots) resetSlot(s); heldCount = 0; counter = CounterState{}; }
        else if (e.cc == 123) { allNotesOff(); counter = CounterState{}; }
        break;
      }
      case T::PitchBend: bendTarget = std::clamp(e.value, -1.f, 1.f); break;
      case T::ChannelPressure: aftertouch = e.value; break;
      case T::PolyPressure:
        for (auto& s : slots) if (s.note == e.note && s.state != VoicePool::State::Free) s.polyAT = e.value;
        break;
      default: break;
    }
  }

  // CC 64. Fully down holds key-ups (s.sustained); half down lets them fade
  // with a stretched release (releaseScale), which follows the pedal as it
  // moves; up releases normally. An instrument without one (features.sustainPedal
  // off) leaves it up: only the arpeggiator and sequencer see it.
  void setPedal(float raw) {
    if (!info.features.sustainPedal) return;
    const bool was = sustain;
    pedal = pedalDepth(raw);
    sustain = pedal >= 1.f;
    if (sustain || !was) return;
    if (mode != Poly && heldCount > 0) {
      for (auto& s : slots) if (s.mono) s.sustained = false;
      return;
    }
    for (auto& s : slots)
      if (s.state == VoicePool::State::Held && s.sustained) { s.sustained = false; releaseSlot(s); }
  }

  // CC 66. Pressing it catches the notes sounding right now (keys down, or
  // held by the sustain pedal; not the arpeggiator's or sequencer's) and holds
  // them after their keys come up; notes played later are not held. Lifting
  // it lets the caught notes go, unless the sustain pedal is down.
  void setSostenuto(bool down) {
    if (down == sostenuto) return;
    sostenuto = down;
    if (down) {
      for (auto& s : slots) s.sos = s.state == VoicePool::State::Held && !s.arp;
      return;
    }
    for (auto& s : slots) {
      if (!s.sos) continue;
      s.sos = false;
      if (s.state == VoicePool::State::Held && s.sustained) { s.sustained = false; releaseSlot(s); }
    }
  }

  void pushHeld(int note) {
    removeHeld(note);
    if (heldCount < 128) held[heldCount++] = note;
  }
  void removeHeld(int note) {
    for (int i = 0; i < heldCount; ++i)
      if (held[i] == note) {
        for (int j = i; j < heldCount - 1; ++j) held[j] = held[j + 1];
        --heldCount;
        return;
      }
  }

  // A played key's voice still held, not by a pedal: the key is down.
  static bool keyDown(const Slot& s, const MidiEvent& e) {
    return s.state == VoicePool::State::Held && !s.sustained && s.played && s.note == e.note && s.channel == e.channel;
  }

  void noteOn(const MidiEvent& e) {
    // A real key can't go down twice without coming up. A note-on for a key
    // whose voice is still held (in Poly; Mono and Legato already restrike
    // one voice) means its note-off never arrived, or the same press came
    // twice (a keyboard the browser sees as two MIDI inputs). Within
    // kDoubledSec it's the same press: ignored. Later, the earlier voice is
    // let go first, so pressing a stuck key again clears it; otherwise the
    // next note-off would end the oldest voice and leave the new one stuck.
    // Only keys that came in (e.input): the arpeggiator's and sequencer's
    // notes (§4b) and a synth's own may overlap.
    if (mode == Poly && e.input && !e.arp && e.arpLane < 0) {
      bool down = false, doubled = false;
      for (auto& s : slots)
        if (keyDown(s, e)) {
          down = true;
          if ((e.beat - s.startBeat) * spb / sr < kDoubledSec) doubled = true;
        }
      const uint64_t at = samplesDone + static_cast<uint64_t>(std::max(e.sample, 0));
      if (doubled) {
        nDoubled.fetch_add(1, std::memory_order_relaxed);
        log.record(LogKind::Doubled, e.channel, e.note, e.vel, at);
        return;
      }
      if (down) {
        nRepress.fetch_add(1, std::memory_order_relaxed);
        log.record(LogKind::Repress, e.channel, e.note, e.vel, at);
        for (auto& s : slots)
          if (keyDown(s, e)) { s.relVel = 64.f / 127.f; releaseSlot(s, false); }
      }
    }
    bool first = true;
    for (auto& s : slots) if (s.state == VoicePool::State::Held) { first = false; break; }
    uint64_t serial = ++serialCounter;
    double tuned = tune(e, serial);
    int uc = uniCount();
    // The sequencer's notes always get voices of their own: in Mono and
    // Legato the keys share one voice (and glide), and the sequence plays
    // over them rather than taking it (§4b).
    if (mode == Poly || e.arpLane >= 0) {
      for (int u = 0; u < uc; ++u) {
        int idx = synth->allocateVoice(NoteOn{e.note, e.vel, e.channel}, pool);
        if (idx < 0 || idx >= static_cast<int>(slots.size())) continue;
        startSlot(idx, e, tuned, serial, u, uc, false, tuned, first);
      }
      return;
    }
    bool othersHeld = heldCount > 0;
    pushHeld(e.note);
    bool any = false;
    for (auto& s : slots) if (s.mono && s.state != VoicePool::State::Free && s.state != VoicePool::State::Fading) any = true;
    if (!any) {
      for (int u = 0; u < uc; ++u) {
        int idx = synth->allocateVoice(NoteOn{e.note, e.vel, e.channel}, pool);
        if (idx < 0 || idx >= static_cast<int>(slots.size())) continue;
        startSlot(idx, e, tuned, serial, u, uc, true, tuned, first);
      }
      return;
    }
    monoTransition(e.note, e.vel, e.channel, tuned, serial, mode == Legato && othersHeld, e.arp, e.arpLane, e.gain, e.sample);
  }

  void monoTransition(int note, float vel, int channel, double tuned, uint64_t serial, bool legato, bool fromArp, int lane, float noteGain, int sample) {
    for (auto& s : slots) {
      if (!s.mono || s.state == VoicePool::State::Free || s.state == VoicePool::State::Fading) continue;
      double from = s.glidePitch;
      s.note = note;
      s.channel = channel;
      s.noteGain = noteGain;                  // a legato change ramps over the next block
      if (!legato) s.noteGainPrev = noteGain;
      s.basePitch = tuned;
      s.serial = serial;
      s.sustained = false;
      s.sos = false;
      s.legato = legato;
      s.relVel = 0;
      s.pedalDamp = false;
      setGlide(s, from);
      if (!s.arp && fromArp) s.arpEnv.reset();
      s.arp = fromArp;
      s.arpLane = lane;
      startAutomation(s, sample);
      if (!legato) {
        s.vel = vel;
        s.startBeat = transport.beat;
        for (auto& env : s.envs) env.gate(true);
        if (fromArp) { s.arpEnv.gate(true); startCrossfade(s); }
        if (mod.enabled()) mod.noteOn(s.mv, note, vel, transport, serial * 16 + static_cast<uint64_t>(s.uniIndex), false);
      }
      bool wasReleased = s.state == VoicePool::State::Released;
      s.state = VoicePool::State::Held;
      if (wasReleased) {
        for (auto& env : s.envs) env.gate(true);
        if (fromArp) { s.arpEnv.gate(true); startCrossfade(s); }
      }
      StartInfo si;
      si.legato = legato && !wasReleased;
      si.sounding = true;
      si.arp = fromArp;
      si.pitch = s.basePitch;
      s.voice->start(NoteOn{note, vel, channel}, si);
    }
  }

  // Key-up velocity: a note-on with velocity 0 (running status) or a note-off
  // with 0 carries none, so it counts as the MIDI default, 64.
  static float keyUpVelocity(const MidiEvent& e) {
    return e.type == MidiEvent::Type::NoteOff && e.vel > 0 ? std::min(e.vel, 1.f) : 64.f / 127.f;
  }

  void noteOff(const MidiEvent& e) {
    const float rv = keyUpVelocity(e);
    if (mode == Poly || e.arpLane >= 0) {
      uint64_t oldest = UINT64_MAX;
      for (auto& s : slots)
        if (s.state == VoicePool::State::Held && !s.sustained && s.note == e.note && s.channel == e.channel && s.arp == e.arp && s.arpLane == e.arpLane)
          oldest = std::min(oldest, s.serial);
      if (oldest == UINT64_MAX) {
        if (e.input && !e.arp && e.arpLane < 0) {
          nUnmatched.fetch_add(1, std::memory_order_relaxed);
          log.record(LogKind::Unmatched, e.channel, e.note, rv, samplesDone + static_cast<uint64_t>(std::max(e.sample, 0)));
        }
        return;
      }
      for (auto& s : slots)
        if (s.state == VoicePool::State::Held && s.serial == oldest) { s.relVel = rv; releaseSlot(s, e.arp || e.moved); }
      return;
    }
    removeHeld(e.note);
    int current = -1;
    float vel = 0.8f, gain = 1.f;
    for (auto& s : slots)
      if (s.mono && s.state == VoicePool::State::Held) { current = s.note; vel = s.vel; gain = s.noteGain; }
    if (current != e.note) return;
    if (heldCount > 0) {
      int back = held[heldCount - 1];
      MidiEvent b = e;
      b.note = back;
      givePitch(b);
      b.vel = vel;
      uint64_t serial = ++serialCounter;
      monoTransition(back, vel, e.channel, tune(b, serial), serial, mode == Legato, e.arp, e.arpLane, gain, e.sample);
      return;
    }
    for (auto& s : slots) if (s.mono && s.state == VoicePool::State::Held) { s.relVel = rv; releaseSlot(s, e.arp || e.moved); }
  }
};

}  // namespace detail

// ============================================================== contexts

using detail::Core;

float VoiceContext::pitchHz() const {
  double a4 = core_->pA4 >= 0 ? values_[core_->pA4] : 440.0;
  return dsp::mtof(pitch(), a4);
}
double VoiceContext::pitch() const {
  double p = slot_->glidePitch;
  p += static_cast<double>(slot_->bend) * (core_->pBend >= 0 ? values_[core_->pBend] : 2.0);
  if (slot_->uniCount > 1 && core_->pUniDetune >= 0) {
    float t = 2.f * slot_->uniIndex / static_cast<float>(slot_->uniCount - 1) - 1.f;
    p += t * values_[core_->pUniDetune] / 100.0;
  }
  if (core_->pPitch >= 0) p += values_[core_->pPitch];
  return p + core_->tuneOffset;
}
int VoiceContext::key() const { return slot_->note; }
float VoiceContext::velocity() const { return slot_->vel; }
float VoiceContext::releaseVelocity() const { return slot_->relVel; }
float VoiceContext::pedal() const { return core_->pedal; }
bool VoiceContext::sostenuto() const { return core_->sostenuto; }
int VoiceContext::channel() const { return slot_->channel; }
bool VoiceContext::released() const { return slot_->state != VoicePool::State::Held; }
bool VoiceContext::legato() const { return slot_->legato; }
bool VoiceContext::arpNote() const { return slot_->arp; }
float VoiceContext::arpEnv() const { return slot_->arp ? slot_->arpBuf[0] : 0.f; }
float VoiceContext::env(int n) const {
  if (n < 1 || n > static_cast<int>(slot_->envs.size())) return 0;
  return slot_->envBuf[static_cast<std::size_t>(n - 1)][0];
}
const float* VoiceContext::envSamples(int n) const {
  static const std::array<float, kControlBlock> zeros{};
  if (n < 1 || n > static_cast<int>(slot_->envs.size())) return zeros.data();
  return slot_->envBuf[static_cast<std::size_t>(n - 1)].data();
}
int VoiceContext::unisonIndex() const { return slot_->uniIndex; }
int VoiceContext::unisonCount() const { return slot_->uniCount; }
dsp::Rng& VoiceContext::rng() const { return slot_->rng; }
float VoiceContext::modwheel() const { return slot_->modwheel; }
float VoiceContext::aftertouch() const { return std::max(core_->aftertouch, slot_->polyAT); }
float VoiceContext::bend() const { return slot_->bend; }
float VoiceContext::bendOffset() const { return slot_->bend - core_->bend; }
float VoiceContext::cc(int n) const { return n == 1 ? slot_->modwheel : core_->ccs[std::clamp(n, 0, 127)]; }
Beats VoiceContext::noteAge() const { return core_->transport.beat - slot_->startBeat; }
const Transport& VoiceContext::transport() const { return core_->transport; }
float VoiceContext::lfo(int n) const { return core_->mod.voiceSource(slot_->mv, core_->mod.sourceIndex(detail::Src::Lfo, n - 1)); }
float VoiceContext::shape(int n) const { return core_->mod.voiceSource(slot_->mv, core_->mod.sourceIndex(detail::Src::Shape, n - 1)); }
float VoiceContext::source(ModSource s) const { return core_->mod.voiceSource(slot_->mv, core_->mod.sourceIndex(detail::Src::Custom, s.index)); }
void VoiceContext::setSource(ModSource s, float v) { core_->mod.setVoiceSource(slot_->mv, s.index, v); }
double VoiceContext::sampleRate() const { return core_->sr; }

float GlobalContext::modwheel() const { return core_->globalModwheel; }
float GlobalContext::cc(int n) const { return n == 1 ? core_->globalModwheel : core_->ccs[std::clamp(n, 0, 127)]; }
int GlobalContext::activeVoices() const {
  int a = 0;
  for (auto& s : core_->slots) a += s.state == VoicePool::State::Held || s.state == VoicePool::State::Released;
  return a;
}
const Transport& GlobalContext::transport() const { return core_->transport; }
float GlobalContext::lfo(int n) const { return core_->mod.globalSource(core_->mod.sourceIndex(detail::Src::Lfo, n - 1)); }
float GlobalContext::shape(int n) const { return core_->mod.globalSource(core_->mod.sourceIndex(detail::Src::Shape, n - 1)); }
void GlobalContext::setSource(ModSource s, float v) { core_->mod.setGlobalSource(s.index, v); }

namespace {
bool postMessage(detail::Core* core, MessageId m, std::initializer_list<float> values) {
  if (!m.valid() || m.index >= static_cast<int>(core->messageIds.size())) return false;
  Message msg;
  msg.id = m;
  for (float v : values) {
    if (msg.count >= Message::kMaxValues) break;
    msg.values[static_cast<std::size_t>(msg.count++)] = v;
  }
  if (core->msgToPage.push(msg)) return true;
  core->statMsgDropped.fetch_add(1);
  return false;
}
}  // namespace

bool GlobalContext::post(MessageId m, std::initializer_list<float> values) { return postMessage(core_, m, values); }
bool EventContext::post(MessageId m, std::initializer_list<float> values) { return postMessage(core_, m, values); }
EventContext::Messages EventContext::messages() const {
  return {core_->msgIn.data(), core_->msgIn.data() + core_->msgCount};
}
double GlobalContext::sampleRate() const { return core_->sr; }
const BusInfo& GlobalContext::bus() const { return core_->bus; }
bool GlobalContext::fxBypassed() const { return core_->fxBypass.load(std::memory_order_relaxed); }
Buffer GlobalContext::send() {
  const int n = std::clamp(frames_, 0, kControlBlock);
  if (!core_->sendTouched) {
    std::fill(core_->sendScratchL.begin(), core_->sendScratchL.begin() + n, 0.f);
    std::fill(core_->sendScratchR.begin(), core_->sendScratchR.begin() + n, 0.f);
    core_->sendTouched = true;
  }
  return Buffer{core_->sendScratchL.data(), core_->sendScratchR.data(), n};
}

EventContext::Range EventContext::in() const {
  return Range{core_->inEv.data(), core_->inEv.data() + core_->inCount};
}
void EventContext::out(const MidiEvent& e) { core_->pushOut(e); }
bool EventContext::schedule(Beats beat, const MidiEvent& e, uint32_t tag) { return core_->schedule(beat, e, tag); }
void EventContext::cancel(uint32_t tag) { core_->cancel(tag, false); }
Beats EventContext::now() const { return core_->blockStart; }
Beats EventContext::blockEnd() const { return core_->blockEnd; }
dsp::Rng EventContext::rng(const MidiEvent& e, bool perKey) {
  if (perKey) return dsp::Rng(dsp::hashSeed(static_cast<uint64_t>(e.note), e.channel, 0x5EEDu));
  return dsp::Rng(dsp::hashSeed(++core_->eventSerial, static_cast<uint64_t>(e.note), 0xE7u));
}
const Transport& EventContext::transport() const { return core_->transport; }
float EventContext::get(Param p) const { return core_->gvals[p.index]; }
void EventContext::setSource(ModSource s, float v) { core_->mod.setGlobalSource(s.index, v); }
void EventContext::setParam(Param p, double value) { core_->moveParam(p.index, value); }
void EventContext::trigger(int shape) {
  auto& held = core_->heldScratch;
  held.clear();
  for (auto& s : core_->slots)
    if (s.state == VoicePool::State::Held) held.push_back(&s.mv);
  core_->mod.trigger(shape - 1, core_->transport, held.data(), static_cast<int>(held.size()));
}
double EventContext::sampleRate() const { return core_->sr; }
double EventContext::scalePitch(int key) const { return sk::scalePitch(*core_->scale, core_->scaleRoot, key, core_->scaleDepth); }
bool EventContext::retuned() const { return core_->retuned(); }
double GlobalContext::scalePitch(int key) const { return sk::scalePitch(*core_->scale, core_->scaleRoot, key, core_->scaleDepth); }
bool GlobalContext::retuned() const { return core_->retuned(); }
const BusInfo& EventContext::bus() const { return core_->bus; }
void EventContext::diag(DiagId id, int note, float value, int channel) { core_->diag(id, note, value, channel); }
void GlobalContext::diag(DiagId id, int note, float value, int channel) { core_->diag(id, note, value, channel); }
int EventContext::pending() const {
  int n = 0;
  for (auto& q : core_->queue) n += q.used;
  return n;
}

Param PrepareInfo::param(std::string_view id) const {
  const int i = params ? params->find(id) : -1;
  if (i < 0) fail("PrepareInfo::param: no parameter '" + std::string(id) + "'");
  return Param{i};
}

void Synth::onTransportJump(EventContext& ctx) { ctx.core_->cancel(0, true); }

int VoicePool::size() const { return static_cast<int>(core_->slots.size()); }
int VoicePool::limit() const { return core_->info.features.voices; }
int VoicePool::activeCount() const {
  int a = 0;
  for (auto& s : core_->slots) a += s.state == State::Held || s.state == State::Released;
  return a;
}
VoicePool::State VoicePool::state(int i) const { return core_->slots[static_cast<std::size_t>(i)].state; }
int VoicePool::note(int i) const { return core_->slots[static_cast<std::size_t>(i)].note; }
uint64_t VoicePool::age(int i) const { return core_->slots[static_cast<std::size_t>(i)].age; }
float VoicePool::level(int i) const { return core_->slots[static_cast<std::size_t>(i)].level; }
int VoicePool::findFree() const {
  for (int i = 0; i < size(); ++i) if (state(i) == State::Free) return i;
  return -1;
}
void VoicePool::fadeOut(int i) {
  auto& s = core_->slots[static_cast<std::size_t>(i)];
  if (s.state == State::Free || s.state == State::Fading) return;
  s.state = State::Fading;
  s.fadeStep = static_cast<float>(1.0 / (0.012 * core_->sr));  // 12 ms
  core_->statSteals.fetch_add(1);
}
int VoicePool::defaultAllocate(const NoteOn&) {
  if (activeCount() >= limit()) {
    // Steal: oldest released voice, else the quietest held one (oldest on ties).
    int victim = -1;
    for (int i = 0; i < size(); ++i)
      if (state(i) == State::Released && (victim < 0 || age(i) < age(victim))) victim = i;
    if (victim < 0)
      for (int i = 0; i < size(); ++i)
        if (state(i) == State::Held &&
            (victim < 0 || level(i) < level(victim) - 1e-4f || (std::fabs(level(i) - level(victim)) <= 1e-4f && age(i) < age(victim))))
          victim = i;
    if (victim >= 0) fadeOut(victim);
  }
  int f = findFree();
  if (f >= 0) return f;
  // Every slot busy (many fades at once): cut the most-faded voice.
  int best = -1;
  for (int i = 0; i < size(); ++i)
    if (state(i) == State::Fading && (best < 0 || core_->slots[static_cast<std::size_t>(i)].fade < core_->slots[static_cast<std::size_t>(best)].fade)) best = i;
  if (best < 0) best = 0;
  core_->resetSlot(core_->slots[static_cast<std::size_t>(best)]);
  return best;
}

// ============================================================== Engine

Engine::Engine(std::unique_ptr<Synth> synth, SynthInfo info)
    : core_(std::make_unique<Core>(std::move(synth), std::move(info))) {}
Engine::~Engine() { core_->epoch.running = false; }

const SynthInfo& Engine::info() const { return core_->info; }
Synth& Engine::synth() { return *core_->synth; }
ParamStore& Engine::params() { return *core_->store; }
const ParamStore& Engine::params() const { return *core_->store; }
void Engine::prepare(double sr, int maxBlock) { core_->prepare(sr, maxBlock); }
void Engine::releaseResources() {
  core_->epoch.running = false;
  for (auto& c : core_->customs) c->collect();
}
void Engine::process(float* const* outs, int nOut, int frames, const MidiEvent* ev, int nEv, const HostTransport& t) {
  core_->process(outs, nOut, frames, ev, nEv, t);
}
void Engine::process(float* const* outs, int nOut, int frames, const MidiEvent* ev, int nEv, const HostTransport& t,
                     float* const* sends) {
  core_->process(outs, nOut, frames, ev, nEv, t, sends);
}
void Engine::setBus(const BusInfo& bus) { core_->bus = bus; }
void Engine::setFxBypass(bool on) { core_->fxBypass.store(on, std::memory_order_relaxed); }
bool Engine::fxBypass() const { return core_->fxBypass.load(std::memory_order_relaxed); }
void Engine::setTuneOffset(float cents) { core_->tuneOffset = static_cast<double>(cents) / 100.0; }
void Engine::setMultiScale(const Scale* scale, int root, bool lock) { core_->multiScale = scale; core_->multiRoot = root; core_->multiLock = lock; }
void Engine::allNotesOff() { core_->reqAllOff.store(1); }
void Engine::setMetronome(const MetronomeSettings& s) { core_->metronome.set(s); }
MetronomeSettings Engine::metronome() const { return core_->metronome.get(); }
void Engine::setClickOutput(float* left, float* right) { core_->clickOutL = left; core_->clickOutR = right; }
void Engine::setLimiterEnabled(bool on) { core_->limiterOn.store(on, std::memory_order_relaxed); }
void Engine::setKeyswitchMarking(bool on) { core_->ksMark.store(on, std::memory_order_relaxed); }
void Engine::advanceClock(int frames, const HostTransport& transport) { core_->advanceClock(frames, transport); }
void Engine::takeClock(const Engine& from) { core_->takeClock(*from.core_); }
void Engine::panic() { core_->reqPanic.store(1); }
PatchMeta& Engine::patchMeta() { return core_->meta; }
const Transport& Engine::transport() const { return core_->transport; }

Json Engine::diagnostics() const {
  const detail::Core& c = *core_;
  const uint32_t now = c.samplesNow.load(std::memory_order_relaxed);
  Json j = Json::object();
  j["sampleRate"] = c.sr;
  j["seconds"] = std::round(static_cast<double>(now) / c.sr * 1000.0) / 1000.0;
  j["voices"] = c.statActive.load();
  Json n = Json::object();
  n["noteOns"] = c.nNoteOns.load(std::memory_order_relaxed);
  n["noteOffs"] = c.nNoteOffs.load(std::memory_order_relaxed);
  n["represses"] = c.nRepress.load(std::memory_order_relaxed);
  n["doubled"] = c.nDoubled.load(std::memory_order_relaxed);
  n["unmatchedOffs"] = c.nUnmatched.load(std::memory_order_relaxed);
  n["eventsLogged"] = c.log.total();
  // The synth's own findings (ctx.diag), by name: only those logged.
  Json sy = Json::object();
  for (std::size_t i = 0; i < c.diagIds.size(); ++i)
    if (const uint32_t k = c.nDiag[i].load(std::memory_order_relaxed)) sy[c.diagIds[i]] = k;
  if (!c.diagIds.empty()) n["synth"] = sy;
  j["counts"] = n;
  j["events"] = c.log.snapshot(now, c.sr, &c.diagIds);
  return j;
}

EngineStats Engine::takeStats() {
  EngineStats s;
  s.activeVoices = core_->statActive.load();
  s.limiterReductionDb = core_->statLimDb.exchange(0);
  s.peakBeforeLimiterDb = dsp::gainToDb(core_->statPeak.exchange(0));
  s.droppedEvents = core_->statDropped.exchange(0);
  s.steals = core_->statSteals.exchange(0);
  s.droppedMessages = core_->statMsgDropped.exchange(0);
  return s;
}

const std::vector<std::string>& Engine::messageIds() const { return core_->messageIds; }
int Engine::messageIndex(const std::string& id) const {
  for (std::size_t i = 0; i < core_->messageIds.size(); ++i)
    if (core_->messageIds[i] == id) return static_cast<int>(i);
  return -1;
}
bool Engine::sendMessage(int index, const float* values, int count) {
  if (index < 0 || index >= static_cast<int>(core_->messageIds.size())) return false;
  Message m;
  m.id = MessageId{index};
  m.count = std::clamp(count, 0, Message::kMaxValues);
  for (int i = 0; i < m.count; ++i) m.values[static_cast<std::size_t>(i)] = values[i];
  if (core_->msgFromPage.push(m)) return true;
  core_->statMsgDropped.fetch_add(1);
  return false;
}
bool Engine::takeMessage(Message& out) { return core_->msgToPage.pop(out); }

bool Engine::takeParamChange(int& index) {
  auto& c = *core_;
  const int tail = c.changeTail.load(std::memory_order_relaxed);
  if (tail == c.changeHead.load(std::memory_order_acquire)) return false;
  index = c.changeRing[static_cast<std::size_t>(tail)].load(std::memory_order_relaxed);
  c.changeTail.store((tail + 1) % detail::Core::kChangeRing, std::memory_order_release);
  return true;
}

bool Engine::patchTempo(double& bpm, int& num, int& den) const {
  if (!core_->tempoSet.load()) return false;
  bpm = core_->tempoBpm.load();
  num = core_->tempoNum.load();
  den = core_->tempoDen.load();
  return true;
}
void Engine::setPatchTempo(double bpm, int num, int den) {
  core_->tempoBpm.store(std::clamp(bpm, 20.0, 400.0));
  core_->tempoNum.store(std::clamp(num, 1, 32));
  core_->tempoDen.store(den == 2 || den == 4 || den == 8 || den == 16 ? den : 4);
  core_->tempoSet.store(true);
}

Json Engine::savePatch() const {
  Json p = Json::object();
  p["synthkit"] = 1;
  p["synth"] = core_->info.id;
  p["patchVersion"] = core_->info.patchVersion;
  p["name"] = core_->meta.name;
  p["author"] = core_->meta.author;
  p["tags"] = Json(core_->meta.tags);
  if (!core_->meta.category.empty()) p["category"] = core_->meta.category;
  if (core_->meta.zone.isObject()) p["zone"] = core_->meta.zone;
  Json params = Json::object();
  auto& st = *core_->store;
  for (int i = 0; i < st.size(); ++i) params[st.spec(i).id] = static_cast<double>(st.get(i));
  p["params"] = params;
  if (!core_->customs.empty()) {
    Json c = Json::object();
    for (auto& s : core_->customs) c[s->id()] = s->save();
    // An automation paused by hand on the page is on again in a saved sound.
    for (const char* id : {"sk.arp", "sk.seq"}) {
      if (!core_->hasArp || !c[id].contains("auto")) continue;
      Json layers = Json::array();
      for (const Json& l : c[id]["auto"].items()) {
        Json o = Json::object();
        for (auto& m : l.members()) if (m.first != "paused") o[m.first] = m.second;
        layers.push(o);
      }
      c[id]["auto"] = layers;
    }
    p["custom"] = c;
  }
  if (core_->mod.modSlots() > 0) p["mod"] = core_->mod.saveMatrix();
  if (core_->mod.shapeCount() > 0) p["shapes"] = core_->mod.saveShapes();
  if (core_->info.features.tempoInPatch && core_->tempoSet.load()) {
    Json t = Json::object();
    t["bpm"] = core_->tempoBpm.load();
    t["timeSig"] = std::array<int, 2>{core_->tempoNum.load(), core_->tempoDen.load()};
    p["tempo"] = t;
  }
  for (auto& m : core_->extra.members()) p[m.first] = m.second;
  return p;
}

LoadResult Engine::loadPatch(const Json& in) {
  LoadResult r;
  if (!in.isObject()) { r.ok = false; r.error = "patch is not a JSON object"; return r; }
  std::string sid = in["synth"].string("");
  if (!sid.empty() && sid != core_->info.id) {
    r.ok = false;
    r.error = "patch is for synth '" + sid + "', not '" + core_->info.id + "'";
    return r;
  }
  Json j = in;
  int pv = static_cast<int>(j["patchVersion"].number(core_->info.patchVersion));
  if (pv < core_->info.patchVersion) {
    PatchData pd(j);
    core_->synth->migratePatch(pv, pd);
  } else if (pv > core_->info.patchVersion) {
    r.warnings.push_back("patch was saved by a newer version (patchVersion " + std::to_string(pv) + ")");
  }
  auto& st = *core_->store;
  const Json& params = j["params"];
  for (int i = 0; i < st.size(); ++i) {
    const Json& v = params[st.spec(i).id];
    st.set(i, v.isNumber() || v.isBool() ? v.number() : st.spec(i).def);
  }
  for (auto& m : params.members())
    if (st.find(m.first) < 0) r.warnings.push_back("unknown parameter '" + m.first + "' ignored");
  for (auto& c : core_->customs) c->load(j["custom"][c->id()]);
  if (core_->scaleBank)
    for (int i = 0; i < kScaleSlots; ++i) {
      ScaleSetting s;
      std::string why;
      if (!scaleFromJson(j["custom"]["sk.scale"]["slots"][i], s, &why)) r.warnings.push_back("scale " + std::string(1, static_cast<char>('A' + i)) + ": " + why + "; piano tuning");
    }
  for (auto& m : j["custom"].members()) {
    bool known = false;
    for (auto& c : core_->customs) known |= c->id() == m.first;
    if (!known) r.warnings.push_back("unknown custom state '" + m.first + "' ignored");
  }
  core_->meta.name = j["name"].string("Untitled");
  core_->meta.author = j["author"].string("");
  core_->meta.category = j["category"].string("");
  core_->meta.tags.clear();
  for (auto& t : j["tags"].items()) core_->meta.tags.push_back(t.string());
  core_->meta.zone = j["zone"].isObject() ? j["zone"] : Json();
  core_->extra = Json::object();
  // Modulation the synth supports is loaded; otherwise it's carried through
  // unchanged so nothing is lost by saving.
  if (core_->mod.modSlots() > 0) core_->mod.loadMatrix(j["mod"], &r.warnings);
  else if (j.contains("mod")) core_->extra["mod"] = j["mod"];
  if (core_->mod.shapeCount() > 0) core_->mod.loadShapes(j["shapes"], &r.warnings);
  else if (j.contains("shapes")) core_->extra["shapes"] = j["shapes"];
  // The patch's tempo (features.tempoInPatch); a patch without one leaves the
  // tempo as it was. Carried through unchanged by synths without the feature.
  if (core_->info.features.tempoInPatch) {
    const Json& t = j["tempo"];
    if (t["bpm"].isNumber()) setPatchTempo(t["bpm"].number(), static_cast<int>(t["timeSig"][0].number(4)), static_cast<int>(t["timeSig"][1].number(4)));
    else core_->tempoSet.store(false);
  } else if (j.contains("tempo")) {
    core_->extra["tempo"] = j["tempo"];
  }
  return r;
}

Json Engine::customState(const std::string& id) const {
  for (auto& c : core_->customs) if (c->id() == id) return c->save();
  return Json();
}
bool Engine::setCustomState(const std::string& id, const Json& v) {
  for (auto& c : core_->customs)
    if (c->id() == id) { c->load(v); return true; }
  return false;
}
std::vector<ModSourceDesc> Engine::modSources() const {
  std::vector<ModSourceDesc> v;
  for (auto& s : core_->mod.sources()) v.push_back(s.desc);
  return v;
}
int Engine::modSlots() const { return core_->mod.modSlots(); }
int Engine::lfoCount() const { return core_->mod.lfoCount(); }
int Engine::shapeCount() const { return core_->mod.shapeCount(); }
Json Engine::modMatrix() const { return core_->mod.saveMatrix(); }
std::vector<std::string> Engine::setModMatrix(const Json& routes) {
  std::vector<std::string> w;
  core_->mod.loadMatrix(routes, &w);
  return w;
}
Json arpGeneratePattern(const Json& s) {
  detail::ArpGenSettings g;
  g.steps = static_cast<int>(s["steps"].number(g.steps));
  g.density = static_cast<float>(s["density"].number(g.density));
  g.range = static_cast<int>(s["range"].number(g.range));
  g.leaps = static_cast<float>(s["leaps"].number(g.leaps));
  g.repetition = static_cast<float>(s["repetition"].number(g.repetition));
  g.ties = static_cast<float>(s["ties"].number(g.ties));
  g.chords = static_cast<float>(s["chords"].number(g.chords));
  g.kind = std::clamp(static_cast<int>(s["kind"].number(0)), 0, 2);
  g.seed = static_cast<uint64_t>(std::max(0.0, s["seed"].number(1)));
  auto bank = std::make_unique<detail::ArpBank>();
  detail::arpGenerate(g, bank->patterns[0]);
  Json all = Json::object();
  detail::arpSaveBank(*bank, all);
  return all["patterns"][0];
}

Json Engine::shapes() const { return core_->mod.saveShapes(); }
std::vector<std::string> Engine::setShapes(const Json& s) {
  std::vector<std::string> w;
  core_->mod.loadShapes(s, &w);
  return w;
}
void Engine::readModMeters(float* sources, float* params, float* shapes) const { core_->mod.readMeters(sources, params, shapes); }
int Engine::seqLaneCount() const { return core_->hasArp ? detail::Seq::kLanes : 0; }
void Engine::readSeqPositions(float* steps) const {
  for (int i = 0; i < seqLaneCount(); ++i) steps[i] = core_->seqPos[static_cast<std::size_t>(i)].load(std::memory_order_relaxed);
}
void Engine::readSeqNotes(float* keys, float* notes, float* bends) const {
  for (int i = 0; i < seqLaneCount(); ++i) {
    const auto k = static_cast<std::size_t>(i);
    keys[i] = core_->seqKey[k].load(std::memory_order_relaxed);
    notes[i] = core_->seqNote[k].load(std::memory_order_relaxed);
    bends[i] = core_->seqBend[k].load(std::memory_order_relaxed);
  }
}

void Engine::armAutomation(const AutomationArm& arm) { detail::TakeCommand c; c.arm = arm; core_->curves.take.in.push(c); }
void Engine::touchAutomation(float v) { detail::TakeCommand c; c.type = detail::TakeCommand::Type::Touch; c.value = v; core_->curves.take.in.push(c); }
void Engine::releaseAutomation() { detail::TakeCommand c; c.type = detail::TakeCommand::Type::LetGo; core_->curves.take.in.push(c); }
void Engine::automationWritten() { detail::TakeCommand c; c.type = detail::TakeCommand::Type::Written; core_->curves.take.in.push(c); }
bool Engine::takeAutomationMove(AutomationMove& out) { return core_->curves.take.out.pop(out); }

std::vector<std::string> Engine::customIds() const {
  std::vector<std::string> ids;
  for (auto& c : core_->customs) ids.push_back(c->id());
  return ids;
}

}  // namespace sk
