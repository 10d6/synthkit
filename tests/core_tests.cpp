// Unit tests for synthkit core. Deliberately dependency-free: a few macros
// and a test synth defined right here.
#include <map>
#include <set>
#include <synthkit/engine.h>
#include <synthkit/multi.h>
#include <synthkit/dsp.h>

#include "../core/src/arp.h"   // internal: the scale table, tested directly

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

using namespace sk;

static int gFail = 0, gRun = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("    %s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); ++gFail; } } while (0)
#define CHECK_NEAR(a, b, tol) do { double _a = (a), _b = (b); if (std::fabs(_a - _b) > (tol)) { std::printf("    %s:%d: %s = %g, expected %g\n", __FILE__, __LINE__, #a, _a, _b); ++gFail; } } while (0)
#define CHECK_THROWS(expr) do { bool _t = false; try { expr; } catch (...) { _t = true; } if (!_t) { std::printf("    %s:%d: expected exception from %s\n", __FILE__, __LINE__, #expr); ++gFail; } } while (0)

static std::vector<std::pair<const char*, std::function<void()>>>& registry() {
  static std::vector<std::pair<const char*, std::function<void()>>> r;
  return r;
}
struct Reg { Reg(const char* n, std::function<void()> f) { registry().emplace_back(n, std::move(f)); } };
#define TEST(name) static void name(); static Reg reg_##name(#name, name); static void name()

// ------------------------------------------------------------ test synth

struct Log {
  struct Start { int note; Beats beat; double pitch; bool legato; bool arp = false; };
  std::vector<Start> starts;
  struct Mod { Beats beat; float value; int key; double pitch; float wheel = 0, bend = 0, bendOffset = 0; };
  std::vector<Mod> mods;  // ctx.get(mod) each block, per voice
};
static Log gLog;

struct TestSynth;

struct TestVoice : Voice {
  explicit TestVoice(TestSynth& s) : synth(s) {}
  void start(const NoteOn&, const StartInfo& s) override {
    pendingLog = true;
    wasLegato = s.legato;
    wasArp = s.arp;
    if (!s.sounding) phase = 0;
  }
  void render(VoiceContext& ctx, Buffer& out) override;
  TestSynth& synth;
  double phase = 0;
  bool pendingLog = false, wasLegato = false, wasArp = false;
};

struct Table { std::array<float, 128> cents{}; };

struct TestSynth : Synth {
  Param gain, modp;
  ModSource custom;
  float setCustomTo = -1;
  Custom<Table> table;
  bool scheduleFifth = false;
  bool swallowInput = false;  // only scheduled notes sound
  bool triggerShapeOnNote = false;
  int jumps = 0;

  void defineParams(ParamBuilder& b) override {
    gain = b.add("gain").range(0, 1).def(0.5);
    modp = b.add("mod").range(0, 1).def(0).modulatable();
  }
  void defineModSources(ModSourceBuilder& b) override { custom = b.add("test.src").name("Test").perVoice(); }
  void defineCustom(CustomBuilder& b) override {
    table = b.add<Table>("table", {
        .save = [](const Table& t, Json& j) { j["cents"] = t.cents; },
        .load = [](const Json& j, Table& t) { j["cents"].to(t.cents); },
    });
  }
  std::unique_ptr<Voice> makeVoice() override { return std::make_unique<TestVoice>(*this); }
  double tune(const NoteContext& n) override { return table.read().cents[static_cast<std::size_t>(n.note)] / 100.0; }
  std::vector<MidiEvent> seen;   // what processEvents was given (when reserved)
  void processEvents(EventContext& ctx) override {
    inEvents = {ctx.retuned(), ctx.scalePitch(64)};
    for (auto& e : ctx.in()) {
      if (seen.size() < seen.capacity()) seen.push_back(e);
      if (!swallowInput) ctx.out(e);
      if (triggerShapeOnNote && e.isNoteOn() && e.note == 72) ctx.trigger(1);
      if (scheduleFifth && e.isNoteOn()) {
        Beats at = ctx.quantize(e.beat, Division::Eighth) + 0.5;
        ctx.schedule(at, NoteOn{e.note + 7, e.vel}, 1);
        ctx.schedule(at + 0.25, NoteOff{e.note + 7}, 1);
      }
    }
  }
  void onTransportJump(EventContext& ctx) override { ++jumps; Synth::onTransportJump(ctx); }
  // The shared bus (API.md §5b): what the part was told, and a synth that
  // writes its own send (here, an empty one).
  BusInfo seenBus;
  bool ownSend = false;
  float seenMod = 0;
  float seenWheel = 0;
  bool seenBypass = false;   // the A/B bypass (API.md §8)
  // The scale, as each context has it (API.md §4c).
  struct Tuned { bool retuned = false; double e4 = 0; } inEvents, inGlobal;
  void processGlobal(GlobalContext& ctx, Buffer&) override {
    seenBus = ctx.bus();
    seenBypass = ctx.fxBypassed();
    seenMod = ctx.get(modp);
    inGlobal = {ctx.retuned(), ctx.scalePitch(64)};
    seenWheel = ctx.modwheel();
    if (ownSend) ctx.send();
    for (auto& e : ctx.events())
      if (heard.size() < heard.capacity()) heard.push_back({clock, e});
    clock += ctx.frames();
  }
  // What the voices were given (ctx.events(), when reserved), and when: the
  // samples played before the block that brought it.
  struct Heard { long at; MidiEvent e; };
  std::vector<Heard> heard;
  long clock = 0;
  std::vector<int> lastHeld;
  int allocateVoice(const NoteOn& n, VoicePool& pool) override {
    int i = pool.defaultAllocate(n);
    lastHeld.clear();
    for (int k = 0; k < pool.size(); ++k)
      if (pool.state(k) == VoicePool::State::Held) lastHeld.push_back(pool.note(k));
    return i;
  }
  void migratePatch(int from, PatchData& p) override {
    if (from < 2) p.renameParam("volume", "gain");
  }
};

void TestVoice::render(VoiceContext& ctx, Buffer& out) {
  if (pendingLog) { gLog.starts.push_back({ctx.key(), ctx.transport().beat, ctx.pitch(), wasLegato, wasArp}); pendingLog = false; }
  if (gLog.mods.size() < gLog.mods.capacity()) gLog.mods.push_back({ctx.transport().beat, ctx.get(synth.modp), ctx.key(), ctx.pitch(), ctx.modwheel(), ctx.bend(), ctx.bendOffset()});
  if (synth.setCustomTo >= 0) ctx.setSource(synth.custom, synth.setCustomTo);
  double inc = ctx.pitchHz() / ctx.sampleRate();
  float g = ctx.get(synth.gain);
  for (int i = 0; i < out.frames; ++i) {
    out.add(i, g * static_cast<float>(std::sin(6.283185307179586 * phase)));
    phase += inc;
    if (phase >= 1) phase -= 1;
  }
}

static SynthInfo testInfo(const char* extra = "") {
  std::string j = std::string(R"({"id":"test","pluginCode":"Test","vendorCode":"Tst1","patchVersion":2,
    "features":{"voices":4,"voiceModes":["poly","mono","legato"],"unison":true,"standardEnvelopes":2)") + extra + "}}";
  return SynthInfo::fromJson(Json::parse(j));
}

struct Harness {
  std::unique_ptr<Engine> eng;
  TestSynth* synth;
  double sr = 48000;
  HostTransport ht;
  long pos = 0;
  bool accumulateBeats = false;  // add up the beat per block, as the browser does
  double accBeat = 0;
  double beatOffset = 0;         // added to the host beat: a transport jump when it changes
  explicit Harness(int block = 256, const char* extra = "") {
    auto s = std::make_unique<TestSynth>();
    synth = s.get();
    eng = std::make_unique<Engine>(std::move(s), testInfo(extra));
    eng->prepare(sr, block);
    ht.valid = true;
    ht.bpm = 120;
    gLog.starts.clear();
    gLog.mods.clear();
    gLog.mods.reserve(200000);
  }
  int param(const char* id) { return eng->params().find(id); }
  // Render n samples in blocks, delivering `events` at absolute sample times.
  std::vector<float> run(long n, std::vector<std::pair<long, MidiEvent>> events = {}, int block = 256) {
    std::vector<float> out;
    std::vector<float> l(static_cast<std::size_t>(block)), r(static_cast<std::size_t>(block));
    std::size_t ei = 0;
    long end = pos + n;
    while (pos < end) {
      int b = static_cast<int>(std::min<long>(block, end - pos));
      std::vector<MidiEvent> ev;
      while (ei < events.size() && events[ei].first < pos + b) {
        MidiEvent e = events[ei].second;
        e.sample = static_cast<int>(events[ei].first - pos);
        ev.push_back(e);
        ++ei;
      }
      if (ht.playing) ht.beat = (accumulateBeats ? accBeat : pos / sr * ht.bpm / 60.0) + beatOffset;
      float* o[2] = {l.data(), r.data()};
      eng->process(o, 2, b, ev.data(), static_cast<int>(ev.size()), ht);
      accBeat += (b / sr) * (ht.bpm / 60.0);
      for (int i = 0; i < b; ++i) out.push_back(l[static_cast<std::size_t>(i)]);
      pos += b;
    }
    return out;
  }
};

// ------------------------------------------------------------ JSON

TEST(json_roundtrip) {
  Json j = Json::parse(R"({"a": 1.5, "b": [1, 2, 3], "c": {"d": "héllo \"q\""}, "e": true, "f": null} // note)");
  CHECK_NEAR(j["a"].number(), 1.5, 0);
  CHECK(j["b"].size() == 3);
  CHECK(j["c"]["d"].string() == "h\xC3\xA9llo \"q\"");
  CHECK(j["e"].boolean());
  CHECK(j["f"].isNull());
  CHECK(j["missing"]["deep"].isNull());
  Json k = Json::parse(j.dump());
  CHECK(k == j);
  CHECK(Json::parse(j.dump(0)) == j);
  CHECK(Json(0.2f).dump() == "0.2");
  CHECK(Json(3.0).dump() == "3");
  Json bad;
  std::string err;
  CHECK(!Json::tryParse("{\"a\": 1,\n  \"b\": ]", bad, &err));
  CHECK(err.find("2:8") != std::string::npos);
  CHECK(Json::tryParse("[1, 2]", bad) && bad.size() == 2);
  CHECK_THROWS(Json::parse("{\"a\": }"));
  CHECK_THROWS(Json::parse("[1, 2"));
}

// ------------------------------------------------------------ params

TEST(param_curves_and_format) {
  ParamBuilder b;
  Param c = b.add("cutoff").name("Cutoff").range(20, 20000).log().def(2000).unit("Hz");
  Param t = b.add("time").range(0.001, 2).log().def(0.25).unit("s");
  Param w = b.add("wave").choices({"Saw", "Square"});
  ParamArray d = b.addArray("detune", 12).name("Detune {note}").range(-50, 50).unit("ct");
  ParamStore st(b.finish());
  auto& cs = st.spec(c.index);
  CHECK_NEAR(cs.fromNorm(cs.toNorm(2000)), 2000, 1e-6);
  CHECK_NEAR(cs.toNorm(cs.min * std::sqrt(cs.max / cs.min)), 0.5, 1e-9);
  CHECK(cs.format(2000) == "2 kHz");
  CHECK(cs.format(350) == "350 Hz");
  CHECK(st.spec(t.index).format(0.25) == "250 ms");
  CHECK(st.spec(w.index).format(1) == "Square");
  CHECK(d.size() == 12);
  CHECK(st.spec(d[1].index).id == "detune.1");
  CHECK(st.spec(d[1].index).name == "Detune C#");
  double v;
  CHECK(cs.parse("1.5 kHz", v) && std::fabs(v - 1500) < 1e-9);
  st.set(c.index, 1e9);
  CHECK_NEAR(st.get(c.index), 20000, 1e-3);
}

TEST(param_id_rules) {
  ParamBuilder b;
  CHECK_THROWS(b.add("master"));
  CHECK_THROWS(b.add("env1.attack"));
  CHECK_THROWS(b.add("lfo2.rate"));
  CHECK_THROWS(b.add("sk.x"));
  b.add("osc2.level");  // '.' is fine otherwise
  b.add("envelope");    // not env<n>
  b.add("x");
  b.add("x");
  CHECK_THROWS(b.finish());
}

// ------------------------------------------------------------ time

// A synth can read kit parameters and give them its own defaults.
struct SilentVoice : Voice {
  void start(const NoteOn&, const StartInfo&) override {}
  void render(VoiceContext&, Buffer&) override {}
};
struct KitParamSynth : Synth {
  Param sustain, master;
  void defineParams(ParamBuilder& b) override {
    b.add("x").range(0, 1);
    b.kitDefault("env1.attack", 0.08);
    b.kitDefault("master", -6);
  }
  void prepare(const PrepareInfo& info) override {
    sustain = info.param("env1.sustain");
    master = info.param("master");
  }
  std::unique_ptr<Voice> makeVoice() override { return std::make_unique<SilentVoice>(); }
};

TEST(kit_params_reachable_and_defaults_overridable) {
  auto s = std::make_unique<KitParamSynth>();
  auto* synth = s.get();
  Engine eng(std::move(s), testInfo());
  eng.prepare(48000, 256);
  auto& ps = eng.params();
  CHECK(synth->sustain.valid() && ps.spec(synth->sustain.index).id == "env1.sustain");
  CHECK(ps.spec(synth->master.index).id == "master");
  CHECK(std::fabs(ps.spec(ps.find("env1.attack")).def - 0.08) < 1e-9);
  CHECK(std::fabs(ps.get(ps.find("master")) + 6) < 1e-6);
  ParamBuilder b;
  b.add("own").range(0, 1);
  b.kitDefault("own", 0.5);
  CHECK_THROWS(b.finish());   // not a kit parameter
  ParamBuilder b2;
  b2.kitDefault("env9.attack", 0.1);
  CHECK_THROWS(b2.finish());  // no such parameter
}

TEST(divisions) {
  Division d;
  CHECK(Division::parse("1/8T", d) && std::fabs(d.beats - 1.0 / 3.0) < 1e-12);
  CHECK(Division::parse("1/4.", d) && std::fabs(d.beats - 1.5) < 1e-12);
  CHECK(Division::parse("2 bars", d) && d.bar && d.beats == 2);
  CHECK(Division::Eighth.dotted().name() == "1/8.");
  CHECK(Division::Sixteenth.triplet().name() == "1/16T");
  Transport t;
  t.timeSigNum = 3; t.timeSigDen = 4; t.barStart = 3;
  CHECK_NEAR(quantizeUp(3.1, Division::Bar, t), 6, 1e-12);
  CHECK_NEAR(quantizeUp(1.0, Division::Eighth, t), 1.0, 1e-12);
  CHECK_NEAR(quantizeUp(1.01, Division::Eighth, t), 1.5, 1e-12);
}

// ------------------------------------------------------------ engine

static MidiEvent on(int n, float v = 0.8f) { return NoteOn{n, v}; }
static MidiEvent off(int n) { return NoteOff{n}; }

TEST(scheduled_events_land_on_the_beat) {
  Harness h;
  h.synth->scheduleFifth = true;
  // Note at 0.3 beats (7200 samples at 120 bpm) -> next 1/8 is 0.5, +0.5 = beat 1.0.
  h.run(48000, {{7200, on(60)}});
  CHECK(gLog.starts.size() == 2);
  if (gLog.starts.size() == 2) {
    CHECK(gLog.starts[1].note == 67);
    CHECK_NEAR(gLog.starts[1].beat, 1.0, 1.0 / 24000);
  }
}

// A note scheduled exactly on a sample lands on that sample whatever the
// block sizes are (the beat clock's rounding used to move it by one).
TEST(scheduled_events_ignore_block_boundaries) {
  std::vector<long> onsets;
  for (int block : {256, 37, 100, 129, 1000, 96, 128, 160})
  for (bool accumulate : {false, true}) {
    Harness h(block);
    h.ht.playing = true;
    h.ht.bpm = 96;  // 30000 samples per beat
    h.accumulateBeats = accumulate;
    h.synth->scheduleFifth = true;
    h.synth->swallowInput = true;
    // Key at beat 7.3: the fifth is due at beat 8.0 = sample 240000, after
    // enough blocks for the beat clock's rounding to build up.
    auto out = h.run(250000, {{219000, on(60)}}, block);
    long first = -1;
    for (std::size_t i = 0; i < out.size(); ++i)
      if (out[i] != 0.f) { first = static_cast<long>(i); break; }
    onsets.push_back(first);
  }
  for (long o : onsets) CHECK(o == onsets[0]);
  CHECK(onsets[0] >= 240000 && onsets[0] <= 240002);
}

TEST(polyphony_limit_and_stealing) {
  Harness h;
  std::vector<std::pair<long, MidiEvent>> ev;
  for (int i = 0; i < 6; ++i) ev.push_back({i * 100L, on(60 + i)});
  h.run(4800, ev);
  auto st = h.eng->takeStats();
  CHECK(st.activeVoices == 4);
  CHECK(st.steals == 2);
}

TEST(stealing_never_takes_layers_of_the_new_note) {
  Harness h;  // 4 voices
  h.eng->params().set(h.param("unison"), 2);
  h.run(4800, {{0, on(60)}, {1000, on(64)}, {2000, on(67)}});
  auto st = h.eng->takeStats();
  CHECK(st.activeVoices == 4);
  CHECK(st.steals == 2);
  // At the last allocation (second layer of 67), note 60's layers were the
  // ones stolen: held voices are 64, 64 and the first layer of 67.
  auto& held = h.synth->lastHeld;
  CHECK(held.size() == 3);
  CHECK(std::count(held.begin(), held.end(), 60) == 0);
  CHECK(std::count(held.begin(), held.end(), 64) == 2);
  CHECK(std::count(held.begin(), held.end(), 67) == 1);
}

TEST(unison_uses_one_voice_per_layer) {
  Harness h;
  h.eng->params().set(h.param("unison"), 3);
  h.run(4800, {{0, on(60)}});
  CHECK(h.eng->takeStats().activeVoices == 3);
}

TEST(sustain_pedal_holds_notes) {
  Harness h;
  h.eng->params().set(h.param("env1.release"), 0.01);
  MidiEvent ped = CC{64, 1.f}, up = CC{64, 0.f};
  h.run(48000, {{0, ped}, {10, on(60)}, {4800, off(60)}});
  CHECK(h.eng->takeStats().activeVoices == 1);
  h.run(24000, {{h.pos + 10, up}});
  CHECK(h.eng->takeStats().activeVoices == 0);
}

// Active voices once everything scheduled so far has played out.
static int activeNow(Harness& h, long settle = 9600) {
  h.run(settle);
  return h.eng->takeStats().activeVoices;
}

TEST(sostenuto_holds_only_the_notes_it_caught) {
  Harness h;
  h.eng->params().set(h.param("env1.release"), 0.01);
  MidiEvent sos = CC{66, 1.f}, up = CC{66, 0.f};
  h.run(4800, {{0, on(60)}, {100, sos}});       // 60 is down when the pedal goes down
  h.run(4800, {{h.pos + 10, on(64)}});          // 64 comes after it
  h.run(4800, {{h.pos + 10, off(60)}, {h.pos + 20, off(64)}});
  CHECK(activeNow(h) == 1);                     // 60 is held, 64 let go
  h.run(100, {{h.pos + 10, up}});
  CHECK(activeNow(h) == 0);                     // lifting the pedal lets 60 go
  // A pedal pressed with nothing sounding catches nothing.
  h.run(100, {{h.pos + 10, sos}});
  h.run(4800, {{h.pos + 10, on(67)}, {h.pos + 2400, off(67)}});
  CHECK(activeNow(h) == 0);
}

TEST(sostenuto_and_sustain_pedals_work_together) {
  Harness h;
  h.eng->params().set(h.param("env1.release"), 0.01);
  MidiEvent sos = CC{66, 1.f}, sosUp = CC{66, 0.f}, sus = CC{64, 1.f}, susUp = CC{64, 0.f};
  h.run(4800, {{0, on(60)}, {100, sos}, {200, off(60)}});
  CHECK(activeNow(h) == 1);
  // The sustain pedal coming down and up again leaves the caught note alone.
  h.run(100, {{h.pos + 10, sus}});
  h.run(100, {{h.pos + 10, susUp}});
  CHECK(activeNow(h) == 1);
  // Lifting sostenuto under a held sustain pedal hands the note to it.
  h.run(100, {{h.pos + 10, sus}});
  h.run(100, {{h.pos + 10, sosUp}});
  CHECK(activeNow(h) == 1);
  h.run(100, {{h.pos + 10, susUp}});
  CHECK(activeNow(h) == 0);
  // Under sostenuto, a sustained note joins the caught ones too.
  h.run(4800, {{h.pos + 10, sus}, {h.pos + 20, on(62)}, {h.pos + 100, off(62)}});
  h.run(100, {{h.pos + 10, sos}});
  h.run(100, {{h.pos + 10, susUp}});
  CHECK(activeNow(h) == 1);
  h.run(100, {{h.pos + 10, sosUp}});
  CHECK(activeNow(h) == 0);
}

TEST(sostenuto_note_played_again_is_not_stuck) {
  Harness h;
  h.eng->params().set(h.param("env1.release"), 0.01);
  MidiEvent sos = CC{66, 1.f}, up = CC{66, 0.f};
  h.run(4800, {{0, on(60)}, {100, sos}, {200, off(60)}});
  h.run(4800, {{h.pos + 10, on(60)}, {h.pos + 2400, off(60)}});   // the same key again
  CHECK(activeNow(h) == 1);                                       // only the caught one remains
  h.run(100, {{h.pos + 10, up}});
  CHECK(activeNow(h) == 0);
}

// A note-off lost on the way (the keyboard, the OS, the browser) leaves a key
// held. Pressing it again used to start a second voice, and the next note-off
// ended the oldest: the stuck voice went, the new one stuck. A real key can't
// go down twice, so the second press lets the earlier voice go first.
TEST(key_pressed_again_while_held_lets_the_earlier_voice_go) {
  Harness h;
  h.eng->params().set(h.param("env1.release"), 0.01);
  h.run(24000, {{0, on(60)}});                                  // its note-off never arrives
  h.run(24000, {{h.pos + 10, on(60)}, {h.pos + 12000, off(60)}});
  CHECK(activeNow(h) == 0);
  const Json d = h.eng->diagnostics();
  CHECK(d["counts"]["represses"].number() == 1);
  CHECK(d["counts"]["noteOns"].number() == 2);
  CHECK(d["counts"]["noteOffs"].number() == 1);
}

// The same press arriving twice (a keyboard the browser sees as two MIDI
// inputs): one voice, and either note-off ends it.
TEST(doubled_note_on_is_one_voice) {
  Harness h;
  h.eng->params().set(h.param("env1.release"), 0.01);
  h.run(2400, {{0, on(60)}, {96, on(60)}});                     // 2 ms apart
  CHECK(h.eng->takeStats().activeVoices == 1);
  h.run(2400, {{h.pos + 10, off(60)}, {h.pos + 106, off(60)}});
  CHECK(activeNow(h) == 0);
  CHECK(h.eng->diagnostics()["counts"]["doubled"].number() == 1);
}

// Another channel is another key (the kit pairs note-offs by note and
// channel), and a held key under the sustain pedal is up: both still stack.
TEST(other_channel_and_pedal_held_notes_still_stack) {
  Harness h;
  h.eng->params().set(h.param("env1.release"), 0.01);
  MidiEvent ch2 = NoteOn{60, 0.8f, 1}, ch2off = NoteOff{60, 1};
  h.run(4800, {{0, on(60)}, {2400, ch2}});
  CHECK(h.eng->takeStats().activeVoices == 2);
  h.run(4800, {{h.pos + 10, off(60)}, {h.pos + 20, ch2off}});
  CHECK(activeNow(h) == 0);
  MidiEvent ped = CC{64, 1.f}, up = CC{64, 0.f};
  h.run(4800, {{h.pos, ped}, {h.pos + 10, on(62)}, {h.pos + 2400, off(62)}});
  h.run(4800, {{h.pos + 10, on(62)}});                          // played again under the pedal
  CHECK(h.eng->takeStats().activeVoices == 2);
  CHECK(h.eng->diagnostics()["counts"]["represses"].number() == 0);
  h.run(100, {{h.pos + 10, off(62)}, {h.pos + 20, up}});
  CHECK(activeNow(h) == 0);
}

// A synth's own notes (ctx.schedule, a new event through ctx.out) aren't keys:
// the same note as a held key still stacks, never counted as a re-press.
TEST(synth_notes_on_a_held_key_still_stack) {
  Harness h;
  h.synth->scheduleFifth = true;
  h.run(27000, {{0, on(67)}, {100, on(60)}});   // 60 schedules a 67 at beat 1 (24000) to 1.25, over the held 67
  CHECK(h.eng->takeStats().activeVoices == 4);  // 67 and its own fifth, 60, and the scheduled 67
  CHECK(h.eng->diagnostics()["counts"]["represses"].number() == 0);
  CHECK(h.eng->diagnostics()["counts"]["doubled"].number() == 0);
}

// The diagnostics log: events in order, with their times before now, the
// engine's own findings among them; it keeps the newest 512.
TEST(diagnostics_log_keeps_the_newest_events) {
  Harness h;
  h.run(4800, {{0, on(60)}, {2400, off(61)}});                  // 61 was never on
  Json d = h.eng->diagnostics();
  CHECK(d["counts"]["unmatchedOffs"].number() == 1);
  const Json& ev = d["events"];
  CHECK(ev.size() == 3);
  CHECK(std::string(ev[0]["kind"].string()) == "on" && ev[0]["note"].number() == 60 && ev[0]["ch"].number() == 1);
  CHECK(std::string(ev[1]["kind"].string()) == "off" && ev[1]["note"].number() == 61);
  CHECK(std::string(ev[2]["kind"].string()) == "unmatchedOff");
  CHECK_NEAR(ev[0]["t"].number(), -0.1, 1e-3);                  // 4800 samples before the end
  CHECK_NEAR(ev[1]["t"].number(), -0.05, 1e-3);
  std::vector<std::pair<long, MidiEvent>> many;
  for (int i = 0; i < 600; ++i) many.push_back({h.pos + i * 8, MidiEvent(CC{1, (i % 128) / 127.f})});
  h.run(4800, many);
  d = h.eng->diagnostics();
  CHECK(d["events"].size() == 512);
  CHECK(d["counts"]["eventsLogged"].number() == 603);
  double last = -1e9;
  bool ordered = true;
  for (std::size_t i = 0; i < d["events"].size(); ++i) {
    ordered = ordered && d["events"][i]["t"].number() >= last && d["events"][i]["t"].number() <= 0;
    last = d["events"][i]["t"].number();
  }
  CHECK(ordered);
  h.eng->panic();
  h.run(256);
  d = h.eng->diagnostics();
  CHECK(std::string(d["events"][d["events"].size() - 1]["kind"].string()) == "panic");
}

TEST(sostenuto_is_cleared_by_all_notes_off) {
  Harness h;
  h.eng->params().set(h.param("env1.release"), 0.01);
  MidiEvent sos = CC{66, 1.f}, allOff = CC{123, 0.f};
  h.run(4800, {{0, on(60)}, {100, sos}, {200, off(60)}});
  CHECK(activeNow(h) == 1);
  h.run(100, {{h.pos + 10, allOff}});
  CHECK(activeNow(h) == 0);
  // The pedal is up now, so a new note is not held by it.
  h.run(4800, {{h.pos + 10, on(62)}, {h.pos + 2400, off(62)}});
  CHECK(activeNow(h) == 0);
}

// Samples until the output stays below -80 dB (the end of a release).
static long tailLength(const std::vector<float>& out, long from) {
  long last = from;
  for (long i = from; i < static_cast<long>(out.size()); ++i) if (std::fabs(out[static_cast<std::size_t>(i)]) > 1e-4f) last = i;
  return last - from;
}

TEST(release_velocity_scales_the_release) {
  auto tail = [](float amount, float rv) {
    Harness h;
    h.eng->params().set(h.param("env1.release"), 0.2);
    h.eng->params().set(h.param("env1.relVel"), amount);
    MidiEvent up = NoteOff{60, 0, rv};
    auto out = h.run(96000, {{0, on(60)}, {4800, up}});
    return tailLength(out, 4800);
  };
  long plain = tail(0, 1.f), neutral = tail(1, 64.f / 127.f), quick = tail(1, 1.f), slow = tail(1, 0.05f), inverted = tail(-1, 1.f);
  CHECK(std::abs(neutral - plain) < 300);        // velocity 64 changes nothing
  CHECK(quick < plain * 0.4);                     // a quick key-up shortens it…
  CHECK(slow > plain * 2.5);                      // …a gentle one lengthens it
  CHECK(inverted > plain * 2.5);                  // negative amounts turn that round
  // A note-on with velocity 0 (running status) counts as 64.
  Harness h;
  h.eng->params().set(h.param("env1.release"), 0.2);
  h.eng->params().set(h.param("env1.relVel"), 1);
  auto out = h.run(96000, {{0, on(60)}, {4800, on(60, 0.f)}});
  CHECK(std::abs(tailLength(out, 4800) - plain) < 300);
}

TEST(release_velocity_reaches_voices_and_the_matrix) {
  Harness h(256, R"(,"modSlots":4)");
  Json p = Json::parse(R"({"synth":"test","mod":[{"src":"release.vel","dst":"mod","amt":1}]})");
  h.eng->loadPatch(p);
  h.eng->params().set(h.param("env1.release"), 1);
  MidiEvent up = NoteOff{60, 0, 0.75f};
  h.run(4800, {{0, on(60)}});
  CHECK_NEAR(gLog.mods.back().value, 0, 1e-6);    // 0 while the key is down
  h.run(4800, {{h.pos + 10, up}});
  CHECK_NEAR(gLog.mods.back().value, 0.75, 1e-4);
}

TEST(half_pedal_lets_notes_fade_slowly) {
  auto activeAfter = [](float pedal, bool halfPedal, long wait) {
    Harness h;
    h.eng->params().set(h.param("env1.release"), 0.05);
    h.eng->params().set(h.param("sk.halfPedal"), halfPedal ? 1 : 0);
    MidiEvent ped = CC{64, pedal};
    h.run(4800 + wait, {{0, ped}, {10, on(60)}, {4800, off(60)}});
    return h.eng->takeStats().activeVoices;
  };
  CHECK(activeAfter(0.f, true, 4800) == 0);       // pedal up: the 50 ms release
  CHECK(activeAfter(0.5f, true, 4800) == 1);      // half down: still fading after 100 ms…
  CHECK(activeAfter(0.5f, true, 96000) == 0);     // …but gone in 2 s
  CHECK(activeAfter(1.f, true, 96000) == 1);      // fully down holds
  CHECK(activeAfter(0.5f, false, 96000) == 1);    // half pedal off: past half way is down
  // Easing a held pedal to half way lets the held notes fade.
  Harness h;
  h.eng->params().set(h.param("env1.release"), 0.05);
  MidiEvent down = CC{64, 1.f}, half = CC{64, 0.45f}, up = CC{64, 0.f};
  h.run(48000, {{0, down}, {10, on(60)}, {4800, off(60)}});
  CHECK(h.eng->takeStats().activeVoices == 1);
  auto out = h.run(96000, {{h.pos + 10, half}});
  long from = 10;
  long t = tailLength(out, from);
  CHECK(t > 4800 && t < 90000);
  // A key released while the pedal is half down fades too, and lifting the
  // pedal lets it finish at the normal speed.
  h.run(4800, {{h.pos + 10, half}, {h.pos + 20, on(64)}, {h.pos + 2400, off(64)}});
  CHECK(h.eng->takeStats().activeVoices == 1);
  h.run(9600, {{h.pos + 10, up}});
  CHECK(h.eng->takeStats().activeVoices == 0);
}

TEST(midi_controllers_are_mod_sources) {
  Harness h(256, R"(,"modSlots":4)");
  Json p = Json::parse(R"({"synth":"test","mod":[{"src":"cc.11","dst":"mod","amt":1},{"src":"cc.64","dst":"mod","amt":0.25}]})");
  h.eng->loadPatch(p);
  bool hasMw = false, hasCc1 = false;
  for (auto& s : h.eng->modSources()) { hasMw |= s.id == "modwheel"; hasCc1 |= s.id == "cc.1"; }
  CHECK(hasMw && !hasCc1);   // the mod wheel has its own source
  MidiEvent expr = CC{11, 0.5f}, ped = CC{64, 1.f};
  h.run(4800, {{0, on(60)}, {10, expr}});
  CHECK_NEAR(gLog.mods.back().value, 0.5, 1e-4);
  h.run(4800, {{h.pos + 10, ped}});
  CHECK_NEAR(gLog.mods.back().value, 0.75, 1e-4);
}

TEST(mono_and_legato) {
  {
    Harness h;
    h.eng->params().set(h.param("voiceMode"), 2);  // legato
    h.run(24000, {{0, on(60)}, {4800, on(64)}, {9600, off(64)}});
    // 60 starts; 64 is a legato transition; releasing 64 returns to 60 legato.
    CHECK(gLog.starts.size() == 3);
    if (gLog.starts.size() == 3) CHECK(!gLog.starts[0].legato && gLog.starts[1].legato && gLog.starts[2].legato);
    CHECK(h.eng->takeStats().activeVoices == 1);
  }
  {
    Harness h;
    h.eng->params().set(h.param("voiceMode"), 1);  // mono: retriggers
    h.run(24000, {{0, on(60)}, {4800, on(64)}});
    CHECK(gLog.starts.size() == 2);
    if (gLog.starts.size() == 2) CHECK(!gLog.starts[1].legato);
    CHECK(h.eng->takeStats().activeVoices == 1);
  }
}

TEST(tuning_hook_and_custom_state) {
  Harness h;
  Table t;
  t.cents[60] = 50;
  h.synth->table.write(t);
  h.run(4800, {{0, on(60)}});
  CHECK(!gLog.starts.empty());
  if (!gLog.starts.empty()) CHECK_NEAR(gLog.starts[0].pitch, 60.5, 1e-6);
  Json saved = h.eng->savePatch();
  CHECK_NEAR(saved["custom"]["table"]["cents"][60].number(), 50, 1e-6);
  Harness h2;
  CHECK(h2.eng->loadPatch(saved).ok);
  CHECK_NEAR(h2.synth->table.read().cents[60], 50, 1e-6);
  CHECK(h2.eng->savePatch() == saved);
}

TEST(patch_load_migrate_and_warn) {
  Harness h;
  Json p = Json::parse(R"({"synth":"test","patchVersion":1,"params":{"volume":0.25,"bogus":3}})");
  auto r = h.eng->loadPatch(p);
  CHECK(r.ok);
  CHECK_NEAR(h.eng->params().get(h.param("gain")), 0.25, 1e-6);
  CHECK(r.warnings.size() == 1);
  // Saved with the version it's now at, or a later version wouldn't know to migrate it.
  CHECK(h.eng->savePatch()["patchVersion"].number(0) == 2);
  auto bad = h.eng->loadPatch(Json::parse(R"({"synth":"other"})"));
  CHECK(!bad.ok);
}

TEST(patch_category_round_trips) {
  Harness h;
  CHECK(h.eng->loadPatch(Json::parse(R"({"synth":"test","name":"Bells","category":"Keys"})")).ok);
  CHECK(h.eng->patchMeta().category == "Keys");
  Json saved = h.eng->savePatch();
  CHECK(saved["category"].string() == "Keys");
  // No category: none saved, and loading a patch without one clears it.
  CHECK(h.eng->loadPatch(Json::parse(R"({"synth":"test","name":"Plain"})")).ok);
  CHECK(h.eng->patchMeta().category.empty() && !h.eng->savePatch().contains("category"));
}

TEST(transport_jump_flushes_pending) {
  Harness h;
  h.synth->scheduleFifth = true;
  h.ht.playing = true;
  h.run(2400, {{0, on(60)}});  // schedules a note at beat 1.0
  h.pos = 96000;                // host jumps to beat 4
  h.run(48000);
  CHECK(h.synth->jumps == 1);
  CHECK(gLog.starts.size() == 1);  // the scheduled fifth never played
}

TEST(block_size_does_not_change_output) {
  auto render = [](int block) {
    Harness h(block);
    return h.run(24000, {{100, on(60)}, {5000, on(67)}, {12000, off(60)}}, block);
  };
  auto a = render(256), b = render(7), c = render(1000);
  double worst = 0;
  for (std::size_t i = 0; i < a.size(); ++i) worst = std::max({worst, static_cast<double>(std::fabs(a[i] - b[i])), static_cast<double>(std::fabs(a[i] - c[i]))});
  CHECK(worst < 1e-5);
}

TEST(synth_json_validation) {
  CHECK_THROWS(SynthInfo::fromJson(Json::parse(R"({"name":"x"})")));
  CHECK_THROWS(SynthInfo::fromJson(Json::parse(R"({"id":"x","pluginCode":"toolong"})")));
  CHECK_THROWS(SynthInfo::fromJson(Json::parse(R"({"id":"x","features":{"voiceModes":["chord"]}})")));
  CHECK_THROWS(SynthInfo::fromJson(Json::parse(R"({"id":"x","categories":["Keys","Keys"]})")));
  CHECK_THROWS(SynthInfo::fromJson(Json::parse(R"({"id":"x","categories":[""]})")));
  auto i = SynthInfo::fromJson(Json::parse(R"({"id":"x"})"));
  CHECK(i.features.voices == 8 && i.features.ampEnv && i.categories.empty());
  auto c = SynthInfo::fromJson(Json::parse(R"({"id":"x","categories":["Pads","Bass"]})"));
  CHECK(c.categories.size() == 2 && c.categories[0] == "Pads" && c.categories[1] == "Bass");
}


// ------------------------------------------------------------ modulation

static const char* kMod = R"(,"standardLfos":2,"modSlots":8,"shapes":2)";

// Value of ctx.get(mod) logged nearest to a beat (first voice only).
static float modAt(Beats b, int key = -1) {
  float v = NAN;
  double best = 1e9;
  for (auto& m : gLog.mods)
    if ((key < 0 || m.key == key) && std::fabs(m.beat - b) < best) { best = std::fabs(m.beat - b); v = m.value; }
  return v;
}

static void loadMod(Harness& h, const char* json) {
  Json p = h.eng->savePatch();
  Json extra = Json::parse(json);
  for (auto& m : extra.members()) p[m.first] = m.second;
  auto r = h.eng->loadPatch(p);
  CHECK(r.ok);
  for (auto& w : r.warnings) std::printf("    warning: %s\n", w.c_str());
}

TEST(matrix_routes_and_via) {
  Harness h(256, kMod);
  loadMod(h, R"({"mod":[{"src":"const","dst":"mod","amt":0.25},{"src":"const","dst":"mod","amt":0.5,"via":"modwheel"}]})");
  MidiEvent mw = CC{1, 0.5f};
  h.run(4800, {{0, on(60)}});
  CHECK_NEAR(gLog.mods.back().value, 0.25, 1e-4);
  h.run(4800, {{h.pos, mw}});
  CHECK_NEAR(gLog.mods.back().value, 0.5, 1e-4);  // 0.25 + 0.5 * 0.5
  // Meters report the modulated value for the sounding voice.
  std::vector<float> src(h.eng->modSources().size()), par(static_cast<std::size_t>(h.eng->params().size())), sh(4);
  h.eng->readModMeters(src.data(), par.data(), sh.data());
  CHECK_NEAR(par[static_cast<std::size_t>(h.param("mod"))], 0.5, 1e-4);
  CHECK(std::isnan(par[static_cast<std::size_t>(h.param("gain"))]));
}

TEST(synced_lfo_is_locked_to_the_beat) {
  Harness h(256, kMod);
  auto& ps = h.eng->params();
  ps.set(h.param("lfo1.shape"), 4);     // square
  ps.set(h.param("lfo1.sync"), 1);
  ps.set(h.param("lfo1.division"), 6);  // 1/4
  loadMod(h, R"({"mod":[{"src":"lfo1","dst":"mod","amt":0.5}]})");
  ps.set(h.param("mod"), 0.5);
  // Start the note off the beat: a global synced LFO doesn't care.
  h.run(96000, {{3000, on(60)}});
  CHECK_NEAR(modAt(1.2), 1.0, 1e-3);   // first half of each beat: +1
  CHECK_NEAR(modAt(1.7), 0.0, 1e-3);   // second half: -1
  CHECK_NEAR(modAt(3.25), 1.0, 1e-3);
}

TEST(lfo_and_shape_params_are_mod_destinations) {
  // Depth: a constant -1 route pulls LFO 1's depth to 0, silencing its route to "mod".
  {
    Harness h(256, kMod);
    auto& ps = h.eng->params();
    ps.set(h.param("lfo1.shape"), 4);     // square
    ps.set(h.param("lfo1.sync"), 1);
    ps.set(h.param("lfo1.division"), 6);
    ps.set(h.param("mod"), 0.5);
    loadMod(h, R"({"mod":[{"src":"lfo1","dst":"mod","amt":0.5},{"src":"const","dst":"lfo1.depth","amt":-1}]})");
    h.run(96000, {{3000, on(60)}});
    CHECK_NEAR(modAt(1.2), 0.5, 1e-3);   // no LFO contribution left
    CHECK_NEAR(modAt(1.7), 0.5, 1e-3);
  }
  // Depth, global mode, driven by modwheel (a different source type).
  {
    Harness h(256, kMod);
    auto& ps = h.eng->params();
    ps.set(h.param("lfo1.shape"), 4);
    ps.set(h.param("lfo1.sync"), 1);
    ps.set(h.param("lfo1.division"), 6);
    ps.set(h.param("lfo1.depth"), 0);
    ps.set(h.param("mod"), 0.5);
    loadMod(h, R"({"mod":[{"src":"lfo1","dst":"mod","amt":0.5},{"src":"modwheel","dst":"lfo1.depth","amt":1}]})");
    MidiEvent mw = CC{1, 1.0f};
    h.run(96000, {{0, on(60)}, {1, mw}});
    CHECK_NEAR(modAt(1.2), 1.0, 1e-3);   // depth opened to 1
  }
  // Rate: a constant route speeds up a free-running per-voice LFO.
  {
    Harness h(256, kMod);
    auto& ps = h.eng->params();
    ps.set(h.param("lfo1.shape"), 4);
    ps.set(h.param("lfo1.mode"), 1);
    ps.set(h.param("lfo1.rate"), 1);
    loadMod(h, R"({"mod":[{"src":"lfo1","dst":"mod","amt":1}]})");
    h.run(96000, {{0, on(60)}});
    float slow = modAt(1.2);             // 1 Hz: second beat is still the negative half -> clamped to 0
    CHECK_NEAR(slow, 0.0, 1e-3);
  }
  {
    Harness h(256, kMod);
    auto& ps = h.eng->params();
    ps.set(h.param("lfo1.shape"), 4);
    ps.set(h.param("lfo1.mode"), 1);
    ps.set(h.param("lfo1.rate"), 1);
    loadMod(h, R"({"mod":[{"src":"lfo1","dst":"mod","amt":1},{"src":"const","dst":"lfo1.rate","amt":0.5}]})");
    h.run(96000, {{0, on(60)}});
    // Two seconds of a square wave: two flips a cycle, at half the knob's travel above 1 Hz.
    const auto& sp = ps.spec(h.param("lfo1.rate"));
    const double hz = sp.fromNorm(std::min(1.0, sp.toNorm(1) + 0.5));
    int flips = 0;
    for (std::size_t i = 1; i < gLog.mods.size(); ++i) flips += (gLog.mods[i].value > 0.5f) != (gLog.mods[i - 1].value > 0.5f);
    CHECK(hz > 5);
    CHECK_NEAR(flips, 4 * hz, 2);
  }
  // Shape depth: pulled to 0 by a constant route.
  {
    Harness h(256, kMod);
    auto& ps = h.eng->params();
    ps.set(h.param("shape1.trigger"), 4);  // Free
    ps.set(h.param("shape1.loop"), 1);
    ps.set(h.param("mod"), 0.5);
    loadMod(h, R"({"mod":[{"src":"shape1","dst":"mod","amt":1},{"src":"const","dst":"shape1.depth","amt":-1}]})");
    h.run(48000, {{0, on(60)}});
    CHECK_NEAR(modAt(1.0), 0.5, 1e-3);
  }
}

TEST(per_voice_sources_drive_lfo_depth) {
  // Shape 1 (Note-triggered, so per voice; a flat curve at 1) pulls LFO 1's
  // Depth to 0, in both LFO modes. Before: a Global LFO ignored per-voice
  // sources, and a Per Voice LFO read the later shape as 0.
  auto swing = [&](int mode, bool routed) {
    Harness h(256, kMod);
    auto& ps = h.eng->params();
    ps.set(h.param("lfo1.shape"), 4);     // square
    ps.set(h.param("lfo1.sync"), 1);
    ps.set(h.param("lfo1.division"), 6);
    ps.set(h.param("lfo1.mode"), mode);
    ps.set(h.param("mod"), 0.5);
    std::string m = R"({"shapes":[{"curves":[{"points":[[0,1,0,0],[1,1,0,0]]}]}],"mod":[{"src":"lfo1","dst":"mod","amt":0.5})";
    if (routed) m += R"(,{"src":"shape1","dst":"lfo1.depth","amt":-1})";
    m += "]}";
    loadMod(h, m.c_str());
    h.run(96000, {{0, on(60)}});
    float lo = 1e9f, hi = -1e9f;
    for (double b = 0.5; b < 3.5; b += 0.05) { float v = modAt(b); lo = std::min(lo, v); hi = std::max(hi, v); }
    return hi - lo;
  };
  for (int mode : {0, 1}) {
    CHECK(swing(mode, false) > 0.4f);     // the LFO moves "mod"
    CHECK(swing(mode, true) < 1e-3f);     // Depth 0 from the shape: it doesn't
  }
  // Velocity on a Global LFO's Depth: one shared wave, a depth per note.
  {
    Harness h(256, kMod);
    auto& ps = h.eng->params();
    ps.set(h.param("lfo1.shape"), 4);
    ps.set(h.param("lfo1.sync"), 1);
    ps.set(h.param("lfo1.division"), 6);
    ps.set(h.param("lfo1.depth"), 0);
    ps.set(h.param("mod"), 0.5);
    loadMod(h, R"({"mod":[{"src":"lfo1","dst":"mod","amt":0.5},{"src":"velocity","dst":"lfo1.depth","amt":1}]})");
    h.run(96000, {{0, on(60, 1.0f)}, {0, on(64, 0.5f)}});
    for (double b : {1.1, 1.6, 2.1}) {
      float a = modAt(b, 60) - 0.5f, c = modAt(b, 64) - 0.5f;
      CHECK(std::fabs(a) > 0.2f);
      CHECK_NEAR(c, a * 0.5f, 0.02f);     // same phase, half the depth
    }
  }
}

TEST(per_voice_lfo_and_fade) {
  Harness h(256, kMod);
  auto& ps = h.eng->params();
  ps.set(h.param("lfo1.shape"), 4);
  ps.set(h.param("lfo1.mode"), 1);      // per voice: restarts with each note
  ps.set(h.param("lfo1.rate"), 1);      // 1 Hz = 1 cycle per 2 beats at 120 bpm
  ps.set(h.param("lfo1.fade"), 1);      // fades in over a second
  loadMod(h, R"({"mod":[{"src":"lfo1","dst":"mod","amt":1}]})");
  h.run(96000, {{12000, on(60)}});       // note at beat 0.5
  // 1 Hz square from the note (beat 0.5): +1 for beats 0.5–1.5, -1 for 1.5–2.5, …
  CHECK(modAt(0.6) < 0.1);               // just started: faded right down
  CHECK_NEAR(modAt(1.45), 0.475, 0.03);  // 0.475 s in: fade at 47.5%
  CHECK_NEAR(modAt(2.4), 0.0, 1e-3);     // negative half (clamped at 0)
  CHECK_NEAR(modAt(2.75), 1.0, 1e-3);    // positive again, fully faded in
}

TEST(note_shape_quantised_start_and_ramp) {
  Harness h(256, kMod);
  auto& ps = h.eng->params();
  ps.set(h.param("shape1.length"), 7);   // 1/4 = one beat
  ps.set(h.param("shape1.start"), 3);    // wait for the next beat
  loadMod(h, R"({"mod":[{"src":"shape1","dst":"mod","amt":1}],
                 "shapes":[{"curves":[{"points":[[0,0,0,0],[1,1,0,0]]}]}]})");
  h.run(96000, {{6000, on(60)}});        // note at beat 0.25
  CHECK_NEAR(modAt(0.6), 0.0, 1e-3);     // waiting for beat 1
  CHECK_NEAR(modAt(1.5), 0.5, 0.02);     // half way through the ramp
  CHECK_NEAR(modAt(3.0), 1.0, 1e-3);     // "once": holds the end
}

TEST(shape_release_segment) {
  Harness h(256, kMod);
  auto& ps = h.eng->params();
  ps.set(h.param("shape1.length"), 7);   // one beat
  ps.set(h.param("shape1.loop"), 4);     // release
  ps.set(h.param("env1.release"), 2);    // keep the voice alive after key up
  loadMod(h, R"({"mod":[{"src":"shape1","dst":"mod","amt":1}],
                 "shapes":[{"curves":[{"points":[[0,0,0,0],[0.5,1,0,0],[1,0,0,0]],"release":0.5}]}]})");
  h.run(72000, {{0, on(60)}, {48000, off(60)}});  // key up at beat 2
  CHECK_NEAR(modAt(1.5), 1.0, 1e-3);      // holding at the release point
  CHECK_NEAR(modAt(2.25), 0.5, 0.03);     // released: half way down the tail
  CHECK_NEAR(modAt(2.9), 0.0, 1e-3);
}

TEST(shape_ping_pong) {
  Harness h(256, kMod);
  auto& ps = h.eng->params();
  ps.set(h.param("shape1.length"), 7);   // one beat
  ps.set(h.param("shape1.loop"), 3);     // ping-pong
  loadMod(h, R"({"mod":[{"src":"shape1","dst":"mod","amt":1}],
                 "shapes":[{"curves":[{"points":[[0,0,0,0],[1,1,0,0]]}]}]})");
  h.run(96000, {{0, on(60)}});
  CHECK_NEAR(modAt(0.25), 0.25, 0.02);   // up
  CHECK_NEAR(modAt(1.25), 0.75, 0.02);   // and back down
  CHECK_NEAR(modAt(1.75), 0.25, 0.02);
  CHECK_NEAR(modAt(2.25), 0.25, 0.02);   // up again
  CHECK_NEAR(modAt(3.25), 0.75, 0.02);
}

TEST(shape_curves_with_handles) {
  Harness h(256, kMod);
  auto& ps = h.eng->params();
  ps.set(h.param("shape1.length"), 7);  // one beat
  // S-curve: flat handles a third of the way in from each end. x(t) = t here,
  // so y(0.25) = 3(0.75)(0.25^2) + 0.25^3 = 0.15625.
  loadMod(h, R"({"mod":[{"src":"shape1","dst":"mod","amt":1}],
                 "shapes":[{"curves":[{"points":[[0,0,0,0, 0.3333333,0,0,0,0],[1,1,0,0, 0,0,-0.3333333,0,0]]}]}]})");
  h.run(48000, {{0, on(60)}});
  CHECK_NEAR(modAt(0.25), 0.15625, 0.01);
  CHECK_NEAR(modAt(0.5), 0.5, 0.01);
  CHECK_NEAR(modAt(0.75), 0.84375, 0.01);
  // Handles are kept through save and load.
  Json saved = h.eng->savePatch();
  CHECK(saved["shapes"][0]["curves"][0]["points"][0].size() == 9);
  Harness h2(256, kMod);
  CHECK(h2.eng->loadPatch(saved).ok);
  CHECK(h2.eng->savePatch() == saved);
  // A handle reaching past half the segment is limited, so the curve can't
  // bend back in time: still increasing everywhere.
  Harness h3(256, kMod);
  h3.eng->params().set(h3.param("shape1.length"), 7);
  loadMod(h3, R"({"mod":[{"src":"shape1","dst":"mod","amt":1}],
                  "shapes":[{"curves":[{"points":[[0,0,0,0, 0.9,0.5,0,0,1],[1,1,0,0, 0,0,-0.9,-0.5,1]]}]}]})");
  h3.run(24000, {{0, on(60)}});
  float last = -1;
  bool monotonic = true;
  for (auto& m : gLog.mods) { if (m.value < last - 1e-4f) monotonic = false; last = m.value; }
  CHECK(monotonic);
}

TEST(bar_shape_follows_the_bar) {
  Harness h(256, kMod);
  h.ht.timeSigNum = 3;
  auto& ps = h.eng->params();
  ps.set(h.param("shape1.trigger"), 2);  // bar
  ps.set(h.param("shape1.length"), 4);   // 1 bar
  loadMod(h, R"({"mod":[{"src":"shape1","dst":"mod","amt":1}],
                 "shapes":[{"curves":[{"points":[[0,0,0,0],[1,1,0,0]]}]}]})");
  h.run(192000, {{100, on(60)}});        // 4 s = 8 beats = bars of 3
  CHECK_NEAR(modAt(1.5), 0.5, 0.02);
  CHECK_NEAR(modAt(4.5), 0.5, 0.02);     // second bar starts at beat 3
  CHECK_NEAR(modAt(6.3), 0.1, 0.02);
}

TEST(custom_source_from_the_voice) {
  Harness h(256, kMod);
  loadMod(h, R"({"mod":[{"src":"test.src","dst":"mod","amt":1}]})");
  h.synth->setCustomTo = 0.4f;
  h.run(4800, {{0, on(60)}});
  CHECK_NEAR(gLog.mods.back().value, 0.4, 1e-4);
}

TEST(pitch_and_level_destinations) {
  Harness h(256, kMod);
  loadMod(h, R"({"mod":[{"src":"const","dst":"sk.pitch","amt":0.25}]})");
  h.run(2400, {{0, on(60)}});
  CHECK_NEAR(gLog.mods.back().pitch, 66.0, 1e-3);  // +0.25 of ±12 st = +6
  Harness q(256, kMod);
  loadMod(q, R"({"mod":[{"src":"const","dst":"sk.level","amt":-1}]})");
  auto out = q.run(9600, {{0, on(60)}});
  float peak = 0;
  for (float x : out) peak = std::max(peak, std::fabs(x));
  CHECK(peak < 1e-6);  // voice level pulled to zero
}

// 0.5 s of the notes given, all at full velocity: each side's RMS over the last
// half, and the left's (or right's) upward zero crossings there.
struct Sides { double l = 0, r = 0; int crossings = 0; };
static Sides sidesOf(Harness& h, std::initializer_list<int> notes) {
  std::vector<MidiEvent> ev;
  for (int n : notes) ev.push_back(on(n, 1.f));
  Sides s;
  float l[256], r[256], last = 0;
  const int blocks = 96;
  for (int b = 0; b < blocks; ++b) {
    float* o[2] = {l, r};
    h.eng->process(o, 2, 256, ev.data(), static_cast<int>(ev.size()), h.ht);
    ev.clear();
    if (b < blocks / 2) continue;
    for (int i = 0; i < 256; ++i) {
      s.l += static_cast<double>(l[i]) * l[i];
      s.r += static_cast<double>(r[i]) * r[i];
      if (last <= 0 && l[i] + r[i] > 0) ++s.crossings;
      last = l[i] + r[i];
    }
  }
  s.l = std::sqrt(s.l / (blocks / 2 * 256));
  s.r = std::sqrt(s.r / (blocks / 2 * 256));
  return s;
}

TEST(pan_destination) {
  auto play = [](const char* mod, std::initializer_list<int> notes, double knob = 0) {
    Harness h(256, kMod);
    loadMod(h, (std::string(R"({"params":{"sk.pan":)") + std::to_string(knob) + R"(},"mod":[)" + mod + "]}").c_str());
    return sidesOf(h, notes);
  };
  const Sides c = play("", {60});
  CHECK(c.l > 0.05);
  CHECK_NEAR(c.l, c.r, 1e-6);
  // Shared by all voices: at the output.
  Sides s = play(R"({"src":"const","dst":"sk.pan","amt":0.5})", {60});
  CHECK(s.l < 1e-6);
  CHECK_NEAR(s.r, c.r, 1e-5);
  // Per voice: each key has its own place, with others sounding too.
  const char* key = R"({"src":"key","dst":"sk.pan","amt":1})";
  const Sides lo = play(key, {30}), hi = play(key, {90}), both = play(key, {30, 90});
  CHECK(lo.l > 0.05 && lo.r < 1e-6);
  CHECK(hi.r > 0.05 && hi.l < 1e-6);
  CHECK_NEAR(both.l, lo.l, 1e-5);
  CHECK_NEAR(both.r, hi.r, 1e-5);
  // From a knob that's off centre: the voice lands where knob + route say.
  s = play(R"({"src":"velocity","dst":"sk.pan","amt":-0.25})", {60}, 0.5);
  CHECK_NEAR(s.l, c.l, 1e-4);
  CHECK_NEAR(s.r, c.r, 1e-4);
  // A shared and a per-voice route together.
  s = play(R"({"src":"const","dst":"sk.pan","amt":0.25},{"src":"velocity","dst":"sk.pan","amt":-0.25})", {60});
  CHECK_NEAR(s.l, c.l, 1e-4);
  CHECK_NEAR(s.r, c.r, 1e-4);
}

TEST(tune_destination) {
  auto crossings = [](const char* mod, int note) {
    Harness h(256, kMod);
    loadMod(h, (std::string(R"({"mod":[)") + mod + "]}").c_str());
    return sidesOf(h, {note}).crossings;   // in 0.256 s
  };
  const double sec = 48 * 256 / 48000.0;
  CHECK_NEAR(crossings("", 93), 1760 * sec, 1.5);
  CHECK_NEAR(crossings(R"({"src":"const","dst":"sk.a4","amt":0.5})", 93), 1920 * sec, 1.5);      // A4 = 480
  CHECK_NEAR(crossings(R"({"src":"velocity","dst":"sk.a4","amt":-0.25})", 93), 1680 * sec, 1.5);  // per voice: 420
}

TEST(mod_patch_round_trip_and_warnings) {
  Harness h(256, kMod);
  Json p = h.eng->savePatch();
  p["mod"] = Json::parse(R"([{"src":"lfo2","dst":"mod","amt":-0.3,"via":"velocity"},{"src":"nope","dst":"mod","amt":1},{"src":"lfo1","dst":"gain","amt":1}])");
  p["shapes"] = Json::parse(R"([{"curves":[{"points":[[0.2,0.5,0.3,1],[0.8,1,0,0]],"release":0.4}]}])");
  auto r = h.eng->loadPatch(p);
  CHECK(r.ok);
  CHECK(r.warnings.size() == 2);  // unknown source; gain isn't modulatable
  Json saved = h.eng->savePatch();
  CHECK(saved["mod"].size() == 1);
  CHECK(saved["mod"][0]["via"].string() == "velocity");
  // Curves are completed to span 0…1.
  CHECK(saved["shapes"][0]["curves"][0]["points"].size() == 4);
  Harness h2(256, kMod);
  CHECK(h2.eng->loadPatch(saved).ok);
  CHECK(h2.eng->savePatch() == saved);
}

TEST(manual_trigger_from_events) {
  // Covered via the event stage: trigger restarts a shape for held voices.
  Harness h(256, kMod);
  auto& ps = h.eng->params();
  ps.set(h.param("shape1.trigger"), 5);  // manual
  ps.set(h.param("shape1.length"), 7);
  loadMod(h, R"({"mod":[{"src":"shape1","dst":"mod","amt":1}],
                 "shapes":[{"curves":[{"points":[[0,0,0,0],[1,1,0,0]]}]}]})");
  h.synth->triggerShapeOnNote = true;
  h.run(48000, {{0, on(60)}});
  CHECK_NEAR(modAt(1.5, 60), 0.0, 1e-3);     // nothing has triggered it yet
  h.run(48000, {{h.pos, on(72)}});           // key 72 triggers it (beat 2) for held voices
  CHECK_NEAR(modAt(2.5, 60), 0.5, 0.03);
}

TEST(first_note_shape_and_key_range) {
  Harness h(256, kMod);
  auto& ps = h.eng->params();
  ps.set(h.param("shape1.trigger"), 1);  // first note of a phrase
  ps.set(h.param("shape1.length"), 7);
  ps.set(h.param("shape2.length"), 7);
  ps.set(h.param("shape2.keyLow"), 64);  // shape 2 ignores keys below E4
  loadMod(h, R"({"mod":[{"src":"shape1","dst":"mod","amt":0.5},{"src":"shape2","dst":"mod","amt":0.5}],
                 "shapes":[{"curves":[{"points":[[0,0,0,0],[1,1,0,0]]}]},{"curves":[{"points":[[0,1,0,1],[1,1,0,0]]}]}]})");
  // 60 starts the phrase at beat 0; 64 joins at beat 0.5 without restarting shape 1.
  h.run(48000, {{0, on(60)}, {12000, on(64)}});
  CHECK_NEAR(modAt(0.75, 60), 0.375, 0.02);  // shape1 at 0.75, shape2 inactive for key 60
  CHECK_NEAR(modAt(0.75, 64), 0.875, 0.02);  // same shape1, plus shape2 (1.0 × 0.5) for key 64
}

// ------------------------------------------------------------ messages

struct MsgVoice : Voice {
  void start(const NoteOn&, const StartInfo&) override {}
  void render(VoiceContext&, Buffer&) override {}
};
struct MsgSynth : Synth {
  MessageId ping, pong;
  std::vector<std::pair<float, int>> seen;   // (value, count) per message seen
  int blocks = 0;
  void defineParams(ParamBuilder&) override {}
  void defineMessages(MessageBuilder& b) override { ping = b.add("ping"); pong = b.add("pong"); }
  std::unique_ptr<Voice> makeVoice() override { return std::make_unique<MsgVoice>(); }
  void prepare(const PrepareInfo&) override { seen.reserve(1024); }
  void processEvents(EventContext& ctx) override {
    ++blocks;
    for (auto& m : ctx.messages())
      if (m.is(ping)) { seen.push_back({m[1], m.count}); ctx.post(pong, {m[0] * 2}); }
  }
};

TEST(messages_round_trip) {
  auto s = std::make_unique<MsgSynth>();
  MsgSynth* syn = s.get();
  Engine eng(std::move(s), testInfo());
  eng.prepare(48000, 128);
  CHECK(eng.messageIds().size() == 2 && eng.messageIndex("pong") == 1 && eng.messageIndex("nope") == -1);
  std::vector<float> l(128), r(128);
  float* outs[2] = {l.data(), r.data()};
  HostTransport ht;
  const float v[3] = {1.5f, 7, 9};
  CHECK(eng.sendMessage(0, v, 3));
  CHECK(!eng.sendMessage(5, v, 1));            // unknown index
  eng.process(outs, 2, 128, nullptr, 0, ht);
  eng.process(outs, 2, 128, nullptr, 0, ht);   // seen once, not again
  CHECK(syn->seen.size() == 1 && syn->seen[0].first == 7 && syn->seen[0].second == 3);
  Message m;
  CHECK(eng.takeMessage(m) && m.is(syn->pong) && m.count == 1 && m[0] == 3.f);
  CHECK(!eng.takeMessage(m));
  // Order is kept, and a full queue refuses (and counts) instead of growing.
  for (int i = 0; i < 300; ++i) { const float x = static_cast<float>(i); eng.sendMessage(0, &x, 1); }
  CHECK(eng.takeStats().droppedMessages == 300 - 255);
  syn->seen.clear();
  eng.process(outs, 2, 128, nullptr, 0, ht);
  CHECK(syn->seen.size() == 255);
  // ... and the synth's 255 answers came back in order.
  int n = 0;
  bool ordered = true;
  while (eng.takeMessage(m)) { ordered &= m[0] == static_cast<float>(n * 2); ++n; }
  CHECK(n == 255 && ordered);
}

TEST(messages_ids_are_checked) {
  struct Bad : MsgSynth {
    void defineMessages(MessageBuilder& b) override { b.add("ok"); b.add("ok"); }
  };
  CHECK_THROWS(Engine(std::make_unique<Bad>(), testInfo()));
  struct Bad2 : MsgSynth {
    void defineMessages(MessageBuilder& b) override { b.add("has space"); }
  };
  CHECK_THROWS(Engine(std::make_unique<Bad2>(), testInfo()));
}

// A synth's own findings in its diagnostics report (ctx.diag, API.md §10a).
struct DiagSynth : MsgSynth {
  DiagId noKey, stray;
  int globals = 0;
  void defineMessages(MessageBuilder& b) override {
    MsgSynth::defineMessages(b);
    noKey = b.diag("bow.noKey");
    stray = b.diag("keys.stray");
  }
  void processEvents(EventContext& ctx) override {
    for (auto& e : ctx.in())
      if (e.isNoteOn()) ctx.diag(noKey, e.note, 2.5f, e.channel);   // a value outside 0…1, kept whole
  }
  void processGlobal(GlobalContext& ctx, Buffer&) override {
    if (++globals == 3) ctx.diag(stray, 61, -3.25f);
  }
};

TEST(synth_diagnostics_findings) {
  Engine eng(std::make_unique<DiagSynth>(), testInfo());
  eng.prepare(48000, 128);
  std::vector<float> l(128), r(128);
  float* outs[2] = {l.data(), r.data()};
  HostTransport ht;
  MidiEvent ev[2] = {NoteOn{60, 0.8f, 2}, NoteOn{64, 0.8f, 0}};
  ev[1].sample = 50;
  eng.process(outs, 2, 128, ev, 2, ht);
  for (int i = 0; i < 4; ++i) eng.process(outs, 2, 128, nullptr, 0, ht);
  Json d = eng.diagnostics();
  CHECK(d["counts"]["synth"]["bow.noKey"].number(0) == 2 && d["counts"]["synth"]["keys.stray"].number(0) == 1);
  int found = 0;
  for (const auto& e : d["events"].items()) {
    if (e["kind"].string() == "bow.noKey" && e["note"].number() == 60) { ++found; CHECK(e["ch"].number() == 3 && e["value"].number() == 2.5); }
    if (e["kind"].string() == "keys.stray") { ++found; CHECK(e["note"].number() == 61 && e["value"].number() == -3.25); }
  }
  CHECK(found == 2);
  // In order with the events: the finding about key 60 comes after the key.
  std::vector<std::string> kinds;
  for (const auto& e : d["events"].items()) kinds.push_back(e["kind"].string());
  CHECK(kinds.size() == 5 && kinds[0] == "on" && kinds[1] == "on");
  // A synth without findings has no "synth" counts.
  Engine plain(std::make_unique<MsgSynth>(), testInfo());
  plain.prepare(48000, 128);
  CHECK(!plain.diagnostics()["counts"].contains("synth"));
}

TEST(synth_diagnostics_names_are_checked) {
  struct Kit : MsgSynth { void defineMessages(MessageBuilder& b) override { b.diag("repress"); } };
  CHECK_THROWS(Engine(std::make_unique<Kit>(), testInfo()));
  struct Twice : MsgSynth { void defineMessages(MessageBuilder& b) override { b.diag("a.b"); b.diag("a.b"); } };
  CHECK_THROWS(Engine(std::make_unique<Twice>(), testInfo()));
  struct Spaced : MsgSynth { void defineMessages(MessageBuilder& b) override { b.diag("no key"); } };
  CHECK_THROWS(Engine(std::make_unique<Spaced>(), testInfo()));
  struct Many : MsgSynth {
    void defineMessages(MessageBuilder& b) override { for (int i = 0; i <= MessageBuilder::kMaxDiags; ++i) b.diag("d" + std::to_string(i)); }
  };
  CHECK_THROWS(Engine(std::make_unique<Many>(), testInfo()));
  // A finding may share a message's name: they're different things.
  struct Shared : MsgSynth { void defineMessages(MessageBuilder& b) override { MsgSynth::defineMessages(b); b.diag("ping"); } };
  Engine ok(std::make_unique<Shared>(), testInfo());
  CHECK(ok.messageIds().size() == 2);
}

// ------------------------------------------------------------ the DAW's stand-ins

struct CtlSynth : Synth {
  Param swell, vol, step;
  std::vector<int> ccSeen;   // CC numbers processEvents saw
  bool moveOnCC7 = false;
  void defineParams(ParamBuilder& b) override {
    swell = b.add("swell").range(0, 100).def(0).cc(11).cc(4);
    vol = b.add("vol").range(0, 150).def(100).cc(7, 0, 100);
    step = b.add("step").range(0, 4).integer().def(0);
  }
  std::unique_ptr<Voice> makeVoice() override { return std::make_unique<MsgVoice>(); }
  void prepare(const PrepareInfo&) override { ccSeen.reserve(64); }
  void processEvents(EventContext& ctx) override {
    for (auto& e : ctx.in()) {
      if (e.type == MidiEvent::Type::CC) {
        ccSeen.push_back(e.cc);
        if (moveOnCC7 && e.cc == 7) ctx.setParam(step, 3);
      }
      ctx.out(e);
    }
  }
};

static MidiEvent ccEvent(int n, float v) { MidiEvent e = CC{n, v, 0}; e.sample = 0; return e; }

TEST(controllers_move_parameters) {
  auto s = std::make_unique<CtlSynth>();
  CtlSynth* syn = s.get();
  Engine eng(std::move(s), testInfo());
  eng.prepare(48000, 128);
  std::vector<float> l(128), r(128);
  float* outs[2] = {l.data(), r.data()};
  HostTransport ht;
  const MidiEvent evs[2] = {ccEvent(11, 1.f), ccEvent(7, 0.5f)};
  eng.process(outs, 2, 128, evs, 2, ht);
  CHECK_NEAR(eng.params().get(syn->swell.index), 100, 1e-3);   // the whole range
  CHECK_NEAR(eng.params().get(syn->vol.index), 50, 1e-3);      // cc(7, 0, 100): half way is 50, not 75
  CHECK(syn->ccSeen.size() == 2);                              // the synth still sees them
  int i = -1, n = 0;
  bool sawSwell = false, sawVol = false;
  while (eng.takeParamChange(i)) { ++n; sawSwell |= i == syn->swell.index; sawVol |= i == syn->vol.index; }
  CHECK(n == 2 && sawSwell && sawVol);
  // A second controller on the same parameter, and nothing queued when nothing moves.
  const MidiEvent cc4 = ccEvent(4, 0.f);
  eng.process(outs, 2, 128, &cc4, 1, ht);
  CHECK_NEAR(eng.params().get(syn->swell.index), 0, 1e-3);
  eng.process(outs, 2, 128, &cc4, 1, ht);
  n = 0;
  while (eng.takeParamChange(i)) ++n;
  CHECK(n == 1);
  // ctx.setParam: a synth's own mapping, in effect at once and queued the same way.
  syn->moveOnCC7 = true;
  const MidiEvent cc7 = ccEvent(7, 1.f);
  eng.process(outs, 2, 128, &cc7, 1, ht);
  CHECK_NEAR(eng.params().get(syn->step.index), 3, 1e-6);
  bool sawStep = false;
  while (eng.takeParamChange(i)) sawStep |= i == syn->step.index;
  CHECK(sawStep);
}

// A mapped controller moves its parameter at the CC's own sample, so the
// host's block size doesn't change when it's heard.
struct LevelVoice : Voice {
  Param level;
  explicit LevelVoice(Param p) : level(p) {}
  void start(const NoteOn&, const StartInfo&) override {}
  void render(VoiceContext& ctx, Buffer& out) override {
    for (int i = 0; i < out.frames; ++i) out.add(i, ctx.get(level));
  }
};
// A library scale's keys and cents, and choosing one in a patch (slot A by default).
static const Scale& scaleOf(const char* name) { const ScaleSetting* s = findScale(name); CHECK(s != nullptr); return s ? s->scale : pianoScale(); }
static void useScale(Engine& e, const std::string& name, int root = 0) {
  Json one = Json::object(), slots = Json::array(), bank = Json::object();
  one["root"] = root; one["scale"] = name;
  slots.push(one);
  bank["slots"] = slots;
  CHECK(e.setCustomState("sk.scale", bank));
}
static ScaleSetting setting(const char* name, int root = 0) { ScaleSetting s = *findScale(name); s.root = root; return s; }

struct LevelSynth : Synth {
  Param level, transpose;
  void defineParams(ParamBuilder& b) override {
    level = b.add("level").range(0, 1).def(0.1).smoothing(0).cc(1, 0.1, 0.4);
    transpose = b.add("transpose").range(-12, 12).integer().def(0).cc(2);
  }
  std::unique_ptr<Voice> makeVoice() override { return std::make_unique<LevelVoice>(level); }
  double lastTuned = 0;
  double tune(const NoteContext& n) override { lastTuned = n.pitch + n.get(transpose); return n.get(transpose); }
};

TEST(controllers_move_parameters_at_their_sample) {
  auto render = [](int block) {
    Engine eng(std::make_unique<LevelSynth>(), testInfo());
    eng.prepare(48000, block);
    HostTransport ht;
    std::vector<float> out, l(static_cast<std::size_t>(block)), r(static_cast<std::size_t>(block));
    for (long pos = 0; pos < 8192; pos += block) {
      std::vector<MidiEvent> ev;
      if (pos == 0) { MidiEvent e = on(60); e.sample = 0; ev.push_back(e); }
      if (3000 >= pos && 3000 < pos + block) { MidiEvent e = ccEvent(1, 1.f); e.sample = static_cast<int>(3000 - pos); ev.push_back(e); }
      float* o[2] = {l.data(), r.data()};
      eng.process(o, 2, block, ev.data(), static_cast<int>(ev.size()), ht);
      out.insert(out.end(), l.begin(), l.end());
    }
    return out;
  };
  auto first = [](const std::vector<float>& x) {
    for (std::size_t i = 0; i < x.size(); ++i) if (x[i] > 0.15f) return static_cast<long>(i);
    return -1L;
  };
  auto a = render(4096), b = render(64), c = render(37 * 8);
  CHECK(first(a) == first(b) && first(a) == first(c));
  CHECK(first(a) >= 3000 && first(a) < 3000 + 64);
  double worst = 0;
  for (std::size_t i = 0; i < 8192; ++i) worst = std::max({worst, static_cast<double>(std::fabs(a[i] - b[i])), static_cast<double>(std::fabs(a[i] - c[i]))});
  CHECK(worst < 1e-6);
}

TEST(tune_reads_parameters) {
  auto s = std::make_unique<LevelSynth>();
  LevelSynth* syn = s.get();
  Engine eng(std::move(s), testInfo());
  eng.prepare(48000, 128);
  std::vector<float> l(128), r(128);
  float* o[2] = {l.data(), r.data()};
  HostTransport ht;
  eng.params().set(syn->transpose.index, 5);
  MidiEvent n1 = on(60);
  n1.sample = 0;
  eng.process(o, 2, 128, &n1, 1, ht);
  CHECK_NEAR(syn->lastTuned, 65, 1e-6);
  // A controller and a note on the same sample: the note hears the moved value.
  MidiEvent evs[2] = {ccEvent(2, 0.f), on(62)};
  evs[1].sample = 40;
  evs[0].sample = 40;
  eng.process(o, 2, 128, evs, 2, ht);
  CHECK_NEAR(syn->lastTuned, 50, 1e-6);
}

TEST(controllers_are_checked) {
  struct Bad : CtlSynth {
    void defineParams(ParamBuilder& b) override { b.add("x").cc(123); }
  };
  CHECK_THROWS(Engine(std::make_unique<Bad>(), testInfo()));
}

TEST(all_notes_off_and_panic_reach_process_events) {
  auto s = std::make_unique<CtlSynth>();
  CtlSynth* syn = s.get();
  Engine eng(std::move(s), testInfo());
  eng.prepare(48000, 128);
  std::vector<float> l(128), r(128);
  float* outs[2] = {l.data(), r.data()};
  HostTransport ht;
  eng.allNotesOff();
  eng.process(outs, 2, 128, nullptr, 0, ht);
  eng.panic();
  eng.process(outs, 2, 128, nullptr, 0, ht);
  eng.process(outs, 2, 128, nullptr, 0, ht);   // once each
  CHECK(syn->ccSeen.size() == 2 && syn->ccSeen[0] == 123 && syn->ccSeen[1] == 120);
}

TEST(tempo_source_and_tempo_in_patches) {
  SynthInfo info = testInfo();
  info.features.tempoInPatch = true;
  Engine eng(std::make_unique<CtlSynth>(), info);
  eng.prepare(48000, 128);
  std::vector<float> l(128), r(128);
  float* outs[2] = {l.data(), r.data()};
  double bpm = 0;
  int num = 0, den = 0;
  CHECK(!eng.patchTempo(bpm, num, den));
  CHECK(!eng.savePatch().contains("tempo"));
  // Saved and loaded with the patch.
  eng.setPatchTempo(74, 6, 8);
  Json p = eng.savePatch();
  CHECK(p["tempo"]["bpm"].number() == 74 && p["tempo"]["timeSig"][0].number() == 6 && p["tempo"]["timeSig"][1].number() == 8);
  Engine other(std::make_unique<CtlSynth>(), info);
  CHECK(other.loadPatch(p).ok);
  CHECK(other.patchTempo(bpm, num, den) && bpm == 74 && num == 6 && den == 8);
  // With no tempo information, the kit's clock runs at the patch's tempo.
  HostTransport none;
  eng.process(outs, 2, 128, nullptr, 0, none);
  CHECK(eng.transport().source == TempoSource::Own && eng.transport().bpm == 74 && eng.transport().timeSigNum == 6);
  // A DAW's tempo wins, and says where it came from.
  HostTransport daw;
  daw.valid = true;
  daw.bpm = 128;
  daw.source = TempoSource::Daw;
  eng.process(outs, 2, 128, nullptr, 0, daw);
  CHECK(eng.transport().source == TempoSource::Daw && eng.transport().bpm == 128);
  // A patch without a tempo clears it.
  Json q = eng.savePatch();
  q.erase("tempo");
  CHECK(eng.loadPatch(q).ok && !eng.patchTempo(bpm, num, den));
  // Synths without the feature carry a patch's tempo through unchanged.
  Engine plain(std::make_unique<CtlSynth>(), testInfo());
  CHECK(plain.loadPatch(p).ok);
  CHECK(plain.savePatch()["tempo"]["bpm"].number() == 74);
}

// ------------------------------------------------------------ sk::wa blocks
// (Bit-level agreement with the browser is checked by
// web/test/webaudio-parity.cjs; these check the blocks on their own.)

// The reverb (synthkit/reverb.h, from 10d6/piano): each space decays at its RT60, and it stops
// (adds nothing, returns false) once the mix has been off for its ring-out.
TEST(reverb_spaces_decay_at_their_rt60) {
  const float sr = 48000;
  for (int k = 0; k < dsp::kReverbSpaceCount; ++k) {
    dsp::Reverb rv;
    rv.prepare(sr);
    const dsp::ReverbSpace& d = dsp::kReverbSpaces[k];
    dsp::Reverb::Settings st{k, 1.f, 1.f, 50.f, 0.f, 0.f, 20.f, 20000.f, true};
    const int block = 32, total = static_cast<int>((d.rt * 1.2f + 0.3f) * sr) / block * block;
    std::vector<float> l(block), r(block), wl(block), wr(block);
    std::vector<double> e;   // energy per 10 ms
    double acc = 0;
    int cnt = 0;
    dsp::Rng rng(3);
    // measured below the tail's 2 kHz split, as the piano measured it (500-1000 Hz): the treble
    // decays faster by design (hfRatio)
    dsp::OnePole lpL, lpR;
    lpL.prepare(sr); lpR.prepare(sr); lpL.set(700); lpR.set(700);
    for (int n = 0; n < total; n += block) {
      for (int i = 0; i < block; ++i) l[i] = r[i] = n + i < static_cast<int>(0.05f * sr) ? rng.bipolar() : 0.f;
      rv.process(st, l.data(), r.data(), wl.data(), wr.data(), block);
      for (int i = 0; i < block; ++i) {
        CHECK(std::isfinite(wl[i]) && std::isfinite(wr[i]));
        float a0 = lpL.lowpass(wl[i]), a1 = lpR.lowpass(wr[i]);
        acc += double(a0) * a0 + double(a1) * a1;
        if (++cnt == static_cast<int>(0.01f * sr)) { e.push_back(acc); acc = 0; cnt = 0; }
      }
    }
    // the slope of the energy (dB) from 5 to 25 dB under its peak after the input stops: T20 × 3
    int peak = 0;
    for (int i = 5; i < static_cast<int>(e.size()); ++i) if (e[i] > e[peak]) peak = i;
    double top = 10 * std::log10(e[peak]);
    int a = -1, b = -1;
    for (int i = peak; i < static_cast<int>(e.size()); ++i) {
      double v = 10 * std::log10(e[i] + 1e-30);
      if (a < 0 && v < top - 5) a = i;
      if (b < 0 && v < top - 25) { b = i; break; }
    }
    CHECK(a > 0 && b > a);
    if (a > 0 && b > a) {
      double rt = (b - a) * 0.01 * 3.0;
      // the piano measured 0.79-1.07 of the design (Plate lowest: the input is still in its burst)
      CHECK(rt / d.rt > 0.75 && rt / d.rt < 1.15);
    }
  }
}

TEST(reverb_stops_when_off) {
  const float sr = 48000;
  dsp::Reverb rv;
  rv.prepare(sr);
  dsp::Reverb::Settings st{0, 1.f, 1.f, 50.f, 0.f, 0.f, 20.f, 20000.f, true};
  std::vector<float> l(32, 0.5f), r(32, 0.5f), wl(32), wr(32);
  CHECK(rv.process(st, l.data(), r.data(), wl.data(), wr.data(), 32));
  st.on = false;
  std::fill(l.begin(), l.end(), 0.f);
  std::fill(r.begin(), r.end(), 0.f);
  int blocks = 0;
  while (rv.process(st, l.data(), r.data(), wl.data(), wr.data(), 32) && blocks < 100000) ++blocks;
  const float ringOut = dsp::kReverbSpaces[0].rt * 1.3f + dsp::kReverbSpaces[0].erLen + 0.02f;
  CHECK(blocks * 32 < static_cast<int>(ringOut * sr) + 64);
  CHECK(!rv.process(st, l.data(), r.data(), wl.data(), wr.data(), 32));
  CHECK(wl[0] == 0 && wr[31] == 0);
}

// The spaces are built once per (sampleRate, weightHz) and shared (API.md §8b). An impulse
// through one space, 300 blocks, folded into an FNV-1a hash of every sample's bits.
static uint64_t reverbHash(dsp::Reverb& rv, int type, uint64_t h = 1469598103934665603ull) {
  float l[32], r[32], wl[32], wr[32];
  for (int b = 0; b < 300; ++b) {
    for (int i = 0; i < 32; ++i) { l[i] = (b == 0 && i == 0) ? 1.f : 0.f; r[i] = (b == 0 && i == 3) ? 0.5f : 0.f; }
    dsp::Reverb::Settings st{type, 1.f, 1.f, 50.f, 5.f, 0.f, 20.f, 20000.f, b < 100};
    rv.process(st, l, r, wl, wr, 32);
    for (int i = 0; i < 32; ++i)
      for (float v : {wl[i], wr[i]}) {
        uint32_t u;
        std::memcpy(&u, &v, 4);
        h = (h ^ u) * 1099511628211ull;
      }
  }
  return h;
}

TEST(reverb_spaces_are_shared_and_render_the_same) {
  for (int type = 0; type < dsp::kReverbSpaceCount; ++type) {
    dsp::Reverb a, b;
    a.prepare(48000.f);
    const uint64_t ha = reverbHash(a, type);
    // prepared after another reverb at the same rate has played: playing mustn't touch what's shared
    b.prepare(48000.f);
    CHECK(reverbHash(b, type) == ha);
    a.prepare(48000.f);   // and again after playing: as new
    CHECK(reverbHash(a, type) == ha);
    // another weighting levels the spaces differently: its own build
    dsp::Reverb c;
    c.prepare(48000.f, 2000.f);
    CHECK(reverbHash(c, type) != ha);
  }
#if defined(__x86_64__) && defined(__linux__)
  // Bit for bit what the reverb renders: the same with GCC and Clang at any optimisation (x86-64
  // doesn't contract to FMA). Last changed when the convolver moved to real FFTs, half spectra
  // and a contiguous head (rounding only: within -130 dB of the convolver before).
  uint64_t h = 1469598103934665603ull;
  for (int type = 0; type < dsp::kReverbSpaceCount; ++type) {
    dsp::Reverb rv;
    rv.prepare(48000.f);
    h = reverbHash(rv, type, h);
  }
  CHECK(h == 0x71ef401305a2ef70ull);
#endif
}

#if !SK_SINGLE_THREADED
TEST(reverb_prepares_on_many_threads_at_once) {
  // Plugin instances prepare on the host's threads: they wait for one build and share it.
  dsp::Reverb rv[4];
  uint64_t h[4] = {};
  std::vector<std::thread> t;
  for (int i = 0; i < 4; ++i) t.emplace_back([&, i] { rv[i].prepare(47000.f); h[i] = reverbHash(rv[i], 1); });
  for (auto& th : t) th.join();
  CHECK(h[0] == h[1] && h[1] == h[2] && h[2] == h[3]);
}
#endif

TEST(wa_convolver_shares_an_impulse) {
  // A convolver sharing another's response plays exactly like it, with its own state: running
  // them interleaved, on different inputs, doesn't disturb either.
  dsp::Rng rng(11);
  const int irLen = 9000, n = 20000;
  std::vector<float> irL(irLen), irR(irLen), x(n), y(n);
  for (int i = 0; i < irLen; ++i) { irL[i] = rng.bipolar() * 0.01f; irR[i] = rng.bipolar() * 0.01f; }
  for (int i = 0; i < n; ++i) { x[i] = rng.bipolar(); y[i] = rng.bipolar(); }
  const float* chans[2] = {irL.data(), irR.data()};
  wa::Convolver a, b, alone;
  a.setImpulse(chans, 2, irLen, 48000, true);
  alone.setImpulse(chans, 2, irLen, 48000, true);
  b.shareImpulse(a);
  double worstA = 0, worstB = 0;
  wa::Convolver bAlone;
  bAlone.setImpulse(chans, 2, irLen, 48000, true);
  for (int i = 0; i < n; ++i) {
    float al = x[i], ar = x[i], bl = y[i], br = -y[i];
    float sl = x[i], sr = x[i], tl = y[i], tr = -y[i];
    a.process(al, ar);
    b.process(bl, br);
    alone.process(sl, sr);
    bAlone.process(tl, tr);
    worstA = std::max(worstA, static_cast<double>(std::max(std::fabs(al - sl), std::fabs(ar - sr))));
    worstB = std::max(worstB, static_cast<double>(std::max(std::fabs(bl - tl), std::fabs(br - tr))));
  }
  CHECK(worstA == 0 && worstB == 0);
  // a mono response stays mono when shared
  wa::Convolver m, ms;
  m.setImpulse(chans, 1, irLen, 48000, false);
  ms.shareImpulse(m);
  float l = 0, r = 0;
  for (int i = 0; i < 2000; ++i) ms.processMono(x[i], l, r);
  CHECK(l == r && l != 0);
}

TEST(wa_convolver_is_exact_convolution) {
  // Long enough to use every partition size, with odd lengths.
  dsp::Rng rng(7);
  const int irLen = 20000, n = 30000;
  std::vector<float> ir(irLen), x(n);
  for (auto& v : ir) v = rng.bipolar() * 0.01f;
  for (auto& v : x) v = rng.bipolar();
  const float* chans[1] = {ir.data()};
  wa::Convolver c;
  c.setImpulse(chans, 1, irLen, 48000, false);
  double worst = 0;
  for (int i = 0; i < n; ++i) {
    float l = x[i], r = x[i];
    c.process(l, r);
    if (i % 997 == 0 || i == n - 1) {
      double ref = 0;
      for (int k = 0; k < irLen && k <= i; ++k) ref += static_cast<double>(ir[k]) * x[i - k];
      worst = std::max(worst, std::fabs(ref - l));
      CHECK(l == r);
    }
  }
  CHECK(worst < 1e-4);
}

TEST(wa_real_fft_matches_a_direct_dft) {
  // The convolver's real FFT (bins 0..N/2) against the DFT summed directly, both ways.
  dsp::Rng rng(3);
  for (int n : {4, 8, 128, 1024}) {
    wa::detail::RealFft f;
    f.prepare(n);
    const int bins = n / 2 + 1;
    std::vector<float> x(n), re(bins), im(bins), back(n);
    for (auto& v : x) v = rng.bipolar();
    f.forward(x.data(), re.data(), im.data());
    double worst = 0;
    for (int k = 0; k < bins; ++k) {
      double sr = 0, si = 0;
      for (int t = 0; t < n; ++t) {
        const double a = -2.0 * dsp::kPi * k * t / n;
        sr += x[t] * std::cos(a);
        si += x[t] * std::sin(a);
      }
      worst = std::max({worst, std::fabs(sr - re[k]), std::fabs(si - im[k])});
    }
    CHECK(worst < 1e-5 * n);
    f.inverse(re.data(), im.data(), back.data());   // unscaled: n × the signal
    worst = 0;
    for (int t = 0; t < n; ++t) worst = std::max(worst, std::fabs(static_cast<double>(back[t]) / n - x[t]));
    CHECK(worst < 1e-5);
  }
}

TEST(wa_convolver_normalises_like_web_audio) {
  // A single-sample response of height h has RMS power h/sqrt(len); the
  // normalised gain is 1/power * 10^(-58/20) * 44100/sampleRate.
  std::vector<float> ir(100, 0.f);
  ir[0] = 0.5f;
  const float* chans[1] = {ir.data()};
  wa::Convolver c;
  c.setImpulse(chans, 1, 100, 44100, true);
  float l = 1, r = 1;
  c.process(l, r);
  const double power = 0.5 / std::sqrt(100.0);
  CHECK_NEAR(l, 0.5 / power * std::pow(10.0, -58.0 / 20), 1e-5);
}

TEST(wa_biquad_responses) {
  wa::BiquadFilter f;
  f.prepare(48000);
  f.set(1000, 0);  // lowpass; Q is in dB here, and Q = 0 dB gives 0 dB at the corner
  CHECK_NEAR(20 * std::log10(f.magnitude(1000)), 0.0, 0.05);
  CHECK(f.magnitude(10) > 0.99 && f.magnitude(10000) < 0.05);
  f.setType(wa::BiquadFilter::Type::Peaking);
  f.set(2000, 2, 6);
  CHECK_NEAR(20 * std::log10(f.magnitude(2000)), 6.0, 0.01);
  f.setType(wa::BiquadFilter::Type::Highshelf);
  f.set(3000, 1, -9);
  CHECK_NEAR(20 * std::log10(f.magnitude(20000)), -9.0, 0.3);
  f.setType(wa::BiquadFilter::Type::Notch);
  f.set(440, 4);
  CHECK(f.magnitude(440) < 1e-6);
  // Detune shifts the frequency: +1200 cents is an octave.
  f.setType(wa::BiquadFilter::Type::Peaking);
  f.set(1000, 3, 12, 1200);
  CHECK_NEAR(20 * std::log10(f.magnitude(2000)), 12.0, 0.01);
}

TEST(wa_compressor_reduces_loud_and_passes_quiet) {
  wa::DynamicsCompressor c;
  c.prepare(48000);
  c.set(-24, 30, 12, 0.003f, 0.25f);
  CHECK(c.latency() == 288);
  float l = 0, r = 0;
  for (int i = 0; i < 48000; ++i) { l = r = (i % 2 ? 0.9f : -0.9f); c.process(l, r); }
  CHECK(c.reduction() < -3);
  CHECK(std::isfinite(l) && std::fabs(l) < 0.9f);
  for (int i = 0; i < 96000; ++i) { l = r = (i % 2 ? 0.001f : -0.001f); c.process(l, r); }
  CHECK(c.reduction() > -1);
}

TEST(wa_oscillator_pitch_and_level) {
  wa::PeriodicWave w;
  w.build(48000, wa::PeriodicWave::Basic::Sine);
  wa::Oscillator o;
  o.prepare(48000);
  o.setWave(&w);
  int up = 0;
  float prev = 0, peak = 0;
  for (int i = 0; i < 48000; ++i) {
    const float v = o.next(441);
    if (prev <= 0 && v > 0) ++up;
    prev = v;
    peak = std::max(peak, std::fabs(v));
  }
  CHECK(up >= 440 && up <= 442);
  CHECK_NEAR(peak, 1.0, 1e-3);
  // Without normalisation, imag = [0, 0.5] is a sine of amplitude 0.5.
  const float re[2] = {0, 0}, im[2] = {0, 0.5f};
  w.build(48000, re, im, 2, true);
  o.reset();
  peak = 0;
  for (int i = 0; i < 4800; ++i) peak = std::max(peak, std::fabs(o.next(100)));
  CHECK_NEAR(peak, 0.5, 1e-3);
}

TEST(wa_shaper_curve_and_oversampling_latency) {
  wa::WaveShaper s;
  const float curve[3] = {-1, 0, 1};
  s.setCurve(curve, 3);
  CHECK_NEAR(s.shape(0.5f), 0.5, 1e-6);
  CHECK_NEAR(s.shape(2.f), 1.0, 1e-6);
  for (auto [os, latency] : {std::pair{wa::WaveShaper::Oversample::X2, 128}, std::pair{wa::WaveShaper::Oversample::X4, 192}}) {
    s.setOversample(os);
    int at = -1;
    float peak = 0;
    for (int i = 0; i < 1024; ++i) {
      const float v = std::fabs(s.process(i == 0 ? 0.5f : 0.f));
      if (v > peak) { peak = v; at = i; }
    }
    CHECK(at == latency);
    CHECK_NEAR(peak, 0.496, 0.001);
  }
}

TEST(wa_param_automation) {
  wa::Param p(0);
  CHECK(p.setValueAtTime(1, 0.1));
  CHECK(p.linearRampToValueAtTime(3, 0.2));
  CHECK(p.exponentialRampToValueAtTime(0.03f, 0.3));
  CHECK(p.setTargetAtTime(1, 0.4, 0.05));
  const float curve[3] = {0, 1, 0};
  CHECK(p.setValueCurveAtTime(curve, 3, 0.6, 0.2));
  CHECK(!p.setValueAtTime(5, 0.65));   // inside the curve: refused
  CHECK(!p.exponentialRampToValueAtTime(0, 1));
  CHECK_NEAR(p.valueAt(0.05), 0, 1e-6);
  CHECK_NEAR(p.valueAt(0.15), 2, 1e-5);
  CHECK_NEAR(p.valueAt(0.25), 0.3, 1e-4);           // halfway, geometrically: sqrt(3 * 0.03)
  CHECK_NEAR(p.valueAt(0.45), 1 + (0.03 - 1) * std::exp(-1.0), 1e-4);
  CHECK_NEAR(p.valueAt(0.7), 1, 1e-5);
  CHECK_NEAR(p.valueAt(0.75), 0.5, 1e-5);
  CHECK_NEAR(p.valueAt(2), 0, 1e-6);                 // holds the curve's last value
  // cancelAndHold in the middle of a ramp freezes it there.
  wa::Param q(0);
  q.linearRampToValueAtTime(1, 1);
  q.cancelAndHoldAtTime(0.25);
  CHECK_NEAR(q.valueAt(0.1), 0.1, 1e-5);
  CHECK_NEAR(q.valueAt(0.9), 0.25, 1e-5);
  // Range clamping.
  wa::Param r(0, 0, 1);
  r.setValueAtTime(4, 0);
  CHECK_NEAR(r.valueAt(0.1), 1, 1e-6);
}

TEST(wa_panner_and_delay) {
  float l = 1, r = 0;
  wa::StereoPanner::process(1, l, r);   // hard right: left moves into right
  CHECK_NEAR(l, 0, 1e-6);
  CHECK_NEAR(r, 1, 1e-6);
  wa::StereoPanner::processMono(0, 1, l, r);
  CHECK_NEAR(l, std::sqrt(0.5), 1e-6);
  CHECK_NEAR(r, std::sqrt(0.5), 1e-6);
  wa::Delay d;
  d.prepare(48000, 0.1);
  float out = 0;
  for (int i = 0; i < 20; ++i) {
    const float y = d.process(i == 0 ? 1.f : 0.f, 10.5 / 48000);
    if (i == 10) out = y;
    if (i == 11) CHECK_NEAR(y, 0.5, 1e-3);
  }
  CHECK_NEAR(out, 0.5, 1e-3);
}

// ------------------------------------------------------------ arpeggiator

static const char* kArp = R"(,"arp":true,"modSlots":4)";

static void arpOn(Harness& h, std::initializer_list<std::pair<const char*, double>> ps = {}) {
  auto& p = h.eng->params();
  p.set(h.param("arp.on"), 1);
  p.set(h.param("env1.release"), 0.002);
  p.set(h.param("arp.release"), 0.002);
  for (auto& [id, v] : ps) p.set(h.param(id), v);
}

static std::vector<int> startedNotes() {
  std::vector<int> n;
  for (auto& s : gLog.starts) n.push_back(s.note);
  return n;
}

TEST(arp_plays_up_on_the_grid) {
  Harness h(256, kArp);
  arpOn(h);   // 1/16 at 120 bpm: a step every 6000 samples
  h.run(24000, {{0, on(60)}, {10, on(64)}, {20, on(67)}});
  auto n = startedNotes();
  CHECK((n == std::vector<int>{60, 64, 67, 60}));
  for (std::size_t i = 0; i < gLog.starts.size(); ++i) {
    CHECK(gLog.starts[i].arp);
    CHECK_NEAR(gLog.starts[i].beat, 0.25 * static_cast<double>(i), 1.0 / 24000);
  }
}

TEST(arp_modes_and_octaves) {
  auto play = [](double mode, double oct, long steps) {
    Harness h(256, kArp);
    arpOn(h, {{"arp.mode", mode}, {"arp.octaves", oct}});
    h.run(steps * 6000 - 100, {{0, on(64)}, {0, on(60)}, {0, on(67)}});
    return startedNotes();
  };
  CHECK((play(1, 1, 4) == std::vector<int>{67, 64, 60, 67}));                  // Down
  CHECK((play(2, 1, 6) == std::vector<int>{60, 64, 67, 64, 60, 64}));          // Up/Down
  CHECK((play(3, 1, 6) == std::vector<int>{67, 64, 60, 64, 67, 64}));          // Down/Up
  CHECK((play(0, 2, 7) == std::vector<int>{60, 64, 67, 72, 76, 79, 60}));      // Up, 2 octaves
  CHECK((play(4, 1, 4) == std::vector<int>{64, 60, 67, 64}));                  // As Played
  auto chord = play(6, 2, 2);                                                   // Chord, 2 octaves
  std::sort(chord.begin(), chord.begin() + std::min<std::ptrdiff_t>(3, static_cast<std::ptrdiff_t>(chord.size())));
  CHECK((chord.size() == 6 && std::vector<int>(chord.begin(), chord.begin() + 3) == std::vector<int>{60, 64, 67}));
  auto rnd = play(5, 1, 32);
  CHECK(rnd.size() == 32);
  for (std::size_t i = 1; i < rnd.size(); ++i) CHECK(rnd[i] != rnd[i - 1]);   // no immediate repeats
}

TEST(arp_grid_and_key_sync) {
  {
    // 0.4 beats in: too late for the 0.25 grid point, so it waits for 0.5.
    Harness h(256, kArp);
    arpOn(h);
    h.run(24000, {{9600, on(60)}});
    CHECK(!gLog.starts.empty());
    if (!gLog.starts.empty()) CHECK_NEAR(gLog.starts[0].beat, 0.5, 1.0 / 24000);
  }
  {
    // Just after a grid point (25 ms): plays at once.
    Harness h(256, kArp);
    arpOn(h);
    h.run(24000, {{7200, on(60)}});
    CHECK(!gLog.starts.empty());
    if (gLog.starts.size() > 1) { CHECK_NEAR(gLog.starts[0].beat, 0.3, 1.0 / 24000); CHECK_NEAR(gLog.starts[1].beat, 0.5, 1.0 / 24000); }
  }
  {
    Harness h(256, kArp);
    arpOn(h, {{"arp.sync", 1}});   // Key: steps count from the key
    h.run(24000, {{9600, on(60)}});
    CHECK(gLog.starts.size() >= 2);
    if (gLog.starts.size() >= 2) { CHECK_NEAR(gLog.starts[0].beat, 0.4, 1.0 / 24000); CHECK_NEAR(gLog.starts[1].beat, 0.65, 1.0 / 24000); }
  }
}

TEST(arp_swing_delays_every_other_step) {
  Harness h(256, kArp);
  arpOn(h, {{"arp.swing", 100}});   // odd steps a third of a step late
  h.run(24000, {{0, on(60)}});
  CHECK(gLog.starts.size() >= 3);
  if (gLog.starts.size() >= 3) {
    CHECK_NEAR(gLog.starts[1].beat, 0.25 + 0.25 / 3, 1.0 / 24000);
    CHECK_NEAR(gLog.starts[2].beat, 0.5, 1.0 / 24000);
  }
}

TEST(arp_gate_sets_note_length) {
  Harness h(256, kArp);
  arpOn(h, {{"arp.gate", 50}});
  h.run(2400, {{0, on(60)}});                    // beat 0.05: playing
  CHECK(h.eng->takeStats().activeVoices == 1);
  h.run(2400 * 3);                               // beat 0.2: step 0 ended at 0.125
  CHECK(h.eng->takeStats().activeVoices == 0);
}

TEST(arp_latch_and_new_phrase) {
  Harness h(256, kArp);
  arpOn(h, {{"arp.latch", 1}});
  h.run(12000, {{0, on(60)}, {1, on(64)}, {6000 - 100, off(60)}, {6000 - 99, off(64)}});
  gLog.starts.clear();
  h.run(24000);                                   // keys up: still playing
  CHECK(gLog.starts.size() == 4);
  gLog.starts.clear();
  h.run(12000, {{h.pos, on(72)}});                // a new phrase replaces the chord
  for (auto& s : gLog.starts) CHECK(s.note == 72);
  CHECK(!gLog.starts.empty());
  h.eng->allNotesOff();                           // the kit's all notes off lets go of a latched chord
  h.run(6000);
  gLog.starts.clear();
  h.run(24000);
  CHECK(gLog.starts.empty());
}

TEST(arp_phrase_tail_and_stop) {
  auto stepsAfterRelease = [](double release) {
    Harness h(256, kArp);
    arpOn(h, {{"arp.phraseRelease", release}});
    h.run(12000, {{0, on(60)}, {1, on(64)}, {11000, off(60)}, {11010, off(64)}});
    gLog.starts.clear();
    h.run(96000);
    return startedNotes();
  };
  CHECK(stepsAfterRelease(0.002).empty());         // stops at once
  auto tail = stepsAfterRelease(1.0);              // plays on while it fades
  CHECK(tail.size() > 4);
  // Both keys belong to the tail, though one was let go of first.
  CHECK(std::count(tail.begin(), tail.end(), 60) > 0 && std::count(tail.begin(), tail.end(), 64) > 0);
}

static double rms(const std::vector<float>& v, std::size_t a, std::size_t b) {
  double s = 0;
  for (std::size_t i = a; i < b && i < v.size(); ++i) s += static_cast<double>(v[i]) * v[i];
  return std::sqrt(s / static_cast<double>(std::max<std::size_t>(1, b - a)));
}

TEST(arp_phrase_envelope_shapes_only_arp_notes) {
  Harness h(256, kArp);
  arpOn(h, {{"arp.phraseAttack", 2.0}, {"arp.gate", 100}});
  auto out = h.run(96000, {{0, on(60)}});
  CHECK(rms(out, 1000, 5000) < 0.25 * rms(out, 90000, 95000));   // fading in over 2 s
  // With the arp off, the phrase envelope doesn't touch played notes.
  Harness k(256, kArp);
  k.eng->params().set(k.param("arp.phraseAttack"), 2.0);
  auto played = k.run(24000, {{0, on(60)}});
  CHECK(rms(played, 2000, 6000) > 0.1);
}

TEST(arp_envelope_multiply_or_replace) {
  auto level = [](double mode) {
    Harness h(256, kArp);
    arpOn(h, {{"arp.envMode", mode}, {"env1.attack", 5.0}, {"arp.gate", 100}});
    auto out = h.run(24000, {{0, on(60)}});
    return rms(out, 12000, 24000);
  };
  double off = level(0), mul = level(1), rep = level(2);
  CHECK(rep > 5 * mul);       // Replace ignores env1's slow attack
  CHECK(mul < 2 * off);       // Multiply keeps it
  CHECK(rep > 0.1);
}

TEST(arp_notes_ignore_the_pedal_but_keys_stay) {
  Harness h(256, kArp);
  arpOn(h);
  MidiEvent ped = CC{64, 1.f}, up = CC{64, 0.f};
  h.run(12000, {{0, ped}, {10, on(60)}, {100, off(60)}});
  gLog.starts.clear();
  h.run(24000);
  CHECK(gLog.starts.size() == 4);                         // pedal keeps the key in the chord
  CHECK(h.eng->takeStats().activeVoices <= 1);            // but arp notes still end
  h.run(12000, {{h.pos + 10, up}});
  gLog.starts.clear();
  h.run(24000);
  CHECK(gLog.starts.empty());
}

TEST(arp_off_passes_keys_and_hands_back_held_ones) {
  Harness h(256, kArp);
  h.run(4800, {{0, on(60)}});
  CHECK(gLog.starts.size() == 1 && !gLog.starts[0].arp);
  Harness k(256, kArp);
  arpOn(k);
  k.run(12000, {{0, on(60)}});
  k.eng->params().set(k.param("arp.on"), 0);
  gLog.starts.clear();
  k.run(24000);
  CHECK(gLog.starts.size() == 1);                         // the held key now sounds as played
  if (!gLog.starts.empty()) CHECK(!gLog.starts[0].arp && gLog.starts[0].note == 60);
  k.run(4800, {{k.pos + 10, off(60)}});
  k.run(4800);
  CHECK(k.eng->takeStats().activeVoices == 0);
}

TEST(arp_mono_mode) {
  Harness h(256, kArp);
  arpOn(h, {{"voiceMode", 1}, {"arp.gate", 150}});
  h.run(24000, {{0, on(60)}, {1, on(64)}});
  CHECK(h.eng->takeStats().activeVoices == 1);
  CHECK(gLog.starts.size() >= 4);
}

TEST(arp_block_size_does_not_change_output) {
  auto render = [](int block) {
    Harness h(block, kArp);
    arpOn(h, {{"arp.swing", 40}, {"arp.mode", 2}, {"arp.octaves", 2}, {"arp.phraseRelease", 0.3}, {"arp.decay", 0.05}, {"arp.sustain", 0.3}});
    h.run(24000, {}, block);   // let the parameters settle
    const long p = h.pos;
    return h.run(48000, {{p + 100, on(60)}, {p + 5000, on(67)}, {p + 7000, on(63)}, {p + 20000, off(60)}, {p + 20000, off(63)}, {p + 20003, off(67)}}, block);
  };
  auto a = render(256), b = render(7), c = render(1000), d = render(1);
  double worst = 0;
  for (std::size_t i = 0; i < a.size(); ++i)
    worst = std::max({worst, static_cast<double>(std::fabs(a[i] - b[i])), static_cast<double>(std::fabs(a[i] - c[i])), static_cast<double>(std::fabs(a[i] - d[i]))});
  CHECK(worst < 1e-5);
}

TEST(arp_follows_a_transport_jump) {
  Harness h(256, kArp);
  arpOn(h, {{"arp.gate", 90}});
  h.ht.playing = true;
  h.run(9000, {{0, on(60)}, {0, on(64)}});
  h.pos = 96000 + 1000;                     // the host loops to just after beat 4
  gLog.starts.clear();
  h.run(12000);
  CHECK(!gLog.starts.empty());
  // Back on the song's grid: the next sixteenth after the jump.
  if (!gLog.starts.empty()) CHECK_NEAR(gLog.starts[0].beat, 4.25, 1.0 / 24000);
  CHECK(h.eng->takeStats().droppedEvents == 0);
}

TEST(arp_pattern_rows_are_chord_tones) {
  Harness h(256, kArp);
  arpOn(h, {{"arp.mode", 7}, {"arp.pattern", 2}, {"arp.gate", 100}});
  // Pattern 2: rows 0, 3 (past three held notes: the lowest an octave up),
  // -1 (the highest an octave down), a rest, and 1 held for two steps.
  Json bank = h.eng->customState("sk.arp");
  bank["patterns"][1] = Json::parse(R"({"steps":6,"notes":[[0,0,1,100],[1,3,1,100],[2,-1,1,64],[4,1,2,100]]})");
  CHECK(h.eng->setCustomState("sk.arp", bank));
  h.run(36100, {{0, on(60)}, {0, on(64)}, {0, on(67)}});
  auto n = startedNotes();
  CHECK((n == std::vector<int>{60, 72, 55, 64, 60}));
  if (gLog.starts.size() == 5) {
    CHECK_NEAR(gLog.starts[3].beat, 1.0, 1.0 / 24000);   // step 4 (a rest at step 3)
    CHECK_NEAR(gLog.starts[4].beat, 1.5, 1.0 / 24000);   // the pattern repeats after 6 steps
  }
  // The two-step note is still held a step and a half later.
  Harness k(256, kArp);
  arpOn(k, {{"arp.mode", 7}, {"arp.pattern", 2}, {"arp.gate", 100}});
  CHECK(k.eng->setCustomState("sk.arp", bank));
  k.run(6000 * 4 + 9000, {{0, on(60)}, {0, on(64)}, {0, on(67)}});
  CHECK(k.eng->takeStats().activeVoices == 1);
}

TEST(arp_pattern_chance_and_round_trip) {
  Harness h(256, kArp);
  arpOn(h, {{"arp.mode", 7}, {"arp.pattern", 3}});
  Json bank = h.eng->customState("sk.arp");
  bank["patterns"][2] = Json::parse(R"({"steps":1,"notes":[[0,0,1,100,50]]})");
  CHECK(h.eng->setCustomState("sk.arp", bank));
  h.run(6000 * 200, {{0, on(60)}});
  CHECK(gLog.starts.size() > 60 && gLog.starts.size() < 140);   // about half the steps
  Json saved = h.eng->savePatch();
  CHECK(saved["custom"]["sk.arp"]["patterns"][2]["notes"][0][4].number() == 50);
  Harness k(256, kArp);
  CHECK(k.eng->loadPatch(saved).ok);
  CHECK(k.eng->savePatch() == saved);
  // Default bank: pattern 1 plays out of the box.
  Harness d(256, kArp);
  arpOn(d, {{"arp.mode", 7}});
  d.run(6000 * 8, {{0, on(60)}, {0, on(64)}, {0, on(67)}});
  CHECK(gLog.starts.size() == 8);
}

TEST(arp_without_a_matrix) {
  Harness h(256, R"(,"arp":true)");
  arpOn(h, {{"arp.mode", 7}});
  h.run(6000 * 8, {{0, on(60)}, {0, on(64)}, {0, on(67)}});
  CHECK(gLog.starts.size() == 8);
  // Meters still carry the arpeggiator's sources (the piano roll's playhead).
  std::vector<float> src(h.eng->modSources().size()), prm(static_cast<std::size_t>(h.eng->params().size())), shp(1);
  h.eng->readModMeters(src.data(), prm.data(), shp.data());
  bool found = false;
  for (std::size_t i = 0; i < src.size(); ++i)
    if (h.eng->modSources()[i].id == "arp.phrase") { found = true; CHECK(src[i] > 0.5f); }
  CHECK(found);
}

static Json gen(double density, double leaps, double repetition, int seed, int steps = 16, int range = 5) {
  Json s = Json::object();
  s["steps"] = steps; s["density"] = density; s["leaps"] = leaps; s["repetition"] = repetition; s["seed"] = seed; s["range"] = range;
  return arpGeneratePattern(s);
}

TEST(arp_generator_is_seeded_and_bounded) {
  CHECK(gen(0.5, 0.3, 0.6, 7) == gen(0.5, 0.3, 0.6, 7));
  int differ = 0;
  for (int seed = 1; seed < 20; ++seed) differ += !(gen(0.5, 0.3, 0.6, seed) == gen(0.5, 0.3, 0.6, seed + 100));
  CHECK(differ >= 17);
  for (int seed = 1; seed < 200; ++seed) {
    Json p = gen(seed % 10 / 9.0, seed % 7 / 6.0, seed % 5 / 4.0, seed, 4 + seed % 61, 2 + seed % 9);
    const int steps = static_cast<int>(p["steps"].number());
    bool downbeat = false;
    for (auto& n : p["notes"].items()) {
      const int st = static_cast<int>(n[0].number()), row = static_cast<int>(n[1].number()), len = static_cast<int>(n[2].number());
      CHECK(st >= 0 && st < steps && len >= 1 && st + len <= steps);
      CHECK(row >= 0 && row <= 2 + seed % 9 + 1);   // within the range (double stops two rows up)
      downbeat |= st == 0 && row == 0;
    }
    CHECK(downbeat);   // every pattern starts on the first chord tone, on the downbeat
  }
}

TEST(arp_generator_is_musical) {
  // Over many seeds: strong steps play more often than weak ones; density
  // adds notes; leaps make bigger jumps; more repetition repeats the motif.
  double strong = 0, weak = 0, nLow = 0, nHigh = 0, leapSmall = 0, leapBig = 0, repLow = 0, repHigh = 0;
  auto onsets = [](const Json& p) { std::vector<std::vector<int>> at(16); for (auto& n : p["notes"].items()) at[static_cast<std::size_t>(n[0].number())].push_back(static_cast<int>(n[1].number())); return at; };
  auto bigJumps = [](const Json& p) {
    int prev = -999, big = 0, all = 0;
    for (auto& n : p["notes"].items()) { int r = static_cast<int>(n[1].number()); if (prev != -999) { ++all; big += std::abs(r - prev) >= 2; } prev = r; }
    return all ? static_cast<double>(big) / all : 0.0;
  };
  for (int seed = 1; seed <= 300; ++seed) {
    auto at = onsets(gen(0.5, 0.3, 0.6, seed));
    for (int st = 0; st < 16; ++st) (st % 4 == 0 ? strong : weak) += at[static_cast<std::size_t>(st)].empty() ? 0 : (st % 4 == 0 ? 1.0 / 4 : 1.0 / 12);
    nLow += gen(0.2, 0.3, 0.6, seed)["notes"].size();
    nHigh += gen(0.9, 0.3, 0.6, seed)["notes"].size();
    leapSmall += bigJumps(gen(0.6, 0.0, 0.6, seed, 16, 8));
    leapBig += bigJumps(gen(0.6, 1.0, 0.6, seed, 16, 8));
    for (double rep : {0.0, 1.0}) {
      Json p = gen(0.6, 0.3, rep, seed);
      auto a = onsets(p);
      int same = 0;
      for (int o = 0; o < 4; ++o) same += a[static_cast<std::size_t>(o)] == a[static_cast<std::size_t>(o + 4)];
      (rep > 0.5 ? repHigh : repLow) += same;
    }
  }
  CHECK(strong > 1.4 * weak);
  CHECK(nHigh > 1.8 * nLow);
  CHECK(leapBig > leapSmall + 0.15);
  CHECK(repHigh > 1.3 * repLow);
}

TEST(arp_evolve_varies_but_stays_close) {
  auto cycles = [](double evolve) {
    Harness h(256, kArp);
    arpOn(h, {{"arp.mode", 7}, {"arp.evolve", evolve}, {"arp.gate", 40}});
    Json bank = h.eng->customState("sk.arp");
    bank["patterns"][0] = gen(0.8, 0.3, 0.6, 11, 8);
    CHECK(h.eng->setCustomState("sk.arp", bank));
    h.run(6000 * 8 * 12, {{0, on(60)}, {0, on(64)}, {0, on(67)}});
    std::vector<std::vector<int>> per(12);
    for (auto& s : gLog.starts) per[static_cast<std::size_t>(std::min(11.0, std::floor(s.beat / 2.0 + 1e-6)))].push_back(s.note);
    return per;
  };
  auto still = cycles(0);
  for (auto& c : still) CHECK(c == still[0]);
  auto moving = cycles(100);
  CHECK(moving[0] == still[0]);            // the first time round is as drawn
  int changed = 0;
  for (std::size_t i = 1; i < moving.size(); ++i) changed += moving[i] != still[0];
  CHECK(changed >= 6);
  // Recognisable: each cycle still shares most of its notes with the original.
  for (auto& c : moving) {
    std::vector<int> x = c, y = still[0], both;
    std::sort(x.begin(), x.end()); std::sort(y.begin(), y.end());
    std::set_intersection(x.begin(), x.end(), y.begin(), y.end(), std::back_inserter(both));
    CHECK(both.size() * 2 >= y.size());
  }
  // And it doesn't depend on the block size.
  auto again = [&](int block) {
    Harness h(block, kArp);
    arpOn(h, {{"arp.mode", 7}, {"arp.evolve", 70}});
    Json bank = h.eng->customState("sk.arp");
    bank["patterns"][0] = gen(0.8, 0.3, 0.6, 11, 8);
    h.eng->setCustomState("sk.arp", bank);
    h.run(24000, {}, block);
    const long p0 = h.pos;
    return h.run(6000 * 40, {{p0, on(60)}, {p0, on(64)}, {p0, on(67)}}, block);
  };
  auto a = again(256), b = again(37);
  double worst = 0;
  for (std::size_t i = 0; i < a.size(); ++i) worst = std::max(worst, static_cast<double>(std::fabs(a[i] - b[i])));
  CHECK(worst < 1e-5);
}

// ------------------------------------------------------------ sequencer

static void seqOn(Harness& h, std::initializer_list<std::pair<const char*, double>> ps = {}) {
  arpOn(h, ps);
  h.eng->params().set(h.param("arp.on"), 2);
  for (auto& [id, v] : ps) h.eng->params().set(h.param(id), v);
}

static void seqPattern(Harness& h, const char* json, int slot = 0) {
  Json bank = h.eng->customState("sk.seq");
  bank["patterns"][static_cast<std::size_t>(slot)] = Json::parse(json);
  CHECK(h.eng->setCustomState("sk.seq", bank));
}

struct StartAt { int note; double beat; bool arp; };
static std::vector<StartAt> startsByTime() {
  std::vector<StartAt> v;
  for (auto& s : gLog.starts) v.push_back({s.note, s.beat, s.arp});
  std::stable_sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.beat < b.beat - 1e-9; });
  return v;
}

TEST(seq_each_key_plays_its_own_pattern) {
  Harness h(256, kArp);
  seqOn(h);
  // Default pattern 1: +12 at step 0, +7 at 2, +10 at 4, +7 at 5, +5 at 7 (8 steps of 1/16).
  h.run(12100, {{0, on(60)}, {7200, on(64)}});   // E 0.3 beats later: its own sequence, from its own step 1
  auto v = startsByTime();
  std::vector<std::pair<int, double>> seqNotes;
  int keys = 0;
  for (auto& x : v) { if (x.arp) seqNotes.push_back({x.note, x.beat}); else ++keys; }
  CHECK(keys == 2);                                  // both keys sound as played
  std::vector<std::pair<int, double>> want = {{72, 0.0}, {76, 0.3}, {67, 0.5}};   // C +12, E +12, C +7
  CHECK(seqNotes.size() == want.size());
  for (std::size_t i = 0; i < std::min(want.size(), seqNotes.size()); ++i) {
    CHECK(seqNotes[i].first == want[i].first);
    CHECK_NEAR(seqNotes[i].second, want[i].second, 1.0 / 24000);
  }
  gLog.starts.clear();
  h.run(12000);                                       // to beat 1: E's step 2 (+7) at 0.8, C's step 4 (+10) at 1.0
  auto w = startsByTime();
  CHECK(w.size() == 2);
  if (w.size() == 2) {
    CHECK(w[0].note == 71); CHECK_NEAR(w[0].beat, 0.8, 1.0 / 24000);
    CHECK(w[1].note == 70); CHECK_NEAR(w[1].beat, 1.0, 1.0 / 24000);
  }
}

TEST(seq_scale_steps) {
  // C major: rows are scale steps from each key; row 0 is the key itself.
  CHECK(scaleRow(64, 2, scaleOf("Major"), 0) == 67);    // E + 2 steps = G
  CHECK(scaleRow(64, 4, scaleOf("Major"), 0) == 71);    // B
  CHECK(scaleRow(64, -1, scaleOf("Major"), 0) == 62);   // D
  CHECK(scaleRow(64, 7, scaleOf("Major"), 0) == 76);    // the octave
  CHECK(scaleRow(64, -8, scaleOf("Major"), 0) == 50);   // D below the octave down
  CHECK(scaleRow(66, 2, scaleOf("Major"), 0) == 69);    // F#: counts from F, the scale note below
  CHECK(scaleRow(66, 0, scaleOf("Major"), 0) == 66);    // but row 0 is the key itself
  CHECK(scaleRow(57, 2, scaleOf("Minor"), 9) == 60);    // A minor: A + 2 = C
  CHECK(scaleRow(60, 5, scaleOf("Minor Pentatonic"), 0) == 72);   // C minor pentatonic: 5 steps = the octave
  CHECK(scaleRow(60, 5, pianoScale(), 0) == 65);    // chromatic: semitones
  Harness h(256, kArp);
  seqOn(h, {{"arp.rows", 1}, {"sk.scaleLock", 0}});
  useScale(*h.eng, "Major", 2);      // D major
  seqPattern(h, R"({"steps":2,"notes":[[0,2,1,100],[1,4,1,100]]})");
  h.run(12000, {{0, on(62)}});                            // D: F# then A
  std::vector<int> seqNotes;
  for (auto& x : startsByTime()) if (x.arp) seqNotes.push_back(x.note);
  CHECK((seqNotes == std::vector<int>{66, 69}));
}

static double rmsDb(const std::vector<float>& v, std::size_t a, std::size_t b) {
  double s = 0;
  for (std::size_t i = a; i < b; ++i) s += static_cast<double>(v[i]) * v[i];
  return 10 * std::log10(s / static_cast<double>(b - a) + 1e-20);
}

TEST(seq_key_and_sequence_levels) {
  auto render = [](double type, double keyDb, double seqDb) {
    Harness h(256, kArp);
    seqOn(h, {{"arp.keyLevel", keyDb}, {"arp.seqLevel", seqDb}});
    h.eng->params().set(h.param("arp.on"), type);
    h.run(24000);
    return h.run(24000, {{h.pos, on(60)}});
  };
  auto plain = render(0, 0, 0), keysOnly = render(2, 0, -60), seqOnly = render(2, -60, 0), quieter = render(2, -6, 0);
  double worst = 0;
  for (std::size_t i = 0; i < plain.size(); ++i) worst = std::max(worst, static_cast<double>(std::fabs(plain[i] - keysOnly[i])));
  CHECK(worst < 1e-6);                                    // sequence at -60 dB: just the key
  CHECK(rmsDb(seqOnly, 0, 2000) > -40);                   // key at -60 dB: the sequence alone (step 0, +12)
  double keyAlone = rmsDb(plain, 6500, 11000), keyQuieter = rmsDb(quieter, 6500, 11000);   // between sequence notes
  CHECK_NEAR(keyQuieter - keyAlone, -6.0, 0.2);
}

TEST(seq_key_sound_can_be_switched_off) {
  auto render = [](double keyOn, double keyDb, double type = 2) {
    Harness h(256, kArp);
    seqOn(h, {{"arp.keyOn", keyOn}, {"arp.keyLevel", keyDb}});
    h.eng->params().set(h.param("arp.on"), type);
    h.run(24000);
    return h.run(24000, {{h.pos, on(60)}});
  };
  CHECK(render(0, 0) == render(1, -60));       // off: just the sequence, whatever the level
  CHECK(render(0, 0, 0) == render(1, 0, 0));   // the sequencer off: keys always sound
  // Switched while the key is held: it goes and comes back, without a jump.
  Harness h(256, kArp);
  seqOn(h);
  seqPattern(h, R"({"steps":1,"notes":[]})");
  h.run(12000, {{0, on(60)}});
  auto before = h.run(4800);
  h.eng->params().set(h.param("arp.keyOn"), 0);
  auto down = h.run(4800);
  h.eng->params().set(h.param("arp.keyOn"), 1);
  auto up = h.run(4800);
  CHECK(rmsDb(down, 1200, 4800) < -100);
  CHECK_NEAR(rmsDb(up, 1200, 4800), rmsDb(before, 0, 4800), 0.5);
  auto step = [](const std::vector<float>& v) { float m = 0; for (std::size_t i = 1; i < v.size(); ++i) m = std::max(m, std::fabs(v[i] - v[i - 1])); return m; };
  CHECK(step(down) <= step(before) * 1.05f && step(up) <= step(before) * 1.05f);
}

TEST(seq_each_key_releases_on_its_own) {
  Harness h(256, kArp);
  seqOn(h, {{"arp.phraseRelease", 1.0}});
  seqPattern(h, R"({"steps":1,"notes":[[0,7,1,100]]})");   // a fifth every step
  h.run(48000, {{0, on(60)}, {12000, on(64)}, {24000, off(60)}});
  gLog.starts.clear();
  h.run(24000);                                            // C let go (tail), E held
  int c = 0, e = 0;
  for (auto& x : gLog.starts) { c += x.note == 67; e += x.note == 71; }
  CHECK(c > 0 && e == 4);                                  // both still playing
  h.run(96000, {{h.pos, off(64)}});
  gLog.starts.clear();
  h.run(24000);
  CHECK(gLog.starts.empty());                              // both tails over
  Harness k(256, kArp);
  seqOn(k, {{"arp.phraseRelease", 0.002}});
  seqPattern(k, R"({"steps":1,"notes":[[0,7,1,100]]})");
  k.run(12000, {{0, on(60)}, {11000, off(60)}});
  gLog.starts.clear();
  k.run(24000);
  CHECK(gLog.starts.empty());                              // no tail: stops with the key
}

// Turning Latch off lets go of the sequences whose keys are up, and only those.
TEST(seq_latch_turned_off) {
  auto voices = [](Harness& h) { h.eng->takeStats(); h.run(24000); return h.eng->takeStats().activeVoices; };
  Harness h(256, kArp);
  seqOn(h, {{"arp.latch", 1}});
  h.run(12000, {{0, on(60)}, {10, on(48)}, {6000, off(60)}});   // 60 latched, 48 still down
  h.run(48000);
  gLog.starts.clear();
  h.run(48000);
  const auto both = gLog.starts.size();
  CHECK(both > 2);
  h.eng->params().set(h.param("arp.latch"), 0);
  h.run(12000);   // 60's phrase fades
  gLog.starts.clear();
  h.run(48000);
  CHECK(gLog.starts.size() * 2 == both);   // 48's alone
  h.run(48000, {{h.pos, off(48)}});
  gLog.starts.clear();
  CHECK(voices(h) == 0);
  CHECK(gLog.starts.empty());

  // The sustain pedal's keys count as held: they go when it comes up.
  Harness p(256, kArp);
  seqOn(p, {{"arp.latch", 1}});
  p.run(12000, {{0, on(60)}, {10, CC{64, 1.f}}, {6000, off(60)}});
  p.eng->params().set(p.param("arp.latch"), 0);
  p.run(12000);
  gLog.starts.clear();
  p.run(48000);
  CHECK(!gLog.starts.empty());
  p.run(48000, {{p.pos, CC{64, 0.f}}});
  gLog.starts.clear();
  CHECK(voices(p) == 0);
  CHECK(gLog.starts.empty());

  // Latched again, the next sequence holds.
  p.eng->params().set(p.param("arp.latch"), 1);
  p.run(48000, {{p.pos, on(62)}, {p.pos + 6000, off(62)}});
  gLog.starts.clear();
  p.run(48000);
  CHECK(!gLog.starts.empty());
}

TEST(seq_grid_sync_and_latch) {
  Harness h(256, kArp);
  seqOn(h, {{"arp.seqSync", 0}});
  // Grid: E at 0.4 beats joins at 0.5, on the pattern's step 2 (+7).
  h.run(24000, {{9600, on(64)}});
  std::vector<StartAt> s;
  for (auto& x : startsByTime()) if (x.arp) s.push_back(x);
  CHECK(!s.empty());
  if (!s.empty()) { CHECK(s[0].note == 71); CHECK_NEAR(s[0].beat, 0.5, 1.0 / 24000); }
  Harness k(256, kArp);
  seqOn(k, {{"arp.latch", 1}});
  seqPattern(k, R"({"steps":1,"notes":[[0,12,1,100]]})");
  k.run(12000, {{0, on(60)}, {100, off(60)}});
  gLog.starts.clear();
  k.run(24000);
  CHECK(gLog.starts.size() == 4);                          // latched: still going
  k.run(12000, {{k.pos, on(62)}, {k.pos + 100, off(62)}}); // a new phrase lets C's go
  gLog.starts.clear();
  k.run(24000);
  for (auto& x : gLog.starts) CHECK(x.note == 74);
  CHECK(gLog.starts.size() == 4);
}

TEST(seq_crossfade_keeps_the_level_and_joins_repeats) {
  Harness h(256, kArp);
  seqOn(h, {{"arp.envMode", 3}, {"arp.xfade", 100}, {"arp.keyLevel", -60}});
  seqPattern(h, R"({"steps":2,"notes":[[0,7,1,100],[1,12,1,100]]})");
  h.run(24000);
  auto out = h.run(48000, {{h.pos, on(60)}});
  // After the first fade-in, the level stays within 1.5 dB through every crossfade.
  double lo = 1e9, hi = -1e9;
  for (std::size_t a = 6000; a + 1500 <= 42000; a += 750) { double d = rmsDb(out, a, a + 1500); lo = std::min(lo, d); hi = std::max(hi, d); }
  CHECK(hi - lo < 1.5);
  CHECK(h.eng->takeStats().activeVoices <= 3);             // two fading, plus the (silent) key
  // The same pitch twice in a row is one note.
  Harness k(256, kArp);
  seqOn(k, {{"arp.envMode", 3}, {"arp.xfade", 50}});
  seqPattern(k, R"({"steps":4,"notes":[[0,7,1,100],[1,7,1,100],[2,7,1,100],[3,12,1,100]]})");
  k.run(24000, {{0, on(60)}});
  int g = 0;
  for (auto& x : gLog.starts) g += x.note == 67;
  CHECK(g == 1);
}

TEST(seq_many_keys_and_block_size) {
  Harness h(256, kArp);
  seqOn(h);
  std::vector<std::pair<long, MidiEvent>> ev;
  for (int i = 0; i < 24; ++i) ev.push_back({i * 50, on(40 + i)});
  h.run(24000, ev);                                        // more keys than lanes: the oldest are reused
  CHECK(h.eng->takeStats().droppedEvents == 0);
  auto render = [](int block) {
    Harness k(block, kArp);
    seqOn(k, {{"arp.envMode", 3}, {"arp.xfade", 60}, {"arp.rows", 1}, {"arp.swing", 30}, {"arp.phraseRelease", 0.4}, {"arp.evolve", 80}, {"arp.quantize", 1}, {"arp.quantizeTo", 6}});
    useScale(*k.eng, "Minor");
    k.run(24000, {}, block);
    const long p = k.pos;
    return k.run(96000, {{p + 10, on(57)}, {p + 3000, on(64)}, {p + 30000, off(57)}, {p + 50000, off(64)}, {p + 52000, on(60)}, {p + 70000, off(60)}}, block);
  };
  auto a = render(256), b = render(7), c = render(1000);
  double worst = 0;
  for (std::size_t i = 0; i < a.size(); ++i) worst = std::max({worst, static_cast<double>(std::fabs(a[i] - b[i])), static_cast<double>(std::fabs(a[i] - c[i]))});
  CHECK(worst < 1e-5);
}

// More keys than lanes: the oldest key's sequence gives way, and its note ends with it. The
// others' play on.
TEST(seq_stolen_lane_ends_its_notes) {
  Harness h(256, R"(,"arp":true,"modSlots":4,"voices":64)");
  seqOn(h, {{"arp.gate", 100}});
  seqPattern(h, R"({"steps":16,"notes":[[0,20,16,100]]})");   // one long note, 20 semitones up
  std::vector<std::pair<long, MidiEvent>> ev;
  for (int i = 0; i < 16; ++i) ev.push_back({i * 50, on(40 + i)});   // a key for every lane
  h.run(12000, ev);
  auto sounding = [&](int note) {
    return std::any_of(gLog.mods.begin(), gLog.mods.end(), [&](auto& m) { return m.key == note; });
  };
  gLog.mods.clear();
  h.run(2400);
  for (int i = 0; i < 16; ++i) CHECK(sounding(60 + i));
  h.run(2400, {{h.pos, on(90)}});                            // a seventeenth: takes the first key's lane
  gLog.mods.clear();
  h.run(2400);
  CHECK(!sounding(60) && sounding(110));
  for (int i = 1; i < 16; ++i) CHECK(sounding(60 + i));
}

TEST(seq_keeps_the_key_in_mono_and_legato) {
  // The keys follow the voice mode; the sequence's notes get voices of their
  // own, so the key (and its glide) carries on under them.
  for (double vm : {1.0, 2.0}) {
    Harness h(256, kArp);
    seqOn(h, {{"voiceMode", vm}, {"arp.gate", 100}});
    seqPattern(h, R"({"steps":1,"notes":[[0,7,1,100]]})");
    h.run(24000, {{0, on(60)}});
    CHECK(h.eng->takeStats().activeVoices == 2);          // the key and the sequence's note
    int keyStarts = 0;
    for (auto& x : gLog.starts) keyStarts += !x.arp;
    CHECK(keyStarts == 1);
    h.run(12000, {{h.pos, on(62)}});                       // a second key: the mono voice moves to it
    CHECK(h.eng->takeStats().activeVoices <= 3);
    h.run(24000, {{h.pos, off(62)}, {h.pos + 10, off(60)}});
    h.run(24000);
    CHECK(h.eng->takeStats().activeVoices == 0);          // nothing left behind
  }
}

TEST(seq_quantize_locks_to_the_nearest_increment) {
  // Rows 1…8 on steps 1…8, so each note says which step played.
  auto run = [](long keySample, double quantizeTo, double beats) {
    Harness h(256, kArp);
    seqOn(h, {{"arp.quantize", 1}, {"arp.quantizeTo", quantizeTo}, {"arp.gate", 40}});
    seqPattern(h, R"({"steps":8,"notes":[[0,1,1,100],[1,2,1,100],[2,3,1,100],[3,4,1,100],[4,5,1,100],[5,6,1,100],[6,7,1,100],[7,8,1,100]]})");
    h.run(static_cast<long>(beats * 24000), {{keySample, on(60)}});
    std::vector<std::pair<int, double>> v;
    for (auto& x : startsByTime()) v.push_back({x.arp ? x.note - 60 : 0, x.beat});
    return v;
  };
  auto check = [](const std::vector<std::pair<int, double>>& got, std::vector<std::pair<int, double>> want) {
    CHECK(got.size() >= want.size());
    for (std::size_t i = 0; i < std::min(got.size(), want.size()); ++i) {
      CHECK(got[i].first == want[i].first);
      CHECK_NEAR(got[i].second, want[i].second, 1.0 / 24000);
    }
  };
  // Quarter notes (a beat). Early (beat 0.8, nearest 1): the key sounds now,
  // step 1 waits for beat 1.
  check(run(19200, 3, 1.6), {{0, 0.8}, {1, 1.0}, {2, 1.25}, {3, 1.5}});
  // Late (1.1, nearest 1): step 1 at once, step 2 back on the grid at 1.25.
  check(run(26400, 3, 1.6), {{0, 1.1}, {1, 1.1}, {2, 1.25}, {3, 1.5}});
  // Very late with a whole-note grid (1.6, nearest 0): step 1 at once, then
  // the timeline from beat 0 picks up at step 8 (1.75).
  check(run(38400, 0, 2.0), {{0, 1.6}, {1, 1.6}, {8, 1.75}});
  // Eighths: 0.3 rounds to 0.5 (wait); off: straight from the key.
  check(run(7200, 6, 1.0), {{0, 0.3}, {1, 0.5}, {2, 0.75}});
  Harness h(256, kArp);
  seqOn(h, {{"arp.quantize", 0}});
  seqPattern(h, R"({"steps":2,"notes":[[0,1,1,100],[1,2,1,100]]})");
  h.run(24000, {{7200, on(60)}});
  auto v = startsByTime();
  CHECK(v.size() >= 3);
  if (v.size() >= 3) { CHECK_NEAR(v[1].beat, 0.3, 1.0 / 24000); CHECK_NEAR(v[2].beat, 0.55, 1.0 / 24000); }
}

// ------------------------------------------------------------ arp / sequencer as mod destinations

// Routes, then a moment for the matrix to run before any key (the arp reads
// global modulation as of the last control block). Event times count from
// h.pos, so resetting it keeps the tests' timings; the engine's own clock
// (not a host's) carries on.
static void route(Harness& h, const char* json) {
  auto r = h.eng->setModMatrix(Json::parse(json));
  CHECK(r.empty());
  h.run(256);
  h.pos = 0;
}

TEST(arp_gate_swing_and_pattern_are_mod_destinations) {
  for (const char* id : {"arp.gate", "arp.swing", "arp.evolve", "arp.pattern", "arp.keyLevel", "arp.seqLevel", "arp.xfade",
                         "arp.phraseAttack", "arp.phraseDecay", "arp.phraseSustain", "arp.phraseRelease"}) {
    Harness h(256, kArp);
    CHECK(h.eng->params().spec(h.param(id)).modulatable);
  }
  {
    // Gate: 50 % plus a constant +0.5 (of its range) holds the note past 0.2 beats.
    Harness h(256, kArp);
    arpOn(h, {{"arp.gate", 50}});
    route(h, R"([{"src":"const","dst":"arp.gate","amt":0.5}])");
    h.run(2400 * 4, {{0, on(60)}});
    CHECK(h.eng->takeStats().activeVoices == 1);
  }
  {
    // Swing: pushed to 100 % by the matrix.
    Harness h(256, kArp);
    arpOn(h);
    route(h, R"([{"src":"const","dst":"arp.swing","amt":1}])");
    h.run(24000, {{0, on(60)}});
    CHECK(gLog.starts.size() >= 2);
    if (gLog.starts.size() >= 2) CHECK_NEAR(gLog.starts[1].beat, 0.25 + 0.25 / 3, 1.0 / 24000);
  }
  {
    // Pattern: 1 + a seventh of the range = pattern 2.
    Harness h(256, kArp);
    seqOn(h);
    seqPattern(h, R"({"steps":1,"notes":[[0,3,1,100]]})", 1);
    route(h, R"([{"src":"const","dst":"arp.pattern","amt":0.15}])");
    h.run(12000, {{0, on(60)}});
    std::vector<int> n;
    for (auto& x : gLog.starts) if (x.arp) n.push_back(x.note);
    CHECK(!n.empty());
    for (int x : n) CHECK(x == 63);
  }
}

// ---- the sequencer's automation (API.md §4b)

// Sets the automations and pattern 1's notes and curves.
static void automate(Harness& h, const char* layers, const char* pattern) {
  Json bank = h.eng->customState("sk.seq");
  bank["auto"] = Json::parse(layers);
  bank["patterns"][std::size_t{0}] = Json::parse(pattern);
  CHECK(h.eng->setCustomState("sk.seq", bank));
}
// What the voices playing `key` had from beat a to b: pitch above the key, and "mod".
static std::vector<std::pair<double, double>> heardOn(int key, double a, double b, bool pitch) {
  std::vector<std::pair<double, double>> v;
  for (auto& m : gLog.mods)
    if (m.key == key && m.beat >= a - 1e-9 && m.beat < b - 1e-9) v.push_back({m.beat, pitch ? m.pitch - key : m.value});
  return v;
}
static bool allNear(const std::vector<std::pair<double, double>>& v, double want, double eps = 1e-3) {
  for (auto& x : v) if (std::fabs(x.second - want) > eps) return false;
  return !v.empty();
}

TEST(seq_automation_each_key_follows_its_own_lane) {
  Harness h(256, kArp);
  seqOn(h, {{"arp.gate", 100}});
  // Four steps, a note on each; the pitch holds 0, +2, -3, +5.
  automate(h, R"([{"id":1,"target":"sk.pitch","follow":"held"}])",
           R"({"steps":4,"notes":[[0,12,1,100],[1,12,1,100],[2,12,1,100],[3,12,1,100]],"auto":{"1":[[0,0,1],[1,2,1],[2,-3,1],[3,5,1]]}})");
  h.run(24000, {{0, on(60)}, {3000, on(64)}});   // E an eighth of a beat later
  const double st[] = {0, 2, -3, 5};
  for (int i = 0; i < 3; ++i) {
    CHECK(allNear(heardOn(72, i * 0.25, (i + 1) * 0.25, true), st[i]) || i > 0);
    // From the note's very first block (its predecessor's tail holds its own pitch).
    bool found = false;
    for (auto& x : heardOn(72, i * 0.25, i * 0.25 + 0.002, true)) found |= std::fabs(x.second - st[i]) < 1e-3;
    CHECK(found);
    found = false;
    for (auto& x : heardOn(76, 0.125 + i * 0.25, 0.127 + i * 0.25, true)) found |= std::fabs(x.second - st[i]) < 1e-3;
    CHECK(found);
  }
  CHECK(allNear(heardOn(60, 0, 1, true), 0));     // the keys themselves aren't moved
}

TEST(seq_automation_eases_and_glides) {
  auto at = [](const char* layer, const char* curve, double beat) {
    Harness h(256, kArp);
    seqOn(h, {{"arp.gate", 100}});
    automate(h, layer, (std::string(R"({"steps":8,"notes":[[0,12,8,100]],"auto":{"1":)") + curve + "}}").c_str());
    h.run(48000, {{0, on(60)}});
    double v = 1e9;
    for (auto& x : heardOn(72, 0, 3, true)) if (x.first <= beat + 1e-9) v = x.second;
    return v;
  };
  const char* L = R"([{"id":1,"target":"sk.pitch"}])";
  // 0 to +4 over steps 0…4 (a beat), then held. A control block is 0.0013 beats.
  CHECK_NEAR(at(L, "[[0,0],[4,4,1]]", 0.5), 2, 0.02);            // a straight line
  CHECK_NEAR(at(L, "[[0,0,2,0.5],[4,4,1]]", 0.5), 2, 0.04);      // an S-curve: half way at the middle
  CHECK(at(L, "[[0,0,2,0.5],[4,4,1]]", 0.25) < 0.6);             //   slow to leave
  CHECK(at(L, "[[0,0,2,0.5],[4,4,1]]", 0.75) > 3.4);             //   and to arrive
  CHECK(at(L, "[[0,0,0,0.5],[4,4,1]]", 0.5) < 1);                // eases in
  CHECK(at(L, "[[0,0,0,-0.5],[4,4,1]]", 0.5) > 3);               // eases out
  CHECK_NEAR(at(L, "[[0,0,2,0.5],[4,4,1]]", 1.1), 4, 1e-3);      // and lands exactly
  // Glide: a jump from 0 to 4 at step 4 takes a step (a quarter beat).
  const char* G = R"([{"id":1,"target":"sk.pitch","glide":1}])";
  CHECK_NEAR(at(G, "[[0,0,1],[4,4,1]]", 0.99), 0, 1e-3);
  CHECK_NEAR(at(G, "[[0,0,1],[4,4,1]]", 1.125), 2, 0.08);
  CHECK_NEAR(at(G, "[[0,0,1],[4,4,1]]", 1.26), 4, 1e-3);
  CHECK_NEAR(at(L, "[[0,0,1],[4,4,1]]", 1.002), 4, 1e-3);        // without it, at once
}

TEST(seq_automation_in_scale_steps) {
  Harness h(256, kArp);
  seqOn(h, {{"arp.gate", 100}});
  useScale(*h.eng, "Major", 0);
  // +2 scale steps: from E a minor third (G), from C a major third (E).
  automate(h, R"([{"id":1,"target":"sk.pitch","snap":"scale"}])", R"({"steps":8,"notes":[[0,0,8,100],[0,4,8,100]],"auto":{"1":[[0,2,1]]}})");
  h.run(12000, {{0, on(60)}});
  bool c = false, e = false;
  for (auto& x : heardOn(60, 0.1, 0.4, true)) c |= std::fabs(x.second - 4) < 1e-3;   // (the key itself plays C too)
  for (auto& x : heardOn(64, 0.1, 0.4, true)) e |= std::fabs(x.second - 3) < 1e-3;
  CHECK(c && e);
}

TEST(seq_automation_sets_adds_and_drives_the_matrix) {
  auto value = [](const char* layers, const char* curves, const char* routes, double knob, int key, double beat) {
    Harness h(256, kArp);
    seqOn(h, {{"arp.gate", 100}});
    h.eng->params().set(h.param("mod"), knob);
    h.run(9600);
    route(h, routes);
    automate(h, layers, (std::string(R"({"steps":4,"notes":[[0,12,4,100]],"auto":)") + curves + "}").c_str());
    gLog.mods.clear();
    h.run(60000, {{h.pos, on(60)}});
    double v = 1e9;
    const auto all = heardOn(key, 0, 9, false);
    const double t0 = all.empty() ? 0 : all.front().first;
    for (auto& x : all) if (x.first <= t0 + beat + 1e-9) v = x.second;
    return v;
  };
  const char* set = R"([{"id":2,"target":"mod"}])";
  const char* add = R"([{"id":2,"target":"mod","mode":"add"}])";
  CHECK_NEAR(value(set, R"({"2":[[0,0.7,1]]})", "[]", 0.2, 72, 0.5), 0.7, 1e-3);     // the knob waits underneath
  CHECK_NEAR(value(add, R"({"2":[[0,0.5,1]]})", "[]", 0.2, 72, 0.5), 0.7, 1e-3);
  CHECK_NEAR(value(set, R"({"2":[[0,0.5,1]]})", R"([{"src":"const","dst":"mod","amt":0.25}])", 0.2, 72, 0.5), 0.75, 1e-3);   // routes add to it
  CHECK_NEAR(value(set, R"({"2":[[0,0.7,1]]})", "[]", 0.2, 60, 0.5), 0.2, 1e-3);     // the held key keeps its knob…
  CHECK_NEAR(value(R"([{"id":2,"target":"mod","keys":true}])", R"({"2":[[0,0.7,1]]})", "[]", 0.2, 60, 0.5), 0.7, 1e-3);   // …unless asked
  CHECK_NEAR(value(set, "{}", "[]", 0.2, 72, 0.5), 0.2, 1e-3);                       // nothing drawn in this pattern
  CHECK_NEAR(value(R"([{"id":2,"target":"mod","on":false}])", R"({"2":[[0,0.7,1]]})", "[]", 0.2, 72, 0.5), 0.2, 1e-3);
  // As a mod source, on a loop of 3 steps against the pattern's 4: at beat 0.8 (step 3.2) it's back at 0.2.
  const char* src = R"([{"id":3,"length":3}])";
  const char* r = R"([{"src":"arp.auto3","dst":"mod","amt":0.5}])";
  CHECK_NEAR(value(src, R"({"3":[[0,0],[3,1]]})", r, 0.2, 72, 0.375), 0.2 + 0.5 * 0.5, 0.01);
  CHECK_NEAR(value(src, R"({"3":[[0,0],[3,1]]})", r, 0.2, 72, 0.8), 0.2 + 0.5 * (0.2 / 3), 0.01);
}

TEST(seq_automation_tails) {
  // A note a step long with a long release; the curve jumps at step 1.
  auto tail = [](const char* follow, double beat) {
    Harness h(256, kArp);
    seqOn(h, {{"arp.gate", 90}, {"arp.envMode", 0}, {"env1.release", 1}});
    automate(h, (std::string(R"([{"id":1,"target":"sk.pitch","follow":")") + follow + "\"}]").c_str(),
             R"({"steps":8,"notes":[[0,12,1,100]],"auto":{"1":[[0,0,1],[0.5,1,1],[1,7,1]]}})");
    h.run(12000, {{0, on(60)}});
    double v = 1e9;
    for (auto& x : heardOn(72, 0, 1, true)) if (x.first <= beat + 1e-9) v = x.second;
    return v;
  };
  for (const char* f : {"tail", "held"}) CHECK_NEAR(tail(f, 0.2), 1, 1e-3);
  CHECK_NEAR(tail("start", 0.2), 0, 1e-3);
  CHECK_NEAR(tail("tail", 0.4), 7, 1e-3);
  CHECK_NEAR(tail("held", 0.4), 1, 1e-3);     // let go before the jump: its tail keeps its pitch
}

TEST(seq_automation_of_what_voices_share) {
  // processGlobal sees the newest key's curve, and the knob again once it ends.
  Harness h(256, kArp);
  seqOn(h, {{"arp.phraseRelease", 0.002}});
  h.eng->params().set(h.param("mod"), 0.2);
  automate(h, R"([{"id":1,"target":"mod"}])", R"({"steps":8,"notes":[],"auto":{"1":[[0,0.9,1],[2,0.4,1]]}})");
  auto meter = [&] {
    std::vector<float> src(h.eng->modSources().size()), par(static_cast<std::size_t>(h.eng->params().size())), sh(8);
    h.eng->readModMeters(src.data(), par.data(), sh.data());
    return h.synth->seenMod;
  };
  h.run(4800);
  CHECK_NEAR(meter(), 0.2, 1e-3);
  h.run(9600, {{h.pos, on(60)}});             // step 1.6
  CHECK_NEAR(meter(), 0.9, 1e-2);
  std::array<float, 16> at{};
  CHECK(h.eng->seqLaneCount() == 16);
  h.eng->readSeqPositions(at.data());
  CHECK_NEAR(at[0], 1.6, 0.01);
  CHECK(at[1] < 0);
  h.run(9600);
  CHECK_NEAR(meter(), 0.4, 1e-2);
  h.run(9600, {{h.pos, off(60)}});
  CHECK_NEAR(meter(), 0.2, 1e-3);
  h.eng->readSeqPositions(at.data());
  CHECK(at[0] < 0);
}

TEST(seq_reports_its_keys_and_notes) {
  Harness h(256, kArp);
  seqOn(h, {{"arp.gate", 100}});
  automate(h, R"([{"id":1,"target":"sk.pitch"}])", R"({"steps":4,"notes":[[0,12,2,100],[0,7,1,100]],"auto":{"1":[[0,2,1]]}})");
  std::array<float, 16> keys{}, notes{}, bends{};
  auto down = [&] {
    h.eng->readSeqNotes(keys.data(), notes.data(), bends.data());
    std::vector<int> v;
    for (std::size_t i = 0; i < notes.size(); ++i) if (notes[i] >= 0) { v.push_back(static_cast<int>(notes[i])); CHECK_NEAR(bends[i], 2, 1e-3); }
    std::sort(v.begin(), v.end());
    return v;
  };
  h.run(2560);
  CHECK(down().empty() && keys[0] < 0);
  h.run(3072, {{h.pos, on(60)}});
  CHECK(down() == (std::vector<int>{67, 72}));      // not the held key
  CHECK(keys[0] == 60.f && keys[1] < 0);
  h.run(6144, {{h.pos, on(62)}});
  h.eng->readSeqNotes(keys.data(), notes.data(), bends.data());
  CHECK(keys[0] == 62.f && keys[1] == 60.f);        // newest first
  h.run(24000, {{h.pos, off(60)}, {h.pos + 1, off(62)}});
  CHECK(down().empty() && keys[0] < 0);
}

// ---- recording automation (§4b)

static MidiEvent wheel(float v) { MidiEvent e; e.type = MidiEvent::Type::PitchBend; e.value = v; return e; }
static MidiEvent modWheel(float v) { return CC{1, v}; }
static std::vector<AutomationMove> movesOf(Harness& h) {
  std::vector<AutomationMove> v;
  AutomationMove m;
  while (h.eng->takeAutomationMove(m)) v.push_back(m);
  return v;
}
static AutomationArm pitchArm(int layer = 1) { AutomationArm a; a.layer = layer; a.low = -12; a.mid = 0; a.high = 12; a.step = 1; return a; }

TEST(recording_the_bend_wheel_as_pitch) {
  for (const int block : {64, 256, 1024}) {
    Harness h(block, kArp);
    seqOn(h, {{"arp.gate", 100}});
    // Steps of 6000 samples (120 BPM, sixteenths).
    automate(h, R"([{"id":1,"target":"sk.pitch","follow":"held"}])", R"({"steps":8,"notes":[[0,12,8,100]],"auto":{"1":[[0,-3,1]]}})");
    h.eng->armAutomation(pitchArm());
    h.run(36000, {{0, on(60)}, {9000, wheel(0.5f)}, {15000, wheel(0.6f)}, {21000, wheel(0)}, {30000, wheel(0)}});
    // The sound follows the hand while it's off centre, the curve before.
    CHECK(allNear(heardOn(72, 0, 8900 / 24000.0, true), -3));
    CHECK(allNear(heardOn(72, 9100 / 24000.0, 14900 / 24000.0, true), 6));
    CHECK(allNear(heardOn(72, 15100 / 24000.0, 20900 / 24000.0, true), 7));
    auto m = movesOf(h);
    CHECK(m.size() > 4 && m.front().kind == AutomationMove::Kind::Start && m.back().kind == AutomationMove::Kind::End);
    CHECK(m.front().layer == 1 && m.front().pattern == 0);
    CHECK_NEAR(m.front().step, 1.5, 0.003);
    CHECK_NEAR(m.front().value, 6, 1e-6);
    CHECK_NEAR(m.back().step, 3.5, 0.003);
    float at7 = 0;
    for (auto& x : m) if (x.value == 7.f && at7 == 0) at7 = x.step;
    CHECK_NEAR(at7, 2.5, 0.003);
    // Until the page has written it (or 0.6 s), its last value holds.
    CHECK(allNear(heardOn(72, 21100 / 24000.0, 35000 / 24000.0, true), 7));
    h.eng->automationWritten();
    h.run(4800);
    CHECK(allNear(heardOn(72, 36300 / 24000.0, 40000 / 24000.0, true), -3));
    // Disarmed, the wheel is the sound's again.
    h.eng->armAutomation({});
    h.run(2400);
    gLog.mods.clear();
    h.run(4800, {{h.pos, wheel(1)}});
    CHECK(movesOf(h).empty());
    CHECK(!allNear(heardOn(72, 0, 100, true), -3));
  }
}

TEST(recording_a_control_until_it_is_let_go) {
  Harness h(256, kArp);
  seqOn(h, {{"arp.gate", 100}});
  automate(h, R"([{"id":2}])", R"({"steps":4,"notes":[[0,12,4,100]]})");
  AutomationArm a;
  a.layer = 2;
  h.eng->armAutomation(a);
  h.eng->touchAutomation(0.4f);     // nothing is playing: nothing to record
  h.run(2560);
  CHECK(movesOf(h).empty());
  h.run(1024, {{h.pos, on(60)}});
  h.eng->touchAutomation(0.4f);
  h.run(3072);
  h.eng->touchAutomation(0.8f);
  h.run(3072);
  h.eng->releaseAutomation();
  h.run(512);
  auto m = movesOf(h);
  CHECK(m.front().kind == AutomationMove::Kind::Start && m.back().kind == AutomationMove::Kind::End);
  CHECK_NEAR(m.front().value, 0.4, 1e-6);
  CHECK_NEAR(m.back().value, 0.8, 1e-6);
  CHECK_NEAR(m.front().step, 1024 / 6000.0, 0.05);
  CHECK_NEAR(m.back().step - m.front().step, 6144 / 6000.0, 0.02);
  // Letting go of the key ends a take too.
  h.eng->touchAutomation(0.2f);
  h.run(3072);
  h.run(3072, {{h.pos, off(60)}});
  m = movesOf(h);
  CHECK(!m.empty() && m.back().kind == AutomationMove::Kind::End);
  // So does stopping everything.
  h.run(1024, {{h.pos, on(60)}});
  h.eng->touchAutomation(0.6f);
  h.run(3072);
  h.eng->panic();
  h.run(3072);
  m = movesOf(h);
  CHECK(!m.empty() && m.back().kind == AutomationMove::Kind::End);
}

TEST(recording_stops_before_a_still_wheel_erases_it) {
  Harness h(256, kArp);
  seqOn(h, {{"arp.gate", 100}});
  automate(h, R"([{"id":1}])", R"({"steps":4,"notes":[[0,12,4,100]]})");
  AutomationArm a;
  a.layer = 1;
  h.eng->armAutomation(a);
  // Moved at steps 1 and 2, then left up: written on to step 5 (1 again), not over it.
  h.run(48000, {{0, on(60)}, {6000, modWheel(0.5f)}, {12000, modWheel(1)}});
  auto m = movesOf(h);
  CHECK(m.back().kind == AutomationMove::Kind::End);
  CHECK_NEAR(m.back().step, 5, 0.01);
  // Moving it again records again.
  h.run(3072, {{h.pos, modWheel(0.25f)}});
  m = movesOf(h);
  CHECK(!m.empty() && m.front().kind == AutomationMove::Kind::Start && std::fabs(m.front().value - 0.25f) < 0.01f);
  CHECK(m.front().step >= 0 && m.front().step < 4.01f);
}

// The wheels as the voices playing `key` had them from beat a to b.
static std::vector<std::pair<double, double>> wheelOn(int key, double a, double b, bool bend) {
  std::vector<std::pair<double, double>> v;
  for (auto& m : gLog.mods)
    if (m.key == key && m.beat >= a - 1e-9 && m.beat < b - 1e-9) v.push_back({m.beat, bend ? m.bend : m.wheel});
  return v;
}

// ctx.bendOffset(): the curve's part of the bend, whatever the wheel is doing.
TEST(automation_bend_offset) {
  for (bool add : {false, true}) {
    Harness h(256, kArp);
    seqOn(h, {{"arp.gate", 100}});
    automate(h, add ? R"([{"id":1,"target":"sk.bend","mode":"add"}])" : R"([{"id":1,"target":"sk.bend"}])",
             R"({"steps":2,"notes":[[0,12,2,100]],"auto":{"1":[[0,0.5,1],[1,0.25,1]]}})");
    MidiEvent w;
    w.type = MidiEvent::Type::PitchBend;
    w.value = 0.25f;
    h.run(11000, {{0, on(60)}, {3000, w}});
    int key = 0, curve = 0;
    for (auto& m : gLog.mods) {
      if (m.key == 60) { ++key; CHECK(m.bendOffset == 0); }              // the player's own key: no curve
      if (m.key != 72) continue;
      ++curve;
      const bool first = m.beat < 0.24, second = m.beat > 0.26 && m.beat < 0.45;
      if (add && first) CHECK_NEAR(m.bendOffset, 0.5, 0.01);
      if (add && second) CHECK_NEAR(m.bendOffset, 0.25, 0.01);
      if (!add && m.beat < 0.12) CHECK_NEAR(m.bendOffset, 0.5, 0.01);     // the wheel at rest
      if (!add && m.beat > 0.15 && first) CHECK_NEAR(m.bendOffset, 0.25, 0.01);   // moved: the curve stays put
      if (!add && second) CHECK_NEAR(m.bendOffset, 0, 0.01);
    }
    CHECK(key > 20 && curve > 20);
  }
}

TEST(automation_stands_in_for_the_wheels) {
  Harness h(256, kArp);
  loadMod(h, R"({"mod":[{"src":"modwheel","dst":"mod","amt":1}]})");
  seqOn(h, {{"arp.gate", 100}, {"bendRange", 12}});
  automate(h, R"([{"id":1,"target":"sk.modwheel"},{"id":2,"target":"sk.bend"}])",
           R"({"steps":2,"notes":[[0,12,2,100]],"auto":{"1":[[0,0.25,1],[1,0.75,1]],"2":[[0,0.5,1],[1,-1,1]]}})");
  // Steps of a quarter beat. The player's own wheels are elsewhere.
  h.run(11000, {{0, CC{1, 1.f}}, {0, on(60)}});
  CHECK(allNear(wheelOn(72, 0, 0.24, false), 0.25));
  CHECK(allNear(wheelOn(72, 0.26, 0.45, false), 0.75));
  CHECK(allNear(wheelOn(72, 0, 0.24, true), 0.5));
  CHECK(allNear(heardOn(72, 0, 0.24, true), 6));          // half of a 12-semitone bend range
  CHECK(allNear(heardOn(72, 0.26, 0.45, true), -12));
  CHECK(allNear(heardOn(72, 0.001, 0.24, false), 0.25));  // a route from the wheel follows it
  CHECK(allNear(wheelOn(60, 0, 0.45, false), 1));         // the key itself keeps the real one
  CHECK_NEAR(h.synth->seenWheel, 0.75, 1e-3);             // what's shared follows the newest key's
  // Nothing real moved: when the sequence stops, the wheel is where it was.
  h.run(48000, {{h.pos, off(60)}});
  CHECK_NEAR(h.synth->seenWheel, 1, 1e-3);

  // Add: on top of the player's, and never past the wheel's ends.
  Harness k(256, kArp);
  seqOn(k, {{"arp.gate", 100}});
  automate(k, R"([{"id":1,"target":"sk.modwheel","mode":"add"}])",
           R"({"steps":2,"notes":[[0,12,2,100]],"auto":{"1":[[0,-0.25,1],[1,0.75,1]]}})");
  k.run(11000, {{0, CC{1, 0.5f}}, {0, on(60)}});
  CHECK(allNear(wheelOn(72, 0, 0.24, false), 0.25));
  CHECK(allNear(wheelOn(72, 0.26, 0.45, false), 1));
}

TEST(arpeggiator_automation) {
  for (const int block : {64, 256, 1024}) for (const int mode : {0, 7}) {   // Up, Pattern
    Harness h(block, kArp);
    arpOn(h, {{"arp.gate", 100}, {"arp.sync", 1}, {"arp.mode", static_cast<double>(mode)}});
    Json bank = h.eng->customState("sk.arp");
    bank["auto"] = Json::parse(R"([{"id":1,"target":"mod"},{"id":2,"target":"sk.pitch","follow":"held"},{"id":4,"target":"sk.bend","paused":true}])");
    bank["patterns"][std::size_t{0}] = Json::parse(R"({"steps":4,"notes":[[0,0,1,100],[1,1,1,100],[2,0,1,100],[3,1,1,100]],"auto":{"1":[[0,0],[4,1]],"2":[[0,0,1],[2,5,1]]}})");
    CHECK(h.eng->setCustomState("sk.arp", bank));
    // The chord begins 1000 samples in; its curve does too (steps of 6000).
    const double t0 = 1000 / 24000.0;
    h.run(27000, {{1000, on(60)}, {1000, on(64)}});
    int n = 0;
    for (auto& m : gLog.mods) {
      const double x = std::fmod((m.beat - t0) * 4, 4.0);
      if (m.beat < t0 + 0.002 || x < 0.02 || x > 3.98) continue;
      ++n;
      CHECK_NEAR(m.value, x / 4, 0.01);
    }
    CHECK(n > 100);
    CHECK(allNear(heardOn(60, t0, t0 + 0.24, true), 0));
    CHECK(allNear(heardOn(60, t0 + 0.51, t0 + 0.74, true), 5));
    // A new phrase starts the curve again.
    h.run(24000, {{h.pos, off(60)}, {h.pos, off(64)}});
    gLog.mods.clear();
    const int at = h.pos;
    h.run(3000, {{at, on(67)}});
    CHECK(!gLog.mods.empty());
    CHECK_NEAR(gLog.mods.back().value, 0.125, 0.02);
    // Saved and loaded with the sound; the sequencer's own bank has none.
    Json patch = h.eng->savePatch();
    CHECK(patch["custom"]["sk.arp"]["auto"].size() == 3);
    CHECK(!patch["custom"]["sk.arp"]["auto"][2].contains("paused"));
    CHECK(!patch["custom"]["sk.seq"].contains("auto"));
    Harness k(block, kArp);
    CHECK(k.eng->loadPatch(patch).ok);
    CHECK(k.eng->savePatch()["custom"]["sk.arp"] == patch["custom"]["sk.arp"]);
  }
}

TEST(recording_over_the_arpeggiator) {
  Harness h(256, kArp);
  arpOn(h, {{"arp.gate", 100}, {"arp.sync", 1}});
  Json bank = h.eng->customState("sk.arp");
  bank["auto"] = Json::parse(R"([{"id":3,"target":"sk.modwheel"}])");
  CHECK(h.eng->setCustomState("sk.arp", bank));
  AutomationArm a;
  a.layer = 3;
  h.eng->armAutomation(a);
  // Steps of 6000: the wheel moves at 1.5, its real place unchanged for the sound.
  h.run(24000, {{0, on(60)}, {9000, modWheel(0.5f)}, {15000, modWheel(0.75f)}, {21000, off(60)}});
  auto m = movesOf(h);
  CHECK(m.size() > 3 && m.front().kind == AutomationMove::Kind::Start && m.back().kind == AutomationMove::Kind::End);
  CHECK(m.front().layer == 3);
  CHECK_NEAR(m.front().step, 1.5, 0.003);
  CHECK_NEAR(m.front().value, 0.5, 0.01);
  CHECK_NEAR(m.back().step, 3.5, 0.05);
  CHECK(allNear(wheelOn(60, 0, 0.37, false), 0));
  CHECK(allNear(wheelOn(60, 0.42, 0.62, false), 0.5, 0.01));
}

TEST(all_notes_off_lifts_the_pedal_for_sequences) {
  // As it does for the voices: the page (or a DAW) thinks the pedal is up, so
  // the next key must stop its arpeggio (1) or sequence (2) when it's let go.
  auto cc = [](int n, float v) { MidiEvent e; e.type = MidiEvent::Type::CC; e.cc = n; e.value = v; return e; };
  for (const int type : {1, 2}) for (const bool wasOff : {false, true}) {
    Harness h(256, kArp);
    seqOn(h);
    automate(h, "[]", R"({"steps":2,"notes":[[0,12,2,100]]})");
    h.eng->params().set(h.param("arp.on"), wasOff ? 0 : type);
    h.run(2560, {{0, cc(64, 1)}});
    h.run(2560, {{h.pos, cc(123, 0)}});
    h.eng->params().set(h.param("arp.on"), type);
    h.run(2560);
    h.run(256, {{h.pos, on(60)}});
    CHECK(h.eng->takeStats().activeVoices > 0);
    h.run(48000, {{h.pos, off(60)}});
    int sounding = 0;
    for (int i = 0; i < 100; ++i) { h.run(256); sounding += h.eng->takeStats().activeVoices; }
    CHECK(sounding == 0);
  }
}

TEST(seq_automation_is_saved) {
  Harness h(256, kArp);
  const char* layers = R"([{"id":1,"target":"sk.pitch","mode":"add","snap":"scale","follow":"held","glide":0.25,"length":12,"keys":true},
                           {"id":2,"target":"no.such","mode":"set","follow":"tail","paused":true},{"id":4,"follow":"start","on":false}])";
  automate(h, layers, R"({"steps":4,"notes":[[0,12,1,100]],"auto":{"1":[[0,0,1],[1,2,2,0.5],[3,-2,0,-0.25],[4,0]],"2":[[0,440]]}})");
  Json live = h.eng->customState("sk.seq");
  CHECK(live["auto"][1]["paused"].boolean(false));
  Json patch = h.eng->savePatch();
  const Json& bank = patch["custom"]["sk.seq"];
  CHECK(bank["auto"].size() == 3);
  CHECK(!bank["auto"][1].contains("paused"));             // a pause by hand isn't part of the sound
  CHECK(bank["auto"][1]["target"].string() == "no.such"); // kept, though it moves nothing here
  CHECK_NEAR(bank["auto"][0]["glide"].number(), 0.25, 0);
  CHECK(bank["patterns"][0]["auto"]["1"].dump(0) == Json::parse("[[0,0,1],[1,2,2,0.5],[3,-2,0,-0.25],[4,0]]").dump(0));
  Harness k(256, kArp);
  CHECK(k.eng->loadPatch(patch).ok);
  CHECK(k.eng->savePatch()["custom"]["sk.seq"] == bank);
  k.run(4800, {{0, on(60)}});                              // and it plays
  // A patch without automation reads as it always did.
  Harness p(256, kArp);
  CHECK(!p.eng->customState("sk.seq").contains("auto"));
  CHECK(!p.eng->customState("sk.seq")["patterns"][0].contains("auto"));
  // Bad data is tamed: no crash, nothing but finite values.
  automate(p, R"([{"id":9},{"id":1,"target":"arp.gate"},{"id":2,"target":"mod","glide":-4,"length":9999}])",
           R"({"steps":4,"notes":[[0,12,1,100]],"auto":{"1":[[0,1e30],["x"],[-5,0]],"2":[[900,5,7,9],[2,-3]]}})");
  p.eng->params().set(p.param("arp.on"), 2);
  for (float x : p.run(24000, {{0, on(60)}})) CHECK(std::isfinite(x));
}

TEST(seq_automation_ignores_the_block_size) {
  auto render = [](int block) {
    Harness h(block, kArp);
    seqOn(h, {{"arp.swing", 40}, {"arp.quantize", 1}, {"arp.phraseRelease", 0.3}, {"env1.release", 0.4}});
    Json bank = h.eng->customState("sk.seq");
    bank["auto"] = Json::parse(R"([{"id":1,"target":"sk.pitch","follow":"held","glide":0.5},{"id":2,"target":"mod"},{"id":3,"length":5}])");
    bank["patterns"][std::size_t{0}] = Json::parse(R"({"steps":8,"notes":[[0,12,2,100],[3,7,1,100],[4,10,3,100]],"auto":{"1":[[0,0,1],[2,3,1],[4,0,2,0.6],[7,-5]],"2":[[0,0],[8,1]],"3":[[0,0],[5,1]]}})");
    CHECK(h.eng->setCustomState("sk.seq", bank));
    route(h, R"([{"src":"arp.auto3","dst":"sk.level","amt":-0.6}])");
    return h.run(120000, {{10, on(57)}, {3000, on(64)}, {30000, off(57)}, {50000, off(64)}, {52000, on(60)}, {70000, off(60)}}, block);
  };
  auto a = render(32), b = render(256), c = render(960);   // (control blocks fall on the same samples)
  double worst = 0;
  for (std::size_t i = 0; i < a.size(); ++i) worst = std::max({worst, static_cast<double>(std::fabs(a[i] - b[i])), static_cast<double>(std::fabs(a[i] - c[i]))});
  CHECK(worst < 1e-3);
}

TEST(seq_levels_follow_per_voice_modulation) {
  // Seq level from velocity: soft keys make quiet sequences, the key itself unchanged.
  auto seqRms = [](int vel) {
    Harness h(256, kArp);
    seqOn(h, {{"arp.seqLevel", -60}, {"arp.keyLevel", -60}});
    seqPattern(h, R"({"steps":1,"notes":[[0,12,1,127]]})");
    route(h, R"([{"src":"velocity","dst":"arp.seqLevel","amt":1}])");
    h.run(24000);
    MidiEvent e = NoteOn{60, vel / 127.f, 0};
    auto out = h.run(12000, {{h.pos, e}});
    return rmsDb(out, 200, 2800);
  };
  const double loud = seqRms(127), soft = seqRms(40);
  CHECK(loud > -30);
  CHECK(loud - soft > 15);
}

TEST(arp_evolve_and_crossfade_are_modulated) {
  {
    // Evolve set to 0 but pushed to 100 % by the matrix: the pattern changes.
    Harness h(256, kArp);
    seqOn(h, {{"arp.evolve", 0}});
    seqPattern(h, R"({"steps":4,"notes":[[0,3,1,100],[1,5,1,100],[2,7,1,100],[3,10,1,100]]})");
    route(h, R"([{"src":"const","dst":"arp.evolve","amt":1}])");
    h.run(6000 * 4 * 16, {{0, on(60)}});
    std::vector<int> first, later;
    for (auto& x : gLog.starts) if (x.arp) (x.beat < 1.0 - 1e-6 ? first : later).push_back(x.note);
    std::vector<int> repeated;
    for (std::size_t i = 0; i + 4 <= later.size(); i += 4) repeated.insert(repeated.end(), first.begin(), first.end());
    later.resize(repeated.size());
    CHECK(later != repeated);
  }
  {
    // Crossfade time pushed from 1 % to 100 %: two notes overlap mid-step.
    auto overlap = [](bool modulated) {
      Harness h(256, kArp);
      seqOn(h, {{"arp.envMode", 3}, {"arp.xfade", 1}, {"arp.keyLevel", -60}});
      seqPattern(h, R"({"steps":2,"notes":[[0,7,1,100],[1,12,1,100]]})");
      if (modulated) route(h, R"([{"src":"const","dst":"arp.xfade","amt":1}])");
      h.run(6000 + 3000, {{0, on(60)}});
      return h.eng->takeStats().activeVoices;
    };
    CHECK(overlap(false) == 2);   // the key (silent) and one note
    CHECK(overlap(true) == 3);    // and the one fading out
  }
}

TEST(phrase_envelope_is_modulated) {
  // The phrase envelope's value (the arp.phrase source, as the meters see it).
  auto phrase = [](Harness& h) {
    std::vector<float> src(h.eng->modSources().size()), prm(static_cast<std::size_t>(h.eng->params().size())), shp(4);
    h.eng->readModMeters(src.data(), prm.data(), shp.data());
    for (std::size_t i = 0; i < src.size(); ++i)
      if (h.eng->modSources()[i].id == "arp.phrase") return src[i];
    CHECK(false);
    return -1.f;
  };
  {
    // Attack 2 ms, pushed to the top of its range (10 s): still rising after 0.25 s.
    auto level = [&](bool modulated) {
      Harness h(256, kArp);
      arpOn(h, {{"arp.gate", 100}});
      if (modulated) route(h, R"([{"src":"const","dst":"arp.phraseAttack","amt":1}])");
      h.run(6000, {{0, on(60)}});
      return phrase(h);
    };
    CHECK(level(false) > 0.9f);
    CHECK(level(true) < 0.1f);
  }
  {
    // Sustain 1, pulled to 0.5 by the matrix, in the arpeggiator and in a sequencer lane.
    for (bool seq : {false, true}) {
      Harness h(256, kArp);
      if (seq) { seqOn(h, {{"arp.phraseDecay", 0.05}}); seqPattern(h, R"({"steps":1,"notes":[[0,12,1,100]]})"); }
      else arpOn(h, {{"arp.phraseDecay", 0.05}, {"arp.gate", 100}});
      route(h, R"([{"src":"const","dst":"arp.phraseSustain","amt":-0.5}])");
      h.run(24000, {{0, on(60)}});
      CHECK_NEAR(phrase(h), 0.5f, 0.02f);
    }
  }
  {
    // Release 50 ms, pushed to 20 s: the phrase still sounds 0.5 s after the key.
    auto tail = [&](bool modulated) {
      Harness h(256, kArp);
      arpOn(h, {{"arp.gate", 100}});
      if (modulated) route(h, R"([{"src":"const","dst":"arp.phraseRelease","amt":1}])");
      h.run(24000 + 12000, {{0, on(60)}, {24000, off(60)}});
      return phrase(h);
    };
    CHECK(tail(false) < 0.01f);
    CHECK(tail(true) > 0.5f);
  }
}

TEST(seq_generator_writes_intervals) {
  for (int seed = 1; seed < 100; ++seed) {
    Json s = Json::object();
    s["kind"] = 1; s["seed"] = seed; s["range"] = 8;
    Json p = arpGeneratePattern(s);
    bool first = false;
    for (auto& n : p["notes"].items()) {
      const int row = static_cast<int>(n[1].number());
      const int pc = ((row % 12) + 12) % 12;
      CHECK(pc == 0 || pc == 3 || pc == 5 || pc == 7 || pc == 10);   // only intervals that sit well over any key
      first |= n[0].number() == 0;
    }
    CHECK(first);
  }
}

TEST(arp_sources_and_reserved_ids) {
  Harness h(256, kArp);
  bool env = false, phrase = false, step = false;
  for (auto& d : h.eng->modSources()) { env |= d.id == "arp.env"; phrase |= d.id == "arp.phrase"; step |= d.id == "arp.step"; }
  CHECK(env && phrase && step);
  auto r = h.eng->setModMatrix(Json::parse(R"([{"src":"arp.env","dst":"mod","amt":1}])"));
  CHECK(r.empty());
  arpOn(h, {{"arp.decay", 0.01}, {"arp.sustain", 0}, {"arp.gate", 100}});
  h.run(6000, {{0, on(60)}});
  // The note envelope reached the voice's "mod" param: high at the start, gone by the end of the step.
  float first = -1, last = -1;
  for (auto& m : gLog.mods) { first = std::max(first, m.value); last = m.value; }
  CHECK(first > 0.3f && last < 0.05f);
  Harness plain;
  for (auto& d : plain.eng->modSources()) CHECK(d.id.rfind("arp.", 0) != 0);
  CHECK(plain.param("arp.on") < 0);

  struct Clash : TestSynth {
    void defineParams(ParamBuilder& b) override { TestSynth::defineParams(b); b.add("arp.speed").range(0, 1); }
  };
  CHECK_THROWS(Engine(std::make_unique<Clash>(), testInfo(kArp)));
  Engine fine(std::make_unique<Clash>(), testInfo());   // without the feature, the ID is the synth's
  CHECK(fine.params().find("arp.speed") >= 0);
}



// The arpeggiator and the sequencer each keep their own copy of the sustain
// pedal. It must not go stale when the pedal moves while they are off: no
// later pedal-up would ever arrive to let go of a sustained key.
static void pedalReleasedWhileOff(int type) {
  Harness h(256, kArp);
  seqOn(h);
  auto& P = h.eng->params();
  P.set(h.param("arp.on"), type);
  h.run(4800, {{0, CC{64, 1.f, 0}}});            // pedal down while it's on
  P.set(h.param("arp.on"), type == 1 ? 2 : 1);   // switched to the other one…
  h.run(4800, {{0, CC{64, 0.f, 0}}});            // …and the pedal comes up there
  P.set(h.param("arp.on"), type);
  h.run(4800, {{0, on(60)}, {2400, off(60)}});   // a tap, no pedal: the key must let go
  h.run(48000);
  int maxActive = 0;
  for (int i = 0; i < 200; ++i) { h.run(480); maxActive = std::max(maxActive, h.eng->takeStats().activeVoices); }
  CHECK(maxActive == 0);
}
TEST(arp_pedal_released_while_off) { pedalReleasedWhileOff(1); }
TEST(seq_pedal_released_while_off) { pedalReleasedWhileOff(2); }

// Whatever is played (pedal, overlapping presses of one key, parameter and mode
// changes, transport jumps and stops, any block size), once every press has been
// matched by its release no voice may stay held: the sequencer's note-offs must
// always arrive.
namespace stress {
struct Seg {
  double seqSync, envMode, gate, rate, pattern, quantize, swing, on, bpm, beatOffset;
  int playing;
  std::vector<std::pair<long, MidiEvent>> ev;   // absolute sample times
};
struct Case { int mode, block; std::vector<Seg> segs; };

static Case make(int mode, int seed) {
  Case c;
  c.mode = mode;
  c.block = seed % 3 == 0 ? 64 : seed % 3 == 1 ? 256 : seed % 2 ? 480 : 2048;
  uint64_t r = 0x9E3779B97F4A7C15ull * static_cast<uint64_t>(seed * 7 + mode + 1);
  auto rnd = [&](int n) { r ^= r << 13; r ^= r >> 7; r ^= r << 17; return static_cast<int>(r % static_cast<uint64_t>(n)); };
  std::map<int, int> down;
  bool pedal = false;
  int playing = seed % 4 != 0;
  double beatOffset = 0;
  long t = 0;
  for (int seg = 0; seg < 12; ++seg) {
    Seg g{};
    g.seqSync = rnd(2); g.envMode = rnd(4); g.gate = 5 + rnd(196); g.rate = rnd(10); g.pattern = 1 + rnd(4);
    g.quantize = rnd(2); g.swing = rnd(60);
    if (rnd(2)) beatOffset = rnd(64) - 8.0 * rnd(3);   // a transport jump
    if (seed % 4 == 1) playing = rnd(2);
    g.bpm = 60 + rnd(180);
    g.on = rnd(8) == 0 ? rnd(3) : 2;
    g.beatOffset = beatOffset;
    g.playing = playing;
    for (int i = 0; i < 12; ++i) {
      t += rnd(seed % 5 == 0 ? 40000 : 9000);   // some with gaps long enough for phrases to end
      int n = 48 + rnd(14), k = rnd(10);
      if (k == 0) {
        pedal = !pedal || rnd(3) == 0;   // sometimes down again while down
        MidiEvent e = CC{64, pedal ? 1.f : 0.f, 0};
        g.ev.push_back({t, e});
        if (rnd(2)) g.ev.push_back({t + 1, e});
      } else if (down.count(n) || (!down.empty() && k < 4)) {
        int m = down.count(n) ? n : down.begin()->first;
        g.ev.push_back({t, off(m)});
        if (--down[m] == 0) down.erase(m);
      } else {
        g.ev.push_back({t, on(n)});
        ++down[n];
        if (k == 9) { g.ev.push_back({t + 1, on(n)}); ++down[n]; }   // pressed twice (two controllers, say)
      }
    }
    c.segs.push_back(std::move(g));
  }
  Seg fin{};
  fin.seqSync = 1; fin.envMode = 0; fin.gate = 100; fin.rate = 3; fin.pattern = 1; fin.bpm = 120; fin.on = 2;
  fin.playing = playing; fin.beatOffset = beatOffset;
  if (pedal) fin.ev.push_back({++t, CC{64, 0.f, 0}});
  for (auto& [m, n] : down) for (int i = 0; i < n; ++i) fin.ev.push_back({++t, off(m)});
  c.segs.push_back(std::move(fin));
  return c;
}

// Plays a case and returns how many voices are still held 5 s after the last release.
static int run(const Case& c) {
  Harness h(c.block, kArp);
  seqOn(h);
  auto& P = h.eng->params();
  P.set(h.param("voiceMode"), c.mode);
  for (const Seg& g : c.segs) {
    P.set(h.param("arp.seqSync"), g.seqSync); P.set(h.param("arp.envMode"), g.envMode);
    P.set(h.param("arp.gate"), g.gate); P.set(h.param("arp.rate"), g.rate);
    P.set(h.param("arp.pattern"), g.pattern); P.set(h.param("arp.quantize"), g.quantize);
    P.set(h.param("arp.swing"), g.swing); P.set(h.param("arp.on"), g.on);
    h.ht.bpm = g.bpm; h.ht.playing = g.playing; h.beatOffset = g.beatOffset;
    long last = h.pos;
    for (auto& [at, e] : g.ev) last = std::max(last, at);
    std::vector<std::pair<long, MidiEvent>> ev;
    for (auto& [at, e] : g.ev) ev.push_back({std::max(at, h.pos), e});
    h.run(last - h.pos + 1, ev, c.block);
  }
  h.run(48000 * 5, {}, c.block);
  return h.eng->takeStats().activeVoices;
}
}  // namespace stress

TEST(seq_never_leaves_notes_stuck) {
  int bad = 0;
  for (int mode = 0; mode < 3; ++mode) {
    for (int seed = 1; seed <= 24; ++seed) {
      stress::Case c = stress::make(mode, seed);
      if (const int stuck = stress::run(c)) {
        ++bad;
        std::printf("  stuck: voiceMode %d seed %d: %d voices\n", mode, seed, stuck);
      }
    }
  }
  CHECK(bad == 0);
}

// MidiEvent::gain (API.md §5b): a level on top of velocity, kept by held, arpeggiated and
// sequenced notes alike.
TEST(note_gain_scales_the_note) {
  auto level = [](float gain, int arpType) {
    Harness h(256, kArp);
    if (arpType) h.eng->params().set(h.param("arp.on"), arpType);
    MidiEvent e = on(60);
    e.gain = gain;
    auto out = h.run(24000, {{0, e}});
    return rmsDb(out, 12000, 24000);
  };
  for (int type : {0, 1, 2}) {                 // played, arpeggiated, sequenced
    CHECK_NEAR(level(0.5f, type) - level(1.f, type), -6.02, 0.3);
    CHECK_NEAR(level(0.25f, type) - level(1.f, type), -12.04, 0.5);
  }
  CHECK(level(0.f, 0) < -100);                 // gain 0 is silent
}

// ------------------------------------------------------------ ctx.events() in processGlobal (API.md §4a)

using Heard = TestSynth::Heard;
static bool sameHeard(const std::vector<Heard>& a, const std::vector<Heard>& b) {
  if (a.size() != b.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    const MidiEvent &x = a[i].e, &y = b[i].e;
    if (a[i].at != b[i].at || x.type != y.type || x.note != y.note || x.vel != y.vel || x.gain != y.gain || x.cc != y.cc ||
        x.arp != y.arp || x.arpLane != y.arpLane || x.input != y.input || std::fabs(x.beat - y.beat) > 1e-6) return false;
  }
  return true;
}

TEST(global_events_are_what_the_voices_get) {
  Harness h;
  h.synth->heard.reserve(64);
  h.synth->scheduleFifth = true;
  h.run(48000, {{100, on(60)}, {5000, CC{11, 0.5f}}, {5000, on(64)}, {5001, off(64)}, {9000, off(60)}});
  std::vector<std::pair<long, int>> ons, offs;
  int ccs = 0;
  for (auto& x : h.synth->heard) {
    if (x.e.isNoteOn()) ons.push_back({x.at, x.e.note});
    if (x.e.isNoteOff()) offs.push_back({x.at, x.e.note});
    if (x.e.isCC(11)) { ++ccs; CHECK(x.at == 5000 && ons.size() == 1); }   // before the note at its sample
    CHECK(x.e.input == (x.e.isCC(11) || x.e.note == 60 || x.e.note == 64));
    CHECK_NEAR(x.e.beat, static_cast<double>(x.at) / 24000, 1.0 / 24000);
  }
  CHECK(ccs == 1);
  // Each once, at its own sample; the scheduled fifths too (1/8 grid + half a beat).
  CHECK((ons == std::vector<std::pair<long, int>>{{100, 60}, {5000, 64}, {24000, 67}, {24000, 71}}));
  CHECK((offs == std::vector<std::pair<long, int>>{{5001, 64}, {9000, 60}, {30000, 67}, {30000, 71}}));

  // What processEvents keeps to itself never arrives.
  Harness q;
  q.synth->heard.reserve(8);
  q.synth->swallowInput = true;
  q.run(4800, {{0, on(60)}, {2000, off(60)}});
  CHECK(q.synth->heard.empty());
}

TEST(global_events_hear_the_arpeggiator) {
  Harness h(256, kArp);
  h.synth->heard.reserve(64);
  arpOn(h);   // 1/16 at 120 bpm: a step every 6000 samples, each 3000 long
  MidiEvent soft = on(64);
  soft.gain = 0.5f;
  h.run(24000, {{0, on(60)}, {10, soft}, {20, on(67)}});
  std::vector<std::pair<long, int>> ons, offs;
  for (auto& x : h.synth->heard) {
    CHECK(x.e.arp && x.e.arpLane < 0 && !x.e.input);   // the keys themselves aren't there
    if (x.e.isNoteOn()) {
      ons.push_back({x.at, x.e.note});
      CHECK(x.e.gain == (x.e.note == 64 ? 0.5f : 1.f));   // the key's level comes along
      CHECK_NEAR(x.e.vel, soft.vel, 1e-6);
    } else {
      offs.push_back({x.at, x.e.note});
    }
  }
  CHECK((ons == std::vector<std::pair<long, int>>{{0, 60}, {6000, 64}, {12000, 67}, {18000, 60}}));
  CHECK((offs == std::vector<std::pair<long, int>>{{3000, 60}, {9000, 64}, {15000, 67}, {21000, 60}}));

  // The sequencer: the key as played, and its lane's notes.
  Harness s(256, kArp);
  s.synth->heard.reserve(64);
  seqOn(s);
  s.run(13000, {{0, on(60)}});
  int keys = 0;
  std::vector<std::pair<long, int>> seq;
  for (auto& x : s.synth->heard) {
    if (!x.e.isNoteOn()) continue;
    if (x.e.arp) { seq.push_back({x.at, x.e.note}); CHECK(x.e.arpLane >= 0); }
    else { ++keys; CHECK(x.e.note == 60 && x.e.input && x.at == 0); }
  }
  CHECK(keys == 1);
  CHECK((seq == std::vector<std::pair<long, int>>{{0, 72}, {12000, 67}}));
}

TEST(global_events_dont_depend_on_the_block_size) {
  for (int type : {0, 1, 2}) {
    std::vector<Heard> want;
    for (int block : {256, 1, 31, 32, 100, 441, 1024}) {
      Harness h(block, kArp);
      h.synth->heard.reserve(512);
      h.synth->scheduleFifth = true;
      if (type) arpOn(h, {{"arp.gate", 130}});   // overlapping notes
      h.eng->params().set(h.param("arp.on"), type);
      h.run(50000, {{7, on(60)}, {900, on(64)}, {901, CC{1, 0.3f}}, {20011, off(60)}, {33333, off(64)}, {40000, on(50)}, {45000, off(50)}}, block);
      auto& got = h.synth->heard;
      int ons = 0, offs = 0;
      for (auto& x : got) { ons += x.e.isNoteOn(); offs += x.e.isNoteOff(); }
      CHECK(ons > 3 && offs > 3 && got.size() < 512);
      if (want.empty()) want = got;
      else CHECK(sameHeard(got, want));
    }
  }
}

TEST(global_events_all_notes_off_ends_the_arpeggio) {
  Harness h(256, kArp);
  h.synth->heard.reserve(64);
  arpOn(h, {{"arp.gate", 100}, {"arp.latch", 1}});
  h.run(7000, {{0, on(60)}, {10, on(64)}, {5000, off(60)}, {5000, off(64)}});   // latched: still playing
  h.eng->allNotesOff();
  h.run(48000);
  int sounding = 0;
  bool allOff = false;
  for (auto& x : h.synth->heard) {
    if (x.e.isCC(123)) { allOff = true; CHECK(sounding == 0); }   // its note-offs come first
    if (allOff) CHECK(!x.e.isNoteOn());
    sounding += x.e.isNoteOn() ? 1 : x.e.isNoteOff() ? -1 : 0;
  }
  CHECK(allOff && sounding == 0);
}

// ------------------------------------------------------------ Multi (API.md §5b)

static const char* kMulti = R"(,"multi":true)";

struct MultiRig {
  std::unique_ptr<Multi> m;
  HostTransport ht;
  long pos = 0;
  explicit MultiRig(int parts = 2, const char* extra = kMulti, int block = 256) : block(block) {
    std::string ex = extra;
    m = std::make_unique<Multi>([ex] { return std::make_unique<Engine>(std::make_unique<TestSynth>(), testInfo(ex.c_str())); }, parts);
    m->prepare(48000, block);
    ht.valid = true;
    ht.bpm = 120;
  }
  int block;
  void layout(int parts, std::vector<Zone> zones) {
    MultiLayout l;
    l.parts = parts;
    l.zones = std::move(zones);
    m->setLayout(l);
  }
  std::vector<float> run(long n, std::vector<std::pair<long, MidiEvent>> events = {}) {
    std::vector<float> out, l(static_cast<std::size_t>(block)), r(static_cast<std::size_t>(block));
    std::size_t ei = 0;
    long end = pos + n;
    while (pos < end) {
      int b = static_cast<int>(std::min<long>(block, end - pos));
      std::vector<MidiEvent> ev;
      while (ei < events.size() && events[ei].first < pos + b) {
        MidiEvent e = events[ei].second;
        e.sample = static_cast<int>(events[ei].first - pos);
        ev.push_back(e);
        ++ei;
      }
      float* o[2] = {l.data(), r.data()};
      m->process(o, 2, b, ev.data(), static_cast<int>(ev.size()), ht);
      for (int i = 0; i < b; ++i) out.push_back(l[static_cast<std::size_t>(i)]);
      pos += b;
    }
    return out;
  }
  // run(), with the events' times from now rather than from the start.
  std::vector<float> play(long n, std::vector<std::pair<long, MidiEvent>> events = {}) {
    for (auto& e : events) e.first += pos;
    return run(n, std::move(events));
  }
  int active(int p) { return m->part(p).takeStats().activeVoices; }
};

static Zone zone(int part, int lo, int hi) { Zone z; z.part = part; z.keyLo = lo; z.keyHi = hi; return z; }

TEST(multi_zone_fade_curves) {
  CHECK_NEAR(zoneFade(60, 36, 72, 0, 0, false), 1, 1e-6);
  CHECK(zoneFade(35, 36, 72, 0, 0, false) == 0 && zoneFade(73, 36, 72, 0, 0, false) == 0);
  CHECK_NEAR(zoneFade(36, 36, 72, 3, 0, true), 0.25, 1e-6);    // linear: 1/4, 2/4, 3/4, then full at lo+3
  CHECK_NEAR(zoneFade(38, 36, 72, 3, 0, true), 0.75, 1e-6);
  CHECK_NEAR(zoneFade(39, 36, 72, 3, 0, true), 1, 1e-6);
  CHECK_NEAR(zoneFade(72, 36, 72, 0, 3, true), 0.25, 1e-6);
  // A lower zone fading out over its top three notes and an upper one fading in
  // over the same three crossfade: linear sums to 1, the default curve keeps power.
  for (int n = 58; n <= 60; ++n) {
    CHECK_NEAR(zoneFade(n, 0, 60, 0, 3, true) + zoneFade(n, 58, 127, 3, 0, true), 1, 1e-6);
    double a = zoneFade(n, 0, 60, 0, 3, false), b = zoneFade(n, 58, 127, 3, 0, false);
    CHECK_NEAR(a * a + b * b, 1, 1e-5);
  }
  CHECK_NEAR(zoneFade(57, 0, 60, 0, 3, false), 1, 1e-6);       // below the fade: full
}

TEST(multi_split_layer_and_channels) {
  MultiRig r(2);
  r.layout(2, {zone(0, 0, 59), zone(1, 60, 127)});
  r.run(2000, {{0, on(48)}});
  CHECK(r.active(0) == 1 && r.active(1) == 0);
  r.run(2000, {{0, on(72)}, {0, off(48)}});
  CHECK(r.active(1) == 1);
  r.run(96000, {{0, off(72)}});
  CHECK(r.active(0) == 0 && r.active(1) == 0);   // both released and finished

  r.layout(2, {zone(0, 0, 127), zone(1, 0, 127)});             // layered: every key plays both
  r.run(2000, {{0, on(60)}});
  CHECK(r.active(0) == 1 && r.active(1) == 1);
  r.run(96000, {{0, off(60)}});

  Zone a = zone(0, 0, 127), b = zone(1, 0, 127);
  a.channel = 0;
  b.channel = 1;
  r.layout(2, {a, b});                                         // multitimbral: a part per channel
  r.run(2000, {{0, NoteOn{60, 0.8f, 1}}});
  CHECK(r.active(0) == 0 && r.active(1) == 1);
  r.run(96000, {{0, NoteOff{60, 1}}});
  CHECK(r.active(1) == 0);

  Zone t = zone(0, 0, 127);
  t.transpose = 12;
  r.layout(1, {t});
  r.run(2000, {{0, on(60)}});
  r.run(2000, {{0, off(60)}});                                 // the off finds the transposed note
  r.run(96000);
  CHECK(r.active(0) == 0);
}

TEST(multi_zone_levels) {
  // Each case is a single part with one zone against the bare engine: the
  // difference is the zone's level.
  auto bare = [](int note, float vel) {
    Harness h(256, kMulti);
    auto out = h.run(12000, {{0, on(note, vel)}});
    return rmsDb(out, 4000, 12000);
  };
  auto through = [](Zone z, int note, float vel) {
    MultiRig r(1);
    r.layout(1, {z});
    auto out = r.run(12000, {{0, on(note, vel)}});
    return rmsDb(out, 4000, 12000);
  };
  Zone z = zone(0, 0, 127);
  CHECK_NEAR(through(z, 60, 0.8f) - bare(60, 0.8f), 0, 1e-3);          // a plain zone changes nothing
  z.gainDb = -6;
  CHECK_NEAR(through(z, 60, 0.8f) - bare(60, 0.8f), -6, 0.05);
  Zone k = zone(0, 60, 80);
  k.keyFadeIn = 3;                                                     // note 60 is at 1/4, equal power
  CHECK_NEAR(through(k, 60, 0.8f) - bare(60, 0.8f), 20 * std::log10(std::sin(0.25 * 3.14159265358979 / 2)), 0.05);
  CHECK_NEAR(through(k, 63, 0.8f) - bare(63, 0.8f), 0, 0.05);
  CHECK(through(k, 59, 0.8f) < -100);                                  // outside: silent
  Zone v = zone(0, 0, 127);
  v.velLo = 40;
  v.velHi = 100;
  v.velFadeOut = 3;
  v.linearFade = true;
  const int velTop = 100;                                              // velocity 100: 1/4 of the way into the fade
  CHECK_NEAR(through(v, 60, velTop / 127.f) - bare(60, velTop / 127.f), 20 * std::log10(0.25), 0.1);
  CHECK(through(v, 60, 20 / 127.f) < -100);                            // below the zone
  CHECK(through(v, 60, 120 / 127.f) < -100);                           // above it
}

TEST(multi_one_part_is_the_engine) {
  const char* extra = R"(,"multi":true,"arp":true,"modSlots":4)";
  Harness h(256, extra);
  h.eng->params().set(h.param("master"), 12);                          // loud enough for the limiter
  arpOn(h, {{"arp.gate", 100}});
  std::vector<std::pair<long, MidiEvent>> ev = {{0, on(60)}, {300, on(64)}, {700, on(67)}, {20000, off(60)}, {20500, off(64)}, {21000, off(67)}};
  auto want = h.run(48000, ev);

  MultiRig r(1, extra);
  auto& pp = r.m->part(0).params();
  for (auto [id, v] : std::initializer_list<std::pair<const char*, double>>{{"master", 12}, {"arp.on", 1}, {"env1.release", 0.002}, {"arp.release", 0.002}, {"arp.gate", 100}})
    pp.set(pp.find(id), v);
  auto got = r.run(48000, ev);
  CHECK(got.size() == want.size());
  double worst = 0;
  for (std::size_t i = 0; i < got.size() && i < want.size(); ++i) worst = std::max(worst, static_cast<double>(std::fabs(got[i] - want[i])));
  CHECK(worst == 0);
  CHECK(rmsDb(want, 4000, 20000) > -40);                               // and it was playing
}

TEST(multi_held_notes_follow_their_note_on) {
  MultiRig r(2);
  r.layout(2, {zone(0, 0, 127)});
  r.run(2000, {{0, on(60)}});
  r.layout(2, {zone(1, 0, 127)});                                      // the keyboard moves to part 2 while 60 is held
  r.run(2000);
  r.run(2000, {{0, off(60)}});                                         // …but the release goes where the note started
  r.run(96000);
  CHECK(r.active(0) == 0 && r.active(1) == 0);
  r.run(2000, {{0, on(62)}});
  CHECK(r.active(0) == 0 && r.active(1) == 1);                         // new notes use the new layout
  r.run(2000, {{0, off(62)}});

  // A key struck again while held: a real key can't go down twice, so its
  // release was lost (or the press arrived twice). One release ends it, as
  // with an engine (API.md §4); before, it took two, so a lost release stuck.
  MultiRig q(1);
  q.layout(1, {zone(0, 0, 127)});
  q.m->part(0).params().set(q.m->part(0).params().find("env1.release"), 0.01);
  q.run(2000, {{0, on(60)}, {100, on(60)}});                           // 2 ms apart: the same press twice
  q.run(96000, {{0, off(60)}});
  CHECK(q.active(0) == 0);
  q.run(96000, {{0, off(60)}});                                        // its double: harmless
  q.run(4800, {{0, on(62)}});                                          // its release is lost…
  q.run(4800, {{0, on(62)}});                                          // …so the key is pressed again
  CHECK(q.active(0) == 1);
  q.run(96000, {{0, off(62)}});
  CHECK(q.active(0) == 0);
  const Json d = q.m->diagnostics();
  CHECK(d["router"]["doubled"].number() == 1 && d["router"]["represses"].number() == 1);

  // Taking a part away stops its notes.
  MultiRig p(2);
  p.layout(2, {zone(1, 0, 127)});
  p.run(2000, {{0, on(60)}});
  CHECK(p.active(1) == 1);
  p.layout(1, {zone(0, 0, 127)});
  p.run(2000);
  p.run(2000);
  CHECK(p.active(1) == 0);
  p.run(2000, {{0, off(60)}});                                         // a stray off is harmless
}

// ---- zones that go by note: Highest, Lowest and Rest (API.md §5b)

// The keys each part is playing: "48|60 64|67" for three parts.
static std::string whoPlays(MultiRig& r, int parts) {
  uint8_t mask[128];
  r.m->keyParts(mask);
  std::string s;
  for (int p = 0; p < parts; ++p) {
    if (p) s += "|";
    bool first = true;
    for (int n = 0; n < 128; ++n)
      if ((mask[n] >> p) & 1) { s += (first ? "" : " ") + std::to_string(n); first = false; }
  }
  return s;
}
static Zone byNote(int part, ZoneNotes notes, int lo = 0, int hi = 127, bool stay = false) {
  Zone z = zone(part, lo, hi);
  z.notes = notes;
  z.stay = stay;
  return z;
}
static std::vector<Zone> bassPadLead(bool stay = false) {
  return {byNote(0, ZoneNotes::Lowest, 0, 59, stay), byNote(1, ZoneNotes::Rest), byNote(2, ZoneNotes::Highest, 60, 127, stay)};
}
#define PLAYS(r, want) do { const std::string got_ = whoPlays(r, 3); if (got_ != want) std::printf("  plays %s, wanted %s\n", got_.c_str(), want); CHECK(got_ == want); } while (0)
static void quickRelease(MultiRig& r) {
  for (int p = 0; p < r.m->maxParts(); ++p) r.m->part(p).params().set(r.m->part(p).params().find("env1.release"), 0.002);
}

TEST(multi_by_note_shares_out_a_chord) {
  MultiRig r(3);
  quickRelease(r);
  r.layout(3, bassPadLead());
  r.play(2000, {{0, on(48)}, {0, on(60)}, {0, on(64)}, {0, on(67)}});
  PLAYS(r, "48|60 64|67");
  CHECK(r.active(0) == 1 && r.active(1) == 2 && r.active(2) == 1);
  r.play(4800, {{0, on(72)}});                                          // a new highest key: the old one joins the pad
  PLAYS(r, "48|60 64 67|72");
  CHECK(r.active(2) == 1);
  r.play(4800, {{0, off(72)}});                                         // let go: the lead moves back, and the pad gives the note up
  PLAYS(r, "48|60 64|67");
  CHECK(r.active(1) == 2 && r.active(2) == 1);
  r.play(4800, {{0, on(43)}});
  PLAYS(r, "43|48 60 64|67");
  r.play(48000, {{0, off(43)}, {0, off(48)}, {0, off(60)}, {0, off(64)}, {0, off(67)}});
  PLAYS(r, "||");
  CHECK(r.active(0) == 0 && r.active(1) == 0 && r.active(2) == 0);

  r.play(2000, {{0, on(50)}});                                          // a note on its own: by the zones' ranges
  PLAYS(r, "50||");
  r.play(4800, {{0, off(50)}, {0, on(70)}});
  PLAYS(r, "||70");
  r.play(4800, {{0, off(70)}});

  // Doubled: the pad plays everything, the outer notes play on their parts too.
  r.layout(3, {byNote(0, ZoneNotes::Lowest, 0, 59), zone(1, 0, 127), byNote(2, ZoneNotes::Highest, 60, 127)});
  r.play(2000, {{0, on(48)}, {0, on(60)}, {0, on(67)}});
  PLAYS(r, "48|48 60 67|67");
  r.play(48000, {{0, off(48)}, {0, off(60)}, {0, off(67)}});
  CHECK(r.active(0) + r.active(1) + r.active(2) == 0);
}

TEST(multi_by_note_same_part) {
  // One part plays both outer notes, and a key it already plays isn't struck again.
  MultiRig r(1, kMulti);
  quickRelease(r);
  r.layout(1, {byNote(0, ZoneNotes::Lowest), byNote(0, ZoneNotes::Highest)});
  r.play(2000, {{0, on(60)}});
  CHECK(r.active(0) == 1);                                             // both zones' note: one voice
  r.play(4800, {{0, on(64)}, {0, on(67)}});
  CHECK(r.active(0) == 2);                                             // 60 and 67; not 64
  r.play(4800, {{0, off(67)}});
  CHECK(r.active(0) == 2);                                             // 60 and 64
  r.play(4800, {{0, off(64)}});
  CHECK(r.active(0) == 1);
  r.play(48000, {{0, off(60)}});
  CHECK(r.active(0) == 0);
}

TEST(multi_by_note_stay) {
  MultiRig r(3);
  quickRelease(r);
  r.layout(3, bassPadLead(true));
  r.play(2000, {{0, on(48)}, {0, on(60)}, {0, on(64)}, {0, on(67)}});
  PLAYS(r, "48|60 64|67");
  r.play(4800, {{0, on(71)}});
  PLAYS(r, "48|60 64 67|71");                                          // one note at a time: 67 joins the pad
  CHECK(r.active(2) == 1);
  r.play(4800, {{0, off(71)}});
  PLAYS(r, "48|60 64 67|");                                            // a held key doesn't take over…
  CHECK(r.active(2) == 0);
  r.play(4800, {{0, on(62)}});
  PLAYS(r, "48|60 62 64 67|");                                         // …nor does a new one that isn't the highest
  r.play(4800, {{0, on(69)}});
  PLAYS(r, "48|60 62 64 67|69");
  r.play(4800, {{0, on(43)}});
  PLAYS(r, "43|48 60 62 64 67|69");                                    // the bass too
  CHECK(r.active(0) == 1);
}

TEST(multi_by_note_one_note_under_the_pedal) {
  for (bool stay : {false, true}) {
    MultiRig r(3);
    quickRelease(r);
    r.layout(3, bassPadLead(stay));
    r.play(4800, {{0, CC{64, 1}}, {100, on(72)}, {2000, off(72)}});
    CHECK(r.active(2) == 1);                                           // held by the pedal
    r.play(4800, {{0, on(76)}, {2000, off(76)}});
    CHECK(r.active(2) == 1);                                           // the next note ends it
    r.play(4800, {{0, on(65)}, {2000, off(65)}});                      // lower, but the only key down
    CHECK(r.active(2) == 1);
    r.play(4800, {{0, on(65)}, {2000, off(65)}});                      // the same key again
    CHECK(r.active(2) == 1);
    r.play(4800, {{0, CC{64, 0}}});
    CHECK(r.active(2) == 0);                                           // up: it ends
    // Let go just before the pedal goes down, with others held: still one note.
    r.play(4800, {{0, on(60)}, {0, on(67)}, {2000, off(67)}, {2400, CC{64, 1}}, {2800, off(60)}});
    r.play(4800, {{0, on(70)}});
    CHECK(r.active(2) == 1);
    r.play(9600, {{0, off(70)}, {10, CC{64, 0}}});
    CHECK(r.active(0) + r.active(1) + r.active(2) == 0);
  }
  // A legato lead strikes detached notes under the pedal, as it would on its own.
  MultiRig r(3, R"(,"multi":true,"voiceModes":["poly","mono","legato"])");
  quickRelease(r);
  r.layout(3, bassPadLead());
  r.m->part(2).params().set(r.m->part(2).params().find("voiceMode"), 2);
  r.play(4800, {{0, CC{64, 1}}, {0, on(72)}, {2000, off(72)}, {3000, on(74)}});
  CHECK(r.active(2) == 1);
  r.play(9600, {{0, off(74)}, {10, CC{64, 0}}});
  CHECK(r.active(2) == 0);
}

TEST(multi_by_note_a_chord_let_go_raggedly) {
  // Fingers leave a chord a few ms apart: the lead ends on its own note.
  MultiRig r(3);
  quickRelease(r);
  r.layout(3, bassPadLead());
  r.play(4800, {{0, on(48)}, {0, on(60)}, {0, on(64)}, {0, on(67)}});
  const auto ons = [&] { return static_cast<int>(r.m->part(2).diagnostics()["counts"]["noteOns"].number()); };
  const int before = ons();
  CHECK(before > 0);
  r.play(4800, {{0, off(67)}, {480, off(64)}, {720, off(60)}, {900, off(48)}});
  CHECK(ons() == before);                                              // nothing else was struck on the lead
  r.play(48000);
  CHECK(r.active(0) + r.active(1) + r.active(2) == 0);
}

TEST(multi_by_note_pedal) {
  MultiRig r(3);
  quickRelease(r);
  r.layout(3, bassPadLead());
  r.play(2000, {{0, CC{64, 1}}, {0, on(60)}, {0, on(64)}, {0, on(67)}});
  r.play(9600, {{0, off(67)}});
  PLAYS(r, "|60 64|");                                                 // the pedal holds 67: the lead stays with it
  CHECK(r.active(2) == 1);
  r.play(9600, {{0, CC{64, 0}}});
  PLAYS(r, "|60|64");                                                  // up: it moves to what's held
  // A note that moves isn't left ringing by the pedal.
  r.play(4800, {{0, CC{64, 1}}});
  r.play(9600, {{0, on(69)}});
  PLAYS(r, "|60 64|69");
  CHECK(r.active(2) == 1);
  r.play(48000, {{0, off(60)}, {0, off(64)}, {0, off(69)}, {10, CC{64, 0}}});
  CHECK(r.active(0) + r.active(1) + r.active(2) == 0);
}

// features.sustainPedal off (API.md §4): the pedal holds no notes.
TEST(no_sustain_pedal_voices) {
  Harness h(256, R"(,"sustainPedal":false)");
  h.eng->params().set(h.param("env1.release"), 0.002);
  h.run(4800, {{0, CC{64, 1}}, {10, on(60)}, {2000, off(60)}});
  CHECK(h.eng->takeStats().activeVoices == 0);
  // Half down, it doesn't stretch the release either.
  h.run(4800, {{h.pos, CC{64, 0.5f}}, {h.pos + 10, on(60)}, {h.pos + 2000, off(60)}});
  CHECK(h.eng->takeStats().activeVoices == 0);
  // The arpeggiator's keys are still held.
  Harness a(256, R"(,"arp":true,"sustainPedal":false)");
  arpOn(a);
  a.run(4800, {{0, CC{64, 1}}, {10, on(60)}, {2000, off(60)}});
  gLog.starts.clear();
  a.run(48000);
  CHECK(gLog.starts.size() >= 4);
  a.run(12000, {{a.pos, CC{64, 0}}});
  gLog.starts.clear();
  a.run(48000);
  CHECK(gLog.starts.empty());
}

TEST(no_sustain_pedal_by_note) {
  const std::string bare = std::string(kMulti) + R"(,"arp":true,"sustainPedal":false)";
  for (bool stay : {false, true}) {
    MultiRig r(3, bare.c_str());
    quickRelease(r);
    r.layout(3, bassPadLead(stay));
    // Every part lets go with its keys.
    r.play(4800, {{0, CC{64, 1}}, {10, on(48)}, {10, on(64)}, {10, on(67)}});
    CHECK(r.active(0) == 1 && r.active(1) == 1 && r.active(2) == 1);
    r.play(4800, {{0, off(48)}, {0, off(64)}, {0, off(67)}});
    CHECK(r.active(0) == 0 && r.active(1) == 0 && r.active(2) == 0);
    // Pedal down, a following zone still moves to a held key, as with it up.
    r.play(4800, {{0, on(64)}, {0, on(67)}});
    r.play(4800, {{0, off(67)}});
    PLAYS(r, (stay ? "|64|" : "||64"));
    r.play(4800, {{0, CC{64, 0}}});
    PLAYS(r, (stay ? "|64|" : "||64"));
    r.play(4800, {{0, off(64)}});
    CHECK(r.active(1) == 0 && r.active(2) == 0);
  }
  // With the arpeggiator on, a part's zone holds its key under the pedal, and
  // its next key ends it. The other parts still don't.
  MultiRig r(3, bare.c_str());
  quickRelease(r);
  r.layout(3, bassPadLead());
  ParamStore& lead = r.m->part(2).params();
  lead.set(lead.find("arp.on"), 1);
  auto& s = static_cast<TestSynth&>(r.m->part(2).synth());
  s.seen.reserve(64);
  auto told = [&] {
    std::string t;
    for (auto& e : s.seen) if (e.isNoteOn() || e.isNoteOff()) t += (e.isNoteOn() ? " on" : " off") + std::to_string(e.note);
    s.seen.clear();
    return t;
  };
  r.play(4800, {{0, CC{64, 1}}, {10, on(48)}, {10, on(67)}, {2000, off(48)}, {2000, off(67)}});
  CHECK(r.active(0) == 0 && told() == " on67");
  r.play(4800, {{0, on(72)}, {2000, off(72)}});
  CHECK(told() == " off67 on72");
  // Turned off with the pedal still down: what only the pedal held ends.
  lead.set(lead.find("arp.on"), 0);
  r.play(4800);
  CHECK(told() == " off72" && r.active(2) == 0);
  r.play(4800, {{0, on(74)}, {2000, off(74)}});
  CHECK(told() == " on74 off74" && r.active(2) == 0);
  // The same with a key still held: the zone moves to it.
  lead.set(lead.find("arp.on"), 1);
  r.play(4800, {{0, on(65)}, {0, on(74)}, {2000, off(74)}});
  told();
  lead.set(lead.find("arp.on"), 0);
  r.play(4800);
  CHECK(told() == " on65 off74");
  r.play(4800, {{0, off(65)}, {10, CC{64, 0}}});
  CHECK(r.active(1) == 0 && r.active(2) == 0);
}

TEST(multi_by_note_chord_wait) {
  MultiRig r(3);
  quickRelease(r);
  MultiLayout l;
  l.parts = 3;
  l.zones = bassPadLead();
  l.chordWaitMs = 20;
  r.m->setLayout(l);
  const auto ons = [&](int p) { return static_cast<int>(r.m->part(p).diagnostics()["counts"]["noteOns"].number()); };
  r.play(4800, {{0, on(60)}, {200, on(64)}, {500, on(67)}});            // rolled over 10 ms
  PLAYS(r, "|60 64|67");
  CHECK(ons(2) == 1 && ons(1) == 2);                                   // decided once
  r.play(4800, {{0, off(60)}, {0, off(64)}, {0, off(67)}});
  const int had = ons(2);
  r.play(4800, {{0, on(72)}, {100, off(72)}});                          // shorter than the wait: it still plays
  CHECK(ons(2) == had + 1);
  r.play(48000);
  CHECK(r.active(0) + r.active(1) + r.active(2) == 0);
  // Without a wait a rolled chord moves the lead along it.
  l.chordWaitMs = 0;
  r.m->setLayout(l);
  r.play(4800, {{0, on(60)}, {200, on(64)}, {500, on(67)}});
  CHECK(ons(2) == had + 4);
  PLAYS(r, "|60 64|67");
}

TEST(multi_by_note_layout_edits_and_all_off) {
  MultiRig r(3);
  quickRelease(r);
  r.layout(3, bassPadLead());
  r.play(4800, {{0, on(48)}, {0, on(60)}, {0, on(67)}});
  auto zs = bassPadLead();
  zs[2].keyLo = 62;                                                    // an edge dragged while playing: nothing changes hands
  r.layout(3, zs);
  r.play(4800);
  PLAYS(r, "48|60|67");
  r.play(4800, {{0, off(67)}});
  PLAYS(r, "48|60|");                                                  // 60 isn't in the lead's range now
  r.layout(3, {zone(0, 0, 127)});
  r.play(4800, {{0, off(48)}, {0, off(60)}});
  r.play(48000);
  CHECK(r.active(0) + r.active(1) + r.active(2) == 0);                 // the notes ended where they were

  // A host that stops with all notes off and no note-offs: the keys it left don't keep the lead.
  r.layout(3, bassPadLead());
  r.play(4800, {{0, on(96)}});
  r.play(4800, {{0, CC{123, 0}}});
  r.play(4800, {{0, on(72)}});
  CHECK(r.active(2) == 1);
  r.play(48000, {{0, off(72)}});
  CHECK(r.active(2) == 0);
}

TEST(multi_by_note_random_playing_always_ends) {
  // Random keys, pedal and zone edits: every note ends, whatever the block
  // size, and the parts play exactly what the held keys say.
  for (uint32_t seed = 1; seed <= 40; ++seed) {
    std::string first;
    for (int block : {256, 37}) {
      MultiRig r(3, seed % 2 ? kMulti : R"(,"multi":true,"sustainPedal":false)", block);
      quickRelease(r);
      MultiLayout l;
      l.parts = 3;
      l.zones = seed % 3 == 0 ? std::vector<Zone>{byNote(0, ZoneNotes::Lowest), zone(1, 0, 127), byNote(2, ZoneNotes::Highest, 0, 127, seed % 2 == 0)} : bassPadLead(seed % 5 == 0);
      l.chordWaitMs = seed % 4 == 0 ? 15.f : 0.f;
      r.m->setLayout(l);
      dsp::Rng rng(seed);
      std::vector<std::pair<long, MidiEvent>> ev;
      std::array<bool, 128> down{};
      long t = 0;
      for (int i = 0; i < 300; ++i) {
        t += static_cast<long>(rng.uniform() * 1500);
        if (rng.uniform() < 0.1) { ev.push_back({t, CC{64, rng.uniform() < 0.5 ? 1.f : 0.f}}); continue; }
        const int n = 48 + static_cast<int>(rng.uniform() * 24);
        ev.push_back({t, down[static_cast<std::size_t>(n)] ? off(n) : on(n)});
        down[static_cast<std::size_t>(n)] = !down[static_cast<std::size_t>(n)];
      }
      r.play(t + 9600, ev);
      // Settled, pedal up: a zone that follows is on the outermost key.
      r.play(9600, {{0, CC{64, 0}}});
      CHECK(r.active(2) <= 1 && r.active(0) <= 1);
      const std::string who = whoPlays(r, 3);
      if (!l.zones[2].stay) {
        int top = -1;
        for (int n = l.zones[2].keyLo; n < 128; ++n) if (down[static_cast<std::size_t>(n)]) top = n;
        CHECK(who.substr(who.rfind('|') + 1) == (top < 0 ? "" : std::to_string(top)));
      }
      // The same notes went to the same parts, whatever the block size.
      std::string told = who;
      for (int p = 0; p < 3; ++p) told += "," + std::to_string(static_cast<int>(r.m->part(p).diagnostics()["counts"]["noteOns"].number()));
      if (first.empty()) first = told;
      CHECK(told == first);
      std::vector<std::pair<long, MidiEvent>> end;
      for (int n = 0; n < 128; ++n) if (down[static_cast<std::size_t>(n)]) end.push_back({1, off(n)});
      r.play(48000, end);
      CHECK(whoPlays(r, 3) == "||");
      CHECK(r.active(0) + r.active(1) + r.active(2) == 0);
    }
  }
}

// A part's voices and buffers are made when a layout first uses it; its patch and parameters are there before.
struct CountingSynth : TestSynth {
  int &voices, &prepares;
  CountingSynth(int& v, int& p) : voices(v), prepares(p) {}
  std::unique_ptr<Voice> makeVoice() override { ++voices; return TestSynth::makeVoice(); }
  void prepare(const PrepareInfo& i) override { ++prepares; TestSynth::prepare(i); }
};

TEST(multi_parts_are_made_when_used) {
  int voices[4] = {}, prepares[4] = {}, made = 0;
  Multi m([&] { const int p = made++; return std::make_unique<Engine>(std::make_unique<CountingSynth>(voices[p], prepares[p]), testInfo(kMulti)); }, 4);
  auto use = [&](int parts) {
    MultiLayout l;
    l.parts = parts;
    for (int p = 0; p < parts; ++p) l.zones.push_back(zone(p, 0, 127));
    m.setLayout(l);
  };
  std::vector<float> l(256), r(256);
  float* o[2] = {l.data(), r.data()};
  HostTransport ht;
  auto block = [&](std::vector<MidiEvent> ev = {}) { m.process(o, 2, 256, ev.data(), static_cast<int>(ev.size()), ht); };
  CHECK(made == 4 && voices[0] == 0);                        // nothing until prepare
  const int gain = m.part(2).params().find("gain");
  m.part(2).params().set(gain, 0.25);                        // a part not in use can be edited
  m.prepare(48000, 256);
  const int all = voices[0];
  CHECK(all > 0 && voices[1] == 0 && voices[2] == 0 && voices[3] == 0);
  m.allNotesOff();
  m.panic();
  block();
  use(3);
  CHECK(voices[1] == all && voices[2] == all && voices[3] == 0 && prepares[3] == 0);
  CHECK_NEAR(m.part(2).params().get(gain), 0.25, 1e-6);
  block();                                                   // (the panic from before it was in use)
  block({on(60)});
  CHECK(m.part(1).takeStats().activeVoices == 1 && m.part(2).takeStats().activeVoices == 1);
  use(1);
  block();
  use(3);                                                    // back again: kept, not made anew
  CHECK(voices[1] == all && prepares[1] == 1);
  m.prepare(44100, 256);                                     // a new rate reaches every part that has been used, and no other
  CHECK(prepares[0] == 2 && prepares[1] == 2 && prepares[2] == 2 && prepares[3] == 0 && voices[1] == all);
  m.releaseResources();
  use(4);                                                    // while stopped: at the next prepare
  CHECK(prepares[3] == 0);
  m.prepare(48000, 256);
  CHECK(prepares[3] == 1 && voices[3] == all);
}

// A part first used in the middle of playing sounds exactly as one that has been there, idle, all along.
TEST(multi_new_part_is_in_time) {
  const std::string extra = std::string(kMulti) + R"(,"arp":true)";
  for (const bool playing : {false, true}) {
    MultiRig fresh(2, extra.c_str()), kept(2, extra.c_str());
    const auto both = std::vector<Zone>{zone(0, 0, 59), zone(1, 60, 127)};
    kept.layout(2, both);
    kept.layout(1, {zone(0, 0, 127)});
    std::vector<float> a, b;
    for (MultiRig* r : {&fresh, &kept}) {
      auto& out = r == &fresh ? a : b;
      r->ht.playing = playing;
      r->ht.bpm = 97;
      Engine& e = r->m->part(1);
      e.params().set(e.params().find("arp.on"), 1);
      auto beats = [&](int blocks) {
        for (int i = 0; i < blocks; ++i) {
          auto x = r->run(256);
          out.insert(out.end(), x.begin(), x.end());
          r->ht.beat += 256 * 97 / 60.0 / 48000;
        }
      };
      beats(333);
      r->layout(2, both);
      auto x = r->play(256, {{0, on(64)}});
      out.insert(out.end(), x.begin(), x.end());
      r->ht.beat += 256 * 97 / 60.0 / 48000;
      beats(400);
      CHECK_NEAR(e.transport().beat, r->m->part(0).transport().beat, 0);
    }
    double sum = 0;
    for (float v : a) sum += std::fabs(v);
    CHECK(sum > 1 && a == b);
  }
}

TEST(multi_by_note_saves_and_loads) {
  MultiRig a(3), b(3);
  MultiLayout l;
  l.parts = 3;
  l.zones = bassPadLead(true);
  l.chordWaitMs = 12;
  a.m->setLayout(l);
  const Json j = a.m->save("x");
  CHECK(j["zones"][0]["notes"].string() == "lowest" && j["zones"][1]["notes"].string() == "rest" && j["zones"][2]["held"].string() == "stay");
  CHECK(!j["zones"][1].contains("held") && j["chordWait"].number() == 12);
  CHECK(b.m->load(j).warnings.empty() && b.m->save("x") == j);
  CHECK(b.m->layout().zones[2].notes == ZoneNotes::Highest && b.m->layout().zones[2].stay);
  a.layout(1, {zone(0, 0, 127)});
  CHECK(!a.m->save("x").contains("chordWait") && !a.m->save("x")["zones"][0].contains("notes"));   // as before for a zone that plays every key
  auto w = b.m->setLayoutJson(Json::parse(R"({"parts":[{}],"zones":[{"part":0,"notes":"top"}],"chordWait":900})"));
  CHECK(w.size() == 1 && b.m->layout().zones[0].notes == ZoneNotes::All && b.m->layout().chordWaitMs == 50);
}

TEST(multi_scale_snaps_to_nearest) {
  const Scale &major = scaleOf("Major"), &penta = scaleOf("Major Pentatonic");
  CHECK(findScale("Nope") == nullptr);
  CHECK(scaleSnap(61, pianoScale(), 0) == 61);                       // Chromatic: every note
  CHECK(scaleSnap(60, major, 0) == 60);                   // in the scale: unchanged
  CHECK(scaleSnap(61, major, 0) == 60);                   // C#: C and D tie, so down
  CHECK(scaleSnap(66, major, 0) == 65);                   // F#: F and G tie, so down
  CHECK(scaleSnap(71, penta, 0) == 72);                   // B in C pentatonic: C (1) is nearer than A (2)
  CHECK(scaleSnap(65, penta, 0) == 64);                   // F: E (1) beats G (2)
  CHECK(scaleSnap(62, penta, 2) == 62 && scaleSnap(63, penta, 2) == 62);   // D pentatonic: D E F# A B
  CHECK(scaleSnap(127, major, 1) == 127 || scaleSnap(127, major, 1) == 126);
  CHECK(scaleSnap(127, penta, 0) <= 127 && scaleSnap(0, penta, 1) >= 0);   // stays in MIDI range

  // A part in a scale is its patch's sk.scale: a key out of it plays the
  // snapped note, the off finds it, and two keys landing on one note keep it
  // until both are up.
  MultiRig r(1);
  r.layout(1, {zone(0, 0, 127)});
  useScale(r.m->part(0), "Major");
  r.run(2000, {{0, on(61)}});
  CHECK(r.active(0) == 1);
  r.run(2000, {{0, on(60)}});                                  // C as well: retriggers the same note
  r.run(96000, {{0, off(61)}});
  CHECK(r.active(0) == 1);                                     // C still held
  r.run(96000, {{0, off(60)}});
  r.run(96000);
  CHECK(r.active(0) == 0);
}

// The metronome (API.md §7): clicks exactly on the meter's beats while the
// transport plays, the bar's first accented; nothing when stopped or off; the
// same at any block size; a Multi clicks once, not once per part.
static std::vector<long> clickOnsets(const std::vector<float>& x) {
  std::vector<long> on;
  long last = -100000;
  for (long i = 0; i < static_cast<long>(x.size()); ++i)
    if (std::fabs(x[static_cast<std::size_t>(i)]) > 1e-4f) {
      if (i - last > 2000) on.push_back(i);
      last = i;
    }
  return on;
}
static float peakAround(const std::vector<float>& x, long at) {
  float p = 0;
  for (long i = at; i < std::min<long>(at + 3000, static_cast<long>(x.size())); ++i) p = std::max(p, std::fabs(x[static_cast<std::size_t>(i)]));
  return p;
}
TEST(metronome_clicks_on_the_beat) {
  for (int block : {256, 37}) {
    Harness h(256);
    MetronomeSettings ms;
    ms.on = true;
    ms.sound = 1;   // Woodblock
    h.eng->setMetronome(ms);
    h.ht.playing = true;
    h.ht.bpm = 120;
    const auto x = h.run(48000 * 4 + 1000, {}, block);
    const auto on = clickOnsets(x);
    CHECK(on.size() == 9);
    for (std::size_t k = 0; k < on.size(); ++k) CHECK(std::labs(on[k] - static_cast<long>(k) * 24000) <= 1);
    CHECK(peakAround(x, on[0]) > peakAround(x, on[1]) * 1.3f);   // the bar's first beat, accented
    CHECK(peakAround(x, on[4]) > peakAround(x, on[3]) * 1.3f);
  }
  // 6/8: every eighth, accented every sixth.
  {
    Harness h(256);
    MetronomeSettings ms;
    ms.on = true;
    h.eng->setMetronome(ms);
    h.ht.playing = true;
    h.ht.timeSigNum = 6;
    h.ht.timeSigDen = 8;
    const auto on = clickOnsets(h.run(48000 * 3 + 1000));
    CHECK(on.size() == 13);
    for (std::size_t k = 0; k < on.size(); ++k) CHECK(std::labs(on[k] - static_cast<long>(k) * 12000) <= 1);
  }
  // Stopped, or off: silent.
  {
    Harness h(256);
    MetronomeSettings ms;
    ms.on = true;
    h.eng->setMetronome(ms);
    h.ht.playing = false;
    CHECK(clickOnsets(h.run(48000 * 2)).empty());
    ms.on = false;
    h.eng->setMetronome(ms);
    h.ht.playing = true;
    CHECK(clickOnsets(h.run(48000 * 2)).empty());
  }
  // Its own volume: -20 dB is a tenth of 0 dB.
  {
    float at[2];
    int i = 0;
    for (float db : {0.f, -20.f}) {
      Harness h(256);
      MetronomeSettings ms;
      ms.on = true;
      ms.volumeDb = db;
      ms.accent = false;
      h.eng->setMetronome(ms);
      h.ht.playing = true;
      const auto x = h.run(30000);
      at[i++] = peakAround(x, clickOnsets(x)[0]);
    }
    CHECK(std::fabs(at[1] / at[0] - 0.1f) < 0.005f);
  }
}

TEST(metronome_in_multi_clicks_once) {
  MultiRig r(2);
  MultiLayout l;
  l.parts = 2;
  l.zones = {zone(0, 0, 127), zone(1, 0, 127)};
  r.m->setLayout(l);
  MetronomeSettings ms;
  ms.on = true;
  r.m->setMetronome(ms);
  r.ht.playing = true;
  r.ht.bpm = 120;
  // MultiRig holds the beat still; a playing host moves it, block by block.
  std::vector<float> x;
  for (long at = 0; at < 48000 * 2 + 1000; at += 256) {
    r.ht.beat = at / 48000.0 * 2.0;
    const auto part = r.run(256);
    x.insert(x.end(), part.begin(), part.end());
  }
  const auto on = clickOnsets(x);
  CHECK(on.size() == 5);
  for (std::size_t k = 0; k < on.size(); ++k) CHECK(std::labs(on[k] - static_cast<long>(k) * 24000) <= 1);
  // One click's level, the same as a single engine's (not one per part).
  Harness h(256);
  h.eng->setMetronome(ms);
  h.ht.playing = true;
  const auto y = h.run(30000);
  CHECK(std::fabs(peakAround(x, on[1]) - peakAround(y, clickOnsets(y)[1])) < 0.01f);
  CHECK(!r.m->part(0).metronome().on && !r.m->part(1).metronome().on);
}

// setClickOutput: the click goes to its own buffers, on the beat, and the
// output is exactly what it is with the metronome off, at any block size.
TEST(metronome_click_apart_from_the_sound) {
  auto play = [](Harness& h, int block, bool click, bool apart, std::vector<float>& clicks) {
    MetronomeSettings ms;
    ms.on = click;
    ms.volumeDb = 0;
    h.eng->setMetronome(ms);
    h.ht.playing = true;
    h.ht.bpm = 120;
    std::vector<float> l(static_cast<std::size_t>(block)), r(l), out;
    if (apart) h.eng->setClickOutput(l.data(), r.data());
    std::vector<std::pair<long, MidiEvent>> on, nothing;
    on.emplace_back(0, NoteOn{60, 0.8f});
    for (long at = 0; at < 60000; at += block) {
      const auto x = h.run(block, at == 0 ? on : nothing, block);
      out.insert(out.end(), x.begin(), x.end());
      clicks.insert(clicks.end(), l.begin(), l.end());
    }
    h.eng->setClickOutput(nullptr, nullptr);
    return out;
  };
  for (int block : {256, 37, 700}) {   // 700: more than the engine's own block
    std::vector<float> none, clicks, mixed;
    Harness a(256), b(256), c(256);
    const auto off = play(a, block, false, false, none);
    const auto apart = play(b, block, true, true, clicks);
    const auto in = play(c, block, true, false, mixed);
    CHECK(off == apart);
    CHECK(off != in);
    const auto on = clickOnsets(clicks);
    CHECK(on.size() == 3);
    for (std::size_t k = 0; k < on.size(); ++k) CHECK(std::labs(on[k] - static_cast<long>(k) * 24000) <= 1);
  }
  // A Multi the same.
  {
    MetronomeSettings ms;
    ms.on = true;
    std::vector<float> l(256), r(256), x, clicks;
    MultiRig rig(1);
    rig.m->setMetronome(ms);
    rig.m->setClickOutput(l.data(), r.data());
    rig.ht.playing = true;
    for (long at = 0; at < 30000; at += 256) {
      rig.ht.beat = at / 48000.0 * 2.0;
      const auto part = rig.run(256);
      x.insert(x.end(), part.begin(), part.end());
      clicks.insert(clicks.end(), l.begin(), l.end());
    }
    CHECK(clickOnsets(x).empty());
    CHECK(clickOnsets(clicks).size() == 2);
  }
}

// sk.counter's chooser: consonances on its side, in the key, no parallel 5ths
// or octaves, and mostly contrary or oblique motion against a moving line.
TEST(counter_step_rules) {
  const Scale& major = scaleOf("Major");
  // Every note against an ascending C major scale, below it: a line of its own.
  {
    CounterState st;
    std::vector<int> line;
    for (int k : {60, 62, 64, 65, 67, 69, 71, 72}) line.push_back(counterStep(k, -1, major, 0, st));
    CHECK((line == std::vector<int>{48, 47, 48, 57, 55, 53, 55, 60}));   // C B C A G F G C: the tonic first and last
  }
  // A bass's cadence: the 2nd degree over V, then the tonic over I (the
  // Walk, as the Pluck counterpoint multi plays it, an octave down).
  {
    CounterState st;
    std::vector<int> line;
    for (int k : {64, 67, 69, 67, 64, 62, 60, 62, 64, 64, 65, 67, 69, 67, 65, 64, 72, 71, 69, 67, 69, 65, 64, 62, 64, 67, 65, 62, 60})
      line.push_back(counterStep(k - 12, -1, major, 0, st));
    CHECK(line[line.size() - 2] == 43 && line.back() == 36);   // G2 under D, C2 under C
  }
  // Above: over the tonic it takes the tonic (an octave) when it can.
  {
    CounterState st;
    int last = 0;
    for (int k : {64, 65, 67, 65, 64, 62, 60}) last = counterStep(k, 1, major, 0, st);
    CHECK(last == 72);
  }
  // Random melodies (steps and leaps), above and below, in three keys.
  uint32_t seed = 12345;
  auto rnd = [&](int n) { seed = seed * 1664525u + 1013904223u; return static_cast<int>((seed >> 8) % static_cast<uint32_t>(n)); };
  auto consonant = [](int semis) { return semis == 3 || semis == 4 || semis == 7 || semis == 8 || semis == 9 || semis == 12 || semis == 15 || semis == 16; };
  int moves = 0, contraryOrOblique = 0;
  for (int trial = 0; trial < 300; ++trial) {
    const int side = trial % 2 ? 1 : -1, key = trial % 3 * 5;   // C, F, Bb
    CounterState st;
    int note = scaleSnap(60 + rnd(12), major, key), prevNote = -1, prevCp = -1;
    for (int i = 0; i < 24; ++i) {
      const int cp = counterStep(note, side, major, key, st);
      const int semis = (cp - note) * side;
      CHECK(consonant(semis));
      CHECK(scaleSnap(cp, major, key) == cp);
      if (prevNote >= 0 && note != prevNote) {
        const int was = std::abs(prevCp - prevNote) % 12, now = std::abs(cp - note) % 12;
        const bool similar = cp != prevCp && (cp > prevCp) == (note > prevNote);
        CHECK(!(similar && was == now && (now == 0 || now == 7)));   // no parallel octaves or 5ths
        ++moves;
        if (!similar) ++contraryOrOblique;
      }
      prevNote = note;
      prevCp = cp;
      note = scaleStep(note, rnd(5) == 0 ? rnd(9) - 4 : rnd(2) ? 1 : -1, major, key);
      note = std::clamp(note, 48, 84);
    }
  }
  CHECK(contraryOrOblique * 10 >= moves * 6);   // most of the time
  // The same state and keys: the same line.
  CounterState a, b;
  for (int k : {62, 65, 64, 62, 67}) CHECK(counterStep(k, 1, major, 0, a) == counterStep(k, 1, major, 0, b));
}

// sk.counter's Melody: a tune over the keys played as a bass. The lines are
// the research's own (10d6/instrument-research, tools/accompaniment: the
// guarded melody weights), fed the bass an octave up as a voice transposed
// +12 hears it; its parity check covers every chorale and folk tune.
TEST(counter_melody) {
  const Scale& major = scaleOf("Major");
  auto line = [&](std::vector<int> bass) {
    CounterState st;
    std::vector<int> out;
    for (int b : bass) out.push_back(counterStep(b + 12, CounterMode::Melody, major, 0, st));
    return out;
  };
  // C2 E2 G2 A2 F2 G2 A2 B2 C3 A2 F2 G2 E2 F2 G2 C2: up to F and home to C.
  CHECK((line({36, 40, 43, 45, 41, 43, 45, 47, 48, 45, 41, 43, 40, 41, 43, 36}) ==
         std::vector<int>{60, 60, 62, 65, 65, 64, 64, 62, 64, 64, 62, 62, 60, 60, 59, 60}));
  // A bass going down by step: the tune runs down over it (C5 D5 C5 B4 A4 G4 F4 E4 E4).
  CHECK((line({48, 47, 45, 43, 41, 40, 38, 43, 48}) == std::vector<int>{72, 74, 72, 71, 69, 67, 65, 64, 64}));
  // By side, +1 is Above and -1 Below, as before.
  for (int side : {1, -1}) {
    CounterState a, b;
    for (int k : {60, 62, 64, 65, 67, 65, 64, 62, 60})
      CHECK(counterStep(k, side, major, 0, a) == counterStep(k, side > 0 ? CounterMode::Above : CounterMode::Below, major, 0, b));
  }
  // Random basses: consonant above, in the key, no parallel 5ths or octaves,
  // and rarely back to the note before last.
  uint32_t seed = 777;
  auto rnd = [&](int n) { seed = seed * 1664525u + 1013904223u; return static_cast<int>((seed >> 8) % static_cast<uint32_t>(n)); };
  int moves = 0, returns = 0;
  for (int trial = 0; trial < 200; ++trial) {
    const int key = trial % 4 * 2;   // C, D, E, F#
    CounterState st;
    int bass = scaleSnap(36 + rnd(12), major, key), prevIn = -1, prevOut = -1, before = -1;
    for (int i = 0; i < 24; ++i) {
      const int in = bass + 12, out = counterStep(in, CounterMode::Melody, major, key, st);
      const int semis = out - in;
      CHECK(semis == 3 || semis == 4 || semis == 7 || semis == 8 || semis == 9 || semis == 12 || semis == 15 || semis == 16);
      CHECK(scaleSnap(out, major, key) == out);
      if (prevIn >= 0 && in != prevIn) {
        const int was = (prevOut - prevIn) % 12, now = semis % 12;
        const bool similar = out != prevOut && (out > prevOut) == (in > prevIn);
        CHECK(!(similar && was == now && (now == 0 || now == 7)));
      }
      if (prevOut >= 0 && out != prevOut) { ++moves; if (out == before) ++returns; }
      before = prevOut;
      prevIn = in;
      prevOut = out;
      bass = std::clamp(scaleStep(bass, rnd(4) == 0 ? rnd(9) - 4 : rnd(2) ? 1 : -1, major, key), 33, 55);
    }
  }
  CHECK(moves > 0 && returns * 5 < moves);   // the wobble the melody terms are there for
}

// sk.counter in a multi: a voice plays the counter-line to the keys in the
// multi's key, and every note-off finds its note.
TEST(counter_in_multi) {
  MultiRig r(2);
  MultiLayout l;
  l.parts = 2;
  l.zones = {zone(0, 0, 127), zone(1, 0, 127)};
  l.master.scale = setting("Major");
  r.m->setLayout(l);
  auto& p = r.m->part(1).params();
  p.set(p.find("sk.counter"), 2);                 // Below
  p.set(p.find("sk.interval"), 4);                // ignored while the counter plays
  gLog.starts.clear();
  for (int k : {60, 62, 64, 65}) { r.run(4000, {{0, on(k)}}); r.run(4000, {{0, off(k)}}); }
  std::vector<int> part1;
  for (auto& st : gLog.starts) if (st.note < 60) part1.push_back(st.note);
  CHECK((part1 == std::vector<int>{48, 47, 48, 57}));   // C B C A below C D E F
  r.run(96000);
  CHECK(r.active(0) == 0 && r.active(1) == 0);
  // Held keys over each other, and all notes off starts a new line.
  for (int i = 0; i < 12; ++i) r.run(1000, {{0, on(60 + i % 5)}, {800, off(60 + (i + 3) % 5)}});
  r.m->allNotesOff();
  r.run(96000);
  CHECK(r.active(0) == 0 && r.active(1) == 0);
  gLog.starts.clear();
  r.run(4000, {{0, on(60)}});
  bool fresh = false;
  for (auto& st : gLog.starts) fresh |= st.note == 48;   // the same first note as before
  CHECK(fresh);
  r.run(96000, {{0, off(60)}});
  CHECK(r.active(1) == 0);
  // Melody (3), a voice an octave up: the tune over the keys played as a bass.
  p.set(p.find("sk.counter"), 3);
  p.set(p.find("sk.transpose"), 12);
  r.m->allNotesOff();
  r.run(96000);
  gLog.starts.clear();
  for (int k : {48, 47, 45, 43}) { r.run(4000, {{0, on(k)}}); r.run(4000, {{0, off(k)}}); }
  std::vector<int> tune;
  for (auto& st : gLog.starts) if (st.note >= 60) tune.push_back(st.note);
  CHECK((tune == std::vector<int>{72, 74, 72, 71}));   // C5 D5 C5 B4 over C3 B2 A2 G2
  r.run(96000);
  CHECK(r.active(0) == 0 && r.active(1) == 0);
}

// Scales and tunings (API.md §4c).
static double heardPitch(Harness& h, int key, double t = 1) {   // what a voice starts at, in fractional MIDI notes
  gLog.starts.clear();
  h.run(static_cast<int>(2000 * t), {{0, on(key)}});
  const double p = gLog.starts.empty() ? -1 : gLog.starts.back().pitch;
  h.run(96000, {{0, off(key)}});
  CHECK(activeNow(h) == 0);
  return p;
}

TEST(scale_library_is_sound) {
  std::unordered_set<std::string> names;
  for (auto& s : scaleLibrary()) {
    CHECK(names.insert(s.name).second);
    CHECK(s.on && s.scale.n >= 1 && s.scale.key[0] == 0 && s.scale.cents[0] == 0.f && !s.source.empty() && !s.group.empty());
    CHECK(s.kind == "theory" || s.kind == "measured" || s.kind == "composed");
    for (int i = 1; i < s.scale.n; ++i) {
      const auto k = static_cast<std::size_t>(i);
      CHECK(s.scale.key[k] > s.scale.key[k - 1] && s.scale.key[k] < s.scale.keys);
      CHECK(s.scale.cents[k] > s.scale.cents[k - 1] && s.scale.cents[k] < s.scale.period);
    }
    // Higher keys never sound lower, and saving and loading changes nothing.
    ScaleSetting back;
    CHECK(scaleFromJson(Json::parse(scaleToJson(s).dump()), back) && back.scale.cents == s.scale.cents && back.scale.key == s.scale.key && back.scale.period == s.scale.period);
    for (int k = 1; k < 128; ++k)
      if (scaleSnap(k, s.scale, 0) == k && scaleSnap(k - 1, s.scale, 0) == k - 1) CHECK(scalePitch(s.scale, 0, k) > scalePitch(s.scale, 0, k - 1));
  }
  CHECK(scaleOf("Partch 43 tones").n == 43 && scaleOf("Persian 17 tones").n == 17);
  // Known values: a comma, a meantone fifth, a Pythagorean third, the tritave.
  CHECK_NEAR(scalePitch(scaleOf("Just major"), 0, 64), 63.86314, 1e-4);
  CHECK_NEAR(scalePitch(scaleOf("Quarter-comma meantone"), 0, 67), 66.96578, 1e-4);
  CHECK_NEAR(scalePitch(scaleOf("Pythagorean"), 0, 64), 64.0782, 1e-4);
  CHECK_NEAR(scalePitch(scaleOf("Bohlen-Pierce"), 0, 73), 79.01955, 1e-4);
  CHECK_NEAR(scalePitch(scaleOf("19 equal steps"), 0, 79), 72, 1e-6);
  CHECK_NEAR(scalePitch(scaleOf("19 equal steps"), 2, 62 - 19), 50, 1e-6);   // rooted on D, an octave down
  CHECK_NEAR(scalePitch(scaleOf("Slendro"), 0, 72), 72.08, 1e-4);
  CHECK_NEAR(scalePitch(scaleOf("Slendro"), 0, 48), 47.92, 1e-4);
  ScaleSetting step;   // one step over and over, with no octave (Wendy Carlos's Alpha)
  CHECK(scaleFromJson(Json::parse(R"({"scale":{"keys":1,"period":78,"notes":[[0,0]]}})"), step) && step.scale.octaveKeys() == 15);
  CHECK(scaleOf("Bohlen-Pierce").octaveKeys() == 13 && scaleOf("Rast").octaveKeys() == 12);
  // Every piano scale leaves every key's pitch exactly where it was.
  for (auto& s : scaleLibrary())
    if (s.group == "Western") for (int root = 0; root < 12; ++root) for (int k = 0; k < 128; ++k) CHECK(scalePitch(s.scale, root, k) == k);
}

TEST(scale_bad_input_is_refused) {
  ScaleSetting s;
  std::string why;
  for (const char* j : {R"({"scale":"Nope"})", R"({"scale":{"notes":[]}})", R"({"scale":{"notes":[[1,0]]}})", R"({"scale":{"notes":[[0,0],[0,5]]}})",
                        R"({"scale":{"notes":[[0,0],[12,5]]}})", R"({"scale":{"keys":0,"notes":[[0,0]]}})", R"({"scale":{"period":-3,"notes":[[0,0]]}})",
                        R"({"scale":{"notes":[[0,"x"]]}})", R"(7)"}) {
    why.clear();
    CHECK(!scaleFromJson(Json::parse(j), s, &why) && !why.empty() && !s.on);
  }
  CHECK(scaleFromJson(Json(), s) && !s.on);
  Harness h;
  auto r = h.eng->loadPatch(Json::parse(R"({"synth":"test","patchVersion":2,"custom":{"sk.scale":{"slots":[{"root":0,"scale":"Nope"}]}}})"));
  CHECK(r.ok && r.warnings.size() == 1);
  CHECK_NEAR(heardPitch(h, 64), 64, 1e-9);
}

TEST(scale_tunes_the_keys) {
  Harness h;
  useScale(*h.eng, "Bayati", 2);
  CHECK_NEAR(heardPitch(h, 62), 62, 1e-6);
  CHECK_NEAR(heardPitch(h, 64), 63.5, 1e-6);                   // E half-flat
  CHECK_NEAR(heardPitch(h, 71), 70, 1e-6);                     // B isn't in it: locked, so B flat
  auto& p = h.eng->params();
  p.set(h.param("sk.scaleLock"), 0);
  CHECK_NEAR(heardPitch(h, 71), 71, 1e-6);                     // unlocked: its piano pitch
  p.set(h.param("sk.scaleDepth"), 50);
  CHECK_NEAR(heardPitch(h, 64), 63.75, 1e-6);
  p.set(h.param("sk.scaleDepth"), 0);
  CHECK_NEAR(heardPitch(h, 64), 64, 1e-6);
  p.set(h.param("sk.scaleDepth"), 100);
  p.set(h.param("sk.scaleSlot"), 1);                           // slot B is empty: piano tuning
  CHECK_NEAR(heardPitch(h, 64), 64, 1e-6);
  p.set(h.param("sk.scaleSlot"), 0);
  // The synth's own tuning goes on top.
  h.synth->table.modify([](auto& t) { t.cents[64] = 10; });
  CHECK_NEAR(heardPitch(h, 64), 63.6, 1e-6);
  // Saved whole, so it survives without the library's name.
  Json saved = h.eng->savePatch();
  CHECK(saved["custom"]["sk.scale"]["slots"][0]["scale"]["notes"].size() == 7);
  Harness k;
  k.eng->loadPatch(saved);
  CHECK_NEAR(heardPitch(k, 64), 63.6, 1e-6);
}

TEST(scale_events_carry_the_pitch) {
  Harness h;
  h.synth->seen.reserve(16);
  useScale(*h.eng, "Rast");
  h.run(2000, {{0, on(64)}});
  CHECK(h.synth->seen.size() == 1 && std::fabs(h.synth->seen[0].pitch - 63.5) < 1e-6);
  // A note with a pitch of its own keeps it; moved to another key, it gets the scale's.
  MidiEvent e = NoteOn{60};
  e.setPitch(60.33);
  gLog.starts.clear();
  h.run(2000, {{0, e}});
  CHECK(gLog.starts.size() == 1 && std::fabs(gLog.starts[0].pitch - 60.33) < 1e-6);
}

// API.md §4, "Two keys on one note": a synth can tell two keys locked onto one
// note (a note-off comes between) from one key pressed again (none does), but
// not in a multi, whose router sends the lost note-off itself.
TEST(scale_locked_keys_differ_from_a_repress) {
  auto told = [](TestSynth& s) {
    std::string t;
    for (auto& e : s.seen) t += (e.isNoteOn() ? " on" : " off") + std::to_string(e.note);
    s.seen.clear();
    return t;
  };
  Harness h;
  h.synth->seen.reserve(64);
  useScale(*h.eng, "Major");
  h.run(4800, {{0, on(60)}, {2400, on(61)}});                      // 61 is locked to 60
  CHECK(h.synth->seen.size() == 3 && h.synth->seen[1].sample == h.synth->seen[2].sample);
  CHECK(told(*h.synth) == " on60 off60 on60");
  h.run(4800, {{h.pos, off(61)}});
  CHECK(told(*h.synth) == "");                                     // 60 still holds it
  h.run(4800, {{h.pos, off(60)}});
  CHECK(told(*h.synth) == " off60");
  h.run(4800, {{h.pos, on(60)}, {h.pos + 2400, on(60)}});          // its note-off was lost
  CHECK(told(*h.synth) == " on60 on60");

  // The same with a multi's scale, and with two zones onto one note.
  for (bool zones : {false, true}) {
    MultiRig r(1);
    auto& s = static_cast<TestSynth&>(r.m->part(0).synth());
    s.seen.reserve(64);
    MultiLayout l;
    l.parts = 1;
    l.zones = {zone(0, 0, 60), zone(0, 61, 127)};
    if (zones) l.zones[1].transpose = -1;
    else { l.master.scale = setting("Major"); l.master.scaleLock = true; }
    r.m->setLayout(l);
    r.play(4800, {{0, on(60)}, {2400, on(61)}});
    CHECK(told(s) == " on60 off60 on60");
    r.play(4800, {{0, off(60)}, {0, off(61)}});
    CHECK(told(s) == " off60");
    r.play(4800, {{0, on(60)}, {2400, on(60)}});                   // its note-off was lost
    CHECK(told(s) == " on60 off60 on60");
    CHECK(r.m->diagnostics()["router"]["represses"].number() == 1);   // only the re-press counts
  }
}

TEST(scale_every_step_arp_and_sequencer) {
  // Nineteen keys to the octave: the arpeggiator's second octave is 19 keys up.
  Harness h(256, kArp);
  useScale(*h.eng, "19 equal steps");
  arpOn(h);
  h.eng->params().set(h.param("arp.octaves"), 2);
  gLog.starts.clear();
  h.run(48000, {{0, on(60)}});
  bool up = false;
  for (auto& st : gLog.starts) {
    CHECK(st.note == 60 || st.note == 79);
    CHECK_NEAR(st.pitch, st.note == 60 ? 60 : 72, 1e-6);
    up |= st.note == 79;
  }
  CHECK(up);
  h.run(96000, {{0, off(60)}});
  CHECK(activeNow(h) == 0);
  // The sequencer's rows step along Bayati, quarter tones and all.
  Harness s(256, kArp);
  seqOn(s, {{"arp.rows", 1}});
  useScale(*s.eng, "Bayati", 2);
  seqPattern(s, R"({"steps":2,"notes":[[0,1,1,100],[1,5,1,100]]})");
  gLog.starts.clear();
  s.run(12000, {{0, on(62)}});
  std::vector<double> got;
  for (auto& st : gLog.starts) if (st.arp) got.push_back(st.pitch);
  CHECK(got.size() >= 2 && std::fabs(got[0] - 63.5) < 1e-6 && std::fabs(got[1] - 70) < 1e-6);
}

// ctx.scalePitch() and ctx.retuned(): the scale, with no note played.
TEST(scale_as_the_contexts_see_it) {
  auto is = [](const TestSynth& s, bool retuned, double e4) {
    return s.inEvents.retuned == retuned && s.inGlobal.retuned == retuned && std::fabs(s.inEvents.e4 - e4) < 1e-6 && std::fabs(s.inGlobal.e4 - e4) < 1e-6;
  };
  Harness h;
  h.run(256);
  CHECK(is(*h.synth, false, 64));                                  // no scale
  useScale(*h.eng, "Major");
  h.run(256);
  CHECK(is(*h.synth, false, 64));                                  // the piano's own notes
  useScale(*h.eng, "Bayati", 2);
  h.run(256);
  CHECK(is(*h.synth, true, 63.5));
  h.eng->params().set(h.param("sk.scaleDepth"), 50);
  h.run(256);
  CHECK(is(*h.synth, true, 63.75));
  h.eng->params().set(h.param("sk.scaleDepth"), 0);
  h.run(256);
  CHECK(is(*h.synth, false, 64));
  useScale(*h.eng, "19 equal steps");                              // depth does nothing here
  h.run(256);
  CHECK(is(*h.synth, true, scalePitch(scaleOf("19 equal steps"), 0, 64)));
  // A multi's scale, and a part that isn't tuned.
  for (bool tuned : {true, false}) {
    const std::string extra = std::string(kMulti) + (tuned ? "" : R"(,"tuning":false)");
    MultiRig r(1, extra.c_str());
    MultiLayout l;
    l.zones = {zone(0, 0, 127)};
    l.master.scale = setting("Bayati", 2);
    r.m->setLayout(l);
    r.run(256);
    CHECK(is(static_cast<TestSynth&>(r.m->part(0).synth()), tuned, tuned ? 63.5 : 64));
  }
}

TEST(scale_in_a_multi) {
  auto pitches = [](const char* extra, std::function<void(MultiRig&, MultiLayout&)> setup, int key) {
    MultiRig r(2, extra);
    MultiLayout l;
    l.parts = 2;
    l.zones = {zone(0, 0, 127), zone(1, 0, 127)};
    l.master.scale = setting("Bayati", 2);
    setup(r, l);
    r.m->setLayout(l);
    gLog.starts.clear();
    r.run(2000, {{0, on(key)}});
    std::vector<double> v;
    for (auto& st : gLog.starts) v.push_back(st.pitch);
    std::sort(v.begin(), v.end());
    r.run(96000, {{0, off(key)}});
    CHECK(r.active(0) == 0 && r.active(1) == 0);
    return v;
  };
  auto near = [](const std::vector<double>& v, double a, double b) { return v.size() == 2 && std::fabs(v[0] - a) < 1e-6 && std::fabs(v[1] - b) < 1e-6; };
  CHECK(near(pitches(kMulti, [](MultiRig&, MultiLayout&) {}, 64), 63.5, 63.5));                     // both follow
  CHECK(near(pitches(kMulti, [](MultiRig&, MultiLayout&) {}, 71), 71, 71));                         // not locked
  CHECK(near(pitches(kMulti, [](MultiRig&, MultiLayout& l) { l.master.scaleLock = true; }, 71), 70, 70));
  CHECK(near(pitches(kMulti, [](MultiRig& r, MultiLayout&) { useScale(r.m->part(1), "Chromatic"); }, 64), 63.5, 64));   // its own
  // A synth with no scale controls still plays in tune with the rest; one that isn't tuned doesn't.
  const std::string none = std::string(kMulti) + R"(,"scale":"none")", drums = std::string(kMulti) + R"(,"tuning":false)";
  CHECK(near(pitches(none.c_str(), [](MultiRig&, MultiLayout&) {}, 64), 63.5, 63.5));
  CHECK(near(pitches(drums.c_str(), [](MultiRig&, MultiLayout&) {}, 64), 64, 64));
}

// sk.interval: steps along a scale, so a third is major or minor as the key
// has it there; a key outside the scale moves as far as the note it snaps to.
TEST(multi_scale_steps) {
  const Scale &major = scaleOf("Major"), &minor = scaleOf("Minor"), &penta = scaleOf("Major Pentatonic");
  CHECK(scaleStep(60, 2, major, 0) == 64);                // C: a major third, E
  CHECK(scaleStep(62, 2, major, 0) == 65);                // D: a minor third, F
  CHECK(scaleStep(71, 4, major, 0) == 77);                // B: a diminished fifth, F
  CHECK(scaleStep(64, -2, major, 0) == 60);               // a third below E: C
  CHECK(scaleStep(60, 7, major, 0) == 72);                // seven steps: an octave
  CHECK(scaleStep(67, 2, minor, 7) == 70);                // G minor: G to Bb
  CHECK(scaleStep(61, 2, major, 0) == 65);                // C# (snaps to C): as far as C's third, +4
  CHECK(scaleStep(71, 1, major, 0) == 72);                // B to C, across the octave
  CHECK(scaleStep(60, 1, penta, 0) == 62 && scaleStep(64, 1, penta, 0) == 67);
  CHECK(scaleStep(60, 5, pianoScale(), 0) == 65);                    // Chromatic: semitones
  CHECK(scaleStep(60, 0, major, 0) == 60);

  // In a multi: the part's interval counts in the multi's key unless its
  // own sk.scale is set, and never moves the part's keys otherwise.
  auto play = [&](int key, std::function<void(MultiRig&, MultiLayout&)> setup) {
    MultiRig r(2);
    MultiLayout l;
    l.parts = 2;
    l.zones = {zone(0, 0, 127), zone(1, 0, 127)};
    setup(r, l);
    r.m->setLayout(l);
    gLog.starts.clear();
    r.run(2000, {{0, on(key)}});
    std::vector<int> notes;
    for (auto& st : gLog.starts) notes.push_back(st.note);
    std::sort(notes.begin(), notes.end());
    r.run(96000, {{0, off(key)}});
    CHECK(r.active(0) == 0 && r.active(1) == 0);
    return notes;
  };
  auto third = [&](MultiRig& r, MultiLayout&) { auto& p = r.m->part(1).params(); p.set(p.find("sk.interval"), 2); };
  auto dMajor = [](MultiLayout& l) { l.master.scale = setting("Major", 2); };
  CHECK((play(62, [&](MultiRig& r, MultiLayout& l) { third(r, l); }) == std::vector<int>{62, 64}));                  // no key: 2 semitones
  CHECK((play(62, [&](MultiRig& r, MultiLayout& l) { third(r, l); dMajor(l); }) == std::vector<int>{62, 66}));       // D major: D, F#
  CHECK((play(64, [&](MultiRig& r, MultiLayout& l) { third(r, l); dMajor(l); }) == std::vector<int>{64, 67}));       // E, G
  CHECK((play(63, [&](MultiRig& r, MultiLayout& l) { third(r, l); dMajor(l); }) == std::vector<int>{63, 67}));       // Eb: the key isn't snapped, its third moves with D's
  // The part's own scale wins (and keeps its keys in it, as sk.scale does).
  CHECK((play(62, [&](MultiRig& r, MultiLayout& l) {
    third(r, l); dMajor(l);
    useScale(r.m->part(1), "Minor", 2);
  }) == std::vector<int>{62, 65}));                                                                                     // D minor: D, F

  // The key changing while a note is held: its note-off still finds it.
  MultiRig r(2);
  MultiLayout l;
  l.parts = 2;
  l.zones = {zone(0, 0, 127), zone(1, 0, 127)};
  dMajor(l);
  r.m->setLayout(l);
  r.m->part(1).params().set(r.m->part(1).params().find("sk.interval"), 2);
  r.run(2000, {{0, on(62)}});
  l.master.scale = setting("Minor", 2);
  r.m->setLayout(l);
  r.run(96000, {{0, off(62)}});
  CHECK(r.active(1) == 0);
  // Saved and loaded with the layout.
  const Json j = r.m->layoutJson();
  CHECK(j["master"]["scale"]["scale"]["name"].string() == "Minor" && j["master"]["scale"]["root"].number() == 2);
  MultiRig back(2);
  back.m->setLayoutJson(j);
  CHECK(back.m->layout().master.scale.name == "Minor" && back.m->layout().master.scale.root == 2 && back.m->layout().master.scale.scale.key == minor.key);
  CHECK(!back.m->setLayoutJson(Json::parse(R"({"master": {"scale": "Nope"}})")).empty());
  CHECK(!back.m->layout().master.scale.on);
}

// Echo (sk.echo…): the keys again, later, as notes of their own.
TEST(echo_plays_the_keys_later) {
  auto echo = [](Harness& h, int time, int reps, double decay = -6, bool dry = false, bool climb = false) {
    auto& p = h.eng->params();
    int t = -1;
    for (int i = 0; i < static_cast<int>(p.spec(h.param("sk.echo")).choices.size()); ++i)
      if (p.spec(h.param("sk.echo")).choices[static_cast<std::size_t>(i)] == std::string(time == 4 ? "1/4" : time == 8 ? "1/8" : "1 bar")) t = i;
    CHECK(t > 0);
    p.set(h.param("sk.echo"), t);
    p.set(h.param("sk.echoRepeats"), reps);
    p.set(h.param("sk.echoDecay"), decay);
    p.set(h.param("sk.echoDry"), dry ? 1 : 0);
    p.set(h.param("sk.echoClimb"), climb ? 1 : 0);
  };
  // 1/4 at 120 bpm is 24000 samples. Without Dry the key itself is silent.
  {
    Harness h;
    echo(h, 4, 2);
    h.run(23000, {{0, on(60)}, {6000, off(60)}});
    CHECK(gLog.starts.empty());
    h.run(2000);
    CHECK(gLog.starts.size() == 1 && gLog.starts[0].note == 60);
    h.run(5000);                                                    // 6000 samples long, like the key
    CHECK(h.eng->takeStats().activeVoices <= 1);
    h.run(19000);
    CHECK(gLog.starts.size() == 2);                                 // the second repeat, at 48000
    CHECK(activeNow(h, 96000) == 0);
  }
  // Dry plays the key at once too; each repeat is Decay quieter.
  {
    Harness h;
    echo(h, 4, 1, -12, true);
    auto out = h.run(48000, {{0, on(60)}, {12000, off(60)}});
    CHECK(gLog.starts.size() == 2);
    CHECK_NEAR(rmsDb(out, 26000, 30000) - rmsDb(out, 2000, 6000), -12, 0.5);
  }
  // A bar follows the time signature (3/4 at 120: 1.5 s).
  {
    Harness h;
    h.ht.timeSigNum = 3;
    echo(h, 1, 1);
    h.run(71000, {{0, on(60)}, {6000, off(60)}});
    CHECK(gLog.starts.empty());
    h.run(2000);
    CHECK(gLog.starts.size() == 1);
    h.run(96000);
  }
  // Climb: each repeat another Interval further along the key (C major, a third).
  {
    Harness h;
    useScale(*h.eng, "Major");
    h.eng->params().set(h.param("sk.interval"), 2);
    echo(h, 8, 3, 0, true, true);
    h.run(48000, {{0, on(60)}, {3000, off(60)}});
    std::vector<int> notes;
    for (auto& st : gLog.starts) notes.push_back(st.note);
    CHECK((notes == std::vector<int>{64, 64, 67, 71}));              // the key's E, then E, G, B
    CHECK(activeNow(h, 96000) == 0);
  }
  // A key held longer than the echo: each repeat of the same note ends the one
  // before, and every one stops in the end.
  {
    Harness h;
    echo(h, 8, 4, -3, true);
    h.run(60000, {{0, on(60)}, {50000, off(60)}});
    CHECK(gLog.starts.size() == 5);
    CHECK(h.eng->takeStats().activeVoices >= 1);
    CHECK(activeNow(h, 120000) == 0);
    // Keys pressed fast, over each other's echoes.
    for (int i = 0; i < 20; ++i) h.run(1500, {{0, on(60 + (i % 3))}, {1000, off(60 + (i % 3))}});
    CHECK(activeNow(h, 200000) == 0);
  }
  // All notes off (and panic) lose the echoes still to come.
  {
    Harness h;
    echo(h, 4, 4);
    h.run(2000, {{0, on(60)}, {1000, off(60)}});
    h.eng->allNotesOff();
    h.run(120000);
    CHECK(gLog.starts.empty());
    h.run(2000, {{0, on(60)}, {1000, off(60)}});
    MidiEvent cc = CC{123, 0.f, 0};
    h.run(2000, {{0, cc}});
    h.run(120000);
    CHECK(gLog.starts.empty());
  }
  // Echo turned off while a key is held: its echoes still end.
  {
    Harness h;
    echo(h, 4, 2);
    h.run(30000, {{0, on(60)}});
    h.eng->params().set(h.param("sk.echo"), 0);
    h.run(2000, {{0, off(60)}});
    CHECK(activeNow(h, 96000) == 0 && gLog.starts.size() == 2);
  }
}

// The patch's transpose, scale and pan (sk.transpose, sk.scale…,
// sk.pan): every engine has them, so a voice keeps them wherever it plays.
TEST(engine_transpose_scale_pan) {
  Harness h;
  h.eng->params().set(h.param("sk.transpose"), 7);
  h.run(2000, {{0, on(60)}});
  CHECK(gLog.starts.size() == 1 && gLog.starts[0].note == 67);
  // The note-off finds the note its key started, even after the setting moved.
  h.eng->params().set(h.param("sk.transpose"), -5);
  h.run(96000, {{0, off(60)}});
  CHECK(activeNow(h) == 0);

  // A scale: C# in C major plays C; with C held too, the note lasts until both keys are up.
  Harness s;
  useScale(*s.eng, "Major");
  s.run(2000, {{0, on(61)}});
  CHECK(gLog.starts.size() == 1 && gLog.starts[0].note == 60);
  s.run(2000, {{0, on(60)}});                                  // the same note again: retriggered
  CHECK(gLog.starts.size() == 2 && gLog.starts[1].note == 60);
  s.run(2000, {{0, off(61)}});
  CHECK(activeNow(s, 0) >= 1);                                 // C still down
  s.run(96000, {{0, off(60)}});
  CHECK(activeNow(s) == 0);
  // The key moves the scale: D major has C#, so C# plays.
  useScale(*s.eng, "Major", 2);
  s.run(2000, {{0, on(61)}});
  CHECK(gLog.starts.back().note == 61);
  s.run(96000, {{0, off(61)}});

  // Settings at their defaults change nothing: a re-press is still the engine's own.
  Harness d;
  d.run(2000, {{0, on(60)}});
  d.run(4800, {{0, on(60)}});
  d.run(96000, {{0, off(60)}});
  CHECK(activeNow(d) == 0 && d.eng->diagnostics()["counts"]["represses"].number() == 1);

  // Pan is a balance: hard right silences the left side, centre leaves it alone.
  auto left = [](double pan) {
    Harness p;
    p.eng->params().set(p.param("sk.pan"), pan);
    auto out = p.run(12000, {{0, on(60)}});
    return rmsDb(out, 4000, 12000);
  };
  const double base = left(0);
  CHECK(left(1) < base - 60);
  CHECK_NEAR(left(-1) - base, 0, 0.01);
  CHECK_NEAR(left(0.5) - base, 20 * std::log10(std::cos(0.25 * 3.14159265)), 0.1);
}

TEST(multi_mix_mute_solo) {
  auto level = [](std::function<void(MultiRig&, MultiLayout&)> edit) {
    MultiRig r(2);
    MultiLayout l;
    l.parts = 2;
    l.zones = {zone(0, 0, 127)};
    edit(r, l);
    r.m->setLayout(l);
    auto out = r.run(12000, {{0, on(60)}});
    return rmsDb(out, 4000, 12000);
  };
  double base = level([](MultiRig&, MultiLayout&) {});
  CHECK_NEAR(level([](MultiRig& r, MultiLayout&) { r.m->part(0).params().set(r.m->part(0).params().find("master"), -6); }) - base, -6, 0.05);
  CHECK(level([](MultiRig& r, MultiLayout&) { r.m->part(0).params().set(r.m->part(0).params().find("sk.pan"), 1); }) < base - 60);
  CHECK(level([](MultiRig&, MultiLayout& l) { l.part[0].mute = true; }) < -100);
  CHECK(level([](MultiRig&, MultiLayout& l) { l.part[1].solo = true; }) < -100);        // soloing the other part
  CHECK_NEAR(level([](MultiRig&, MultiLayout& l) { l.part[0].solo = true; }) - base, 0, 0.01);
}

// The master (API.md §5b): one level, balance and tuning on top of every part.
TEST(multi_master_level_pan_tune) {
  auto run = [](std::function<void(MultiLayout&)> edit, bool right = false) {
    MultiRig r(2);
    MultiLayout l;
    l.parts = 2;
    l.zones = {zone(0, 0, 127), zone(1, 0, 127)};
    edit(l);
    r.m->setLayout(l);
    std::vector<float> outL, outR, bl(256), br(256);
    std::vector<MidiEvent> ev = {on(60)};
    for (int b = 0; b < 48; ++b) {
      float* o[2] = {bl.data(), br.data()};
      r.m->process(o, 2, 256, ev.data(), static_cast<int>(ev.size()), r.ht);
      ev.clear();
      outL.insert(outL.end(), bl.begin(), bl.end());
      outR.insert(outR.end(), br.begin(), br.end());
    }
    return rmsDb(right ? outR : outL, 4000, 12000);
  };
  const double base = run([](MultiLayout&) {});
  CHECK_NEAR(run([](MultiLayout& l) { l.master.levelDb = -6; }) - base, -6, 0.05);
  CHECK(run([](MultiLayout& l) { l.master.levelDb = -120; }) < -100);
  CHECK(run([](MultiLayout& l) { l.master.pan = 1; }) < -100);                       // left side gone
  CHECK_NEAR(run([](MultiLayout& l) { l.master.pan = 1; }, true) - base, 0, 0.05);    // right side as it was
  CHECK_NEAR(run([](MultiLayout& l) { l.master.pan = -0.5f; }, true) - base, -6.02, 0.05);
  // Tuning moves every part's pitch, on top of its own.
  gLog.starts.clear();
  run([](MultiLayout& l) { l.master.tuneCents = 50; });
  CHECK(gLog.starts.size() == 2);
  for (auto& s : gLog.starts) CHECK_NEAR(s.pitch, 60.5, 1e-6);
  // Corrected, saved and loaded; left out when it's the default.
  MultiRig r(2);
  MultiLayout l;
  l.parts = 1;
  l.zones = {zone(0, 0, 127)};
  l.master.levelDb = 40;
  l.master.pan = -0.25f;
  l.master.tuneCents = -7;
  r.m->setLayout(l);
  CHECK(r.m->layout().master.levelDb == 12.f);
  Json j = r.m->save("M");
  CHECK(j["master"]["level"].number(0) == 12 && j["master"]["pan"].number(0) == -0.25 && j["master"]["tune"].number(0) == -7);
  MultiRig r2(2);
  CHECK(r2.m->load(j).ok);
  CHECK(r2.m->layout().master.pan == -0.25f && r2.m->layout().master.tuneCents == -7.f);
  l.master = MasterSettings{};
  r.m->setLayout(l);
  CHECK(!r.m->save("M").contains("master") && !r.m->layoutJson().contains("master"));
}

// The multi's EQ (API.md §5b, §8c): on the whole mix, follows Bypass FX,
// saved with the multi and left out at its defaults.
TEST(multi_eq_shapes_the_mix) {
  auto run = [](std::function<void(MultiLayout&)> edit, bool bypass = false) {
    MultiRig r(2);
    MultiLayout l;
    l.parts = 2;
    l.zones = {zone(0, 0, 127), zone(1, 0, 127)};
    edit(l);
    r.m->setLayout(l);
    r.m->setFxBypass(bypass);
    std::vector<float> outL, bl(256), br(256);
    std::vector<MidiEvent> ev = {on(60)};
    for (int b = 0; b < 48; ++b) {
      float* o[2] = {bl.data(), br.data()};
      r.m->process(o, 2, 256, ev.data(), static_cast<int>(ev.size()), r.ht);
      ev.clear();
      outL.insert(outL.end(), bl.begin(), bl.end());
    }
    return rmsDb(outL, 4000, 12000);
  };
  const double base = run([](MultiLayout&) {});
  const float hz = sk::dsp::mtof(60);
  // A -6 dB bell on the note's pitch: the mix of both parts is 6 dB down
  // (a cut, so the output limiter stays out of it).
  auto bell = [hz](MultiLayout& l) { l.eq.on = true; l.eq.eq.band[1] = {hz, -6.f, 1.f}; };
  CHECK_NEAR(run(bell) - base, -6, 0.05);
  CHECK_NEAR(run([](MultiLayout& l) { l.eq.eq.band[1].gainDb = 12; }) - base, 0, 1e-6);   // off: nothing
  CHECK_NEAR(run(bell, true) - base, 0, 1e-6);                                              // bypassed: nothing
  // A steep high-pass well above the note takes almost all of it.
  CHECK(run([](MultiLayout& l) { l.eq.on = true; l.eq.eq.lowCutHz = 2500; l.eq.eq.lowCutSlope = 2; }) - base < -60);
  // Saved and loaded; limited to its ranges; left out at its defaults.
  MultiRig r(2);
  MultiLayout l;
  l.parts = 1;
  l.zones = {zone(0, 0, 127)};
  l.eq.on = true;
  l.eq.eq.lowCutHz = 90;
  l.eq.eq.highCutSlope = 2;
  l.eq.eq.band[2] = {5000.f, 40.f, 2.f};
  r.m->setLayout(l);
  CHECK(r.m->layout().eq.eq.band[2].gainDb == 18.f);
  Json j = r.m->save("M");
  CHECK(j["eq"]["on"].boolean(false) && j["eq"]["hp"].number(0) == 90 && j["eq"]["lpSlope"].number(0) == 48);
  CHECK(j["eq"]["bands"][2]["gain"].number(0) == 18);
  MultiRig r2(2);
  CHECK(r2.m->load(j).ok);
  CHECK(r2.m->layout().eq.on && r2.m->layout().eq.eq.lowCutHz == 90.f && r2.m->layout().eq.eq.highCutSlope == 2);
  CHECK(r2.m->layout().eq.eq.band[2].freqHz == 5000.f && r2.m->layout().eq.eq.band[2].q == 2.f);
  Json bad = j;
  bad["eq"]["hpSlope"] = 36;
  MultiRig r3(2);
  const LoadResult lr = r3.m->load(bad);
  CHECK(lr.ok && !lr.warnings.empty() && r3.m->layout().eq.eq.lowCutSlope == 1);
  l.eq = MasterEqSettings{};
  r.m->setLayout(l);
  CHECK(!r.m->save("M").contains("eq") && !r.m->layoutJson().contains("eq"));
}

// Each part's peak, for the page's meters: after mute, before the master.
TEST(multi_part_peaks) {
  MultiRig r(3);
  MultiLayout l;
  l.parts = 3;
  l.zones = {zone(0, 0, 59), zone(1, 60, 127), zone(2, 60, 127)};
  l.part[2].mute = true;
  l.master.levelDb = -20;
  r.m->setLayout(l);
  float pk[kMaxParts];
  r.run(4800, {{0, on(40)}, {0, on(72)}});
  r.m->takePartPeaks(pk, kMaxParts);
  CHECK(pk[0] > 0.1f && pk[1] > 0.1f);
  CHECK(pk[2] == 0.f && pk[3] == 0.f);          // muted; not in use
  CHECK(std::fabs(pk[0] - pk[1]) < 0.05f);       // the master doesn't count
  r.m->takePartPeaks(pk, kMaxParts);
  CHECK(pk[0] == 0.f);                           // taken
}

// Multis saved when a part's level, pan and scale were the part's own: they
// move into its patch.
TEST(multi_old_part_settings_move_into_the_patch) {
  MultiRig r(2);
  auto res = r.m->load(Json::parse(R"({"format":"sk.multi","parts":[
    {"patch":{"name":"A","params":{"master":-3}},"level":-4.5,"pan":0.25,"scale":"Major Pentatonic","key":2},
    {"patch":{"name":"B","params":{"master":3}},"level":9,"transpose":-7},
    {"patch":{"name":"C"},"scale":"Martian"}]})"));
  CHECK(res.ok);
  ParamStore& a = r.m->part(0).params();
  CHECK_NEAR(a.get(a.find("master")), -7.5, 1e-4);
  CHECK_NEAR(a.get(a.find("sk.pan")), 0.25, 1e-6);
  const Json own = r.m->part(0).customState("sk.scale")["slots"][0];
  CHECK(own["scale"]["name"].string() == "Major Pentatonic" && own["root"].number() == 2);
  ParamStore& b = r.m->part(1).params();
  CHECK_NEAR(b.get(b.find("master")), 6, 1e-4);                 // 3 + 9 doesn't fit: the most it can be, and a warning
  int clipped = 0;
  for (auto& w : res.warnings) clipped += w.find("level") != std::string::npos;
  CHECK(clipped == 1);
  CHECK(std::lround(b.get(b.find("sk.transpose"))) == -7);       // a hand-written part's transpose is its patch's
  CHECK(!r.m->save()["parts"][0].contains("level") && !r.m->save()["parts"][0].contains("scale"));
}

// A hand-written multi's part can set any of its patch's parameters, and its interval.
TEST(multi_part_params_adjust_the_patch) {
  MultiRig r(1);
  auto res = r.m->load(Json::parse(R"({"format":"sk.multi","parts":[
    {"patch":{"name":"A"},"interval":3,"params":{"sk.echo":"1/8.","sk.echoRepeats":3,"sk.pan":0.5,"nope":1,"sk.echoDry":"maybe"}}]})"));
  CHECK(res.ok);
  ParamStore& a = r.m->part(0).params();
  const auto& times = a.spec(a.find("sk.echo")).choices;
  CHECK(times[static_cast<std::size_t>(std::lround(a.get(a.find("sk.echo"))))] == "1/8.");
  CHECK(std::lround(a.get(a.find("sk.echoRepeats"))) == 3 && std::lround(a.get(a.find("sk.interval"))) == 3);
  CHECK_NEAR(a.get(a.find("sk.pan")), 0.5, 1e-6);
  CHECK(res.warnings.size() == 2);                              // no "nope"; "maybe" isn't a value
}

TEST(multi_layout_is_corrected) {
  MultiRig r(2);
  MultiLayout l;
  l.parts = 5;                                  // more than the multi has
  Zone bad = zone(3, 90, 10);                   // part not in use
  Zone odd = zone(0, 90, 10);                   // reversed range
  odd.velLo = 0;
  odd.channel = 40;
  l.zones = {bad, odd};
  auto w = r.m->setLayout(l);
  CHECK(w.size() == 2);
  const MultiLayout& got = r.m->layout();
  CHECK(got.parts == 2 && got.zones.size() == 1);
  CHECK(got.zones[0].keyLo == 10 && got.zones[0].keyHi == 90 && got.zones[0].velLo == 1 && got.zones[0].channel == 15);
  l.zones.assign(kMaxZones + 3, zone(0, 0, 127));
  r.m->setLayout(l);
  CHECK(static_cast<int>(r.m->layout().zones.size()) == kMaxZones);
}

TEST(multi_save_and_load) {
  MultiRig a(3);
  a.m->part(0).patchMeta().name = "Bass";
  a.m->part(1).params().set(a.m->part(1).params().find("master"), -9);
  Zone z = zone(0, 0, 59);
  z.keyFadeOut = 4;
  z.channel = 2;
  Zone y = zone(1, 56, 127);
  y.keyFadeIn = 4;
  y.velLo = 30;
  y.linearFade = true;
  y.transpose = -12;
  y.gainDb = -3;
  MultiLayout l;
  l.parts = 2;
  l.zones = {z, y};
  l.part[1].mute = true;
  a.m->setLayout(l);
  // The page's own state rides along with the layout.
  Json ui = a.m->layoutJson();
  ui["ui"] = Json::parse(R"({"layersOpen":false})");
  CHECK(a.m->setLayoutJson(ui).empty());
  Json saved = a.m->save("Split");
  CHECK(saved["ui"]["layersOpen"].isBool() && !saved["ui"]["layersOpen"].boolean());
  CHECK(saved["format"].string() == "sk.multi" && saved["name"].string() == "Split" && saved["parts"].size() == 2);

  MultiRig b(3);
  auto res = b.m->load(Json::parse(saved.dump()));
  CHECK(res.ok && res.warnings.empty());
  CHECK(b.m->save("Split") == saved);
  CHECK(b.m->part(0).patchMeta().name == "Bass");

  // The layout alone, as a page or plugin edits it.
  Json lj = a.m->layoutJson();
  MultiRig c(3);
  CHECK(c.m->setLayoutJson(lj).empty() && c.m->layoutJson() == lj);
  CHECK(c.m->layout().zones.size() == 2 && c.m->layout().part[1].mute);
  CHECK(c.m->setLayoutJson(Json::parse(R"({"parts":[{},{}]})")).empty() && c.m->layout().zones.size() == 2);   // no zones: one per part

  CHECK(!b.m->load(Json::parse(R"({"format":"sk.multi","synth":"other","parts":[{}]})")).ok);
  CHECK(!b.m->load(Json::parse(R"({"format":"sk.patch","parts":[{}]})")).ok);
  CHECK(!b.m->load(Json::parse(R"({"parts":[]})")).ok);
  // Hand-written: no zones means every part plays every key; a missing preset is a warning.
  auto hand = b.m->load(Json::parse(R"({"parts":[{"preset":"nowhere/none"},{"patch":{"name":"Two"}}]})"));
  CHECK(hand.ok && hand.warnings.size() == 1);
  CHECK(b.m->layout().parts == 2 && b.m->layout().zones.size() == 2);
  CHECK(b.m->part(1).patchMeta().name == "Two");
  CHECK(!b.m->save().contains("ui"));                            // a multi without one starts afresh
}

// ---- the shared effects bus (API.md §5b)

static std::vector<float> busRun(std::function<void(MultiLayout&)> edit, int block = 256, long n = 48000 * 2,
                                 std::function<void(MultiRig&)> rig = nullptr) {
  MultiRig r(2, kMulti, block);
  MultiLayout l;
  l.parts = 2;
  l.zones = {zone(0, 0, 63), zone(1, 64, 127)};
  edit(l);
  r.m->setLayout(l);
  if (rig) rig(r);
  return r.run(n, {{0, on(60)}, {100, on(72)}, {12000, off(60)}, {12000, off(72)}});
}

static double worstDiff(const std::vector<float>& a, const std::vector<float>& b) {
  double w = a.size() == b.size() ? 0 : 1;
  for (std::size_t i = 0; i < a.size() && i < b.size(); ++i) w = std::max(w, static_cast<double>(std::fabs(a[i] - b[i])));
  return w;
}

TEST(multi_bus_off_or_own_effects_change_nothing) {
  auto dry = busRun([](MultiLayout&) {});
  // Sends with the bus off, and the bus on with every part on its own effects: as before, sample for sample.
  CHECK(worstDiff(dry, busRun([](MultiLayout& l) { l.part[0].sendDb = 0; l.part[1].sendDb = 0; })) == 0);
  CHECK(worstDiff(dry, busRun([](MultiLayout& l) {
    l.bus.on = true;
    for (int p = 0; p < 2; ++p) { l.part[static_cast<std::size_t>(p)].sendDb = 0; l.part[static_cast<std::size_t>(p)].ownFx = true; }
  })) == 0);
  // The bus on but no part sending: nothing reaches it.
  CHECK(worstDiff(dry, busRun([](MultiLayout& l) { l.bus.on = true; l.part[0].sendDb = -120; l.part[1].sendDb = -120; })) == 0);
}

TEST(multi_bus_adds_a_room_that_rings_out) {
  auto dry = busRun([](MultiLayout&) {}, 256, 48000 * 8);
  auto wet = busRun([](MultiLayout& l) { l.bus.on = true; l.bus.space = 2; l.bus.levelDb = 0; }, 256, 48000 * 8);   // sends default to 0 dB
  CHECK(worstDiff(dry, wet) > 1e-3);
  // After the notes have faded (released at 0.25 s), the room is still sounding…
  CHECK(rmsDb(dry, 48000, 60000) < -100);
  CHECK(rmsDb(wet, 48000, 60000) > -70);
  // …and stops: Hall's RT60 is 2.2 s, so by 7 s it has rung out to silence.
  CHECK(rmsDb(wet, 48000 * 7, 48000 * 8) < -120);
  bool finite = true;
  for (float v : wet) finite = finite && std::isfinite(v);
  CHECK(finite);
}

// The Room's reverb is made when the Room is first on. First on in the middle of playing, it sounds
// exactly as one made before the start.
TEST(multi_bus_made_when_first_on) {
  auto run = [](bool before, double again) {
    MultiRig r(2);
    MultiLayout dry = r.m->layout(), wet = dry;
    wet.bus.on = true;
    wet.bus.space = 2;
    wet.bus.levelDb = 0;
    if (before) {
      r.m->setLayout(wet);
      r.m->prepare(48000, 256);
      r.run(256);
      r.m->setLayout(dry);
    }
    if (again > 0) r.m->prepare(again, 256);   // (a new rate, the Room off: made again at that rate when it's next on)
    auto out = r.play(4800, {{0, on(60)}});
    r.m->setLayout(wet);
    auto x = r.run(24000);
    out.insert(out.end(), x.begin(), x.end());
    r.m->setLayout(dry);                       // off while it rings, then on again
    x = r.run(4800);
    out.insert(out.end(), x.begin(), x.end());
    r.m->setLayout(wet);
    x = r.play(48000, {{0, off(60)}});
    out.insert(out.end(), x.begin(), x.end());
    return out;
  };
  const auto a = run(false, 0);
  CHECK(rmsDb(a, 60000, 80000) > -70);         // the Room rings after the note
  CHECK(a == run(true, 48000));
  CHECK(run(false, 44100) == run(true, 44100));
}

TEST(multi_bus_send_level_and_mute) {
  // The room alone: the render minus the same render with the bus off (part 1 sends nothing).
  auto room = [](float send, bool mute) {
    auto wet = busRun([&](MultiLayout& l) { l.bus.on = true; l.bus.levelDb = -6; l.part[1].sendDb = -120; l.part[0].sendDb = send; l.part[0].mute = mute; }, 256, 48000 * 2);
    auto dry = busRun([&](MultiLayout& l) { l.part[0].mute = mute; }, 256, 48000 * 2);
    for (std::size_t i = 0; i < wet.size(); ++i) wet[i] -= dry[i];
    return rmsDb(wet, 0, wet.size());
  };
  CHECK_NEAR(room(-6, false) - room(0, false), -6, 0.2);
  CHECK(room(0, true) < -120);   // a muted part sends nothing
}

TEST(multi_bus_block_size_doesnt_matter) {
  auto edit = [](MultiLayout& l) { l.bus.on = true; l.bus.levelDb = -6; l.part[0].sendDb = 0; l.part[1].sendDb = -3; };
  auto a = busRun(edit, 512), b = busRun(edit, 37);
  CHECK_NEAR(rmsDb(a, 0, static_cast<long>(a.size())), rmsDb(b, 0, static_cast<long>(b.size())), 0.1);
  CHECK_NEAR(rmsDb(a, 20000, 60000), rmsDb(b, 20000, 60000), 0.1);
}

TEST(multi_bus_synth_writes_its_own_send) {
  // A synth that writes its send (an empty one here) replaces the kit's: no room.
  auto edit = [](MultiLayout& l) { l.bus.on = true; l.bus.space = 3; l.bus.levelDb = -3; l.part[0].sendDb = 0; l.part[1].sendDb = 0; };
  BusInfo seen;
  auto out = busRun(edit, 256, 48000 * 2, [&](MultiRig& r) {
    for (int p = 0; p < 2; ++p) static_cast<TestSynth&>(r.m->part(p).synth()).ownSend = true;
  });
  CHECK(worstDiff(out, busRun([](MultiLayout&) {})) == 0);
  // What the part is told.
  MultiRig r(2);
  MultiLayout l;
  l.parts = 2;
  l.zones = {zone(0, 0, 127)};
  edit(l);
  l.part[1].ownFx = true;
  r.m->setLayout(l);
  r.run(256);
  seen = static_cast<TestSynth&>(r.m->part(0).synth()).seenBus;
  CHECK(seen.shared && seen.space == 3 && seen.levelDb == -3.f);
  CHECK(!static_cast<TestSynth&>(r.m->part(1).synth()).seenBus.shared);
  // A plain engine: never shared, and send() is harmless.
  Harness h(256, kMulti);
  h.synth->ownSend = true;
  h.run(1000, {{0, on(60)}});
  CHECK(!h.synth->seenBus.shared);
}

// The A/B bypass (API.md §8): the synth is told; in a multi every part is,
// and the Room's return fades out and nothing feeds it.
TEST(fx_bypass_is_dry) {
  Harness h;
  h.run(256);
  CHECK(!h.synth->seenBypass && !h.eng->fxBypass());
  h.eng->setFxBypass(true);
  h.run(256);
  CHECK(h.synth->seenBypass);
  h.eng->setFxBypass(false);
  h.run(256);
  CHECK(!h.synth->seenBypass);

  auto room = [](MultiLayout& l) { l.bus.on = true; l.bus.space = 2; l.bus.levelDb = 0; };
  auto dry = busRun([](MultiLayout&) {}, 256, 48000 * 3);
  // Bypassed from the start: exactly dry (the parts stay on the bus, so their own rooms stay off too).
  bool told = false;
  auto bypassed = busRun(room, 256, 48000 * 3, [&](MultiRig& r) { r.m->setFxBypass(true); });
  CHECK(worstDiff(dry, bypassed) == 0);
  {
    MultiRig r(2);
    MultiLayout l;
    l.parts = 2;
    l.zones = {zone(0, 0, 127)};
    room(l);
    r.m->setLayout(l);
    r.m->setFxBypass(true);
    r.run(256);
    told = static_cast<TestSynth&>(r.m->part(0).synth()).seenBypass && static_cast<TestSynth&>(r.m->part(1).synth()).seenBypass;
    CHECK(r.m->fxBypass());
  }
  CHECK(told);
  // Bypassed while the room rings: the room fades out over one chunk (256
  // samples here), a straight ramp from where it was, and is gone after.
  auto rig = [&](std::unique_ptr<MultiRig>& r, bool withRoom) {
    r = std::make_unique<MultiRig>(2, kMulti, 256);
    MultiLayout l;
    l.parts = 2;
    l.zones = {zone(0, 0, 63), zone(1, 64, 127)};
    if (withRoom) room(l);
    r->m->setLayout(l);
    return r->run(24000, {{0, on(60)}, {100, on(72)}, {12000, off(60)}, {12000, off(72)}});
  };
  std::unique_ptr<MultiRig> r1, r2, r3;
  auto a = rig(r1, true);
  rig(r2, true);
  rig(r3, false);
  CHECK(rmsDb(a, 20000, 24000) > -70);                          // the room, after the notes
  r1->m->setFxBypass(true);
  auto bypassedNow = r1->run(24000), roomOn = r2->run(24000), noRoom = r3->run(24000);
  double worst = 0;
  for (std::size_t i = 0; i < 256; ++i) {
    const float roomPart = roomOn[i] - noRoom[i];
    const float expect = noRoom[i] + roomPart * (1.f - static_cast<float>(i + 1) / 256.f);
    worst = std::max(worst, static_cast<double>(std::fabs(bypassedNow[i] - expect)));
  }
  CHECK(worst < 1e-4);                                          // a fade, not a cut
  CHECK(worstDiff(std::vector<float>(bypassedNow.begin() + 256, bypassedNow.end()), std::vector<float>(noRoom.begin() + 256, noRoom.end())) == 0);
  // Back on: the room returns (fed again by new notes).
  r1->m->setFxBypass(false);
  auto c = r1->run(48000, {{0, on(60)}, {12000, off(60)}});
  CHECK(rmsDb(c, 20000, 24000) > -70);
}

// dsp::FxSwitch: on is exactly 1; off fades out, says so once, and costs nothing after.
TEST(fx_switch_fades) {
  dsp::FxSwitch fx;
  fx.prepare(48000, 10);                                        // 480 samples
  CHECK(fx.active() && fx.next() == 1.f && fx.next() == 1.f);
  fx.set(false);
  float last = 1;
  int n = 0;
  bool down = true;
  while (fx.active() && n < 2000) { const float g = fx.next(); down = down && g <= last; last = g; ++n; }
  CHECK(down && n >= 479 && n <= 481 && fx.gain() == 0.f);
  CHECK(fx.stopped() && !fx.stopped());
  CHECK(!fx.active());
  fx.set(true);
  CHECK(fx.active() && fx.next() > 0.f && fx.next() < 0.01f);
  for (int i = 0; i < 600; ++i) fx.next();
  CHECK(fx.next() == 1.f && !fx.stopped());
  fx.reset(false);
  CHECK(!fx.active() && fx.gain() == 0.f);
}

TEST(multi_bus_saves_and_loads) {
  MultiRig r(2);
  MultiLayout l;
  l.parts = 2;
  l.zones = {zone(0, 0, 127), zone(1, 0, 127)};
  l.bus.on = true;
  l.bus.space = 1;
  l.bus.levelDb = -9;
  l.bus.decay = 1.5f;
  l.bus.lowCutHz = 5;            // corrected to 20
  l.part[0].sendDb = -4;
  l.part[1].ownFx = true;
  r.m->setLayout(l);
  CHECK(r.m->layout().bus.lowCutHz == 20.f);
  Json j = r.m->save("Room");
  CHECK(j["bus"]["space"].string() == "Chamber" && j["bus"]["on"].boolean(false));
  CHECK(j["parts"][0]["send"].number(0) == -4 && j["parts"][1]["fx"].string() == "own");
  MultiRig r2(2);
  CHECK(r2.m->load(j).ok);
  const MultiLayout& g = r2.m->layout();
  CHECK(g.bus.on && g.bus.space == 1 && g.bus.levelDb == -9.f && g.bus.decay == 1.5f);
  CHECK(g.part[0].sendDb == -4.f && !g.part[0].ownFx && g.part[1].ownFx);
  // A multi from before the bus: off, and nothing sent.
  Json old = Json::parse(R"({"format":"sk.multi","synth":"test","parts":[{"patch":{}}]})");
  CHECK(r2.m->load(old).ok);
  CHECK(!r2.m->layout().bus.on && r2.m->layout().part[0].sendDb == 0.f);
  CHECK(!r2.m->layoutJson().contains("bus"));
  // An unknown space warns.
  Json bad = r.m->layoutJson();
  bad["bus"]["space"] = "Cave";
  auto w = r2.m->setLayoutJson(bad);
  CHECK(w.size() == 1 && r2.m->layout().bus.space == 2);
}

// ---- keyswitches (API.md §4) and default zones (§5b)

// testInfo's extra goes inside "features": this closes it and adds the range
// at the top level (24…35, as String Model's).
static const char* kKeys = R"(,"multi":true,"arp":true},"keyswitches":{"lo":24,"hi":35,"names":{"25":"G string","29":"Arco"})";

static const MidiEvent* seenNote(const TestSynth& s, int note, bool on = true) {
  for (const auto& e : s.seen)
    if (e.note == note && (on ? e.isNoteOn() : e.isNoteOff())) return &e;
  return nullptr;
}

TEST(keyswitches_parse_and_validate) {
  SynthInfo i = testInfo(kKeys);
  CHECK(i.keyswitches.lo == 24 && i.keyswitches.hi == 35 && i.keyswitches.has(25) && !i.keyswitches.has(36) && !i.keyswitches.has(23));
  CHECK(i.keyswitches.names.size() == 2 && i.keyswitches.names[0].first == 25 && i.keyswitches.names[1].second == "Arco");
  CHECK(!testInfo().keyswitches.has(0));
  auto info = [](const char* ks) { return SynthInfo::fromJson(Json::parse(std::string(R"({"id":"t","keyswitches":)") + ks + "}")); };
  CHECK(info(R"({"lo":24,"hi":24})").keyswitches.has(24));   // (the helper parses)
  CHECK_THROWS(info(R"({"lo":40,"hi":30})"));
  CHECK_THROWS(info(R"({"lo":24,"hi":35,"names":{"60":"no"}})"));
  CHECK_THROWS(info(R"([24,35])"));
}

TEST(keyswitches_skip_transpose_scale_and_arp) {
  Harness h(256, kKeys);
  h.synth->seen.reserve(64);
  auto& p = h.eng->params();
  p.set(h.param("sk.transpose"), 12);
  useScale(*h.eng, "Major");
  arpOn(h);
  h.run(24000, {{0, on(25)}, {100, on(61)}, {12000, off(25)}, {12000, off(61)}});
  const MidiEvent* ks = seenNote(*h.synth, 25);
  const MidiEvent* key = seenNote(*h.synth, 72);   // 61 + 12 = 73 (C#5), snapped down to C5 in C major
  CHECK(ks && ks->keyswitch && ks->input);
  CHECK(key && !key->keyswitch);
  CHECK(seenNote(*h.synth, 25, false) && seenNote(*h.synth, 25, false)->keyswitch);
  // The arpeggiator plays the key, never the switch: 25 starts once, as itself.
  int ksStarts = 0, arpStarts = 0;
  for (auto& st : gLog.starts) { if (st.note == 25) { ++ksStarts; CHECK(!st.arp); } if (st.arp) ++arpStarts; }
  CHECK(ksStarts == 1 && arpStarts >= 2);
  // Diagnostics call it a keyswitch.
  CHECK(h.eng->diagnostics().dump(0).find("\"keyswitch\"") != std::string::npos);
}

TEST(keyswitches_reach_every_part_listening) {
  MultiRig r(3, kKeys);
  for (int p = 0; p < 3; ++p) static_cast<TestSynth&>(r.m->part(p).synth()).seen.reserve(64);
  Zone low = zone(0, 36, 59), high = zone(1, 60, 127), other = zone(2, 0, 127);
  other.channel = 5;                        // listens on channel 6 only
  high.transpose = -36;                     // its key 61 lands on 25: a note, not a switch
  r.layout(3, {low, high, other});
  for (int p = 0; p < 3; ++p) {
    auto& ps = r.m->part(p).params();
    ps.set(ps.find("sk.transpose"), 7);    // a part's own transpose leaves switches alone too
  }
  r.run(4800, {{0, on(25)}, {10, on(61)}});
  auto seen = [&](int p) -> TestSynth& { return static_cast<TestSynth&>(r.m->part(p).synth()); };
  CHECK(seenNote(seen(0), 25) && seenNote(seen(0), 25)->keyswitch);
  CHECK(seenNote(seen(1), 25) && seenNote(seen(1), 25)->keyswitch && seenNote(seen(1), 25)->gain == 1.f);
  CHECK(!seenNote(seen(2), 25));            // not on its channel
  // Part 2's key 61 through its zone's -36: the engine sees 25 + 7 = 32, unmarked.
  CHECK(seenNote(seen(1), 32) && !seenNote(seen(1), 32)->keyswitch);
  // The zones change while the switch is held; its note-off still reaches both parts.
  r.layout(3, {zone(0, 0, 127), zone(1, 0, 127), other});
  r.run(4800, {{0, off(25)}, {0, off(61)}});
  CHECK(seenNote(seen(0), 25, false) && seenNote(seen(0), 25, false)->keyswitch);
  CHECK(seenNote(seen(1), 25, false) && seenNote(seen(1), 25, false)->keyswitch);
  CHECK(!seenNote(seen(2), 25, false));
}

TEST(default_zones_validate_and_stay_with_the_patch) {
  std::string why;
  CHECK(validZone(Json::parse(R"({"key":[36,88]})"), why));
  CHECK(validZone(Json::parse(R"({"key":[36,88],"vel":[1,100],"keyFade":[0,4]})"), why));
  CHECK(!validZone(Json::parse(R"({"key":[88,36]})"), why) && why.find("key") != std::string::npos);
  CHECK(!validZone(Json::parse(R"({"vel":[1,100]})"), why));
  CHECK(!validZone(Json::parse(R"({"key":[0,200]})"), why));
  SynthInfo i = SynthInfo::fromJson(Json::parse(R"({"id":"t","defaultZone":{"key":[55,103]}})"));
  CHECK(i.defaultZone["key"][0].number() == 55);
  CHECK_THROWS(SynthInfo::fromJson(Json::parse(R"({"id":"t","defaultZone":{"key":[55]}})")));
  // A preset's zone is kept in the patch: loaded, saved, and gone when a patch has none.
  Harness h;
  CHECK(h.eng->loadPatch(Json::parse(R"({"name":"Cello","zone":{"key":[36,88]},"params":{}})")).ok);
  CHECK(h.eng->savePatch()["zone"]["key"][1].number() == 88);
  CHECK(h.eng->loadPatch(Json::parse(R"({"name":"Plain","params":{}})")).ok);
  CHECK(!h.eng->savePatch().contains("zone"));
}

TEST(multi_needs_the_feature) {
  CHECK_THROWS(Multi([] { return std::make_unique<Engine>(std::make_unique<TestSynth>(), testInfo()); }, 2));
}

// ---- Linked controls (API.md §5b)

static const char* kLinks = R"(,"multi":true},"links":{"params":["gain","mod"],"default":["gain"])";

TEST(multi_links_from_synth_json) {
  SynthInfo i = testInfo(kLinks);
  CHECK(i.links.params.size() == 2 && i.links.defaults.size() == 1 && i.links.defaults[0] == "gain");
  CHECK_THROWS(testInfo(R"(,"multi":true},"links":{"params":["gain","gain"])"));          // twice
  CHECK_THROWS(testInfo(R"(,"multi":true},"links":{"params":["gain"],"default":["mod"])"));  // a default not listed
  CHECK_THROWS(testInfo(R"(},"links":{"params":["gain"])"));                                 // needs multi
  // An ID that isn't a parameter fails when the Multi is made.
  CHECK_THROWS(Multi([] { return std::make_unique<Engine>(std::make_unique<TestSynth>(), testInfo(R"(,"multi":true},"links":{"params":["nope"])")); }, 2));
  MultiRig r(3, kLinks);
  CHECK(r.m->linkCount() == 2 && r.m->linkParam(0) == r.m->part(0).params().find("gain"));
  CHECK(r.m->linkParam(2) == -1);
}

TEST(multi_links_set_every_following_part) {
  MultiRig r(3, kLinks);
  const int g = r.m->part(0).params().find("gain");
  auto gain = [&](int p) { return r.m->part(p).params().get(g); };
  for (int p = 0; p < 3; ++p) r.m->part(p).params().set(g, 0.1 * (p + 1));
  MultiLayout l = r.m->layout();
  l.parts = 3;
  l.links.active = 1;          // gain on the Linked bar
  l.links.value[0] = 0.7;
  r.m->setLayout(l);           // off: nothing moves
  CHECK_NEAR(gain(0), 0.1, 1e-6);
  CHECK_NEAR(gain(2), 0.3, 1e-6);
  l.links.on = true;
  l.part[1].unlinked = 1;      // part 2 doesn't follow
  r.m->setLayout(l);
  CHECK_NEAR(gain(0), 0.7, 1e-6);
  CHECK_NEAR(gain(1), 0.2, 1e-6);
  CHECK_NEAR(gain(2), 0.7, 1e-6);
  l.links.value[0] = 0.4;      // the shared knob moves
  r.m->setLayout(l);
  CHECK_NEAR(gain(0), 0.4, 1e-6);
  CHECK_NEAR(gain(1), 0.2, 1e-6);
  // A part's own change stays until the link itself changes: editing zones
  // doesn't put it back (the last change wins).
  r.m->part(0).params().set(g, 0.9);
  l.zones = {zone(0, 0, 60), zone(1, 61, 127), zone(2, 0, 127)};
  r.m->setLayout(l);
  CHECK_NEAR(gain(0), 0.9, 1e-6);
  // Unlinking keeps the value; linking again takes the shared one.
  l.part[2].unlinked = 1;
  r.m->setLayout(l);
  CHECK_NEAR(gain(2), 0.4, 1e-6);
  l.part[1].unlinked = 0;
  r.m->setLayout(l);
  CHECK_NEAR(gain(1), 0.4, 1e-6);
  // A part that loads a patch takes the shared values again (applyLinks).
  CHECK(r.m->part(1).loadPatch(Json::parse(R"({"name":"x","params":{"gain":0.05}})")).ok);
  CHECK_NEAR(gain(1), 0.05, 1e-6);
  CHECK(r.m->applyLinks(1));
  CHECK_NEAR(gain(1), 0.4, 1e-6);
  CHECK(!r.m->applyLinks(2));   // unlinked: nothing to do
  // Turning linking off leaves every value where it is.
  l.links.on = false;
  r.m->setLayout(l);
  CHECK_NEAR(gain(1), 0.4, 1e-6);
  // Values are clamped to the parameter's range.
  l.links.on = true;
  l.links.value[0] = 9;
  r.m->setLayout(l);
  CHECK_NEAR(r.m->layout().links.value[0], 1, 1e-9);
  CHECK_NEAR(gain(1), 1, 1e-6);
}

TEST(multi_links_json_round_trip) {
  MultiRig r(2, kLinks);
  const int g = r.m->part(0).params().find("gain"), md = r.m->part(0).params().find("mod");
  auto w = r.m->setLayoutJson(Json::parse(R"({"parts":[{},{"unlinked":["mod","nope"]}],
    "links":{"on":true,"params":{"gain":0.25,"mod":"0.6","what":1}}})"));
  CHECK(w.size() == 2);   // "nope" and "what"
  CHECK(r.m->layout().links.on && r.m->layout().links.active == 3);
  CHECK(r.m->layout().part[1].unlinked == 2);
  CHECK_NEAR(r.m->part(1).params().get(g), 0.25, 1e-6);
  CHECK_NEAR(r.m->part(0).params().get(md), 0.6, 1e-6);
  CHECK(r.m->part(1).params().get(md) != 0.6f);
  Json j = r.m->layoutJson();
  CHECK(j["links"]["on"].boolean() && j["links"]["params"]["gain"].number() == 0.25);
  CHECK(j["parts"][1]["unlinked"][0].string() == "mod");
  CHECK(!j["parts"][0].contains("unlinked"));
  // A saved multi keeps them, and loading it sets the linked values again over
  // whatever the parts' patches say.
  Json saved = r.m->save("Linked");
  CHECK(saved["links"]["params"]["mod"].number() == 0.6);
  MultiRig r2(2, kLinks);
  saved["parts"][0]["patch"]["params"]["gain"] = 0.9;
  CHECK(r2.m->load(saved).ok);
  CHECK_NEAR(r2.m->part(0).params().get(g), 0.25, 1e-6);
  CHECK(r2.m->layout().part[1].unlinked == 2);
  // Off but with controls on the bar: kept, so turning it on again finds them.
  Json off = Json::parse(R"({"parts":[{}],"links":{"on":false,"params":{"mod":0.3}}})");
  r.m->setLayoutJson(off);
  CHECK(!r.m->layout().links.on && r.m->layout().links.active == 2);
  CHECK(r.m->layoutJson()["links"]["params"]["mod"].number() == 0.3);
  // Never linked: no "links" at all.
  MultiRig r3(2, kLinks);
  CHECK(!r3.m->layoutJson().contains("links") && !r3.m->save().contains("links"));
}

// ---- dsp::Eq (API.md §8c)

// The level of a steady sine at `hz` through the EQ, in dB (measured after it settles).
static double eqSineGainDb(const sk::dsp::Eq::Settings& st, double hz, float sr = 48000) {
  sk::dsp::Eq eq;
  eq.prepare(sr);
  const int n = static_cast<int>(sr);   // 1 s: 0.5 s to settle, 0.5 s measured
  std::vector<float> l(static_cast<std::size_t>(n)), r(static_cast<std::size_t>(n));
  for (int i = 0; i < n; ++i) l[static_cast<std::size_t>(i)] = r[static_cast<std::size_t>(i)] = static_cast<float>(std::sin(2 * M_PI * hz * i / sr));
  for (int at = 0; at < n; at += 128) eq.process(st, l.data() + at, r.data() + at, std::min(128, n - at));
  double in = 0, out = 0;
  for (int i = n / 2; i < n; ++i) {
    const double x = std::sin(2 * M_PI * hz * i / sr);
    in += x * x;
    out += static_cast<double>(l[static_cast<std::size_t>(i)]) * l[static_cast<std::size_t>(i)];
  }
  return 10 * std::log10(out / in);
}

TEST(eq_at_its_defaults_changes_nothing) {
  sk::dsp::Eq eq;
  eq.prepare(48000);
  sk::dsp::Eq::Settings st;
  sk::dsp::Rng rng(7);
  std::vector<float> l(4096), r(4096), l0, r0;
  for (std::size_t i = 0; i < l.size(); ++i) { l[i] = rng.bipolar(); r[i] = rng.bipolar(); }
  l0 = l; r0 = r;
  eq.process(st, l.data(), r.data(), 4096);
  CHECK(l == l0);
  CHECK(r == r0);
  for (float hz : {20.f, 100.f, 1000.f, 10000.f, 20000.f}) CHECK_NEAR(sk::dsp::Eq::responseDb(st, hz, 48000), 0, 1e-4);
}

TEST(eq_bells_and_cuts_do_what_they_say) {
  using sk::dsp::Eq;
  Eq::Settings bell;
  bell.band[1] = {1000.f, 12.f, 1.f};
  CHECK_NEAR(Eq::responseDb(bell, 1000, 48000), 12, 0.01);
  CHECK_NEAR(eqSineGainDb(bell, 1000), 12, 0.1);
  CHECK_NEAR(eqSineGainDb(bell, 60), 0, 0.2);
  Eq::Settings cut;
  cut.band[0] = {200.f, -9.f, 4.f};
  CHECK_NEAR(eqSineGainDb(cut, 200), -9, 0.1);
  // High-pass, 24 dB/oct at 500 Hz: -3 dB there, -24 an octave down.
  Eq::Settings hp;
  hp.lowCutHz = 500;
  hp.lowCutSlope = 1;
  CHECK_NEAR(Eq::responseDb(hp, 500, 48000), -3.01, 0.05);
  CHECK_NEAR(Eq::responseDb(hp, 250, 48000), -24.1, 0.3);
  CHECK_NEAR(eqSineGainDb(hp, 250), -24.1, 0.3);
  CHECK_NEAR(eqSineGainDb(hp, 4000), 0, 0.05);
  hp.lowCutSlope = 2;   // 48: twice as steep
  CHECK_NEAR(Eq::responseDb(hp, 250, 48000), -48.2, 0.5);
  hp.lowCutSlope = 0;   // 12
  CHECK_NEAR(Eq::responseDb(hp, 250, 48000), -12.3, 0.3);
  // Low-pass, 12 dB/oct at 2 kHz.
  Eq::Settings lp;
  lp.highCutHz = 2000;
  lp.highCutSlope = 0;
  CHECK_NEAR(Eq::responseDb(lp, 2000, 48000), -3.01, 0.05);
  CHECK_NEAR(eqSineGainDb(lp, 2000), -3.01, 0.1);
  CHECK_NEAR(eqSineGainDb(lp, 200), 0, 0.05);
  // What the curve says is what plays, everything at once.
  Eq::Settings all;
  all.lowCutHz = 80; all.lowCutSlope = 2; all.highCutHz = 9000; all.highCutSlope = 1;
  all.band[0] = {150.f, 4.f, 0.7f}; all.band[1] = {900.f, -6.f, 2.f}; all.band[2] = {4000.f, 3.f, 1.f};
  for (double hz : {60.0, 100.0, 300.0, 900.0, 2500.0, 8000.0, 12000.0})
    CHECK_NEAR(eqSineGainDb(all, hz), Eq::responseDb(all, static_cast<float>(hz), 48000), 0.15);
}

TEST(eq_stays_clean_while_its_settings_move) {
  using sk::dsp::Eq;
  Eq eq;
  eq.prepare(44100);
  sk::dsp::Rng rng(3);
  std::vector<float> l(64), r(64);
  float peak = 0;
  for (int block = 0; block < 4000; ++block) {
    Eq::Settings st;
    // Every few blocks, jump to somewhere random (cuts and slopes on and off too).
    const int k = block / 5;
    sk::dsp::Rng pick(static_cast<uint32_t>(k + 1));
    st.lowCutHz = pick.chance(0.5) ? 20.f : 20.f * std::pow(250.f, static_cast<float>(pick.uniform()));
    st.highCutHz = pick.chance(0.5) ? 20000.f : 100.f * std::pow(200.f, static_cast<float>(pick.uniform()));
    st.lowCutSlope = pick.integer(0, 2);
    st.highCutSlope = pick.integer(0, 2);
    for (auto& b : st.band) b = {20.f * std::pow(1000.f, static_cast<float>(pick.uniform())), static_cast<float>(pick.uniform(-18, 18)), 0.3f * std::pow(40.f, static_cast<float>(pick.uniform()))};
    for (std::size_t i = 0; i < l.size(); ++i) { l[i] = 0.5f * rng.bipolar(); r[i] = 0.5f * rng.bipolar(); }
    eq.process(st, l.data(), r.data(), 64);
    for (std::size_t i = 0; i < l.size(); ++i) {
      CHECK(std::isfinite(l[i]) && std::isfinite(r[i]));
      peak = std::max(peak, std::max(std::fabs(l[i]), std::fabs(r[i])));
    }
  }
  CHECK(peak < 40);   // +18 dB bells on noise can be loud, but never run away
  // Out-of-range and non-finite settings are limited, not trusted.
  Eq::Settings bad;
  bad.lowCutHz = NAN; bad.highCutHz = 1e9f; bad.lowCutSlope = 9; bad.band[0] = {-5.f, 99.f, 0.f};
  const Eq::Settings s = Eq::sanitize(bad);
  CHECK(s.lowCutHz == 20.f && s.highCutHz == 20000.f && s.lowCutSlope == 2);
  CHECK(s.band[0].freqHz == 20.f && s.band[0].gainDb == 18.f && s.band[0].q == 0.3f);
}

// The kit's key settings can be turned off per synth (API.md §2, §4): their
// parameters are then absent, keys play as they come, and nothing else changes.
TEST(key_settings_can_be_turned_off) {
  // All five off: no parameters, and a key plays itself.
  {
    Harness h(256, R"(,"transpose":false,"scale":false,"interval":false,"counter":false,"echo":false)");
    for (const char* id : {"sk.transpose", "sk.scaleSlot", "sk.scaleLock", "sk.scaleDepth", "sk.interval", "sk.counter",
                           "sk.echo", "sk.echoRepeats", "sk.echoDecay", "sk.echoDry", "sk.echoClimb"})
      CHECK(h.param(id) < 0);
    CHECK(h.param("sk.pan") >= 0 && h.param("sk.a4") >= 0 && h.param("env1.attack") >= 0);
    h.eng->setMultiScale(&scaleOf("Major"), 0, false);   // a multi's key: nothing to count in it
    h.run(2000, {{0, on(61)}});
    CHECK(gLog.starts.size() == 1 && gLog.starts[0].note == 61);
    h.run(4800, {{0, on(61)}});                         // a re-press still clears a stuck key
    h.run(96000, {{0, off(61)}});
    CHECK(activeNow(h) == 0);
    // A patch that sets them loads with a warning (so --check catches a preset that does).
    auto r = h.eng->loadPatch(Json::parse(R"({"synth":"test","patchVersion":2,"params":{"sk.echo":3,"sk.transpose":5}})"));
    CHECK(r.ok && r.warnings.size() == 2);
  }
  // Echo without Interval: echo works, and Climb (which moves by the Interval) isn't there.
  {
    Harness h(256, R"(,"interval":false,"counter":false)");
    CHECK(h.param("sk.echo") >= 0 && h.param("sk.echoClimb") < 0 && h.param("sk.interval") < 0);
    auto& p = h.eng->params();
    CHECK(p.spec(h.param("sk.echo")).choices[9] == std::string("1/4"));
    p.set(h.param("sk.echo"), 9);
    p.set(h.param("sk.echoDry"), 1);
    h.run(30000, {{0, on(60)}, {6000, off(60)}});
    CHECK(gLog.starts.size() == 2 && gLog.starts[0].note == 60 && gLog.starts[1].note == 60);
    CHECK(activeNow(h, 96000) == 0);
  }
  // Transpose and scale still work without the rest.
  {
    Harness h(256, R"(,"interval":false,"counter":false,"echo":false)");
    h.eng->params().set(h.param("sk.transpose"), 2);
    useScale(*h.eng, "Major");
    h.run(2000, {{0, on(61)}});                         // C# + 2 = D# → D in C major
    CHECK(gLog.starts.size() == 1 && gLog.starts[0].note == 62);
    h.run(96000, {{0, off(61)}});
    CHECK(activeNow(h) == 0);
  }
  // The defaults keep them all, in the same order as before.
  {
    Harness h;
    CHECK(h.param("sk.transpose") >= 0 && h.param("sk.echoClimb") >= 0);
    CHECK(h.param("sk.pan") < h.param("sk.transpose") && h.param("sk.transpose") < h.param("sk.scaleSlot") &&
          h.param("sk.interval") < h.param("sk.counter") && h.param("sk.counter") < h.param("sk.echo") &&
          h.param("sk.echoDry") < h.param("sk.echoClimb"));
  }
}

TEST(multi_part_settings_warn_without_their_parameter) {
  std::string ex = std::string(kMulti) + R"(,"transpose":false,"scale":false,"interval":false)";
  MultiRig r(2, ex.c_str());
  auto res = r.m->load(Json::parse(R"({"format":"sk.multi","version":1,"synth":"test",
    "parts":[{"patch":{"synth":"test","patchVersion":2},"transpose":12,"interval":2,"scale":"Major"}]})"));
  CHECK(res.ok);
  int n = 0;
  for (auto& w : res.warnings) n += w.find("this synth has no") != std::string::npos;
  CHECK(n == 3);
}

int main() {
  for (auto& [name, fn] : registry()) {
    int before = gFail;
    ++gRun;
    fn();
    std::printf("%s  %s\n", gFail == before ? "PASS" : "FAIL", name);
  }
  std::printf("\n%d tests, %d failed checks\n", gRun, gFail);
  return gFail ? 1 : 0;
}
