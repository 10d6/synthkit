// The runtime that hosts a Synth. Adapters (render tool, web, plugin) talk
// to this; synths never need to.
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "synthkit/synth.h"
#include "synthkit/metronome.h"

namespace sk {

struct SynthInfo {
  std::string id, name, vendor, version, pluginCode, vendorCode;
  int patchVersion = 1;
  std::vector<std::string> categories;   // preset categories, in display order (API.md §5)
  // Keys that switch something rather than play (API.md §4): they skip zones,
  // transpose, scale and the arpeggiator, reach every part listening on their
  // channel, and arrive marked MidiEvent::keyswitch. lo = -1: none.
  struct Keyswitches {
    int lo = -1, hi = -1;
    std::vector<std::pair<int, std::string>> names;   // (key, label) for the page's keyboard
    bool has(int note) const { return lo >= 0 && note >= lo && note <= hi; }
  } keyswitches;
  // The zone a voice added to a multi gets, unless its preset has a "zone"
  // (API.md §5b): {"key": [lo, hi], "keyFade"?, "vel"?, "velFade"?}. Null: every key.
  Json defaultZone;
  // Controls a multi can link across its voices (API.md §5b, "Linked
  // controls"): parameter IDs, in the Linked bar's order, at most 64; and the
  // ones on the bar when linking is first turned on.
  struct Links {
    std::vector<std::string> params;
    std::vector<std::string> defaults;
  } links;
  struct Features {
    int voices = 8;
    std::vector<std::string> voiceModes{"poly"};
    bool unison = false;
    int standardEnvelopes = 1;
    bool ampEnv = true;     // env1 shapes each voice's output
    int standardLfos = 0;
    int modSlots = 0;
    int shapes = 0;
    int eventQueue = 256;
    bool tempoInPatch = false;   // the browser's tempo and time signature are saved in patches
    bool fxBypass = false;       // its effects follow the A/B bypass (API.md §8): the page shows Bypass FX
    bool arp = false;            // the kit's arpeggiator (API.md §4b)
    bool multi = false;          // the synth can be played as a Multi: parts and zones (API.md §5b)
    // The kit's key settings (API.md §4), each on unless the synth turns it off.
    bool transpose = true;       // sk.transpose
    bool scale = true;           // the patch's scales (API.md §4c): sk.scaleSlot, sk.scaleLock, sk.scaleDepth
    bool scaleFull = false;      // … and the page shows the editor straight away ("full")
    bool tuning = true;          // plays in scales at all, its own or a multi's; off for drums and the like
    bool interval = true;        // sk.interval (and the multi's Key, which counts it)
    bool counter = true;         // sk.counter
    bool echo = true;            // sk.echo… (sk.echoClimb only with interval)
    bool sustainPedal = true;    // off: CC 64 holds no notes, only the arpeggiator's and sequencer's keys (API.md §4)
  } features;
  // synth.json "scales": the scales the page offers, by name or group (empty: all).
  std::vector<std::string> scales;

  static SynthInfo fromJson(const Json& j);  // throws std::invalid_argument
};

// What the wheels do to the automation curve being recorded, in the units it
// counts in: knob travel (0…1, or -1…1 for Add), semitones or scale steps for
// Pitch offset, 0…1 for a mod source.
struct AutomationArm {
  int layer = 0;                       // 1…4; 0: nothing armed
  float low = 0, mid = 0, high = 1;    // the bend wheel right down, at rest, right up
  float modLow = 0;                    // the mod wheel at 0 (at the top: high)
  float step = 0;                      // values are multiples of this; 0: any
};
struct AutomationMove {
  enum class Kind : uint8_t { Start, Move, End } kind = Kind::Move;
  int layer = 0;                       // 1…4
  int pattern = 0;                     // 0-based
  float step = 0;                      // where: counted on from the loop it started in, so past its length is the next time round
  float value = 0;
};

struct EngineStats {
  int activeVoices = 0;
  float limiterReductionDb = 0;   // max since last call
  float peakBeforeLimiterDb = -120;
  int droppedEvents = 0;          // queue overflows since last call
  int steals = 0;
  int droppedMessages = 0;        // message queue overflows since last call
};

class Engine {
 public:
  Engine(std::unique_ptr<Synth> synth, SynthInfo info);
  ~Engine();
  Engine(const Engine&) = delete;
  Engine& operator=(const Engine&) = delete;

