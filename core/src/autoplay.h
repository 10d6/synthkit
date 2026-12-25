// Internal: plays the automation curves (API.md §4b). automation.h holds the
// curves; the sequencer and the arpeggiator say where each of their runs
// through a pattern is (a lane: one per key for the sequencer, one phrase for
// the arpeggiator). This works out what the curves do to each voice and to
// what all voices share, and records them from a hand on a control or a wheel
// (take.h).
#pragma once

#include <array>

#include "arp.h"
#include "seq.h"
#include "synthkit/scale.h"
#include "take.h"

namespace sk::detail {

class AutoPlay {
 public:
  // A voice remembers which lane it belongs to and where along the curves it
  // is. While that lane plays, it reads the lane's position; once the lane has
  // ended or gone to another key, the voice's tail carries on by itself.
  struct Voice {
    int lane = -1;            // -1: no automation
    int from = ArpTypeSeq;    // whose lane, and whose curves
    uint64_t serial = 0;
    double pos = 0;           // now, in steps since the lane began
    double start = 0, held = 0;   // at its note-on; and the last while it was held
    int pattern = 0, heldPattern = 0;
    // The curve being recorded, as the voice last had it while held, and as it
    // started (layer -1: it wasn't).
    int heldLayer = -1, startLayer = -1;
    float heldValue = 0, startValue = 0;
  };

  AutoPlay(const Arp& arp, const Seq& seq) : arp_(arp), seq_(seq) {}
  void setBanks(const CustomSlot<ArpBank>* arp, const CustomSlot<ArpBank>* seq) { arpBank_ = arp; seqBank_ = seq; }
  void prepare(double sampleRate) { sr_ = sampleRate; reset(); }
  void reset();
  // Each block, once the arpeggiator and the sequencer have run.
  void begin(const float* vals, double spb, int frames, const Scale* s, int root, double depth);

  // All for sample `sample` of that block.
  Voice start(int from, int lane, int sample) const;
  void advance(Voice& v, int sample, int len, bool held) const;
  void voice(const Voice& v, bool isKey, int note, AutoValues& out) const;
  // For what all voices share (effects, a Global LFO's rate): the newest lane.
  void global(int sample, int len, const ParamStore& store, AutoValues& out);
  // A curve stands in for this wheel, for some voice.
  bool movesWheel(AutoWheel w) const;
  // Each lane's position in steps, newest first, and its key; -1 for the rest.
  void positions(float* out, float* keys, int n) const;

  // Recording a curve (take.h). At the start of a block, after begin(): what
  // the page asked. Then for each stretch of it, in order.
  AutoTake take;
  void takeCommands();
  bool takeWheel(const MidiEvent& e, int sample);   // true: it moved the curve, so the sound doesn't get it
  bool takesWheels() const { return take.arm.layer > 0 && takeLane() >= 0; }
  void takeAdvance(int sample, int len);

 private:
  const CustomSlot<ArpBank>* bank(int from) const { return from == ArpTypeArp ? arpBank_ : from == ArpTypeSeq ? seqBank_ : nullptr; }
  bool lane(int from, int i, int sample, AutoLane& out) const { return from == ArpTypeArp ? i == 0 && arp_.lane(sample, out) : from == ArpTypeSeq && seq_.lane(i, sample, out); }
  int lanes(int from) const { return from == ArpTypeSeq ? Seq::kLanes : from == ArpTypeArp ? 1 : 0; }
  float value(const ArpBank& b, int layer, int pattern, double pos, int note) const;
  float offset(const AutoLayer& l, float v, int note) const;   // a curve's value as the matrix takes it
  bool recording(int from, int layer) const { return take.from == from && take.layer == layer && take.live(); }
  int takeLane() const;             // the lane a take follows: the newest one held
  void takeMove(float v, int sample);
  void takeEnd(double at);
  void takeFollow(int sample);      // where along the pattern it is now
  void takeTell(AutomationMove::Kind kind, double at);

  const Arp& arp_;
  const Seq& seq_;
  const CustomSlot<ArpBank>* arpBank_ = nullptr;
  const CustomSlot<ArpBank>* seqBank_ = nullptr;
  double sr_ = 48000;

  // Per block.
  int type_ = ArpTypeOff;           // arp.on
  double spb_ = 24000, stepLen_ = 0.25;
  int frames_ = 0;
  const Scale* scale_ = &pianoScale();
  int root_ = 0;
  double depth_ = 1;

  // Global automation glides over a few milliseconds when another lane takes
  // over, and back to the knob when the last one ends.
  Voice g_;
  int gnote_ = 60;
  bool glive_ = false;
  std::array<float, kAutoLayers> gv_{}, gw_{};
};

}  // namespace sk::detail
