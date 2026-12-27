#pragma once

// A Multi (API.md §5b): several parts, each a whole Engine running one patch of
// the synth, played through a set of zones that decide which keys, velocities
// and MIDI channels reach which part. Splits, layers and velocity layers are
// all zones; so is a channel-per-part multitimbral setup.

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "engine.h"
#include "synthkit/dsp/eq.h"
#include "synthkit/scale.h"

namespace sk {

constexpr int kMaxParts = 8;
constexpr int kMaxZones = 64;
constexpr int kMaxLinks = 64;   // synth.json's "links" (API.md §5b, Linked controls)
// The bus's wet gain at level 0 dB: a clear room (about 10 dB under the dry
// sound for sustained notes at full send), with headroom up to +6 dB.
constexpr float kBusWet = 0.25f;

// Which of the keys held in a zone's ranges it plays (API.md §5b, By note):
// every one; only the highest or the lowest; or the rest, those no Highest or
// Lowest zone is playing.
enum class ZoneNotes : uint8_t { All = 0, Highest, Lowest, Rest };

// One rule: notes inside these ranges play `part`. Like an SFZ region or an
// Ableton rack zone: ranges are inclusive, and a note can match several zones
// (layers) or none.
struct Zone {
  int part = 0;                       // 0…parts-1
  int keyLo = 0, keyHi = 127;
  int velLo = 1, velHi = 127;         // 1…127
  // Crossfades, in notes / velocity steps, inside the range: the zone rises
  // from nearly silent at its low edge to full level `fadeIn` steps above it,
  // and the same down to the high edge. Two zones whose fades overlap
  // crossfade: fade a lower zone out by n over the n top notes of its range,
  // and the upper zone in by n starting at the same note.
  int keyFadeIn = 0, keyFadeOut = 0;
  int velFadeIn = 0, velFadeOut = 0;
  bool linearFade = false;            // false: equal power (the sum of squares stays 1)
  int channel = -1;                   // only this input MIDI channel (0…15); -1 = any
  int transpose = 0;                  // semitones, applied to the note the part plays
  float gainDb = 0;                   // on top of the fades (-120…+12)
  ZoneNotes notes = ZoneNotes::All;
  // Highest and Lowest: false, the zone follows the keys: it moves to a held
  // key when that becomes the highest (lowest). true, a note stays where it
  // started until its key is let go, and only a new key can take the zone.
  bool stay = false;
};

// A part's level, pan, transpose and scale are its patch's (master, sk.pan,
// sk.transpose, its scales: API.md §3, §4c), so they go with the patch.
// (The page keeps them when a voice is swapped for another preset: API.md §5b.)
struct PartSettings {
  bool mute = false, solo = false;
  float sendDb = 0;      // its send to the shared bus, post-fader (-120 = none … +6)
  bool ownFx = false;    // plays through its own effects only, never the bus
  // Linked controls this part doesn't follow (bit k: info().links.params[k]).
  uint64_t unlinked = 0;
};

// Linked controls (API.md §5b): one value for a control in every part that
// follows it. Off by default. While on, each control on the Linked bar
// (`active`) sets that parameter in every part in use whose `unlinked` bit
// for it is clear, whenever the link changes and after a part's patch loads
// (Multi::applyLinks). Bit k is info().links.params[k].
struct LinkSettings {
  bool on = false;
  uint64_t active = 0;                       // the controls on the Linked bar
  std::array<double, kMaxLinks> value{};     // each one's value, real units
};

// The multi's shared effects bus: one dsp::Reverb (API.md §8b) that every
// part sends to. Off by default, so a multi sounds as its parts do.
struct BusSettings {
  bool on = false;
  int space = 2;               // dsp::kReverbSpaces index (Hall)
  float levelDb = -6;          // the wet signal (-120 … +6; 0 dB = kBusWet)
  float decay = 1;             // × the space's RT60 (0.25 … 4)
  float size = 1;              // × its delays (0.5 … 2)
  float damping = 50;          // 0 … 100
  float predelayMs = 0;        // 0 … 200
  float lowCutHz = 20, highCutHz = 20000;
};

// The multi's EQ (dsp::Eq, API.md §8c): on the mix of every part and the
// bus, before the master's level and the limiter. Off by default.
struct MasterEqSettings {
  bool on = false;
  dsp::Eq::Settings eq;
};

// The multi as a whole, after its parts and the bus, before the limiter: one
// level, a balance and a tuning for every part on top of its own (sk.a4).
struct MasterSettings {
  float levelDb = 0;     // -120 (silent) … +12
  float pan = 0;         // balance, -1 (left only) … +1 (right only)
  float tuneCents = 0;   // -100 … +100, added to every part's pitch
  // The multi's scale (API.md §4c). A part whose own scale slot is empty is
  // tuned to it and counts its Interval and scale steps in it. `lock` also
  // keeps those parts' keys in it; off, a key outside it has its piano pitch.
  ScaleSetting scale;
  bool scaleLock = false;
};

// Counterpoint (sk.counter, API.md §4 *Counter*): a second line against the
// keys, chosen note by note. What it remembers of the line so far: the last
// key and the note played against it (-1: none yet), the note it played
// before that, how many 3rds or 6ths in a row moved in parallel, and its own
// last move.
struct CounterState {
  int melody = -1, counter = -1;
  int before = -1;
  int parallels = 0;
  int lastMove = 0;
};
// The counter-voices, numbered as sk.counter's choices (0 is Off): Above, a
// voice over the tune; Below, a bass under it; Melody, a tune over the keys
// played as a bass.
enum class CounterMode { Above = 1, Below = 2, Melody = 3 };
// The note to play against `melody` as that counter-voice (Above and Melody
// above it, Below below), in that scale and root (pianoScale(): any note), and the
// state moved on to it. `strong`: the key falls on a strong beat. Only
// consonances (3rds, 6ths, 5ths, octaves, 10ths, at most a 10th away) and
// never parallel 5ths or octaves; the rest is weighed (motion, leaps, the
// cadence, Below the bass's harmony, Melody the shape of a tune) with weights
// tuned against Bach's chorales. The same state and keys always give the
// same notes.
int counterStep(int melody, CounterMode mode, const Scale& scale, int root, CounterState& state, bool strong = false);
// The same, by side: +1 is Above, -1 Below.
int counterStep(int melody, int side, const Scale& scale, int root, CounterState& state, bool strong = false);

// Everything about a multi except the patches themselves.
struct MultiLayout {
  int parts = 1;                      // parts in use, 1…maxParts (the rest are idle)
  std::array<PartSettings, kMaxParts> part{};
  std::vector<Zone> zones;            // at most kMaxZones
  BusSettings bus;
  MasterEqSettings eq;
  MasterSettings master;
  LinkSettings links;
  // How long Highest, Lowest and Rest zones wait after a key for the rest of
  // its chord before deciding who plays what (0 … 50 ms). 0: at once, and
  // notes move as the chord arrives.
  float chordWaitMs = 0;
};

// What a part playing in the bus is told about it (GlobalContext::bus()).
BusInfo busInfo(const BusSettings& bus, const PartSettings& part);

class Multi {
 public:
  using EngineFactory = std::function<std::unique_ptr<Engine>()>;
  // Finds a preset by key ("pads/warm"); false if there is none.
  using PresetResolver = std::function<bool(const std::string& key, Json& patch)>;