  const SynthInfo& info() const;
  Synth& synth();
  ParamStore& params();
  const ParamStore& params() const;

  void prepare(double sampleRate, int maxBlock);
  void releaseResources();

  // Events must be sorted by sample offset. outs: 1 (mono) or 2 channels.
  void process(float* const* outs, int numOutputs, int frames,
               const MidiEvent* events, int numEvents, const HostTransport& transport);

  void allNotesOff();  // thread-safe request, handled at the next block
  void panic();        // immediate silence at the next block

  // For a Multi (API.md §5b), which mixes its parts and limits the mix once:
  // the engine's own limiter can be switched off (thread-safe; on by default),
  // and a part that isn't playing can keep its clock in step without rendering
  // (audio thread, in place of process).
  void setLimiterEnabled(bool on);
  // For a Multi, whose router marks keyswitches (MidiEvent::keyswitch) before
  // the parts see them: the engine's own marking off (thread-safe; on by default).
  void setKeyswitchMarking(bool on);
  void advanceClock(int frames, const HostTransport& transport);
  // For a Multi's part coming into use for the first time: the same time as
  // `from`, as if it had run beside it all along (audio thread).
  void takeClock(const Engine& from);
  // The shared effects bus (API.md §5b), audio thread, before process: what
  // the synth's contexts report, and process with `sends` (two channels of
  // `frames`) also writes the part's send there: the synth's ctx.send(), or
  // its output, through the same master and pan. Zeros when !bus.shared.
  void setBus(const BusInfo& bus);
  // For a Multi's master tuning (API.md §5b), audio thread, before process:
  // cents added to every voice's pitch (VoiceContext::pitch, pitchHz). 0 by default.
  void setTuneOffset(float cents);
  // For a Multi's scale (API.md §5b), audio thread, before process: a part
  // without a scale of its own is tuned to it and counts its Interval and
  // scale steps in it; with `lock` its keys stay in it too. nullptr (the
  // default) is none. The scale must stay valid until the next call.
  void setMultiScale(const Scale* scale, int root, bool lock);
  // The A/B bypass (API.md §8): every effect off while listening. Any thread;
  // in effect from the next block. Not a parameter: not saved, not undone.
  void setFxBypass(bool on);
  bool fxBypass() const;
  // The metronome (API.md §7): clicks on the beat while the transport plays,
  // into this engine's output. Any thread; not saved with the patch. Off by
  // default; a Multi's parts leave it off (the Multi has its own).
  void setMetronome(const MetronomeSettings& settings);
  MetronomeSettings metronome() const;
  // The click apart from the sound, for an adapter that records the output
  // (API.md §7): process() then writes it to these (its `frames` long, zeros
  // when there's no click) instead of mixing it in. Call between process()
  // calls; nullptr, the default, mixes it in ahead of the safety limiter.
  void setClickOutput(float* left, float* right);
  void process(float* const* outs, int numOutputs, int frames,
               const MidiEvent* events, int numEvents, const HostTransport& transport,
               float* const* sends);

  Json savePatch() const;
  LoadResult loadPatch(const Json& patch);
  PatchMeta& patchMeta();

  // Custom state access for UIs: by id, as JSON.
  Json customState(const std::string& id) const;
  bool setCustomState(const std::string& id, const Json& value);
  std::vector<std::string> customIds() const;

