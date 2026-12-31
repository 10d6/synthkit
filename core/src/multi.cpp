// Multi: parts (Engines), zones, the router and the mix. API.md §5b.
//
// The audio thread reads a MultiLayout through a triple buffer (the control
// thread writes, the audio thread picks up the newest at each block), and a
// note's route table, so a note-off goes where its note-on went, whatever the
// layout says by then.
#include "synthkit/multi.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "synthkit/dsp/util.h"
#include "synthkit/dsp/misc.h"
#include "synthkit/error.h"
#include "eventlog.h"
#include "metronome.h"

namespace sk {

namespace {

constexpr float kPi = 3.14159265358979f;
constexpr int kMaxRoutes = 16;      // sounding zones per key (a note held twice counts twice)
constexpr int kEventsPerPart = 4096;

void atomicMax(std::atomic<float>& a, float v) {
  float cur = a.load(std::memory_order_relaxed);
  while (v > cur && !a.compare_exchange_weak(cur, v, std::memory_order_relaxed)) {}
}

// What the audio thread needs of a layout, derived on the control thread.
struct Rt {
  struct Z { Zone z; float gain = 1; };
  int parts = 1;
  uint32_t built = 0;               // the parts that are prepared (bit p): the audio thread leaves the others alone
  bool room = false;                // the shared reverb is prepared: likewise
  int zoneCount = 0;
  bool byNote = false;              // a zone plays only some of its keys (ZoneNotes)
  uint64_t chordWait = 0;           // samples
  std::array<Z, kMaxZones> zones{};
  std::array<float, kMaxParts> gainL{}, gainR{};
  std::array<uint32_t, kMaxParts> listens{};   // input channels (bit n) whose CCs, bend and pressure reach the part
  // The shared bus (API.md §5b): what each part is told, its send gain, and the bus itself.
  std::array<BusInfo, kMaxParts> bus{};
  std::array<float, kMaxParts> send{};
  BusSettings busSet;
  float busGain = 0;
  MasterEqSettings eq;              // the multi's EQ (sanitized)
  float masterL = 1, masterR = 1;   // master level and balance
  float tuneCents = 0;
  bool hasScale = false, scaleLock = false;   // the multi's scale
  int scaleRoot = 0;
  Scale scale;
};

// The multi's EQ in a saved multi (API.md §5b): slopes as dB per octave.
const int kEqSlopeDb[dsp::kEqSlopes] = {12, 24, 48};

bool eqIsDefault(const dsp::Eq::Settings& e) {
  const dsp::Eq::Settings d;
  if (e.lowCutHz != d.lowCutHz || e.lowCutSlope != d.lowCutSlope || e.highCutHz != d.highCutHz || e.highCutSlope != d.highCutSlope) return false;
  for (int b = 0; b < dsp::kEqBands; ++b)
    if (e.band[b].freqHz != d.band[b].freqHz || e.band[b].gainDb != d.band[b].gainDb || e.band[b].q != d.band[b].q) return false;
  return true;
}

Json eqToJson(const MasterEqSettings& m) {
  const dsp::Eq::Settings& e = m.eq;
  Json j = Json::object();
  j["on"] = m.on;
  j["hp"] = e.lowCutHz;
  j["hpSlope"] = kEqSlopeDb[e.lowCutSlope];
  j["lp"] = e.highCutHz;
  j["lpSlope"] = kEqSlopeDb[e.highCutSlope];
  Json bands = Json::array();
  for (const auto& b : e.band) {
    Json o = Json::object();
    o["freq"] = b.freqHz;
    o["gain"] = b.gainDb;
    o["q"] = b.q;
    bands.push(o);
  }
  j["bands"] = bands;
  return j;
}

MasterEqSettings eqFromJson(const Json& j, std::vector<std::string>& bad) {
  MasterEqSettings m;
  dsp::Eq::Settings& e = m.eq;
  m.on = j["on"].boolean(false);
  e.lowCutHz = static_cast<float>(j["hp"].number(e.lowCutHz));
  e.highCutHz = static_cast<float>(j["lp"].number(e.highCutHz));
  auto slope = [&](const char* key, int def) {
    if (!j[key].isNumber()) return def;
    const int db = static_cast<int>(j[key].number(0));
    for (int i = 0; i < dsp::kEqSlopes; ++i) if (kEqSlopeDb[i] == db) return i;
    bad.push_back(std::string("eq: ") + key + " " + std::to_string(db) + " isn't 12, 24 or 48 dB/oct; using 24");
    return 1;
  };
  e.lowCutSlope = slope("hpSlope", e.lowCutSlope);
  e.highCutSlope = slope("lpSlope", e.highCutSlope);
  if (j["bands"].isArray()) {
    if (static_cast<int>(j["bands"].size()) > dsp::kEqBands) bad.push_back("eq: only the first 3 bands are used");
    for (int b = 0; b < std::min(static_cast<int>(j["bands"].size()), dsp::kEqBands); ++b) {
      const Json& jb = j["bands"][b];
      e.band[b].freqHz = static_cast<float>(jb["freq"].number(e.band[b].freqHz));
      e.band[b].gainDb = static_cast<float>(jb["gain"].number(0));
      e.band[b].q = static_cast<float>(jb["q"].number(e.band[b].q));
    }
  }
  return m;
}

float sendGain(float db) { return db <= -120.f ? 0.f : dsp::dbToGain(db); }

Rt makeRt(const MultiLayout& l, double sr) {
  Rt rt;
  rt.chordWait = static_cast<uint64_t>(std::lround(l.chordWaitMs * 0.001 * sr));
  for (const Zone& z : l.zones) rt.byNote |= z.notes != ZoneNotes::All;
  rt.parts = l.parts;
  rt.zoneCount = static_cast<int>(l.zones.size());
  for (int i = 0; i < rt.zoneCount; ++i) {
    rt.zones[static_cast<std::size_t>(i)].z = l.zones[static_cast<std::size_t>(i)];
    rt.zones[static_cast<std::size_t>(i)].gain = dsp::dbToGain(l.zones[static_cast<std::size_t>(i)].gainDb);
  }
  bool anySolo = false;
  for (int p = 0; p < l.parts; ++p) anySolo |= l.part[static_cast<std::size_t>(p)].solo;
  for (int p = 0; p < kMaxParts; ++p) {
    const PartSettings& s = l.part[static_cast<std::size_t>(p)];
    const bool audible = anySolo ? s.solo : !s.mute;
    const float g = audible && p < l.parts ? 1.f : 0.f;
    rt.gainL[static_cast<std::size_t>(p)] = g;
    rt.gainR[static_cast<std::size_t>(p)] = g;
    uint32_t mask = 0;
    for (const Zone& z : l.zones)
      if (z.part == p) mask |= z.channel < 0 ? 0xFFFFu : 1u << z.channel;
    rt.listens[static_cast<std::size_t>(p)] = mask;
    const BusInfo bi = busInfo(l.bus, s);
    rt.bus[static_cast<std::size_t>(p)] = bi;
    rt.send[static_cast<std::size_t>(p)] = bi.shared && p < l.parts ? sendGain(s.sendDb) : 0.f;
  }
  rt.busSet = l.bus;
  rt.eq = l.eq;
  rt.busGain = busInfo(l.bus, PartSettings{}).wetGain;
  // Balance: the far side goes down, the near one stays at the master level.
  const float lvl = l.master.levelDb <= -120.f ? 0.f : dsp::dbToGain(l.master.levelDb);
  rt.masterL = lvl * (l.master.pan > 0 ? 1.f - l.master.pan : 1.f);
  rt.masterR = lvl * (l.master.pan < 0 ? 1.f + l.master.pan : 1.f);
  rt.tuneCents = l.master.tuneCents;
  rt.hasScale = l.master.scale.on;
  rt.scaleLock = l.master.scaleLock;
  rt.scaleRoot = l.master.scale.root;
  rt.scale = l.master.scale.scale;
  return rt;
}

}  // namespace

BusInfo busInfo(const BusSettings& bus, const PartSettings& part) {
  BusInfo b;
  b.shared = bus.on && !part.ownFx;
  b.space = bus.space;
  b.levelDb = bus.levelDb;
  b.wetGain = bus.levelDb <= -120.f ? 0.f : kBusWet * dsp::dbToGain(bus.levelDb);
  b.decay = bus.decay;
  b.size = bus.size;
  return b;
}

namespace {
// The consonances a counter-voice may stand at, in semitones from the key:
// 3rds, 5th, 6ths, octave, 10ths. (Unisons would hide it; a 4th counts as a
// dissonance against the bass in two-part writing.)
constexpr int kCounterIntervals[] = {3, 4, 7, 8, 9, 12, 15, 16};
bool counterPerfect(int semis) { return semis % 12 == 7 || semis % 12 == 0; }
// The kind of interval, for parallels: major and minor 3rds and 10ths are
// all 3rds (3), both 6ths are 6ths (6), then the 5th (5) and octave (8).
int counterKind(int semis) {
  switch (semis % 12) {
    case 3: case 4: return 3;
    case 8: case 9: return 6;
    case 7: return 5;
    default: return 8;
  }
}

// How the chooser weighs a candidate. The three sets were tuned against Bach's
// chorales (364 four-part settings, music21's corpus), on half of them, and
// checked on the other half: Below against his bass under each tune, Above
// against his soprano over the alto, Melody against his soprano over his bass
// (with guardrails on the shape of a tune). See API.md §4 *Counter*; the
// research, and the Python these must match note for note, is in
// 10d6/instrument-research (docs/accompaniment/).
struct CounterWeights {
  double imperfect;            // a 3rd or 6th rather than a 5th or octave
  int homeCenter;              // the distance it likes to keep, in semitones
  double homePull;             // … and how much, per semitone away
  double hold, oblique, contrary;   // the motion: the key repeats and it holds; it holds; it moves the other way
  double hidden;               // similar motion into a 5th or octave (unless the key moves by step)
  int parFrom; double parPen;  // parallel 3rds/6ths in a row from parFrom on, each one more
  double step, leap57, leap812, leapBig, awkward, octaveLeap;   // its own moves
  double tonicBelow, dominantBelow, dimBass, strongBass;        // Below: the bass's harmony
  double tonicAbove, thirdAbove, leadingAbove;                  // Above: the cadence
  double openPerfect, openTonic;                                // the first note
  double recover;              // after a leap of a 4th or more, step back the other way
  // Melody's own (0 in the others): back to the note before last; a second
  // step the same way; the tonic over a key that just went from the 5th to the tonic.
  double returnPen, runStep, cadenceAbove;
};
constexpr CounterWeights kCounterBelow{1, 10, 0.188, 0, 0, 4, 3, 2, 9, 1, 2, 1.875, 10, 3.75, 1,
                                       12, 3.75, 2, 2, 4, 2, 3, 4.688, 4, 8, 0, 0, 0};
constexpr CounterWeights kCounterAbove{4, 9, 0.375, 0, 0.75, 4, 0, 5, 2, 2, 1.125, 1.406, 10, 3.75, 0,
                                       8, 3, 2, 1, 5, 0, 0, 6, 4, 4, 0, 0, 0};
// instrument-research data/accompaniment/melody_weights_guarded.json.
constexpr CounterWeights kCounterMelody{1.5, 7, 0.562, 0, 5, 0, 0, 5, 0, 2, 3, 6.25, 14.062, 6, 1,
                                        8, 3, 2, 1, 8, 3, 0, 1.875, 4, 1.5, 4, 2, 4};

// `note`'s degree in a seven-note scale (0 is the key), or -1: outside it, or no such scale.
int counterDegree(int note, const Scale* sc, int key) {
  if (!sc) return -1;
  const int pc = (((note - key) % 12) + 12) % 12;
  for (int i = 0; i < sc->n; ++i)
    if (sc->key[static_cast<std::size_t>(i)] == pc) return i;
  return -1;
}
// A degree whose triad has a diminished 5th (vii° in major; ii° and vii° in harmonic minor).
bool counterDiminished(int deg, const Scale* sc) {
  return sc && deg >= 0 && ((sc->key[static_cast<std::size_t>((deg + 4) % 7)] - sc->key[static_cast<std::size_t>(deg)]) % 12 + 12) % 12 == 6;
}
}  // namespace

int counterStep(int melody, int side, const Scale& scale, int root, CounterState& st, bool strong) {
  return counterStep(melody, side < 0 ? CounterMode::Below : CounterMode::Above, scale, root, st, strong);
}

int counterStep(int melody, CounterMode mode, const Scale& scale, int root, CounterState& st, bool strong) {
  const int side = mode == CounterMode::Below ? -1 : 1;
  const CounterWeights& W = mode == CounterMode::Below ? kCounterBelow : mode == CounterMode::Melody ? kCounterMelody : kCounterAbove;
  // The rules about degrees (the cadence, the bass's harmony) need a key with seven notes.
  const Scale* sc7 = scale.n == 7 ? &scale : nullptr;
  const int key = ((root % 12) + 12) % 12;
  const bool hasPrev = st.melody >= 0 && st.counter >= 0;
  const int m = hasPrev ? melody - st.melody : 0;             // how the melody moved
  const int prevSemis = hasPrev ? std::abs(st.counter - st.melody) : 0;
  const int mdeg = counterDegree(melody, sc7, key);
  int best = -1, bestParallels = 0;
  double bestScore = -1e9;
  for (int d : kCounterIntervals) {
    const int x = melody + side * d;
    if (x < 0 || x > 127) continue;
    if (scaleSnap(x, scale, root) != x) continue;
    double s = counterPerfect(d) ? 0 : W.imperfect;
    s -= std::abs(d - W.homeCenter) * W.homePull;
    int parallels = 0;
    int c = 0;
    if (hasPrev) {
      c = x - st.counter;                                       // how the counter-voice moves
      const int leap = std::abs(c);
      const bool similar = m != 0 && c != 0 && (m > 0) == (c > 0);
      if (m == 0) s += c == 0 ? W.hold : 0;
      else if (c == 0) s += W.oblique;
      else if (!similar) s += W.contrary;
      if (similar && counterPerfect(d)) {
        // Parallel 5ths and octaves are out. Reaching one by similar motion is
        // fine when the melody moves by step (as at a cadence), else penalised.
        if (counterKind(d) == counterKind(prevSemis)) s -= 1000;
        else if (std::abs(m) > 2) s -= W.hidden;
      }
      if (similar && counterKind(d) == counterKind(prevSemis)) {
        parallels = st.parallels + 1;
        if (parallels >= W.parFrom) s -= W.parPen * (parallels - W.parFrom + 1);
      }
      if (leap >= 1 && leap <= 2) s += W.step;
      else if (leap >= 5 && leap <= 7) s -= W.leap57;
      else if (leap >= 8 && leap <= 12) s -= W.leap812;
      else if (leap > 12) s -= W.leapBig;
      if (leap == 6 || leap == 10 || leap == 11) s -= W.awkward;   // a tritone or a 7th
      if (leap == 12) s -= W.octaveLeap;
      s -= leap * 0.01;                                         // ties: the smaller move
    }
    const int xdeg = counterDegree(x, sc7, key);
    if (side < 0) {
      if (mdeg == 0 && xdeg == 0) s += W.tonicBelow;                      // the tonic under the tonic
      if ((mdeg == 1 || mdeg == 6) && xdeg == 4) s += W.dominantBelow;    // V under the 2nd or 7th: V-I
      if (counterDiminished(xdeg, sc7)) s -= W.dimBass;
      if (strong && (xdeg == 0 || xdeg == 3 || xdeg == 4)) s += W.strongBass;   // I, IV, V on strong beats
    } else {
      if (mdeg == 0 && xdeg == 0) s += W.tonicAbove;
      if (mdeg == 0 && xdeg == 2) s += W.thirdAbove;
      if (mdeg == 1 && xdeg == 6) s += W.leadingAbove;                    // the leading tone over the 2nd
    }
    if (!hasPrev) {
      if (counterPerfect(d)) s += W.openPerfect;
      if (side < 0 && (mdeg == 0 || mdeg == 2 || mdeg == 4) && xdeg == 0) s += W.openTonic;
    } else if (std::abs(st.lastMove) >= 5 && c != 0 && !(side < 0 && (std::abs(st.lastMove) == 5 || std::abs(st.lastMove) == 7))) {
      // After a leap (a bass's 4th or 5th excepted), step back the other way.
      if (std::abs(c) <= 2 && (c > 0) != (st.lastMove > 0)) s += W.recover;
      else if ((c > 0) == (st.lastMove > 0)) s -= W.recover;
    }
    // Melody: a tune, not an inner voice.
    if (hasPrev && c != 0) {
      if (W.returnPen != 0 && x == st.before) s -= W.returnPen;   // back to the note before last
      if (W.runStep != 0 && std::abs(c) <= 2 && std::abs(st.lastMove) >= 1 && std::abs(st.lastMove) <= 2 && (c > 0) == (st.lastMove > 0))
        s += W.runStep;                                         // a second step the same way: a run
    }
    if (W.cadenceAbove != 0 && hasPrev && mdeg == 0 && xdeg == 0 && counterDegree(st.melody, sc7, key) == 4)
      s += W.cadenceAbove;                                      // the tonic as the bass goes 5 -> 1
    if (s > bestScore) { bestScore = s; best = x; bestParallels = parallels; }
  }
  if (best < 0) {
    // A scale with no consonance there (or the edge of the keyboard): an octave, else the key itself.
    best = melody + side * 12;
    if (best < 0 || best > 127) best = melody;
  }
  st.lastMove = hasPrev ? best - st.counter : 0;
  st.before = st.counter;
  st.melody = melody;
  st.counter = best;
  st.parallels = bestParallels;
  return best;
}

float zoneFade(int pos, int lo, int hi, int in, int out, bool linear) {
  if (pos < lo || pos > hi) return 0.f;
  float t = 1.f;
  if (in > 0 && pos < lo + in) t = std::min(t, static_cast<float>(pos - lo + 1) / static_cast<float>(in + 1));
  if (out > 0 && pos > hi - out) t = std::min(t, static_cast<float>(hi - pos + 1) / static_cast<float>(out + 1));
  return linear ? t : std::sin(t * kPi * 0.5f);
}

// ============================================================== Impl

struct Multi::Impl {
  struct Route {
    uint8_t part = 0, note = 0;
    uint32_t serial = 0;
    bool keyswitch = false;
    ZoneNotes kind = ZoneNotes::All;
    int8_t zone = -1;       // the Highest, Lowest or Rest zone it came from; -1: none, or one that has changed since
    bool ghost = false;     // its key is up; its zone holds it until it moves, or the pedal lifts
    bool kept = false;      // a ghost the sustain pedal holds
    bool drop = false;      // decide(): its zone has moved away
  };
  struct Key {
    uint8_t count = 0;
    bool down = false, live = false;
    bool fresh = false;               // new, and the zones that go by note haven't decided yet
    bool lost = false, took = false;  // decide()
    float offVel = 0;
    uint32_t serial = 0;
    uint64_t lastPress = 0;
    MidiEvent on;                     // its note-on, for a zone that moves to it later
    std::array<Route, kMaxRoutes> r{};
  };