  // Makes `maxParts` engines of one synth. Needs info().features.multi.
  explicit Multi(const EngineFactory& make, int maxParts = kMaxParts);
  ~Multi();
  Multi(const Multi&) = delete;
  Multi& operator=(const Multi&) = delete;

  const SynthInfo& info() const;
  int maxParts() const;
  Engine& part(int index);                // 0…maxParts-1, for patches, params and state
  const Engine& part(int index) const;

  void prepare(double sampleRate, int maxBlock);
  void releaseResources();

  // Events must be sorted by sample offset. outs: 1 (mono) or 2 channels.
  void process(float* const* outs, int numOutputs, int frames,
               const MidiEvent* events, int numEvents, const HostTransport& transport);

  void allNotesOff();  // thread-safe request, handled at the next block
  void panic();
  // The A/B bypass (API.md §8): every part's effects and the shared Room
  // off, so the whole sound is dry. Any thread; not saved.
  void setFxBypass(bool on);
  bool fxBypass() const;
  // The metronome (API.md §7), one for the whole multi, into its output.
  // Any thread; not saved with the multi. Off by default.
  void setMetronome(const MetronomeSettings& settings);
  MetronomeSettings metronome() const;
  // The click apart from the sound, for an adapter that records the output
  // (API.md §7): process() then writes it to these (its `frames` long, zeros
  // when there's no click) instead of mixing it in. Call between process()
  // calls; nullptr, the default, mixes it in ahead of the safety limiter.
  void setClickOutput(float* left, float* right);