  // Modulation, for UIs. Sources in matrix order; the matrix and shapes as
  // their patch JSON ("mod" / "shapes").
  std::vector<ModSourceDesc> modSources() const;
  int modSlots() const;
  int lfoCount() const;
  int shapeCount() const;
  Json modMatrix() const;
  std::vector<std::string> setModMatrix(const Json& routes);  // returns warnings
  Json shapes() const;
  std::vector<std::string> setShapes(const Json& shapes);
  // Latest values from the audio thread: one per source, one per parameter
  // (NaN when not modulated), and (phase or -1, value) per shape. Values are
  // for the most recently started voice, or global when none is sounding.
  void readModMeters(float* sources, float* params, float* shapes) const;
  // How far each of the sequencer's lanes (or the arpeggiator's one phrase)
  // has played, in steps since it began
  // (fractional; -1: not playing), the most recently started first. For the
  // page's playheads. seqLaneCount() values; none without features.arp.
  int seqLaneCount() const;
  void readSeqPositions(float* steps) const;
  // The key each of those lanes plays from; and the sequence's notes now down,
  // in no order, with how many semitones Pitch offset moves each. -1: none.
  // seqLaneCount() values each.
  void readSeqNotes(float* keys, float* notes, float* bends) const;

  // Recording automation (API.md §4b). The calls are for one
  // thread, the page's; takeAutomationMove's moves are for the page too.
  // Arms one curve (layer 0: none). From then on, with a sequence playing, the
  // bend and mod wheels move that curve instead of the sound.
  void armAutomation(const AutomationArm& arm);
  // Its control, moved by hand to v (in the curve's units); and let go of.
  void touchAutomation(float v);
  void releaseAutomation();
  // The take that ended is in the curve now (until this, or 0.6 s, its last
  // value holds).
  void automationWritten();
  bool takeAutomationMove(AutomationMove& out);

  // Messages (API.md §9b). Ids in declaration order; index -1 if unknown.
  const std::vector<std::string>& messageIds() const;
  int messageIndex(const std::string& id) const;
  // From the page: one producer thread (the UI or message thread). Delivered
  // at the start of the next block. False if the queue is full.
  bool sendMessage(int index, const float* values, int count);
  // To the page: one consumer thread. False when there are none waiting.
  bool takeMessage(Message& out);

  // Parameters the audio thread moved (MIDI controllers, ctx.setParam), for
  // adapters to tell the host and the page. One consumer thread.
  bool takeParamChange(int& index);

  // The tempo saved in the current patch (features.tempoInPatch). False when
  // the patch has none.
  bool patchTempo(double& bpm, int& num, int& den) const;
  void setPatchTempo(double bpm, int num, int den);

  EngineStats takeStats();
  const Transport& transport() const;

  // Diagnostics (API.md §10a), any thread, not the audio thread (it builds
  // JSON): the last events this engine was given, with their times before
  // now, and counts of note-ons, note-offs and the ones that can't be right
  // (a held key pressed again, the same press twice, a note-off with no held
  // note). For a report when something goes wrong.
  Json diagnostics() const;

 private:
  std::unique_ptr<detail::Core> core_;
};

// A zone as synth.json's "defaultZone" or a preset's "zone" gives it (API.md
// §5b): "key" [lo, hi] (0…127) required; "vel", "keyFade", "velFade" optional.
// False, with the reason, when it isn't one.
bool validZone(const Json& zone, std::string& why);

// Provided by the build (SK_SYNTH + embedded synth.json/presets).
struct EmbeddedPreset {
  const char* path;
  const char* json;
};
const char* embeddedSynthJson();
const EmbeddedPreset* embeddedPresets(int& count);
const EmbeddedPreset* embeddedMultis(int& count);   // multis/*.json (API.md §5b)
std::unique_ptr<Engine> makeEngine();  // createSynth + synth.json

// The arpeggiator's pattern generator (API.md §4b), for pages: settings
// { steps, density, range, leaps, repetition, ties, chords, seed } in, one
// pattern { steps, notes } (the "sk.arp" format) out.
Json arpGeneratePattern(const Json& settings);

}  // namespace sk

std::unique_ptr<::sk::Synth> sk_createSynth();
