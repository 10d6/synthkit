// Internal: the kit's step sequencer (API.md §4b, arp.on = Sequencer). Owned
// by the engine core; not part of the public API.
//
// Each key plays as usual and also starts its own copy of a drawn pattern
// whose rows are intervals from that key: semitones, or scale steps when a
// scale is set. Every key has its own lane: its own step clock and its own
// phrase envelope, which keeps the sequence playing through its release
// after the key is let go. The lanes run sample by sample like the
// arpeggiator, so the result doesn't depend on the block size.
#pragma once

#include <array>
#include <vector>

#include "arp.h"
#include "synthkit/scale.h"

#include "take.h"

namespace sk::detail {

class Seq {
 public:
  static constexpr int kLanes = 16;
  static constexpr int kMaxOffs = 256;

  void setBank(const CustomSlot<ArpBank>* bank) { bank_ = bank; }
  void prepare(double sampleRate, int maxBlock);
  void reset();
  void requestAllOff() { allOff_ = true; }
  // The scale its rows count in (arp.rows), valid until process() returns.
  void setScale(const Scale* s, int root, double depth = 1) { scale_ = s; root_ = root; depth_ = depth; }

  // Automation (API.md §4b). A voice remembers which lane it belongs to and
  // where along the curves it is. While that lane plays, it reads the lane's
  // position; once the lane has ended or gone to another key, the voice's tail
  // carries on by itself.
  struct AutoVoice {
    int lane = -1;            // -1: no automation
    uint64_t serial = 0;
    double pos = 0;           // now, in steps since the lane began
    double start = 0, held = 0;   // at its note-on; and the last while it was held
    int pattern = 0, heldPattern = 0;
    // The curve being recorded, as the voice last had it while held, and as it
    // started (layer -1: it wasn't).
    int heldLayer = -1, startLayer = -1;
    float heldValue = 0, startValue = 0;
  };
  // All for sample `sample` of the block just processed.
  AutoVoice autoStart(int lane, int sample) const;
  int laneOf(int key, int channel) const;   // the lane this key started, or -1
  void autoAdvance(AutoVoice& v, int sample, int len, bool held) const;
  void autoVoice(const AutoVoice& v, bool isKey, int note, AutoValues& out) const;
  // For what all voices share (effects, a Global LFO's rate): the newest lane.
  void autoGlobal(int sample, int len, const ParamStore& store, AutoValues& out);
  // Each lane's position in steps, newest first; -1 for the rest, and
  // its key. For the page.
  void autoPositions(float* out, float* keys, int n) const;

  // Recording a curve (take.h). At the start of a block, once process() is done:
  // what the page asked. Then for each stretch of it, in order.
  AutoTake take;
  void takeCommands();
  bool takeWheel(const MidiEvent& e, int sample);   // true: it moved the curve, so the sound doesn't get it
  bool takesWheels() const { return take.arm.layer > 0 && takeLane() >= 0; }
  void takeAdvance(int sample, int len);

  void process(const ArpParams& P, const MidiEvent* in, int nIn, MidiEvent* out, int& outCount, int outCap, int& dropped,
               const float* vals, Beats blockStart, double spb, int frames, const Transport& t, bool jumped);

  // A lane's phrase envelope for this block, one value per sample.
  const float* phrase(int lane) const { return phraseBuf_.data() + static_cast<std::size_t>(std::clamp(lane, 0, kLanes - 1)) * maxBlock_; }
  // For the mod sources: the most recently started lane.
  float phraseAt(int sample) const { return latest_ >= 0 ? phrase(latest_)[std::clamp(sample, 0, maxBlock_ - 1)] : 0.f; }
  float stepPosAt(int sample) const;

 private:
  struct Lane {
    bool used = false;
    bool gate = false;          // key held (or latched)
    int key = 0, channel = 0;
    float vel = 0;
    float gain = 1;             // the key's MidiEvent::gain, carried to its notes
    dsp::Adsr env;
    Beats gridBeat = 0, stepBeat = 0;
    long step = 0;
    uint64_t serial = 0;
    dsp::Rng rng{1};
    ArpPattern evolved{};
    int evolvedFrom = -1;
    uint32_t evolvedGen = 0;
    // The pattern its last step came from, and until which sample of this
    // block it was another one.
    int pattern = 0, patternWas = 0, patternAt = 0;
    int startAt = 0;            // the sample of this block it started at (0: before it)
  };
  struct Off { Beats beat = 0; int note = 0; int channel = 0; int lane = 0; };

  double lanePos(const Lane& l, int sample) const;
  int lanePattern(const Lane& l, int sample) const { return sample < l.patternAt ? l.patternWas : l.pattern; }
  int patternNow() const { return std::clamp(choice(P_->pattern) - 1, 0, kArpPatterns - 1); }
  float autoValue(const ArpBank& b, int layer, int pattern, double pos, int note) const;
  float autoOffset(const AutoLayer& l, float v, int note) const;   // a curve's value as the matrix takes it
  bool recording(int layer) const { return take.layer == layer && take.live(); }
  int takeLane() const;             // the key a take follows: the newest one held
  void takeMove(float v, int sample);
  void takeEnd(double at);
  void takeFollow(int sample);      // where along the pattern it is now
  void takeTell(AutomationMove::Kind kind, double at);
  int choice(int i) const { return i >= 0 ? static_cast<int>(std::lround(vals_[i])) : 0; }
  float get(int i) const { return i >= 0 ? vals_[i] : 0.f; }
  double stepLen() const { return arpRateBeats(choice(P_->rate)); }
  int sampleOf(Beats b) const;
  void emit(MidiEvent e, int sample);
  void flushOffs(int sample, bool all, int lane = -1);
  void advanceEnvs(int to);
  void handle(const MidiEvent& e);
  void startLane(int li, const MidiEvent& e, Beats keyBeat);
  void releaseKey(int note);
  void unlatch();
  void clearAll(bool hard);
  void step(int li, int sample);
  int heldKeys() const;

  const ArpParams* P_ = nullptr;
  const Scale* scale_ = &pianoScale();
  int root_ = 0;
  double depth_ = 1;
  const CustomSlot<ArpBank>* bank_ = nullptr;
  double sr_ = 48000;
  int maxBlock_ = 1;
  std::vector<float> phraseBuf_;   // kLanes × maxBlock

  // Per block.
  const float* vals_ = nullptr;     // parameter values this block (with global modulation)
  MidiEvent* out_ = nullptr;
  int* outCount_ = nullptr;
  int outCap_ = 0;
  int* dropped_ = nullptr;
  Beats blockStart_ = 0;
  double spb_ = 24000;
  int frames_ = 0;
  int envPos_ = 0;
  const Transport* t_ = nullptr;

  std::array<Lane, kLanes> lanes_{};
  std::array<Off, kMaxOffs> offs_{};
  int nOffs_ = 0;
  std::array<uint8_t, 128> down_{};
  std::array<bool, 128> sustained_{};
  bool pedal_ = false;
  bool wasOn_ = false, wasLatched_ = false, allOff_ = false;
  uint64_t serial_ = 0;
  int latest_ = -1;
  float stepPos_ = 0, stepPosStart_ = 0;
  static constexpr int kMaxStepMarks = 256;
  std::array<std::pair<int, float>, kMaxStepMarks> stepMarks_{};
  int nStepMarks_ = 0;
  // Global automation glides over a few milliseconds when another key takes
  // over, and back to the knob when the last one ends.
  AutoVoice gauto_;
  int gnote_ = 60;
  bool glive_ = false;
  std::array<float, kAutoLayers> gv_{}, gw_{};
};

}  // namespace sk::detail