  std::vector<std::unique_ptr<Engine>> engines;
  SynthInfo info;
  bool prepared = false;
  // The parts that have been in use, so have their voices and buffers (prepare,
  // setLayout). A part has its parameters, patch and state from the start, but
  // the rest of it is most of an instrument's memory and start-up, so it
  // waits for the first layout with the part in it. Once made it stays.
  uint32_t built = 0;
  // The shared reverb likewise waits for the first layout with the Room on:
  // most multis, and every single voice, never use it.
  bool roomBuilt = false;
  detail::Mutex buildLock;          // prepare and setLayout may come from different threads (never the audio thread)
  double sr = 48000;
  int maxBlock = 512;

  // The layout: the control thread's copy, and the triple buffer to the audio thread.
  MultiLayout layout;
  std::array<Rt, 3> slots;
  int front = 0, back = 1;
  std::atomic<int> mid{2};          // the middle slot, with bit 3 set when it's new
  Rt* rt = nullptr;                 // what the audio thread is using (slots[front])

  PresetResolver resolver;
  Json ui = Json::object();         // the page's own state for this multi (layoutJson "ui")

  // Audio thread state.
  std::vector<Key> keys = std::vector<Key>(16 * 128);
  // Notes held on each part's engine, by channel and pitch. When zones send
  // two keys to one note, the second retriggers it and the note stops with
  // the last key released, so the engine sees one note.
  std::vector<uint8_t> held = std::vector<uint8_t>(kMaxParts * 16 * 128);
  uint8_t& heldOf(int part, int channel, int note) { return held[static_cast<std::size_t>((part * 16 + (channel & 15)) * 128 + (note & 127))]; }
  uint32_t serial = 0;
  // Zones that go by note: the keys down or still routed (indexes into keys),
  // when the chord arriving is decided and when each zone may move to a key
  // held already (samples since prepare), and the sustain pedal per channel.
  static constexpr uint64_t kNever = UINT64_MAX;
  std::vector<uint16_t> live;
  uint64_t chordDue = kNever;
  std::array<uint64_t, kMaxZones> moveDue = [] { std::array<uint64_t, kMaxZones> a; a.fill(kNever); return a; }();
  std::array<bool, 16> pedal{};
  // The parts whose Highest and Lowest zones the pedal holds: all of them or,
  // for an instrument without one (features.sustainPedal off), those with the
  // arpeggiator or sequencer on, whose keys it still holds (API.md §4b).
  std::array<bool, kMaxParts> pedalParts{};
  int pArpOn = -1;
  bool pedalHolds(int part, int channel) const {
    return pedal[static_cast<std::size_t>(channel & 15)] && pedalParts[static_cast<std::size_t>(part)];
  }
  static constexpr double kMoveSec = 0.03;
  bool keysChanged = false;
  std::array<std::atomic<uint8_t>, 128> keyMask{};   // keyParts()
  std::array<std::vector<MidiEvent>, kMaxParts> events;
  std::array<int, kMaxParts> drain{};
  std::array<float, kMaxParts> prevL{}, prevR{};
  std::vector<float> partL, partR, mixL, mixR;
  // The shared bus: each part's send, their sum, and the reverb.
  std::vector<float> sendL, sendR, busL, busR;
  std::array<float, kMaxParts> prevSend{};
  float prevBusGain = 0;
  float prevMasterL = 1, prevMasterR = 1;
  std::array<std::atomic<float>, kMaxParts> statPartPeak{};
  dsp::Reverb reverb;
  bool busRinging = false;    // the reverb is still sounding (it returned true last time)
  dsp::Limiter limiter;
  // The metronome (API.md §7): the multi's own; its parts never click.
  Metronome metronome;
  std::vector<float> clickL, clickR;
  float* clickOutL = nullptr;   // setClickOutput: the click apart from the sound
  float* clickOutR = nullptr;
  // The multi's EQ, on the mix (parts and bus) before the master level: an
  // insert, faded in and out (its power and the A/B bypass).
  dsp::Eq eq;
  dsp::FxSwitch eqFx;
  std::vector<float> eqDryL, eqDryR;
  std::atomic<int> reqAllOff{0}, reqPanic{0};
  std::atomic<bool> fxBypass{false};   // the A/B bypass: every part's effects and the Room
  std::atomic<float> statPeak{0}, statLimDb{0};
  std::atomic<int> statDropped{0};
  // A key pressed again while its routes are held (API.md §4, §10a).
  uint64_t samples = 0;                       // audio thread: samples since prepare, at the current sub-block
  std::atomic<uint32_t> samplesNow{0};        // the same, for other threads (low 32 bits)
  std::atomic<uint32_t> nRepress{0}, nDoubled{0};
  detail::EventLog log;                       // the router's findings (re-presses, doubled presses)
  static constexpr double kDoubledSec = 0.03;

