#include "seq.h"

#include <algorithm>
#include <cmath>

namespace sk::detail {

namespace {
constexpr double kGraceSeconds = 0.04;   // as the arpeggiator: a key this late for a grid step plays at once
}

void Seq::prepare(double sampleRate, int maxBlock) {
  sr_ = sampleRate;
  maxBlock_ = std::max(maxBlock, 1);
  phraseBuf_.assign(static_cast<std::size_t>(kLanes) * static_cast<std::size_t>(maxBlock_), 0.f);
  for (auto& l : lanes_) l.env.prepare(static_cast<float>(sr_));
  reset();
}

void Seq::reset() {
  for (auto& l : lanes_) { l.used = l.gate = false; l.env.reset(); l.evolvedFrom = -1; }
  nOffs_ = 0;
  down_.fill(0);
  sustained_.fill(false);
  pedal_ = allOff_ = wasLatched_ = false;
  latest_ = -1;
  stepPos_ = 0;
  gauto_ = AutoVoice{};
  glive_ = false;
  gv_.fill(0);
  gw_.fill(0);
  if (take.on) takeEnd(take.pos);
  take.wait = 0;
}

float Seq::stepPosAt(int sample) const {
  float v = stepPosStart_;
  for (int i = 0; i < nStepMarks_ && stepMarks_[static_cast<std::size_t>(i)].first <= sample; ++i) v = stepMarks_[static_cast<std::size_t>(i)].second;
  return v;
}

int Seq::sampleOf(Beats b) const {
  const double pos = std::floor((b - blockStart_) * spb_ + 1e-6);
  return pos < 0 ? 0 : pos >= frames_ ? frames_ : static_cast<int>(pos);
}

int Seq::heldKeys() const {
  int n = 0;
  for (int i = 0; i < 128; ++i) n += down_[static_cast<std::size_t>(i)] > 0 || sustained_[static_cast<std::size_t>(i)];
  return n;
}

void Seq::emit(MidiEvent e, int sample) {
  e.sample = std::clamp(sample, 0, frames_ - 1);
  e.beat = blockStart_ + e.sample / spb_;
  if (*outCount_ >= outCap_) { ++*dropped_; return; }
  out_[(*outCount_)++] = e;
}

void Seq::flushOffs(int sample, bool all, int lane) {
  int k = 0;
  for (int i = 0; i < nOffs_; ++i) {
    const Off& o = offs_[static_cast<std::size_t>(i)];
    const int s = sampleOf(o.beat);
    const bool mine = lane < 0 || o.lane == lane;
    if (mine && (all || s <= sample)) {
      MidiEvent e = NoteOff{o.note, o.channel};
      e.arp = true;
      e.arpLane = static_cast<int8_t>(o.lane);
      emit(e, all ? sample : s);
    } else {
      offs_[static_cast<std::size_t>(k++)] = o;
    }
  }
  nOffs_ = k;
}

void Seq::advanceEnvs(int to) {
  if (to <= envPos_) return;
  for (int li = 0; li < kLanes; ++li) {
    Lane& l = lanes_[static_cast<std::size_t>(li)];
    float* buf = phraseBuf_.data() + static_cast<std::size_t>(li) * static_cast<std::size_t>(maxBlock_);
    if (l.env.idle() && !l.gate) { std::fill(buf + envPos_, buf + to, 0.f); continue; }
    for (int i = envPos_; i < to; ++i) buf[i] = l.env.next();
  }
  envPos_ = to;
}

void Seq::clearAll(bool hard) {
  flushOffs(envPos_, true);
  for (auto& l : lanes_) {
    l.used = l.gate = false;
    l.env.gate(false);
    if (hard) l.env.reset();
  }
  down_.fill(0);
  sustained_.fill(false);
  pedal_ = false;   // all notes off lifts it, as it does for the voices
}

void Seq::process(const ArpParams& P, const MidiEvent* in, int nIn, MidiEvent* out, int& outCount, int outCap, int& dropped,
                  const float* vals, Beats blockStart, double spb, int frames, const Transport& t, bool jumped) {
  P_ = &P;
  vals_ = vals;
  out_ = out;
  outCount_ = &outCount;
  outCap_ = outCap;
  dropped_ = &dropped;
  blockStart_ = blockStart;
  spb_ = spb;
  frames_ = frames;
  t_ = &t;
  envPos_ = 0;
  stepPosStart_ = stepPos_;
  nStepMarks_ = 0;
  for (auto& l : lanes_) { l.patternWas = l.pattern; l.patternAt = l.startAt = 0; }
  for (auto& l : lanes_) l.env.set(get(P.pa), get(P.pd), get(P.ps), get(P.pr));

  if (allOff_) { allOff_ = false; clearAll(false); }
  const bool on = choice(P.on) == ArpTypeSeq;
  if (!on) {
    if (wasOn_) {
      // Turned off: sequences stop and fade with their envelopes; the keys
      // were already sounding as ordinary notes.
      flushOffs(0, true);
      for (auto& l : lanes_) { l.used = l.gate = false; l.env.gate(false); }
      down_.fill(0);
      sustained_.fill(false);
      wasOn_ = false;
    }
    // The pedal keeps being tracked while off, so that a pedal-up that happens now
    // isn't missed when this is turned back on (no later one would ever come).
    for (int i = 0; i < nIn; ++i) {
      if (in[i].isCC(64)) pedal_ = in[i].value >= 0.5f;
      else if (in[i].isCC(123) || in[i].isCC(120)) pedal_ = false;
      if (outCount >= outCap) { ++dropped; continue; }
      out[outCount++] = in[i];
    }
    advanceEnvs(frames);
    return;
  }
  wasOn_ = true;

  if (jumped) {
    flushOffs(0, true);
    const double len = stepLen();
    for (auto& l : lanes_) {
      if (!l.used) continue;
      if (choice(P.seqSync) == ArpSyncGrid) {
        l.gridBeat = l.stepBeat = std::ceil((blockStart - 1e-9) / len) * len;
        l.step = std::lround(l.gridBeat / len);
      } else {
        l.gridBeat = l.stepBeat = blockStart;
      }
    }
  }

  const bool latched = get(P.latch) >= 0.5f;
  if (wasLatched_ && !latched) unlatch();
  wasLatched_ = latched;

  int ei = 0;
  for (;;) {
    const int nextEv = ei < nIn ? std::clamp(in[ei].sample, 0, frames - 1) : frames;
    int nextOff = frames;
    for (int i = 0; i < nOffs_; ++i) nextOff = std::min(nextOff, sampleOf(offs_[static_cast<std::size_t>(i)].beat));
    int nextStep = frames, lane = -1;
    for (int li = 0; li < kLanes; ++li) {
      const Lane& l = lanes_[static_cast<std::size_t>(li)];
      if (!l.used) continue;
      const int s = sampleOf(l.stepBeat);
      if (s < nextStep || (s == nextStep && lane >= 0 && l.serial < lanes_[static_cast<std::size_t>(lane)].serial)) { nextStep = s; lane = li; }
    }
    const int at = std::min({nextEv, nextOff, nextStep});
    if (at >= frames) break;
    advanceEnvs(at);
    // Same sample: note-offs, then keys, then steps; except that with
    // Crossfade a step goes before the note-offs, so a repeated pitch can
    // carry on instead of ending (its note-off moves later).
    const bool stepFirst = nextStep == at && choice(P.envMode) == ArpEnvCrossfade;
    if (nextOff == at && !stepFirst) { flushOffs(at, false); continue; }
    if (nextEv == at) { handle(in[ei++]); continue; }
    if (nextStep != at) { flushOffs(at, false); continue; }
    Lane& l = lanes_[static_cast<std::size_t>(lane)];
    if (!l.gate && l.env.idle()) { l.used = false; continue; }   // its release has finished
    step(lane, at);
  }
  advanceEnvs(frames);
  for (auto& l : lanes_)
    if (l.used && !l.gate && l.env.idle()) l.used = false;
}

void Seq::handle(const MidiEvent& e) {
  if (e.isNoteOn() && !e.arp) {
    emit(e, e.sample);   // the key itself plays as usual
    const int n = std::clamp(e.note, 0, 127);
    const bool latch = get(P_->latch) >= 0.5f;
    if (latch && heldKeys() == 0)   // a new phrase lets go of the latched sequences
      for (auto& l : lanes_) if (l.gate) { l.gate = false; l.env.gate(false); }
    // The key's lane: its own if it's still playing (a retrigger), else a
    // free one, else the oldest released, else the oldest.
    int li = -1;
    for (int i = 0; i < kLanes; ++i) if (lanes_[static_cast<std::size_t>(i)].used && lanes_[static_cast<std::size_t>(i)].key == n) li = i;
    if (li < 0) for (int i = 0; i < kLanes && li < 0; ++i) if (!lanes_[static_cast<std::size_t>(i)].used && lanes_[static_cast<std::size_t>(i)].env.idle()) li = i;
    if (li < 0) for (int i = 0; i < kLanes && li < 0; ++i) if (!lanes_[static_cast<std::size_t>(i)].used) li = i;
    auto oldest = [&](bool released) {
      int best = -1;
      for (int i = 0; i < kLanes; ++i) {
        const Lane& l = lanes_[static_cast<std::size_t>(i)];
        if (released && l.gate) continue;
        if (best < 0 || l.serial < lanes_[static_cast<std::size_t>(best)].serial) best = i;
      }
      return best;
    };
    if (li < 0) li = oldest(true);
    if (li < 0) li = oldest(false);
    const bool retrigger = lanes_[static_cast<std::size_t>(li)].used && lanes_[static_cast<std::size_t>(li)].key == n;
    if (!retrigger) {
      flushOffs(e.sample, true, li);   // a stolen lane's notes end
      lanes_[static_cast<std::size_t>(li)].env.reset();
    }
    startLane(li, e, blockStart_ + std::clamp(e.sample, 0, frames_ - 1) / spb_);
    if (down_[static_cast<std::size_t>(n)] < 255) ++down_[static_cast<std::size_t>(n)];
    sustained_[static_cast<std::size_t>(n)] = false;
    return;
  }
  if (e.isNoteOff() && !e.arp) {
    emit(e, e.sample);
    const int n = std::clamp(e.note, 0, 127);
    if (down_[static_cast<std::size_t>(n)] == 0) return;
    if (--down_[static_cast<std::size_t>(n)] == 0) {
      if (pedal_) sustained_[static_cast<std::size_t>(n)] = true;
      else releaseKey(n);
    }
    return;
  }
  if (e.isCC(64)) {
    const bool p = e.value >= 0.5f;
    if (pedal_ && !p) {
      pedal_ = false;
      for (int n = 0; n < 128; ++n)
        if (sustained_[static_cast<std::size_t>(n)]) { sustained_[static_cast<std::size_t>(n)] = false; releaseKey(n); }
    }
    pedal_ = p;
  } else if (e.isCC(123) || e.isCC(120)) {
    clearAll(e.isCC(120));
  }
  emit(e, e.sample);
}

void Seq::releaseKey(int note) {
  if (get(P_->latch) >= 0.5f) return;
  for (auto& l : lanes_)
    if (l.used && l.gate && l.key == note) { l.gate = false; l.env.gate(false); }
}

void Seq::unlatch() {
  // Latch turned off: the lanes only it was holding go; a key that's down, or
  // held by the pedal, keeps its own.
  for (auto& l : lanes_) {
    const auto n = static_cast<std::size_t>(l.key);
    if (l.used && l.gate && down_[n] == 0 && !sustained_[n]) { l.gate = false; l.env.gate(false); }
  }
}

void Seq::startLane(int li, const MidiEvent& e, Beats keyBeat) {
  Lane& l = lanes_[static_cast<std::size_t>(li)];
  l.used = true;
  l.gate = true;
  l.key = std::clamp(e.note, 0, 127);
  l.channel = e.channel;
  l.vel = e.vel;
  l.gain = e.gain;
  l.serial = ++serial_;
  l.rng.seed(dsp::hashSeed(serial_, 0x5E9u, static_cast<uint64_t>(l.key)));
  l.evolvedFrom = -1;
  l.pattern = l.patternWas = patternNow();
  l.patternAt = 0;
  l.startAt = std::clamp(e.sample, 0, frames_ - 1);
  l.env.gate(true);
  latest_ = li;
  const double len = stepLen();
  if (choice(P_->seqSync) == ArpSyncKey) {
    l.step = 0;
    l.gridBeat = l.stepBeat = keyBeat;
    if (get(P_->quantize) >= 0.5f) {
      // Quantize: the sequence locks to the nearest increment. Early, it
      // waits for it; late, step 1 plays at once and the steps after it
      // fall on the timeline counted from the increment (step() catches up).
      const double q = arpRateBeats(choice(P_->quantizeTo));
      const Beats anchor = std::round(keyBeat / q) * q;
      l.gridBeat = anchor;
      l.stepBeat = std::max(anchor, keyBeat);
    }
    return;
  }
  // Grid: join the song's grid where it is, so every key's sequence lines
  // up; a key just late for a grid step plays at once.
  const Beats g = std::ceil(keyBeat / len - 1e-9) * len;
  const Beats prev = g - len;
  if (keyBeat - prev <= t_->seconds(kGraceSeconds)) {
    l.gridBeat = prev;
    l.stepBeat = keyBeat;
  } else {
    l.gridBeat = g;
    const long gi = std::lround(g / len);
    l.stepBeat = g + ((gi & 1) ? get(P_->swing) / 100.0 * len / 3.0 : 0.0);
  }
  l.step = std::lround(l.gridBeat / len);
}

void Seq::step(int li, int sample) {
  Lane& l = lanes_[static_cast<std::size_t>(li)];
  const ArpParams& P = *P_;
  const double len = stepLen();
  const Beats at = l.stepBeat;

  const int pi = patternNow();
  if (l.pattern != pi) { l.patternWas = l.pattern; l.pattern = pi; l.patternAt = sample; }
  const ArpPattern* pat = bank_ ? &bank_->read().patterns[static_cast<std::size_t>(pi)] : nullptr;
  const int steps = pat ? std::clamp(pat->steps, 1, kArpMaxSteps) : 1;
  const int p = static_cast<int>(((l.step % steps) + steps) % steps);
  const float evolve = std::clamp(get(P.evolve) / 100.f, 0.f, 1.f);
  if (pat && evolve > 0) {
    if (l.evolvedFrom != pi || l.evolvedGen != bank_->generation()) {
      l.evolved = *pat;
      l.evolvedFrom = pi;
      l.evolvedGen = bank_->generation();
    } else if (p == 0 && l.step > 0) {
      arpEvolve(*pat, l.evolved, evolve, l.rng);
    }
    pat = &l.evolved;
  }

  if (pat) {
    const bool xf = choice(P.envMode) == ArpEnvCrossfade;
    const double gate = get(P.gate) / 100.0;
    const bool fixed = choice(P.velMode) == 1;
    const float fv = std::clamp(get(P.velFixed), 1.f, 127.f) / 127.f;
    const bool inScale = choice(P.rows) == 1;
    const Beats minLen = t_->seconds(0.003);
    for (int i = 0; i < std::min(pat->count, kArpMaxPatternNotes); ++i) {
      const ArpPatternNote& n = pat->notes[static_cast<std::size_t>(i)];
      if (n.step != p) continue;
      if (n.chance < 100 && l.rng.uniform() * 100.f >= static_cast<float>(n.chance)) continue;
      const int pitch = inScale ? scaleRow(l.key, n.row, *scale_, root_) : l.key + n.row;
      if (pitch < 0 || pitch > 127) continue;
      const Beats dur = std::max((std::max<int>(n.len, 1) - 1 + (xf ? 1.0 : gate)) * len, minLen);
      if (xf) {
        // The same pitch again: carry on rather than fade into itself.
        bool joined = false;
        for (int k = 0; k < nOffs_ && !joined; ++k) {
          Off& o = offs_[static_cast<std::size_t>(k)];
          if (o.lane == li && o.note == pitch && std::fabs(o.beat - at) < 1e-6) { o.beat = at + dur; joined = true; }
        }
        if (joined) continue;
      }
      MidiEvent on = NoteOn{pitch, std::clamp(n.vel / 127.f * (fixed ? fv : l.vel), 1.f / 127.f, 1.f), l.channel};
      on.arp = true;
      on.gain = l.gain;
      on.arpLane = static_cast<int8_t>(li);
      emit(on, sample);
      if (nOffs_ >= kMaxOffs) flushOffs(sample, true);   // never lose a note-off
      offs_[static_cast<std::size_t>(nOffs_++)] = Off{at + dur, pitch, l.channel, li};
    }
    if (li == latest_) {
      stepPos_ = static_cast<float>(p) / static_cast<float>(steps);
      if (nStepMarks_ < kMaxStepMarks) stepMarks_[static_cast<std::size_t>(nStepMarks_++)] = {sample, stepPos_};
    }
  }

  ++l.step;
  const double swing = get(P.swing) / 100.0 * len / 3.0;
  if (choice(P.seqSync) == ArpSyncKey) {
    l.gridBeat += len;
    // A quantized lane that started late skips the slots already gone,
    // staying on its timeline.
    while (l.gridBeat <= at + 1e-9) { l.gridBeat += len; ++l.step; }
    l.stepBeat = l.gridBeat + ((l.step & 1) ? swing : 0.0);
  } else {
    l.gridBeat = (std::floor(l.gridBeat / len + 1e-6) + 1.0) * len;
    const long gi = std::lround(l.gridBeat / len);
    l.stepBeat = l.gridBeat + ((gi & 1) ? swing : 0.0);
  }
  if (l.stepBeat <= at) l.stepBeat = at + len;
}

// ---------------------------------------------------------------- automation

double Seq::lanePos(const Lane& l, int sample) const {
  // The lane's steps lie on a straight line through its next one, before
  // swing. Events are placed on whole samples, up to one early: the extra
  // sample keeps a step's own note from reading the step before.
  const Beats beat = blockStart_ + (sample + 1.01) / spb_;
  return std::max(0.0, static_cast<double>(l.step) + (beat - l.gridBeat) / stepLen());
}

int Seq::laneOf(int key, int channel) const {
  int best = -1;
  for (int i = 0; i < kLanes; ++i) {
    const Lane& l = lanes_[static_cast<std::size_t>(i)];
    if (l.used && l.key == key && l.channel == channel && (best < 0 || l.serial > lanes_[static_cast<std::size_t>(best)].serial)) best = i;
  }
  return best;
}

Seq::AutoVoice Seq::autoStart(int lane, int sample) const {
  AutoVoice v;
  if (lane < 0 || lane >= kLanes || !P_) return v;
  const Lane& l = lanes_[static_cast<std::size_t>(lane)];
  v.lane = lane;
  v.serial = l.serial;
  v.pos = v.start = v.held = lanePos(l, sample);
  v.pattern = v.heldPattern = lanePattern(l, sample);
  if (take.live()) {
    v.heldLayer = v.startLayer = take.layer;
    v.heldValue = v.startValue = take.heard;
  }
  return v;
}

void Seq::autoAdvance(AutoVoice& v, int sample, int len, bool held) const {
  if (v.lane < 0 || !bank_ || !autoAny(bank_->read().autos)) return;
  const Lane& l = lanes_[static_cast<std::size_t>(v.lane)];
  if (l.used && l.serial == v.serial) {
    v.pos = lanePos(l, sample);
    v.pattern = lanePattern(l, sample);
  } else {
    v.pos += len / (spb_ * stepLen());
  }
  if (held) {
    v.held = v.pos;
    v.heldPattern = v.pattern;
    v.heldLayer = take.live() ? take.layer : -1;
    v.heldValue = take.heard;
  }
}

float Seq::autoValue(const ArpBank& b, int layer, int pattern, double pos, int note) const {
  const auto li = static_cast<std::size_t>(layer), pi = static_cast<std::size_t>(pattern);
  const AutoLayer& l = b.autos[li];
  const int len = l.len > 0 ? l.len : std::clamp(b.patterns[pi].steps, 1, kArpMaxSteps);
  const float v = b.curves[pi][li].eval(static_cast<float>(std::fmod(pos, len)), l.glide);
  return autoOffset(l, v, note);
}

float Seq::autoOffset(const AutoLayer& l, float v, int note) const {
  if (!l.pitch) return v;
  double st = v;
  if (l.snap == AutoSnap::Scale) {
    // Steps of the scale, from this note: between two of them, part of the way.
    const int key = std::clamp(note, 0, 127);
    const double from = scalePitch(*scale_, root_, key, depth_);
    auto at = [&](int k) { return k == 0 ? 0.0 : scalePitch(*scale_, root_, scaleRow(key, k, *scale_, root_), depth_) - from; };
    const double lo = std::floor(v + 1e-4), f = std::max(0.0, v - lo);
    st = at(static_cast<int>(lo));
    if (f > 1e-4) st += (at(static_cast<int>(lo) + 1) - st) * f;
  }
  return static_cast<float>(st / 24.0);   // sk.pitch runs -12…12
}

void Seq::autoVoice(const AutoVoice& v, bool isKey, int note, AutoValues& out) const {
  out.n = 0;
  out.src.fill(0.f);
  if (v.lane < 0 || !bank_ || !autoAny(bank_->read().autos)) return;
  if (isKey && choice(P_->on) != ArpTypeSeq) return;   // turned off: a held key goes back to its knobs
  const ArpBank& b = bank_->read();
  for (int i = 0; i < kAutoLayers; ++i) {
    const auto k = static_cast<std::size_t>(i);
    const AutoLayer& l = b.autos[k];
    const bool tail = l.follow == AutoFollow::Tail, byHand = tail ? recording(i) : (l.follow == AutoFollow::Held ? v.heldLayer : v.startLayer) == i;
    if (!(l.active() || (byHand && l.used)) || (isKey && !l.keys)) continue;
    const int pattern = tail ? v.pattern : v.heldPattern;
    if (!byHand && b.curves[static_cast<std::size_t>(pattern)][k].pts.empty()) continue;
    const float y = byHand ? autoOffset(l, tail ? take.heard : l.follow == AutoFollow::Held ? v.heldValue : v.startValue, note)
                           : autoValue(b, i, pattern, tail ? v.pos : l.follow == AutoFollow::Held ? v.held : v.start, note);
    if (l.param >= 0) out.items[static_cast<std::size_t>(out.n++)] = {l.param, l.set, l.pitch && l.set ? 0.5f + y : y, 1.f};
    else out.src[k] = y;
  }
}

void Seq::autoGlobal(int sample, int len, const ParamStore& store, AutoValues& out) {
  out.n = 0;
  out.src.fill(0.f);
  if (!bank_ || !P_) return;
  if (!autoAny(bank_->read().autos)) { glive_ = false; gw_.fill(0); return; }
  bool lane = false;
  if (latest_ >= 0 && choice(P_->on) == ArpTypeSeq) {
    const Lane& l = lanes_[static_cast<std::size_t>(latest_)];
    if (l.startAt > sample) {   // it starts later in this block: until then, carry on as before
      lane = glive_;
      autoAdvance(gauto_, sample, len, false);
    } else if (l.gate || phrase(latest_)[std::clamp(sample, 0, maxBlock_ - 1)] > 0) {
      lane = true;
      gauto_ = autoStart(latest_, sample);
      gnote_ = l.key;
    }
  }
  glive_ = lane;
  const ArpBank& b = bank_->read();
  const float slew = 1.f - static_cast<float>(std::exp(-len / (0.008 * sr_)));
  for (int i = 0; i < kAutoLayers; ++i) {
    const auto k = static_cast<std::size_t>(i);
    const AutoLayer& l = b.autos[k];
    const bool byHand = l.used && recording(i), on = lane && (byHand || (l.active() && !b.curves[static_cast<std::size_t>(gauto_.pattern)][k].pts.empty()));
    // A parameter in whole steps can't glide without playing what's between.
    const bool jump = l.param >= 0 && store.spec(l.param).step > 0;
    if (on) {
      const float y = byHand ? autoOffset(l, take.heard, gnote_) : autoValue(b, i, gauto_.pattern, gauto_.pos, gnote_);
      gv_[k] = jump || gw_[k] < 1e-3f ? y : gv_[k] + (y - gv_[k]) * slew;
    }
    gw_[k] = jump ? (on ? 1.f : 0.f) : gw_[k] + ((on ? 1.f : 0.f) - gw_[k]) * slew;
    if (gw_[k] < 1e-3f || !l.used) { if (!on) gw_[k] = 0; if (gw_[k] <= 0) continue; }
    if (l.param >= 0) out.items[static_cast<std::size_t>(out.n++)] = {l.param, l.set, l.pitch && l.set ? 0.5f + gv_[k] : gv_[k], gw_[k]};
    else if (l.target.empty()) out.src[k] = gv_[k] * gw_[k];
  }
}

// ----------------------------------------------------------------- recording it

int Seq::takeLane() const {
  if (!P_ || !vals_ || !bank_ || choice(P_->on) != ArpTypeSeq) return -1;
  int best = -1;
  for (int i = 0; i < kLanes; ++i) {
    const Lane& l = lanes_[static_cast<std::size_t>(i)];
    if (l.used && l.gate && (best < 0 || l.serial > lanes_[static_cast<std::size_t>(best)].serial)) best = i;
  }
  return best;
}

void Seq::takeTell(AutomationMove::Kind kind, double at) {
  AutomationMove m;
  m.kind = kind;
  m.layer = take.layer + 1;
  m.pattern = take.pattern;
  m.step = static_cast<float>(std::fmod(take.start, take.loop) + (at - take.start));
  m.value = take.value;
  take.out.push(m);
  take.told = 0;
}

void Seq::takeEnd(double at) {
  take.on = false;
  take.wait = 0.6;
  takeTell(AutomationMove::Kind::End, std::max(at, take.start));
}

void Seq::takeFollow(int sample) {
  const Lane& l = lanes_[static_cast<std::size_t>(take.lane)];
  if (l.used && l.gate && l.serial == take.serial) take.pos = std::max(take.pos, lanePos(l, sample));
}

void Seq::takeMove(float v, int sample) {
  if (take.arm.layer < 1 || take.arm.layer > kAutoLayers || !std::isfinite(v)) return;
  if (take.arm.step > 0) v = std::round(v / take.arm.step) * take.arm.step;
  if (take.on) {
    if (v == take.value) return;
    takeFollow(sample);
    take.value = v;
    take.moved = take.pos;
    take.still = 0;
    takeTell(AutomationMove::Kind::Move, take.pos);
    return;
  }
  const int li = takeLane();
  if (li < 0) return;
  const Lane& l = lanes_[static_cast<std::size_t>(li)];
  const ArpBank& b = bank_->read();
  const int layer = take.arm.layer - 1, pattern = lanePattern(l, sample);
  if (!b.autos[static_cast<std::size_t>(layer)].used) return;
  if (take.wait <= 0 || take.layer != layer) take.heard = v;   // (else from the last take's value)
  take.on = true;
  take.wait = 0;
  take.layer = layer;
  take.value = v;
  take.lane = li;
  take.serial = l.serial;
  take.pattern = pattern;
  const int own = b.autos[static_cast<std::size_t>(layer)].len;
  take.loop = own > 0 ? own : std::clamp(b.patterns[static_cast<std::size_t>(pattern)].steps, 1, kArpMaxSteps);
  take.start = take.pos = take.moved = lanePos(l, std::max(sample, l.startAt));
  take.still = 0;
  takeTell(AutomationMove::Kind::Start, take.start);
}

void Seq::takeCommands() {
  TakeCommand c;
  while (take.in.pop(c)) {
    switch (c.type) {
      case TakeCommand::Type::Arm:
        if (take.on && c.arm.layer != take.layer + 1) takeEnd(take.pos);
        take.arm = c.arm;
        break;
      case TakeCommand::Type::Touch: takeMove(c.value, 0); break;
      case TakeCommand::Type::LetGo: if (take.on) { takeFollow(0); takeEnd(take.pos); } break;
      case TakeCommand::Type::Written: take.wait = 0; break;
    }
  }
}

bool Seq::takeWheel(const MidiEvent& e, int sample) {
  const bool bend = e.type == MidiEvent::Type::PitchBend;
  if ((!bend && !e.isCC(1)) || !takesWheels()) return false;
  const AutomationArm& a = take.arm;
  if (!bend) { takeMove(a.modLow + (a.high - a.modLow) * std::clamp(e.value, 0.f, 1.f), sample); return true; }
  // Back at rest, the bend wheel has let go.
  if (std::fabs(e.value) < 1e-3f) { if (take.on) { takeFollow(sample); takeEnd(take.pos); } return true; }
  takeMove(a.mid + (e.value > 0 ? a.high - a.mid : a.mid - a.low) * std::clamp(e.value, -1.f, 1.f), sample);
  return true;
}

void Seq::takeAdvance(int sample, int len) {
  if (!take.live()) return;
  const double secs = len / sr_;
  // Values in steps are heard as steps; others glide over the jumps between MIDI's 128.
  if (take.arm.step > 0) take.heard = take.value;
  else take.heard += (take.value - take.heard) * (1.f - static_cast<float>(std::exp(-secs / 0.005)));
  if (!take.on) { take.wait = std::max(0.0, take.wait - secs); return; }
  const Lane& l = lanes_[static_cast<std::size_t>(take.lane)];
  // Its key was let go, or the pattern changed under it.
  if (choice(P_->on) != ArpTypeSeq || !l.used || !l.gate || l.serial != take.serial || lanePattern(l, sample) != take.pattern) { takeEnd(take.pos); return; }
  take.pos = std::max(take.pos, lanePos(l, sample));
  take.still += secs;
  take.told += secs;
  // Once round, a hand holding still would wipe out what it just did.
  if (take.still > 0.25 && take.pos >= take.start + take.loop) { takeEnd(std::max(take.start + take.loop, take.moved)); return; }
  if (take.told >= 0.02) takeTell(AutomationMove::Kind::Move, take.pos);
}

void Seq::autoPositions(float* out, float* keys, int n) const {
  std::fill(out, out + n, -1.f);
  std::fill(keys, keys + n, -1.f);
  if (!P_ || !vals_ || choice(P_->on) != ArpTypeSeq) return;
  uint64_t below = UINT64_MAX;
  for (int k = 0; k < n; ++k) {
    const Lane* best = nullptr;
    for (const Lane& l : lanes_)
      if (l.used && l.serial < below && (!best || l.serial > best->serial)) best = &l;
    if (!best) return;
    below = best->serial;
    out[k] = static_cast<float>(lanePos(*best, frames_));
    keys[k] = static_cast<float>(best->key);
  }
}

}  // namespace sk::detail