  // The layout. Safe to change while playing: the audio thread picks the new
  // one up at the next block. A note keeps going to the parts it started on
  // until it's released, whatever the zones say now. One control thread.
  // Returns warnings for what had to be corrected.
  std::vector<std::string> setLayout(const MultiLayout& layout);
  const MultiLayout& layout() const;

  // Linked controls (API.md §5b): how many the synth has (synth.json
  // "links"), and the k-th one's index in a part's ParamStore.
  int linkCount() const;
  int linkParam(int k) const;
  // Sets part's linked controls to their shared values: call after loading a
  // patch into a part (Engine::loadPatch) while linking may be on. load()
  // and setLayout() do this themselves. Returns whether anything changed.
  bool applyLinks(int part);

  // Presets named in a multi's parts ("preset": "pads/warm") come from here.
  void setPresetResolver(PresetResolver r);

  // Just the layout as JSON, `{"parts":[{mute, solo}…], "zones":[…], "ui":{…}}`
  // in the form save() uses, for a page or plugin that edits it. setLayoutJson
  // is setLayout() from that form; fields left out take their defaults, and a
  // missing "zones" is one zone per part (every part plays every key). "ui" is
  // the page's own state for this multi (any object, kept as it is; left out,
  // the current one stays).
  Json layoutJson() const;
  std::vector<std::string> setLayoutJson(const Json& layout);

  // The multi as JSON ("format": "sk.multi"): the layout and every part's
  // patch (as the part is right now). Loading sets all the patches and the
  // layout; parts the multi doesn't use go back to the synth's default.
  Json save(const std::string& name = std::string()) const;
  LoadResult load(const Json& multi);

  // Largest figures since the last call, summed voices.
  EngineStats takeStats();
  // The loudest sample (linear, 1 = 0 dBFS) of each part's output since the
  // last call, after its mute and solo, before the master and the limiter:
  // for a page's per-part meters. Fills `count` values (parts past the ones
  // in use read 0); any thread but the audio thread.
  void takePartPeaks(float* peaks, int count);

  // Which parts are playing each key that's down (bit p: part p), by the key
  // played, all channels together: for a page's keyboard. Fills 128 values; 0
  // for a key that's up, plays nothing or is a keyswitch. As of the last
  // block; any thread.
  void keyParts(uint8_t* out) const;

  // Diagnostics (API.md §10a), any thread but the audio thread:
  // {"router": {represses, doubled, events}, "parts": [{"part": i,
  // …Engine::diagnostics()}]} for the parts in use. The router deals with a
  // key pressed again while held before the parts see it (they get its
  // note-off, then the note-on), so its findings are here.
  Json diagnostics() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// From the build, like makeEngine(): a Multi of the embedded synth, whose
// factory presets can be named in a multi's parts. Needs features.multi.
std::unique_ptr<Multi> makeMulti();

// The zone fade: how loud a note is, 0…1, at `pos` in a range [lo, hi] whose
// edges fade in over `in` and out over `out` steps. Public so a page's zone
// editor can draw the same curve.
float zoneFade(int pos, int lo, int hi, int in, int out, bool linear);

}  // namespace sk