  // Linked controls (API.md §5b): each one's parameter index, and what was
  // last set in the parts, so a layout change sets only what moved.
  std::vector<int> linkIndex;
  std::array<uint64_t, kMaxParts> linkApplied{};   // per part: the links it followed
  std::array<double, kMaxLinks> linkAppliedValue{};
  int linkAppliedParts = 0;

  // Sets the parts' linked controls from the layout: those whose link, value
  // or following changed since last time (all of them with force), or only
  // `onlyPart`'s. Control thread.
  bool applyLinks(bool force, int onlyPart = -1) {
    const LinkSettings& ln = layout.links;
    const int n = static_cast<int>(linkIndex.size());
    const int used = std::clamp(layout.parts, 1, static_cast<int>(engines.size()));
    bool changed = false;
    for (int p = 0; p < used; ++p) {
      const std::size_t ps = static_cast<std::size_t>(p);
      const uint64_t eff = ln.on ? ln.active & ~layout.part[ps].unlinked : 0;
      if (onlyPart >= 0 && p != onlyPart) continue;
      for (int k = 0; k < n; ++k) {
        if (!((eff >> k) & 1u)) continue;
        const bool need = force || onlyPart >= 0 || p >= linkAppliedParts || !((linkApplied[ps] >> k) & 1u) ||
                          linkAppliedValue[static_cast<std::size_t>(k)] != ln.value[static_cast<std::size_t>(k)];
        if (!need) continue;
        ParamStore& st = engines[ps]->params();
        const int i = linkIndex[static_cast<std::size_t>(k)];
        const float before = st.get(i);
        st.set(i, ln.value[static_cast<std::size_t>(k)]);
        if (st.get(i) != before) changed = true;
      }
      linkApplied[ps] = eff;
    }
    if (onlyPart < 0) {
      linkAppliedValue = ln.value;
      linkAppliedParts = used;
    }
    return changed;
  }

  // Prepares the parts the layout uses and hasn't before, and the Room once it's on. Not on the audio
  // thread (in the browser, between two blocks); publish() after it.
  void buildParts() {
    for (int p = 0; p < std::clamp(layout.parts, 1, static_cast<int>(engines.size())); ++p) {
      if ((built >> p) & 1u) continue;
      engines[static_cast<std::size_t>(p)]->prepare(sr, maxBlock);
      built |= 1u << p;
    }
    if (layout.bus.on && !roomBuilt) {
      reverb.prepare(static_cast<float>(sr));
      roomBuilt = true;
    }
  }

  void publish() {
    slots[static_cast<std::size_t>(back)] = makeRt(layout, sr);
    slots[static_cast<std::size_t>(back)].built = built;
    slots[static_cast<std::size_t>(back)].room = roomBuilt;
    int old = mid.exchange(back | 8, std::memory_order_acq_rel);
    back = old & 7;
  }

  // Block start: take the newest layout, and deal with parts that fell out of use.
  void pickLayout() {
    if (mid.load(std::memory_order_relaxed) & 8) {
      int old = mid.exchange(front, std::memory_order_acq_rel);
      const int before = rt->parts;
      const uint32_t had = rt->built;
      beforeLayout();
      front = old & 7;
      rt = &slots[static_cast<std::size_t>(front)];
      for (std::size_t p = 1; p < engines.size(); ++p)   // new: in time with the others (part 1 always runs)
        if ((rt->built & ~had) >> p & 1u) engines[p]->takeClock(*engines[0]);
      for (int p = rt->parts; p < before; ++p) retire(p);
      afterLayout();
    }
  }

  // A part leaves the multi: its notes stop (a hard stop, which is what taking
  // a part away means) and routes to it go.
  void retire(int p) {
    engines[static_cast<std::size_t>(p)]->panic();
    drain[static_cast<std::size_t>(p)] = 2;
    for (Key& k : keys) {
      int w = 0;
      for (int i = 0; i < k.count; ++i)
        if (k.r[static_cast<std::size_t>(i)].part != p) k.r[static_cast<std::size_t>(w++)] = k.r[static_cast<std::size_t>(i)];
      k.count = static_cast<uint8_t>(w);
    }
    keysChanged = true;
  }

  void push(int part, MidiEvent e, int sample) {
    auto& v = events[static_cast<std::size_t>(part)];
    if (v.size() >= v.capacity()) { statDropped.fetch_add(1, std::memory_order_relaxed); return; }
    e.sample = sample;
    v.push_back(e);
  }

  Key& key(const MidiEvent& e) { return keys[static_cast<std::size_t>((e.channel & 15) * 128 + (e.note & 127))]; }

  void route(const MidiEvent& in, int sample) {
    MidiEvent e = in;
    // Keyswitches (API.md §4): marked here, once; the parts don't mark again.
    if ((e.type == MidiEvent::Type::NoteOn || e.type == MidiEvent::Type::NoteOff || e.type == MidiEvent::Type::PolyPressure) &&
        info.keyswitches.has(e.note))
      e.keyswitch = true;
    switch (e.type) {
      case MidiEvent::Type::NoteOn:
        if (e.vel > 0) { noteOn(e, sample); break; }
        [[fallthrough]];
      case MidiEvent::Type::NoteOff: noteOff(e, sample); break;
      case MidiEvent::Type::PolyPressure: {
        Key& k = key(e);
        for (int i = 0; i < k.count; ++i) {
          MidiEvent o = e;
          o.note = k.r[static_cast<std::size_t>(i)].note;
          push(k.r[static_cast<std::size_t>(i)].part, o, sample);
        }
        break;
      }
      default:
        if (e.isCC(64)) pedalMoved(e.channel & 15, e.value >= 0.85f, sample);   // fully down, half pedal or not (engine.cpp, pedalDepth)
        else if (e.isCC(120) || e.isCC(123)) channelOff(e.channel & 15, sample);
        for (int p = 0; p < rt->parts; ++p)
          if (rt->listens[static_cast<std::size_t>(p)] & (1u << (e.channel & 15))) push(p, e, sample);
    }
  }

  void noteOn(const MidiEvent& e, int sample) {
    Key& k = key(e);
    dropGhosts(k, sample, true);   // pressed again while a zone still had its last note
    // The same key again while its routes are held: a real key can't go down
    // twice. Within kDoubledSec it's the same press arriving twice (a keyboard
    // the browser sees as two MIDI inputs): ignored. Later, its note-off never
    // arrived: its routes are let go first, as that note-off would have. (The
    // held count below would otherwise keep the note on after the one
    // release that does come: a stuck note that pressing the key again can't
    // clear.) Two different keys a scale sends to one note still count twice.
    const uint64_t at = samples + static_cast<uint64_t>(std::max(sample, 0));
    if (k.count > 0 || k.fresh) {
      if (static_cast<double>(at - k.lastPress) < kDoubledSec * sr) {
        nDoubled.fetch_add(1, std::memory_order_relaxed);
        log.record(detail::LogKind::Doubled, e.channel, e.note, e.vel, at);
        return;
      }
      nRepress.fetch_add(1, std::memory_order_relaxed);
      log.record(detail::LogKind::Repress, e.channel, e.note, e.vel, at);
      if (k.fresh) flushChord(sample);
      release(k, e, sample, false);
    }
    k.lastPress = at;
    k.serial = ++serial;
    k.on = e;
    addLive(k, e);
    // A keyswitch skips the zones: every part listening on its channel gets
    // it as it is (as CCs do), at full level.
    if (e.keyswitch) {
      for (int p = 0; p < rt->parts && k.count < kMaxRoutes; ++p)
        if (rt->listens[static_cast<std::size_t>(p)] & (1u << (e.channel & 15))) addRoute(k, p, e, sample);
      return;
    }
    k.down = true;
    for (int i = 0; i < rt->zoneCount; ++i) {
      const Rt::Z& rz = rt->zones[static_cast<std::size_t>(i)];
      if (rz.z.notes != ZoneNotes::All) continue;
      const float g = zoneGain(rz, e);
      if (g >= 1e-4f) addRoute(k, rz.z.part, zoneNote(rz.z, e, g), sample);
    }
    if (!rt->byNote) return;
    // The zones that go by the other keys held decide once every key of this
    // sample is in (a quantized chord), or the chord has had time to arrive.
    k.fresh = true;
    if (chordDue == kNever) chordDue = at + rt->chordWait;
  }

  // How loud a zone plays a key; 0 if it isn't the zone's.
  float zoneGain(const Rt::Z& rz, const MidiEvent& e) const {
    const Zone& z = rz.z;
    if (z.channel >= 0 && z.channel != (e.channel & 15)) return 0;
    const int vel = std::clamp(static_cast<int>(std::lround(e.vel * 127.f)), 1, 127);
    return zoneFade(e.note, z.keyLo, z.keyHi, z.keyFadeIn, z.keyFadeOut, z.linearFade) *
           zoneFade(vel, z.velLo, z.velHi, z.velFadeIn, z.velFadeOut, z.linearFade) * rz.gain;
  }
  // The note a zone's part plays for a key.
  static MidiEvent zoneNote(const Zone& z, const MidiEvent& e, float g) {
    MidiEvent o = e;
    o.note = std::clamp(e.note + z.transpose, 0, 127);   // (the part's own transpose and scale are its engine's)
    o.gain = e.gain * g;
    return o;
  }

  // A route: the part plays `o`; its note-off will follow the note-on there.
  // From a zone that goes by note (zone >= 0), a note this key already plays on
  // the part goes on as it is: a held key changing zones isn't struck again.
  void addRoute(Key& k, int part, const MidiEvent& o, int sample, ZoneNotes kind = ZoneNotes::All, int zone = -1) {
    if (k.count >= kMaxRoutes) return;
    keysChanged = true;
    Route r{static_cast<uint8_t>(part), static_cast<uint8_t>(o.note), k.serial, o.keyswitch, kind, static_cast<int8_t>(zone)};
    if (o.keyswitch) {
      // Not counted with the notes held on the part: the engine doesn't
      // transpose a keyswitch, so it's never the same note as a key a zone
      // moved onto that number. (A switch pressed again is a re-press, above.)
      push(part, o, sample);
      k.r[k.count++] = r;
      return;
    }
    uint8_t& h = heldOf(part, o.channel, o.note);
    bool ours = false;
    if (zone >= 0)
      for (int i = 0; i < k.count; ++i) {
        const Route& q = k.r[static_cast<std::size_t>(i)];
        ours |= !q.keyswitch && q.part == r.part && q.note == r.note;
      }
    if (!ours) {
      if (h > 0) {   // already sounding: retrigger
        MidiEvent off = o;
        off.type = MidiEvent::Type::NoteOff;
        push(part, off, sample);
      }
      push(part, o, sample);
    }
    if (h < 255) ++h;
    k.r[k.count++] = r;
  }

  // Ends a route: the part's note-off, unless another key (or another of this
  // key's zones) still holds the note there. moved: its key is still down, so
  // the pedals don't hold the note.
  void endRoute(const Route& r, const MidiEvent& like, float vel, int sample, bool moved) {
    keysChanged = true;
    if (!r.keyswitch) {
      uint8_t& h = heldOf(r.part, like.channel, r.note);
      if (h > 0) --h;
      if (h > 0) return;
    }
    MidiEvent o = like;
    o.keyswitch = r.keyswitch;
    o.type = MidiEvent::Type::NoteOff;
    o.note = r.note;
    o.vel = vel;
    o.moved = moved;
    push(r.part, o, sample);
  }

  // Ends the routes of `k` that `which` picks, keeping the others in order.
  template <class F>
  void endRoutes(Key& k, const MidiEvent& like, float vel, int sample, bool moved, F which) {
    int w = 0;
    for (int i = 0; i < k.count; ++i) {
      const Route r = k.r[static_cast<std::size_t>(i)];
      if (which(r)) endRoute(r, like, vel, sample, moved);
      else k.r[static_cast<std::size_t>(w++)] = r;
    }
    k.count = static_cast<uint8_t>(w);
  }

  // A note-off releases the oldest note held on this key: all the parts it
  // started, like an engine pairing a note-off with its oldest held voice.
  void noteOff(const MidiEvent& e, int sample) {
    Key& k = key(e);
    if (k.fresh) flushChord(sample);   // let go before its chord was decided: a short note still plays
    const bool wasDown = k.down;
    k.down = false;
    keysChanged = true;
    // The note a Highest or Lowest zone was playing. Under the pedal the zone
    // keeps it, so its next note can end it: one note at a time, pedal or not.
    // Else, with another key held for a following zone to move to, it goes on
    // for up to kMoveSec, so a chord let go a finger at a time ends on its own
    // notes instead of running through what's left of it.
    if (wasDown && rt->byNote)
      for (int i = 0; i < k.count; ++i) {
        Route& r = k.r[static_cast<std::size_t>(i)];
        if (r.zone < 0 || !outer(r.kind)) continue;
        if (pedalHolds(r.part, e.channel)) {
          r.ghost = r.kept = true;
          k.offVel = e.vel;
          continue;
        }
        if (!follows(r.zone) || bestKey(r.zone) < 0) continue;
        r.ghost = true;
        k.offVel = e.vel;
        moveDue[static_cast<std::size_t>(r.zone)] = samples + static_cast<uint64_t>(std::max(sample, 0)) + static_cast<uint64_t>(kMoveSec * sr);
      }
    release(k, e, sample, true);
    if (wasDown && rt->byNote)
      for (int z = 0; z < rt->zoneCount; ++z)
        if (moveDue[static_cast<std::size_t>(z)] != kNever && bestKey(z) < 0) endGhosts(z, sample);   // the last of the chord: nothing to move to
    pruneLive();
  }

  // Lets go of a key's routes: the oldest press's (a note-off), or all of them
  // (a re-press, whose earlier note-off never came).
  void release(Key& k, const MidiEvent& e, int sample, bool oldestOnly) {
    if (k.count == 0) return;
    uint32_t oldest = k.r[0].serial;
    for (int i = 1; i < k.count; ++i) oldest = std::min(oldest, k.r[static_cast<std::size_t>(i)].serial);
    endRoutes(k, e, e.vel, sample, false, [&](const Route& r) { return !r.ghost && (!oldestOnly || r.serial == oldest); });
  }

  // ---- zones that go by note (API.md §5b): Highest, Lowest and Rest -----------------

  static bool outer(ZoneNotes n) { return n == ZoneNotes::Highest || n == ZoneNotes::Lowest; }
  bool follows(int zone) const {
    const Zone& z = rt->zones[static_cast<std::size_t>(zone)].z;
    return outer(z.notes) && !z.stay;
  }
  static bool plays(const Key& k, int zone) {
    for (int i = 0; i < k.count; ++i)
      if (k.r[static_cast<std::size_t>(i)].zone == zone && !k.r[static_cast<std::size_t>(i)].ghost) return true;
    return false;
  }
  void addLive(Key& k, const MidiEvent& e) {
    if (k.live) return;
    k.live = true;
    live.push_back(static_cast<uint16_t>((e.channel & 15) * 128 + (e.note & 127)));   // at most one per key: never grows past its reserve
  }
  void pruneLive() {
    std::size_t w = 0;
    for (uint16_t i : live) {
      Key& k = keys[i];
      if (k.down || k.fresh || k.count > 0) live[w++] = i;
      else k.live = false;
    }
    live.resize(w);
  }

  // The highest (lowest) key down in a zone's ranges, or -1. Of the same key
  // on two channels, the one the zone is already playing.
  int bestKey(int zone) const {
    const Rt::Z& rz = rt->zones[static_cast<std::size_t>(zone)];
    int best = -1;
    for (uint16_t i : live) {
      const Key& k = keys[i];
      if (!k.down || zoneGain(rz, k.on) < 1e-4f) continue;
      if (best >= 0) {
        const int was = keys[static_cast<std::size_t>(best)].on.note, now = k.on.note;
        if (now == was ? !plays(k, zone) : (now > was) != (rz.z.notes == ZoneNotes::Highest)) continue;
      }
      best = i;
    }
    return best;
  }

  // Decides who plays what after new keys (`fresh`), or when a zone may move to
  // a key that was held already (`moveZone`). A part's new notes come before
  // the note-offs of those that moved, so a mono part goes from one to the
  // next as if the keys had been played legato.
  void decide(int sample, int moveZone) {
    for (uint16_t i : live) keys[i].lost = keys[i].took = false;
    for (int z = 0; z < rt->zoneCount; ++z) {
      const Rt::Z& rz = rt->zones[static_cast<std::size_t>(z)];
      if (!outer(rz.z.notes)) continue;
      const int best = bestKey(z);
      if (best < 0) continue;
      Key& k = keys[static_cast<std::size_t>(best)];
      if (plays(k, z)) continue;
      if (!k.fresh && (z != moveZone || rz.z.stay || pedalHolds(rz.z.part, k.on.channel))) continue;
      if (k.count >= kMaxRoutes) continue;
      // Only the pedal had the last note: it ends first, as its key is up and
      // a legato part should strike the new one.
      for (uint16_t i : live)
        endRoutes(keys[i], keys[i].on, keys[i].offVel, sample, true, [&](const Route& r) { return r.zone == z && r.kept; });
      addRoute(k, rz.z.part, zoneNote(rz.z, k.on, zoneGain(rz, k.on)), sample, rz.z.notes, z);
      k.took = true;
      for (uint16_t i : live) {
        Key& o = keys[i];
        if (&o == &k) continue;
        for (int n = 0; n < o.count; ++n)
          if (o.r[static_cast<std::size_t>(n)].zone == z) o.r[static_cast<std::size_t>(n)].drop = o.lost = true;
      }
      moveDue[static_cast<std::size_t>(z)] = kNever;
    }
    for (uint16_t i : live) {
      Key& k = keys[i];
      if (!k.down) continue;
      bool taken = false;
      for (int n = 0; n < k.count; ++n) taken |= outer(k.r[static_cast<std::size_t>(n)].kind) && !k.r[static_cast<std::size_t>(n)].drop;
      if (taken) {
        if (k.took)
          for (int n = 0; n < k.count; ++n)
            if (k.r[static_cast<std::size_t>(n)].kind == ZoneNotes::Rest) k.r[static_cast<std::size_t>(n)].drop = true;
        continue;
      }
      if (!k.fresh && !k.lost) continue;
      for (int z = 0; z < rt->zoneCount; ++z) {
        const Rt::Z& rz = rt->zones[static_cast<std::size_t>(z)];
        if (rz.z.notes != ZoneNotes::Rest || plays(k, z)) continue;
        const float g = zoneGain(rz, k.on);
        if (g >= 1e-4f) addRoute(k, rz.z.part, zoneNote(rz.z, k.on, g), sample, ZoneNotes::Rest, z);
      }
    }
    for (uint16_t i : live) {
      Key& k = keys[i];
      endRoutes(k, k.on, k.down ? 64.f / 127.f : k.offVel, sample, true, [](const Route& r) { return r.drop; });
    }
  }

  void flushChord(int sample) {
    if (chordDue == kNever) return;
    chordDue = kNever;
    if (rt->byNote) decide(sample, -1);
    for (uint16_t i : live) keys[i].fresh = false;
  }

  // A let-go note a zone was waiting to move from ends as its key-up would have.
  void dropGhosts(Key& k, int sample, bool moved = false) {
    endRoutes(k, k.on, k.offVel, sample, moved, [](const Route& r) { return r.ghost; });
  }
  // (With the pedal down, it holds the note from here.)
  void endGhosts(int zone, int sample) {
    moveDue[static_cast<std::size_t>(zone)] = kNever;
    for (uint16_t i : live) {
      Key& k = keys[i];
      if (!pedalHolds(rt->zones[static_cast<std::size_t>(zone)].z.part, i / 128)) {
        endRoutes(k, k.on, k.offVel, sample, false, [&](const Route& r) { return r.ghost && r.zone == zone; });
        continue;
      }
      for (int n = 0; n < k.count; ++n)
        if (Route& r = k.r[static_cast<std::size_t>(n)]; r.ghost && r.zone == zone) r.kept = true;
    }
  }

  // Everything due before `limit` (samples since prepare), in time order: a
  // chord whose wait is over, then zones moving to a key held already.
  void runDue(uint64_t limit) {
    if (!rt->byNote) return;
    for (;;) {
      uint64_t due = chordDue;
      int zone = -1;
      for (int z = 0; z < rt->zoneCount; ++z) {
        if (moveDue[static_cast<std::size_t>(z)] < due) { due = moveDue[static_cast<std::size_t>(z)]; zone = z; }
      }
      if (due == kNever || due >= limit) return;
      const int sample = static_cast<int>(due > samples ? due - samples : 0);
      if (zone < 0) { flushChord(sample); continue; }
      if (chordDue != kNever) { moveDue[static_cast<std::size_t>(zone)] = chordDue; continue; }   // new keys are on their way: they decide first
      moveDue[static_cast<std::size_t>(zone)] = kNever;
      decide(sample, zone);
      endGhosts(zone, sample);
      pruneLive();
    }
  }

  // The sustain pedal, as Highest and Lowest zones see it: while it's down
  // they only go to new keys, and keep the note of a key let go. As it comes
  // up, a following zone moves to what's still held; else that note ends.
  void pedalMoved(int channel, bool downNow, int sample) {
    bool& p = pedal[static_cast<std::size_t>(channel)];
    const bool lifted = p && !downNow;
    p = downNow;
    if (!lifted || !rt->byNote) return;
    for (int z = 0; z < rt->zoneCount; ++z)
      if (pedalParts[static_cast<std::size_t>(rt->zones[static_cast<std::size_t>(z)].z.part)]) pedalLetsGo(z, sample);
    pruneLive();
  }
  // The pedal no longer holds this zone.
  void pedalLetsGo(int z, int sample) {
    if (!outer(rt->zones[static_cast<std::size_t>(z)].z.notes) || moveDue[static_cast<std::size_t>(z)] != kNever) return;
    const int best = follows(z) ? bestKey(z) : -1;
    if (best < 0 || plays(keys[static_cast<std::size_t>(best)], z)) { endGhosts(z, sample); return; }
    for (uint16_t i : live)
      for (int n = 0; n < keys[i].count; ++n)
        if (Route& r = keys[i].r[static_cast<std::size_t>(n)]; r.zone == z) r.kept = false;   // from here it moves as from any key let go
    moveDue[static_cast<std::size_t>(z)] = samples + static_cast<uint64_t>(std::max(sample, 0)) + static_cast<uint64_t>(kMoveSec * sr);
  }
  // Which parts the pedal holds now. One whose arpeggiator has just been turned
  // off, in an instrument without a pedal, lets go of what only the pedal held.
  void updatePedalParts() {
    if (info.features.sustainPedal) return;
    for (std::size_t p = 0; p < engines.size(); ++p) {
      const bool was = pedalParts[p], now = pArpOn >= 0 && engines[p]->params().get(pArpOn) >= 0.5f;
      pedalParts[p] = now;
      if (!was || now || !rt->byNote) continue;
      for (int z = 0; z < rt->zoneCount; ++z)
        if (rt->zones[static_cast<std::size_t>(z)].z.part == static_cast<int>(p)) pedalLetsGo(z, 0);
      pruneLive();
    }
  }

  // All notes off, or all sound off, on a channel: its keys count as up, so one
  // whose note-off never comes can't keep a zone.
  void channelOff(int channel, int sample) {
    pedal[static_cast<std::size_t>(channel)] = false;
    for (uint16_t i : live) {
      if (i / 128 != channel) continue;
      Key& k = keys[i];
      k.down = k.fresh = false;
      dropGhosts(k, sample);
    }
    pruneLive();
  }

  // The layout is about to change, or just has. Routes keep going to the zone
  // they came from while it's the same kind on the same part (an edge dragged,
  // say); else they stay where they are until their key is let go.
  void beforeLayout() {
    flushChord(0);
    for (uint16_t i : live) dropGhosts(keys[i], 0);
  }
  void afterLayout() {
    for (uint16_t i : live)
      for (int n = 0; n < keys[i].count; ++n) {
        Route& r = keys[i].r[static_cast<std::size_t>(n)];
        if (r.zone < 0) continue;
        const Zone& z = rt->zones[static_cast<std::size_t>(r.zone)].z;
        if (r.zone >= rt->zoneCount || z.part != r.part || z.notes != r.kind) r.zone = -1;
      }
    for (int z = 0; z < kMaxZones; ++z)
      if (z >= rt->zoneCount || !follows(z)) moveDue[static_cast<std::size_t>(z)] = kNever;
    pruneLive();
  }

  void publishKeys() {
    if (!keysChanged) return;
    keysChanged = false;
    std::array<uint8_t, 128> now{};
    for (uint16_t i : live)
      for (int n = 0; n < keys[i].count; ++n) {
        const Route& r = keys[i].r[static_cast<std::size_t>(n)];
        if (!r.keyswitch && keys[i].down) now[i & 127] = static_cast<uint8_t>(now[i & 127] | (1u << r.part));
      }
    for (std::size_t n = 0; n < 128; ++n) keyMask[n].store(now[n], std::memory_order_relaxed);
  }

  // The shared bus for one chunk: the parts' sends (busL/R) through the
  // reverb, added to the mix at the bus level. The reverb is fed while there's
  // something to feed it, so after the last note it rings out, stops and
  // costs nothing; with the bus off, nothing reaches it.
  // Bypassed (the A/B), the Room's return fades out over the chunk and
  // nothing feeds it: it rings out unheard and stops.
  void runBus(int n, bool fed, bool bypassed) {
    const float target = bypassed ? 0.f : rt->busGain;
    if (!rt->room || (!fed && !busRinging)) { prevBusGain = target; return; }
    const BusSettings& b = rt->busSet;
    float wetL[kControlBlock], wetR[kControlBlock];
    const float g0 = prevBusGain, g1 = target, inv = 1.f / static_cast<float>(n);
    bool ringing = false;
    for (int at = 0; at < n; at += kControlBlock) {
      const int len = std::min(kControlBlock, n - at);
      bool signal = false;
      if (fed)
        for (int i = 0; i < len && !signal; ++i)
          signal = std::fabs(busL[static_cast<std::size_t>(at + i)]) > 1e-7f || std::fabs(busR[static_cast<std::size_t>(at + i)]) > 1e-7f;
      dsp::Reverb::Settings st{b.space, b.decay, b.size, b.damping, b.predelayMs, 0.f, b.lowCutHz, b.highCutHz, signal};
      if (!reverb.process(st, busL.data() + at, busR.data() + at, wetL, wetR, len)) continue;
      ringing = true;
      for (int i = 0; i < len; ++i) {
        const float g = g0 + (g1 - g0) * static_cast<float>(at + i + 1) * inv;
        mixL[static_cast<std::size_t>(at + i)] += wetL[i] * g;
        mixR[static_cast<std::size_t>(at + i)] += wetR[i] * g;
      }
    }
    busRinging = ringing;
    prevBusGain = g1;
  }

  // The multi's EQ on the mix (mixL/R) for one chunk.
  void runEq(int n, bool bypassed) {
    eqFx.set(rt->eq.on && !bypassed);
    if (eqFx.stopped()) eq.reset();
    if (!eqFx.active()) return;
    std::copy(mixL.begin(), mixL.begin() + n, eqDryL.begin());
    std::copy(mixR.begin(), mixR.begin() + n, eqDryR.begin());
    eq.process(rt->eq.eq, mixL.data(), mixR.data(), n);
    for (int i = 0; i < n; ++i) {
      const float g = eqFx.next();
      if (g == 1.f) continue;
      const auto si = static_cast<std::size_t>(i);
      mixL[si] = eqDryL[si] + (mixL[si] - eqDryL[si]) * g;
      mixR[si] = eqDryR[si] + (mixR[si] - eqDryR[si]) * g;
    }
  }

  void clearRoutes() {
    for (Key& k : keys) { k.count = 0; k.down = k.live = k.fresh = false; }
    live.clear();
    chordDue = kNever;
    moveDue.fill(kNever);
    pedal.fill(false);
    keysChanged = true;
    std::fill(held.begin(), held.end(), uint8_t{0});
  }
};

// ============================================================== Multi

Multi::Multi(const EngineFactory& make, int maxParts) : impl_(std::make_unique<Impl>()) {
  maxParts = std::clamp(maxParts, 1, kMaxParts);
  for (int i = 0; i < maxParts; ++i) impl_->engines.push_back(make());
  impl_->info = impl_->engines[0]->info();
  if (!impl_->info.features.multi) fail("synth.json: features.multi is not enabled for '" + impl_->info.id + "'");
  impl_->layout.parts = 1;
  impl_->layout.zones.push_back(Zone{});
  for (auto& s : impl_->slots) s = makeRt(impl_->layout, impl_->sr);
  impl_->rt = &impl_->slots[0];
  for (auto& e : impl_->engines) {
    e->setLimiterEnabled(false);
    e->setKeyswitchMarking(false);   // the router marks them (API.md §4)
  }
  const ParamStore& ps = impl_->engines[0]->params();
  impl_->pedalParts.fill(impl_->info.features.sustainPedal);
  impl_->pArpOn = impl_->info.features.arp ? ps.find("arp.on") : -1;
  // Linked controls: synth.json's "links" must name parameters.
  for (const auto& id : impl_->info.links.params) {
    const int i = ps.find(id);
    if (i < 0) fail("synth.json: \"links\" has \"" + id + "\", which isn't a parameter");
    impl_->linkIndex.push_back(i);
    impl_->layout.links.value[impl_->linkIndex.size() - 1] = ps.spec(i).def;
  }
}

Multi::~Multi() = default;

const SynthInfo& Multi::info() const { return impl_->info; }
int Multi::maxParts() const { return static_cast<int>(impl_->engines.size()); }
Engine& Multi::part(int i) { return *impl_->engines[static_cast<std::size_t>(std::clamp(i, 0, maxParts() - 1))]; }
const Engine& Multi::part(int i) const { return *impl_->engines[static_cast<std::size_t>(std::clamp(i, 0, maxParts() - 1))]; }
const MultiLayout& Multi::layout() const { return impl_->layout; }
void Multi::setPresetResolver(PresetResolver r) { impl_->resolver = std::move(r); }
int Multi::linkCount() const { return static_cast<int>(impl_->linkIndex.size()); }
int Multi::linkParam(int k) const { return k >= 0 && k < linkCount() ? impl_->linkIndex[static_cast<std::size_t>(k)] : -1; }
bool Multi::applyLinks(int part) {
  if (part < 0 || part >= std::clamp(impl_->layout.parts, 1, maxParts())) return false;
  return impl_->applyLinks(false, part);
}

void Multi::prepare(double sampleRate, int maxBlock) {
  Impl& m = *impl_;
  detail::Lock lock(m.buildLock);
  m.sr = sampleRate;
  m.maxBlock = std::max(1, maxBlock);
  for (int p = 0; p < maxParts(); ++p)
    if ((m.built >> p) & 1u) m.engines[static_cast<std::size_t>(p)]->prepare(sampleRate, m.maxBlock);
  m.roomBuilt = false;   // at this sample rate: again if the Room is on
  m.buildParts();
  m.publish();   // the chord wait is in samples
  m.live.reserve(m.keys.size());
  m.samples = 0;
  m.samplesNow.store(0, std::memory_order_relaxed);
  m.log.clear();
  m.clearRoutes();
  const std::size_t n = static_cast<std::size_t>(m.maxBlock);
  m.partL.assign(n, 0.f);
  m.partR.assign(n, 0.f);
  m.mixL.assign(n, 0.f);
  m.clickL.assign(n, 0.f);
  m.clickR.assign(n, 0.f);
  m.mixR.assign(n, 0.f);
  m.sendL.assign(n, 0.f);
  m.sendR.assign(n, 0.f);
  m.busL.assign(n, 0.f);
  m.busR.assign(n, 0.f);
  m.busRinging = false;
  for (auto& v : m.events) { v.clear(); v.reserve(kEventsPerPart); }
  m.limiter.prepare(static_cast<float>(sampleRate));
  m.metronome.prepare(sampleRate);
  m.eq.prepare(static_cast<float>(sampleRate));
  m.eqFx.prepare(static_cast<float>(sampleRate));
  m.eqFx.reset(m.rt->eq.on);
  m.eqDryL.assign(n, 0.f);
  m.eqDryR.assign(n, 0.f);
  m.clearRoutes();
  m.drain.fill(0);
  for (int p = 0; p < kMaxParts; ++p) {
    m.prevL[static_cast<std::size_t>(p)] = m.rt->gainL[static_cast<std::size_t>(p)];
    m.prevR[static_cast<std::size_t>(p)] = m.rt->gainR[static_cast<std::size_t>(p)];
    m.prevSend[static_cast<std::size_t>(p)] = m.rt->send[static_cast<std::size_t>(p)];
  }
  m.prevBusGain = m.rt->busGain;
  m.prevMasterL = m.rt->masterL;
  m.prevMasterR = m.rt->masterR;
  m.prepared = true;
}

void Multi::releaseResources() {
  detail::Lock lock(impl_->buildLock);
  impl_->prepared = false;
  for (auto& e : impl_->engines) e->releaseResources();
}

void Multi::allNotesOff() {
  impl_->reqAllOff.store(1);
  for (auto& e : impl_->engines) e->allNotesOff();
}
void Multi::panic() {
  impl_->reqPanic.store(1);
  for (auto& e : impl_->engines) e->panic();
}
void Multi::setFxBypass(bool on) { impl_->fxBypass.store(on, std::memory_order_relaxed); }
bool Multi::fxBypass() const { return impl_->fxBypass.load(std::memory_order_relaxed); }

void Multi::process(float* const* outs, int nOut, int frames, const MidiEvent* ev, int nEv, const HostTransport& host) {
  Impl& m = *impl_;
  if (m.clickOutL) std::memset(m.clickOutL, 0, sizeof(float) * static_cast<std::size_t>(frames));
  if (m.clickOutR) std::memset(m.clickOutR, 0, sizeof(float) * static_cast<std::size_t>(frames));
  if (!m.prepared) {
    for (int c = 0; c < nOut; ++c) std::memset(outs[c], 0, sizeof(float) * static_cast<std::size_t>(frames));
    return;
  }
  for (auto& v : m.events) v.clear();
  m.pickLayout();                     // (may end notes: into the first chunk's events)
  const bool stopped = m.reqAllOff.exchange(0) != 0;
  if (m.reqPanic.exchange(0) != 0 || stopped) m.clearRoutes();
  m.updatePedalParts();

  const double bpm = host.bpm > 1 ? host.bpm : 120;
  const int nParts = static_cast<int>(m.engines.size());
  float peak = 0;
  std::array<float, kMaxParts> partPeak{};
  int done = 0, ei = 0;
  while (done < frames) {
    const int n = std::min(frames - done, m.maxBlock);
    HostTransport t = host;
    if (host.valid && host.playing) t.beat = host.beat + done * bpm / 60.0 / m.sr;

    if (done > 0) for (auto& v : m.events) v.clear();
    while (ei < nEv && std::max(0, ev[ei].sample) < done + n) {
      const int at = std::max(0, ev[ei].sample) - done;
      // (Keys at the very same sample are one chord: they all go in first.)
      m.runDue(m.samples + static_cast<uint64_t>(std::max(at, 0)) + (ev[ei].isNoteOn() ? 0 : 1));
      m.route(ev[ei], at);
      ++ei;
    }
    m.runDue(m.samples + static_cast<uint64_t>(n));

    std::fill(m.mixL.begin(), m.mixL.begin() + n, 0.f);
    std::fill(m.mixR.begin(), m.mixR.begin() + n, 0.f);
    std::fill(m.busL.begin(), m.busL.begin() + n, 0.f);
    std::fill(m.busR.begin(), m.busR.begin() + n, 0.f);
    bool busFed = false;
    const bool bypassed = m.fxBypass.load(std::memory_order_relaxed);
    for (int p = 0; p < nParts; ++p) {
      if (!((m.rt->built >> p) & 1u)) continue;       // never used: another thread may be preparing it
      Engine& e = *m.engines[static_cast<std::size_t>(p)];
      const auto sp = static_cast<std::size_t>(p);
      e.setBus(p < m.rt->parts ? m.rt->bus[sp] : BusInfo{});
      e.setTuneOffset(m.rt->tuneCents);
      e.setMultiScale(m.rt->hasScale ? &m.rt->scale : nullptr, m.rt->scaleRoot, m.rt->scaleLock);
      e.setFxBypass(bypassed);
      if (p >= m.rt->parts) {
        if (m.drain[sp] > 0) {
          float* o[2] = {m.partL.data(), m.partR.data()};
          e.process(o, 2, n, nullptr, 0, t);          // the hard stop takes effect; nothing is mixed
          --m.drain[sp];
        } else {
          e.advanceClock(n, t);
        }
        continue;
      }
      float* o[2] = {m.partL.data(), m.partR.data()};
      auto& pe = m.events[sp];
      const bool sends = m.rt->bus[sp].shared;
      float* so[2] = {m.sendL.data(), m.sendR.data()};
      if (sends) e.process(o, 2, n, pe.data(), static_cast<int>(pe.size()), t, so);
      else e.process(o, 2, n, pe.data(), static_cast<int>(pe.size()), t);
      const float gl0 = m.prevL[sp], gr0 = m.prevR[sp], gl1 = m.rt->gainL[sp], gr1 = m.rt->gainR[sp];
      // Its send, after its mute and solo and at its send level, ramped like them.
      const float s0 = m.prevSend[sp] * gl0, s1 = m.rt->send[sp] * gl1;
      if (sends && !bypassed && (s0 > 0 || s1 > 0)) {
        busFed = true;
        const float inv = 1.f / static_cast<float>(n);
        for (int i = 0; i < n; ++i) {
          const float g = s0 + (s1 - s0) * static_cast<float>(i + 1) * inv;
          m.busL[static_cast<std::size_t>(i)] += m.sendL[static_cast<std::size_t>(i)] * g;
          m.busR[static_cast<std::size_t>(i)] += m.sendR[static_cast<std::size_t>(i)] * g;
        }
      }
      m.prevSend[sp] = m.rt->send[sp];
      float pk = partPeak[sp];
      if (gl0 == gl1 && gr0 == gr1) {
        for (int i = 0; i < n; ++i) {
          const float l = m.partL[static_cast<std::size_t>(i)] * gl1, r = m.partR[static_cast<std::size_t>(i)] * gr1;
          m.mixL[static_cast<std::size_t>(i)] += l;
          m.mixR[static_cast<std::size_t>(i)] += r;
          pk = std::max(pk, std::max(std::fabs(l), std::fabs(r)));
        }
      } else {
        const float inv = 1.f / static_cast<float>(n);   // a click-free change of level, over this chunk
        for (int i = 0; i < n; ++i) {
          const float f = static_cast<float>(i + 1) * inv;
          const float l = m.partL[static_cast<std::size_t>(i)] * (gl0 + (gl1 - gl0) * f);
          const float r = m.partR[static_cast<std::size_t>(i)] * (gr0 + (gr1 - gr0) * f);
          m.mixL[static_cast<std::size_t>(i)] += l;
          m.mixR[static_cast<std::size_t>(i)] += r;
          pk = std::max(pk, std::max(std::fabs(l), std::fabs(r)));
        }
      }
      if (std::isfinite(pk)) partPeak[sp] = pk;
      m.prevL[sp] = gl1;
      m.prevR[sp] = gr1;
    }
    for (int p = m.rt->parts; p < nParts; ++p) {   // an unused part keeps its gains at rest
      m.prevL[static_cast<std::size_t>(p)] = m.rt->gainL[static_cast<std::size_t>(p)];
      m.prevR[static_cast<std::size_t>(p)] = m.rt->gainR[static_cast<std::size_t>(p)];
      m.prevSend[static_cast<std::size_t>(p)] = m.rt->send[static_cast<std::size_t>(p)];
    }
    m.runBus(n, busFed, bypassed);
    m.runEq(n, bypassed);

    // The master level and balance, ramped over the chunk when they change.
    const float ml0 = m.prevMasterL, mr0 = m.prevMasterR, ml1 = m.rt->masterL, mr1 = m.rt->masterR;
    const bool masterRamp = ml0 != ml1 || mr0 != mr1, masterUnity = !masterRamp && ml1 == 1.f && mr1 == 1.f;
    const float minv = 1.f / static_cast<float>(n);
    // On the beat as the parts count it: the host's position at this chunk's start
    // (the metronome only clicks while the transport plays, when the host gives one).
    Transport tp;
    tp.playing = t.valid && t.playing;
    tp.bpm = bpm;
    tp.timeSigNum = std::max(1, t.timeSigNum);
    tp.timeSigDen = std::max(1, t.timeSigDen);
    tp.beat = t.beat;
    const double bpb = tp.beatsPerBar();
    tp.barStart = t.barStart + std::floor((t.beat - t.barStart) / bpb + 1e-9) * bpb;
    bool clicks = m.metronome.render(m.clickL.data(), m.clickR.data(), n, tp, m.sr * 60.0 / bpm);
    if (m.clickOutL && m.clickOutR) {   // apart from the sound (setClickOutput)
      if (clicks)
        for (int i = 0; i < n; ++i) {
          m.clickOutL[done + i] = m.clickL[static_cast<std::size_t>(i)];
          m.clickOutR[done + i] = m.clickR[static_cast<std::size_t>(i)];
        }
      clicks = false;
    }
    for (int i = 0; i < n; ++i) {
      float l = m.mixL[static_cast<std::size_t>(i)], r = m.mixR[static_cast<std::size_t>(i)];
      if (!masterUnity) {
        const float f = masterRamp ? static_cast<float>(i + 1) * minv : 1.f;
        l *= ml0 + (ml1 - ml0) * f;
        r *= mr0 + (mr1 - mr0) * f;
      }
      if (!std::isfinite(l)) l = 0;
      if (!std::isfinite(r)) r = 0;
      peak = std::max(peak, std::max(std::fabs(l), std::fabs(r)));
      if (clicks) {   // after the master and the level meter, before the limiter: it can't clip
        l += m.clickL[static_cast<std::size_t>(i)];
        r += m.clickR[static_cast<std::size_t>(i)];
      }
      m.limiter.process(l, r);
      if (nOut >= 2) {
        outs[0][done + i] = l;
        outs[1][done + i] = r;
      } else if (nOut == 1) {
        outs[0][done + i] = 0.5f * (l + r);
      }
    }
    m.prevMasterL = ml1;
    m.prevMasterR = mr1;
    for (int c = 2; c < nOut; ++c) std::memset(outs[c] + done, 0, sizeof(float) * static_cast<std::size_t>(n));
    m.samples += static_cast<uint64_t>(n);
    m.samplesNow.store(static_cast<uint32_t>(m.samples), std::memory_order_relaxed);
    done += n;
  }
  m.publishKeys();
  atomicMax(m.statPeak, peak);
  atomicMax(m.statLimDb, m.limiter.takeMaxReductionDb());
  for (int p = 0; p < kMaxParts; ++p) atomicMax(m.statPartPeak[static_cast<std::size_t>(p)], partPeak[static_cast<std::size_t>(p)]);
}

void Multi::setMetronome(const MetronomeSettings& s) { impl_->metronome.set(s); }
MetronomeSettings Multi::metronome() const { return impl_->metronome.get(); }
void Multi::setClickOutput(float* left, float* right) { impl_->clickOutL = left; impl_->clickOutR = right; }

void Multi::takePartPeaks(float* peaks, int count) {
  Impl& m = *impl_;
  for (int p = 0; p < count; ++p)
    peaks[p] = p < kMaxParts ? m.statPartPeak[static_cast<std::size_t>(p)].exchange(0) : 0.f;
}

void Multi::keyParts(uint8_t* out) const {
  for (std::size_t n = 0; n < 128; ++n) out[n] = impl_->keyMask[n].load(std::memory_order_relaxed);
}

std::vector<std::string> Multi::setLayout(const MultiLayout& in) {
  Impl& m = *impl_;
  std::vector<std::string> warnings;
  MultiLayout l;
  l.parts = std::clamp(in.parts, 1, maxParts());
  if (l.parts != in.parts) warnings.push_back("parts limited to " + std::to_string(l.parts));
  auto finite = [](float v, float def) { return std::isfinite(v) ? v : def; };
  const int nLinks = static_cast<int>(m.linkIndex.size());
  const uint64_t linkMask = nLinks >= 64 ? ~uint64_t{0} : (uint64_t{1} << nLinks) - 1;
  for (int p = 0; p < kMaxParts; ++p) {
    PartSettings s = in.part[static_cast<std::size_t>(p)];
    s.sendDb = std::clamp(finite(s.sendDb, 0.f), -120.f, 6.f);
    s.unlinked &= linkMask;
    l.part[static_cast<std::size_t>(p)] = s;
  }
  l.links.on = in.links.on && nLinks > 0;
  l.links.active = in.links.active & linkMask;
  for (int k = 0; k < nLinks; ++k) {
    const ParamSpec& sp = m.engines[0]->params().spec(m.linkIndex[static_cast<std::size_t>(k)]);
    const double v = in.links.value[static_cast<std::size_t>(k)];
    l.links.value[static_cast<std::size_t>(k)] = sp.clamp(std::isfinite(v) ? v : sp.def);
  }
  BusSettings b = in.bus;
  b.space = std::clamp(b.space, 0, dsp::kReverbSpaceCount - 1);
  b.levelDb = std::clamp(finite(b.levelDb, -6.f), -120.f, 6.f);
  b.decay = std::clamp(finite(b.decay, 1.f), 0.25f, 4.f);
  b.size = std::clamp(finite(b.size, 1.f), 0.5f, 2.f);
  b.damping = std::clamp(finite(b.damping, 50.f), 0.f, 100.f);
  b.predelayMs = std::clamp(finite(b.predelayMs, 0.f), 0.f, 200.f);
  b.lowCutHz = std::clamp(finite(b.lowCutHz, 20.f), 20.f, 2000.f);
  b.highCutHz = std::clamp(finite(b.highCutHz, 20000.f), 1000.f, 20000.f);
  l.bus = b;
  l.eq.on = in.eq.on;
  l.eq.eq = dsp::Eq::sanitize(in.eq.eq);
  l.master.levelDb = std::clamp(finite(in.master.levelDb, 0.f), -120.f, 12.f);
  l.master.pan = std::clamp(finite(in.master.pan, 0.f), -1.f, 1.f);
  l.master.tuneCents = std::clamp(finite(in.master.tuneCents, 0.f), -100.f, 100.f);
  l.master.scale = in.master.scale;
  l.master.scale.root = ((in.master.scale.root % 12) + 12) % 12;
  l.master.scaleLock = in.master.scaleLock;
  int index = 0;
  for (Zone z : in.zones) {
    ++index;
    if (static_cast<int>(l.zones.size()) >= kMaxZones) {
      warnings.push_back("zone " + std::to_string(index) + " dropped: at most " + std::to_string(kMaxZones) + " zones");
      continue;
    }
    if (z.part < 0 || z.part >= l.parts) {
      warnings.push_back("zone " + std::to_string(index) + " dropped: part " + std::to_string(z.part + 1) + " isn't in use");
      continue;
    }
    z.keyLo = std::clamp(z.keyLo, 0, 127);
    z.keyHi = std::clamp(z.keyHi, 0, 127);
    if (z.keyLo > z.keyHi) std::swap(z.keyLo, z.keyHi);
    z.velLo = std::clamp(z.velLo, 1, 127);
    z.velHi = std::clamp(z.velHi, 1, 127);
    if (z.velLo > z.velHi) std::swap(z.velLo, z.velHi);
    z.keyFadeIn = std::clamp(z.keyFadeIn, 0, 127);
    z.keyFadeOut = std::clamp(z.keyFadeOut, 0, 127);
    z.velFadeIn = std::clamp(z.velFadeIn, 0, 127);
    z.velFadeOut = std::clamp(z.velFadeOut, 0, 127);
    z.channel = std::clamp(z.channel, -1, 15);
    z.transpose = std::clamp(z.transpose, -48, 48);
    z.gainDb = std::clamp(std::isfinite(z.gainDb) ? z.gainDb : 0.f, -120.f, 12.f);
    if (z.notes > ZoneNotes::Rest) z.notes = ZoneNotes::All;
    l.zones.push_back(z);
  }
  l.chordWaitMs = std::clamp(finite(in.chordWaitMs, 0.f), 0.f, 50.f);
  detail::Lock lock(m.buildLock);
  m.layout = l;
  m.applyLinks(false);
  if (m.prepared) m.buildParts();
  m.publish();
  return warnings;
}

Json Multi::diagnostics() const {
  const Impl& m = *impl_;
  Json parts = Json::array();
  const int used = std::clamp(m.layout.parts, 1, static_cast<int>(m.engines.size()));
  for (int i = 0; i < used; ++i) {
    Json p = m.engines[static_cast<std::size_t>(i)]->diagnostics();
    p["part"] = i + 1;
    parts.push(std::move(p));
  }
  Json j = Json::object();
  Json router = Json::object();
  router["represses"] = m.nRepress.load(std::memory_order_relaxed);
  router["doubled"] = m.nDoubled.load(std::memory_order_relaxed);
  router["events"] = m.log.snapshot(m.samplesNow.load(std::memory_order_relaxed), m.sr);
  j["router"] = std::move(router);
  j["parts"] = std::move(parts);
  return j;
}

EngineStats Multi::takeStats() {
  Impl& m = *impl_;
  EngineStats s;
  for (auto& e : m.engines) {
    EngineStats p = e->takeStats();
    s.activeVoices += p.activeVoices;
    s.droppedEvents += p.droppedEvents;
    s.steals += p.steals;
    s.droppedMessages += p.droppedMessages;
  }
  s.droppedEvents += m.statDropped.exchange(0);
  s.limiterReductionDb = m.statLimDb.exchange(0);
  s.peakBeforeLimiterDb = dsp::gainToDb(m.statPeak.exchange(0));
  return s;
}

// ------------------------------------------------------------ saving and loading

namespace {

// A zone's "notes" in a saved multi, by ZoneNotes.
const char* const kZoneNotes[] = {"all", "highest", "lowest", "rest"};

Json zoneToJson(const Zone& z) {
  Json o = Json::object();
  o["part"] = z.part;
  o["key"] = std::vector<int>{z.keyLo, z.keyHi};
  o["vel"] = std::vector<int>{z.velLo, z.velHi};
  if (z.keyFadeIn || z.keyFadeOut) o["keyFade"] = std::vector<int>{z.keyFadeIn, z.keyFadeOut};
  if (z.velFadeIn || z.velFadeOut) o["velFade"] = std::vector<int>{z.velFadeIn, z.velFadeOut};
  if (z.linearFade) o["curve"] = "linear";
  if (z.channel >= 0) o["channel"] = z.channel;
  if (z.transpose) o["transpose"] = z.transpose;
  if (z.gainDb != 0) o["gain"] = z.gainDb;
  if (z.notes != ZoneNotes::All) o["notes"] = kZoneNotes[static_cast<int>(z.notes)];
  if (z.stay) o["held"] = "stay";
  return o;
}

Zone zoneFromJson(const Json& jz, int index, std::vector<std::string>& bad) {
  Zone z;
  z.part = static_cast<int>(jz["part"].number(0));
  if (jz["key"].isArray()) { z.keyLo = static_cast<int>(jz["key"][0].number(0)); z.keyHi = static_cast<int>(jz["key"][1].number(127)); }
  if (jz["vel"].isArray()) { z.velLo = static_cast<int>(jz["vel"][0].number(1)); z.velHi = static_cast<int>(jz["vel"][1].number(127)); }
  if (jz["keyFade"].isArray()) { z.keyFadeIn = static_cast<int>(jz["keyFade"][0].number(0)); z.keyFadeOut = static_cast<int>(jz["keyFade"][1].number(0)); }
  if (jz["velFade"].isArray()) { z.velFadeIn = static_cast<int>(jz["velFade"][0].number(0)); z.velFadeOut = static_cast<int>(jz["velFade"][1].number(0)); }
  z.linearFade = jz["curve"].string() == "linear";
  z.channel = jz["channel"].isNumber() ? static_cast<int>(jz["channel"].number(-1)) : -1;
  z.transpose = static_cast<int>(jz["transpose"].number(0));
  z.gainDb = static_cast<float>(jz["gain"].number(0));
  if (jz.contains("notes")) {
    int n = 3;
    while (n >= 0 && jz["notes"].string("") != kZoneNotes[n]) --n;
    if (n < 0) bad.push_back("zone " + std::to_string(index) + ": \"notes\" must be all, highest, lowest or rest; using all");
    z.notes = static_cast<ZoneNotes>(std::max(n, 0));
  }
  z.stay = jz["held"].string("") == "stay";
  return z;
}

// A scale as a hand-written multi may give it, {"scale": "Bayati", "key": 2}, or as it's saved
// ({"scale": {"root", "scale": {…}}}).
bool scaleIn(const Json& j, ScaleSetting& out, std::string* why) {
  if (!j["scale"].isString()) return scaleFromJson(j["scale"], out, why);
  Json s = Json::object();
  s["root"] = j["key"].number(0);
  s["scale"] = j["scale"];
  return scaleFromJson(s, out, why);
}

// A hand-written multi can give a part a level, pan, transpose, interval, scale
// and any parameters, to adjust its preset: fold them into the patch.
void migratePart(Engine& e, const Json& jp, int p, std::vector<std::string>& warnings) {
  ParamStore& ps = e.params();
  const std::string part = "part " + std::to_string(p + 1) + ": ";
  const double level = jp["level"].number(0);
  const int iMaster = ps.find("master");
  if (level != 0 && iMaster >= 0) {
    const double want = ps.get(iMaster) + level;
    ps.set(iMaster, want);
    if (std::fabs(ps.get(iMaster) - want) > 0.01) warnings.push_back(part + "its level didn't fit in the patch's master level (now " + std::to_string(static_cast<int>(std::lround(ps.get(iMaster)))) + " dB)");
  }
  const double pan = jp["pan"].number(0);
  const int iPan = ps.find("sk.pan");
  if (pan != 0 && iPan >= 0) ps.set(iPan, std::clamp(ps.get(iPan) + pan, -1.0, 1.0));
  const double transpose = jp["transpose"].number(0);
  const int iTr = ps.find("sk.transpose");
  if (transpose != 0 && iTr < 0) warnings.push_back(part + "\"transpose\": this synth has no sk.transpose");
  if (transpose != 0 && iTr >= 0) ps.set(iTr, std::clamp(ps.get(iTr) + std::round(transpose), -48.0, 48.0));
  // Any of the patch's parameters, by ID: a number in real units (a choice's index), or text as
  // the parameter shows it (a choice's name: "1/8.").
  if (jp["params"].isObject()) {
    for (const auto& kv : jp["params"].members()) {
      const int i = ps.find(kv.first);
      if (i < 0) warnings.push_back(part + "no parameter \"" + kv.first + "\"");
      else if (kv.second.isNumber()) ps.set(i, kv.second.number(0));
      else {
        double v = 0;
        if (kv.second.isString() && ps.spec(i).parse(kv.second.string(), v)) ps.set(i, v);
        else warnings.push_back(part + "\"" + kv.first + "\": not a value it can take");
      }
    }
  }
  const double interval = jp["interval"].number(0);
  const int iIv = ps.find("sk.interval");
  if (interval != 0 && iIv < 0) warnings.push_back(part + "\"interval\": this synth has no sk.interval");
  if (interval != 0 && iIv >= 0) ps.set(iIv, std::clamp(ps.get(iIv) + std::round(interval), -14.0, 14.0));
  if (!jp["scale"].isNull()) {
    ScaleSetting set;
    std::string why;
    if (!scaleIn(jp, set, &why)) warnings.push_back(part + why + "; none");
    else {
      Json slots = Json::array(), bank = Json::object();
      slots.push(scaleToJson(set));
      bank["slots"] = slots;
      if (!e.setCustomState("sk.scale", bank)) warnings.push_back(part + "\"scale\": this synth has no scales");
    }
  }
}

}  // namespace

Json Multi::layoutJson() const {
  const MultiLayout& l = impl_->layout;
  Json j = Json::object();
  Json parts = Json::array();
  for (int p = 0; p < l.parts; ++p) {
    const PartSettings& s = l.part[static_cast<std::size_t>(p)];
    Json o = Json::object();
    if (s.mute) o["mute"] = true;
    if (s.solo) o["solo"] = true;
    if (s.sendDb != 0.f) o["send"] = s.sendDb;
    if (s.ownFx) o["fx"] = "own";
    if (s.unlinked) {
      Json u = Json::array();
      for (std::size_t k = 0; k < impl_->linkIndex.size(); ++k)
        if ((s.unlinked >> k) & 1u) u.push(impl_->info.links.params[k]);
      o["unlinked"] = u;
    }
    parts.push(o);
  }
  j["parts"] = parts;
  if (l.links.on || l.links.active) {
    Json jl = Json::object();
    jl["on"] = l.links.on;
    Json vals = Json::object();
    for (std::size_t k = 0; k < impl_->linkIndex.size(); ++k)
      if ((l.links.active >> k) & 1u) vals[impl_->info.links.params[k]] = l.links.value[k];
    jl["params"] = vals;
    j["links"] = jl;
  }
  const BusSettings& b = l.bus, def;
  if (b.on || b.space != def.space || b.levelDb != def.levelDb || b.decay != def.decay || b.size != def.size || b.damping != def.damping ||
      b.predelayMs != def.predelayMs || b.lowCutHz != def.lowCutHz || b.highCutHz != def.highCutHz) {
    Json jb = Json::object();
    jb["on"] = b.on;
    jb["space"] = dsp::kReverbSpaces[std::clamp(b.space, 0, dsp::kReverbSpaceCount - 1)].name;
    jb["level"] = b.levelDb;
    jb["decay"] = b.decay;
    jb["size"] = b.size;
    jb["damping"] = b.damping;
    jb["predelay"] = b.predelayMs;
    jb["lowCut"] = b.lowCutHz;
    jb["highCut"] = b.highCutHz;
    j["bus"] = jb;
  }
  if (l.eq.on || !eqIsDefault(l.eq.eq)) j["eq"] = eqToJson(l.eq);
  const MasterSettings& ms = l.master;
  if (ms.levelDb != 0.f || ms.pan != 0.f || ms.tuneCents != 0.f || ms.scale.on || ms.scaleLock) {
    Json jm = Json::object();
    if (ms.levelDb != 0.f) jm["level"] = ms.levelDb;
    if (ms.pan != 0.f) jm["pan"] = ms.pan;
    if (ms.tuneCents != 0.f) jm["tune"] = ms.tuneCents;
    if (ms.scale.on) jm["scale"] = scaleToJson(ms.scale);
    if (ms.scaleLock) jm["lock"] = true;
    j["master"] = jm;
  }
  Json zones = Json::array();
  for (const Zone& z : l.zones) zones.push(zoneToJson(z));
  j["zones"] = zones;
  if (l.chordWaitMs != 0.f) j["chordWait"] = l.chordWaitMs;
  if (impl_->ui.isObject() && impl_->ui.size() > 0) j["ui"] = impl_->ui;
  return j;
}

std::vector<std::string> Multi::setLayoutJson(const Json& in) {
  MultiLayout l;
  std::vector<std::string> bad;
  auto linkOf = [&](const std::string& id) {
    const auto& ps = impl_->info.links.params;
    const auto it = std::find(ps.begin(), ps.end(), id);
    return it == ps.end() || id.empty() ? -1 : static_cast<int>(it - ps.begin());
  };
  l.parts = in["parts"].isArray() ? static_cast<int>(in["parts"].size()) : 1;
  for (int p = 0; p < std::min(l.parts, kMaxParts); ++p) {
    const Json& jp = in["parts"][p];
    PartSettings& s = l.part[static_cast<std::size_t>(p)];
    s.mute = jp["mute"].boolean(false);
    s.solo = jp["solo"].boolean(false);
    s.sendDb = static_cast<float>(jp["send"].number(0));
    s.ownFx = jp["fx"].string("") == "own";
    for (const auto& id : jp["unlinked"].items()) {
      const int k = linkOf(id.string());
      if (k < 0) bad.push_back("part " + std::to_string(p + 1) + ": \"" + id.string() + "\" isn't a linked control");
      else s.unlinked |= uint64_t{1} << k;
    }
  }
  // Linked controls: {"on", "params": {id: value (real units, or text as the parameter shows it)}}.
  // A control not on the Linked bar has no value to keep: its default, so a
  // load always ends in the same state (and the plugin's host parameter with it).
  for (std::size_t k = 0; k < impl_->linkIndex.size(); ++k) l.links.value[k] = impl_->engines[0]->params().spec(impl_->linkIndex[k]).def;
  if (in["links"].isObject()) {
    const Json& jl = in["links"];
    l.links.on = jl["on"].boolean(false);
    for (const auto& [id, v] : jl["params"].members()) {
      const int k = linkOf(id);
      if (k < 0) { bad.push_back("links: \"" + id + "\" isn't a linked control"); continue; }
      const ParamSpec& sp = impl_->engines[0]->params().spec(impl_->linkIndex[static_cast<std::size_t>(k)]);
      double x = sp.def;
      if (v.isNumber() || v.isBool()) x = v.number(sp.def);
      else if (!v.isString() || !sp.parse(v.string(), x)) { bad.push_back("links: \"" + id + "\" has a value it can't use"); continue; }
      l.links.active |= uint64_t{1} << k;
      l.links.value[static_cast<std::size_t>(k)] = x;
    }
  }
  if (in["bus"].isObject()) {
    const Json& jb = in["bus"];
    BusSettings& b = l.bus;
    b.on = jb["on"].boolean(false);
    if (jb["space"].isString()) {
      b.space = -1;
      for (int k = 0; k < dsp::kReverbSpaceCount; ++k)
        if (jb["space"].string() == dsp::kReverbSpaces[k].name) b.space = k;
      if (b.space < 0) { bad.push_back("bus: no space \"" + jb["space"].string() + "\"; using Hall"); b.space = 2; }
    } else if (jb["space"].isNumber()) {
      b.space = static_cast<int>(jb["space"].number(2));
    }
    b.levelDb = static_cast<float>(jb["level"].number(b.levelDb));
    b.decay = static_cast<float>(jb["decay"].number(b.decay));
    b.size = static_cast<float>(jb["size"].number(b.size));
    b.damping = static_cast<float>(jb["damping"].number(b.damping));
    b.predelayMs = static_cast<float>(jb["predelay"].number(b.predelayMs));
    b.lowCutHz = static_cast<float>(jb["lowCut"].number(b.lowCutHz));
    b.highCutHz = static_cast<float>(jb["highCut"].number(b.highCutHz));
  }
  if (in["eq"].isObject()) l.eq = eqFromJson(in["eq"], bad);
  if (in["master"].isObject()) {
    const Json& jm = in["master"];
    l.master.levelDb = static_cast<float>(jm["level"].number(0));
    l.master.pan = static_cast<float>(jm["pan"].number(0));
    l.master.tuneCents = static_cast<float>(jm["tune"].number(0));
    std::string why;
    if (!scaleIn(jm, l.master.scale, &why)) bad.push_back("master: " + why + "; no scale");
    l.master.scaleLock = jm["lock"].boolean(false);
  }
  if (in["ui"].isObject()) impl_->ui = in["ui"];
  l.chordWaitMs = static_cast<float>(in["chordWait"].number(0));
  if (in["zones"].isArray()) {
    for (auto& jz : in["zones"].items()) l.zones.push_back(zoneFromJson(jz, static_cast<int>(l.zones.size()) + 1, bad));
  } else {
    for (int p = 0; p < std::clamp(l.parts, 1, kMaxParts); ++p) { Zone z; z.part = p; l.zones.push_back(z); }   // no zones: every part plays every key
  }
  auto w = setLayout(l);
  bad.insert(bad.end(), w.begin(), w.end());
  return bad;
}

Json Multi::save(const std::string& name) const {
  const Impl& m = *impl_;
  Json j = Json::object();
  j["format"] = "sk.multi";
  j["version"] = 1;
  j["synth"] = m.info.id;
  if (!name.empty()) j["name"] = name;
  Json lay = layoutJson();
  Json parts = Json::array();
  for (int p = 0; p < m.layout.parts; ++p) {
    Json o = lay["parts"][p];
    o["patch"] = m.engines[static_cast<std::size_t>(p)]->savePatch();
    parts.push(o);
  }
  j["parts"] = parts;
  j["zones"] = lay["zones"];
  if (lay.contains("chordWait")) j["chordWait"] = lay["chordWait"];
  if (lay.contains("bus")) j["bus"] = lay["bus"];
  if (lay.contains("eq")) j["eq"] = lay["eq"];
  if (lay.contains("master")) j["master"] = lay["master"];
  if (lay.contains("links")) j["links"] = lay["links"];
  if (lay.contains("ui")) j["ui"] = lay["ui"];
  return j;
}

LoadResult Multi::load(const Json& in) {
  Impl& m = *impl_;
  LoadResult r;
  if (!in.isObject()) { r.ok = false; r.error = "multi is not a JSON object"; return r; }
  if (in.contains("format") && in["format"].string() != "sk.multi") {
    r.ok = false;
    r.error = "not a multi (format '" + in["format"].string() + "')";
    return r;
  }
  const std::string sid = in["synth"].string("");
  if (!sid.empty() && sid != m.info.id) {
    r.ok = false;
    r.error = "multi is for synth '" + sid + "', not '" + m.info.id + "'";
    return r;
  }
  if (!in["parts"].isArray() || in["parts"].size() == 0) { r.ok = false; r.error = "multi has no parts"; return r; }

  const int used = std::min(static_cast<int>(in["parts"].size()), maxParts());
  if (static_cast<int>(in["parts"].size()) > used)
    r.warnings.push_back("only the first " + std::to_string(used) + " parts were loaded");
  Json init = Json::object();
  init["name"] = "Init";
  for (int p = 0; p < maxParts(); ++p) {
    Engine& e = *m.engines[static_cast<std::size_t>(p)];
    if (p >= used) { e.loadPatch(init); continue; }
    const Json& jp = in["parts"][p];
    Json patch;
    if (jp["patch"].isObject()) {
      patch = jp["patch"];
    } else if (jp["preset"].isString()) {
      if (!m.resolver || !m.resolver(jp["preset"].string(), patch))
        r.warnings.push_back("part " + std::to_string(p + 1) + ": no preset '" + jp["preset"].string() + "'");
    }
    LoadResult pr = patch.isObject() ? e.loadPatch(patch) : e.loadPatch(init);
    if (!pr.ok) {
      r.warnings.push_back("part " + std::to_string(p + 1) + ": " + pr.error);
      e.loadPatch(init);
    }
    for (auto& w : pr.warnings) r.warnings.push_back("part " + std::to_string(p + 1) + ": " + w);
    migratePart(e, jp, p, r.warnings);
  }
  // One tempo for the multi: the first part's.
  double bpm = 0;
  int num = 4, den = 4;
  if (m.engines[0]->patchTempo(bpm, num, den))
    for (int p = 1; p < maxParts(); ++p) m.engines[static_cast<std::size_t>(p)]->setPatchTempo(bpm, num, den);

  m.ui = Json::object();   // a multi without "ui" starts the page's state afresh
  m.linkAppliedParts = 0;  // every part has a new patch: its linked controls are set again
  for (auto& w : setLayoutJson(in)) r.warnings.push_back(w);
  return r;
}

}  // namespace sk
