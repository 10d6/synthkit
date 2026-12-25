#include "autoplay.h"

#include <algorithm>
#include <cmath>

namespace sk::detail {

void AutoPlay::reset() {
  g_ = Voice{};
  glive_ = false;
  gv_.fill(0);
  gw_.fill(0);
  if (take.on) takeEnd(take.pos);
  take.wait = 0;
}

void AutoPlay::begin(const float* vals, double spb, int frames, const Scale* s, int root, double depth) {
  const ArpParams& P = arp_.params();
  type_ = std::clamp(static_cast<int>(std::lround(vals[P.on])), 0, 2);
  stepLen_ = arpRateBeats(static_cast<int>(std::lround(vals[P.rate])));
  spb_ = spb;
  frames_ = frames;
  scale_ = s;
  root_ = root;
  depth_ = depth;
}

AutoPlay::Voice AutoPlay::start(int from, int li, int sample) const {
  Voice v;
  AutoLane l;
  if (li < 0 || li >= lanes(from) || !lane(from, li, sample, l)) return v;
  v.lane = li;
  v.from = from;
  v.serial = l.serial;
  v.pos = v.start = v.held = l.pos;
  v.pattern = v.heldPattern = l.pattern;
  if (take.live() && take.from == from) {
    v.heldLayer = v.startLayer = take.layer;
    v.heldValue = v.startValue = take.heard;
  }
  return v;
}

void AutoPlay::advance(Voice& v, int sample, int len, bool held) const {
  if (v.lane < 0 || !bank(v.from) || !autoAny(bank(v.from)->read().autos)) return;
  AutoLane l;
  if (lane(v.from, v.lane, sample, l) && l.used && l.serial == v.serial) {
    v.pos = l.pos;
    v.pattern = l.pattern;
  } else {
    v.pos += len / (spb_ * stepLen_);
  }
  if (held) {
    v.held = v.pos;
    v.heldPattern = v.pattern;
    v.heldLayer = take.live() && take.from == v.from ? take.layer : -1;
    v.heldValue = take.heard;
  }
}

float AutoPlay::value(const ArpBank& b, int layer, int pattern, double pos, int note) const {
  const auto li = static_cast<std::size_t>(layer), pi = static_cast<std::size_t>(pattern);
  const AutoLayer& l = b.autos[li];
  const int len = l.len > 0 ? l.len : std::clamp(b.patterns[pi].steps, 1, kArpMaxSteps);
  const float v = b.curves[pi][li].eval(static_cast<float>(std::fmod(pos, len)), l.glide);
  return offset(l, v, note);
}

float AutoPlay::offset(const AutoLayer& l, float v, int note) const {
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

void AutoPlay::voice(const Voice& v, bool isKey, int note, AutoValues& out) const {
  out.clear();
  if (v.lane < 0 || !bank(v.from) || !autoAny(bank(v.from)->read().autos)) return;
  if (isKey && type_ != ArpTypeSeq) return;   // turned off: a held key goes back to its knobs
  const ArpBank& b = bank(v.from)->read();
  for (int i = 0; i < kAutoLayers; ++i) {
    const auto k = static_cast<std::size_t>(i);
    const AutoLayer& l = b.autos[k];
    const bool tail = l.follow == AutoFollow::Tail, byHand = tail ? recording(v.from, i) : (l.follow == AutoFollow::Held ? v.heldLayer : v.startLayer) == i;
    if (!(l.active() || (byHand && l.used)) || (isKey && !l.keys)) continue;
    const int pattern = tail ? v.pattern : v.heldPattern;
    if (!byHand && b.curves[static_cast<std::size_t>(pattern)][k].pts.empty()) continue;
    const float y = byHand ? offset(l, tail ? take.heard : l.follow == AutoFollow::Held ? v.heldValue : v.startValue, note)
                           : value(b, i, pattern, tail ? v.pos : l.follow == AutoFollow::Held ? v.held : v.start, note);
    if (l.param >= 0) out.items[static_cast<std::size_t>(out.n++)] = {l.param, l.set, l.pitch && l.set ? 0.5f + y : y, 1.f};
    else if (l.wheel != AutoWheel::None) out.moveWheel(l.wheel, l.set, y, 1.f);
    else out.src[k] = y;
  }
}

bool AutoPlay::movesWheel(AutoWheel w) const {
  for (const auto* slot : {arpBank_, seqBank_})
    if (slot)
      for (const AutoLayer& l : slot->read().autos)
        if (l.used && l.wheel == w) return true;
  return false;
}

void AutoPlay::global(int sample, int len, const ParamStore& store, AutoValues& out) {
  out.clear();
  if (!bank(type_)) {   // turned off: nothing to follow, but what it moved glides back
    if (!glive_ && std::all_of(gw_.begin(), gw_.end(), [](float w) { return w <= 0; })) return;
  } else {
    if (type_ != g_.from) { gw_.fill(0); g_ = Voice{}; g_.from = type_; glive_ = false; }
    if (!autoAny(bank(type_)->read().autos)) { glive_ = false; gw_.fill(0); return; }
  }
  bool live = false;
  if (bank(type_)) {
    AutoLane l;
    const int newest = type_ == ArpTypeSeq ? seq_.latest() : 0;
    if (newest >= 0 && lane(type_, newest, sample, l)) {
      if (l.startAt > sample) {   // it starts later in this block: until then, carry on as before
        live = glive_;
        advance(g_, sample, len, false);
      } else if (l.sounding) {
        live = true;
        g_ = start(type_, newest, sample);
        gnote_ = l.key;
      }
    }
  }
  glive_ = live;
  if (!bank(g_.from)) return;
  const ArpBank& b = bank(g_.from)->read();
  const float slew = 1.f - static_cast<float>(std::exp(-len / (0.008 * sr_)));
  for (int i = 0; i < kAutoLayers; ++i) {
    const auto k = static_cast<std::size_t>(i);
    const AutoLayer& l = b.autos[k];
    const bool byHand = l.used && recording(g_.from, i), on = live && (byHand || (l.active() && !b.curves[static_cast<std::size_t>(g_.pattern)][k].pts.empty()));
    // A parameter in whole steps can't glide without playing what's between.
    const bool jump = l.param >= 0 && store.spec(l.param).step > 0;
    if (on) {
      const float y = byHand ? offset(l, take.heard, gnote_) : value(b, i, g_.pattern, g_.pos, gnote_);
      gv_[k] = jump || gw_[k] < 1e-3f ? y : gv_[k] + (y - gv_[k]) * slew;
    }
    gw_[k] = jump ? (on ? 1.f : 0.f) : gw_[k] + ((on ? 1.f : 0.f) - gw_[k]) * slew;
    if (gw_[k] < 1e-3f || !l.used) { if (!on) gw_[k] = 0; if (gw_[k] <= 0) continue; }
    if (l.param >= 0) out.items[static_cast<std::size_t>(out.n++)] = {l.param, l.set, l.pitch && l.set ? 0.5f + gv_[k] : gv_[k], gw_[k]};
    else if (l.wheel != AutoWheel::None) out.moveWheel(l.wheel, l.set, gv_[k], gw_[k]);
    else if (l.target.empty()) out.src[k] = gv_[k] * gw_[k];
  }
}

// ----------------------------------------------------------------- recording it

int AutoPlay::takeLane() const {
  int best = -1;
  uint64_t serial = 0;
  AutoLane l;
  for (int i = 0; i < lanes(type_); ++i)
    if (lane(type_, i, 0, l) && l.used && l.gate && (best < 0 || l.serial > serial)) { best = i; serial = l.serial; }
  return best;
}

void AutoPlay::takeTell(AutomationMove::Kind kind, double at) {
  AutomationMove m;
  m.kind = kind;
  m.layer = take.layer + 1;
  m.pattern = take.pattern;
  m.step = static_cast<float>(std::fmod(take.start, take.loop) + (at - take.start));
  m.value = take.value;
  take.out.push(m);
  take.told = 0;
}

void AutoPlay::takeEnd(double at) {
  take.on = false;
  take.wait = 0.6;
  takeTell(AutomationMove::Kind::End, std::max(at, take.start));
}

void AutoPlay::takeFollow(int sample) {
  AutoLane l;
  if (type_ == take.from && lane(take.from, take.lane, sample, l) && l.used && l.gate && l.serial == take.serial) take.pos = std::max(take.pos, l.pos);
}

void AutoPlay::takeMove(float v, int sample) {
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
  AutoLane l;
  lane(type_, li, sample, l);
  if (l.startAt > sample) lane(type_, li, l.startAt, l);
  const ArpBank& b = bank(type_)->read();
  const int layer = take.arm.layer - 1, pattern = l.pattern;
  if (!b.autos[static_cast<std::size_t>(layer)].used) return;
  if (take.wait <= 0 || take.layer != layer || take.from != type_) take.heard = v;   // (else from the last take's value)
  take.on = true;
  take.wait = 0;
  take.layer = layer;
  take.value = v;
  take.from = type_;
  take.lane = li;
  take.serial = l.serial;
  take.pattern = pattern;
  const int own = b.autos[static_cast<std::size_t>(layer)].len;
  take.loop = own > 0 ? own : std::clamp(b.patterns[static_cast<std::size_t>(pattern)].steps, 1, kArpMaxSteps);
  take.start = take.pos = take.moved = l.pos;
  take.still = 0;
  takeTell(AutomationMove::Kind::Start, take.start);
}

void AutoPlay::takeCommands() {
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

bool AutoPlay::takeWheel(const MidiEvent& e, int sample) {
  const bool bend = e.type == MidiEvent::Type::PitchBend;
  if ((!bend && !e.isCC(1)) || !takesWheels()) return false;
  const AutomationArm& a = take.arm;
  if (!bend) { takeMove(a.modLow + (a.high - a.modLow) * std::clamp(e.value, 0.f, 1.f), sample); return true; }
  // Back at rest, the bend wheel has let go.
  if (std::fabs(e.value) < 1e-3f) { if (take.on) { takeFollow(sample); takeEnd(take.pos); } return true; }
  takeMove(a.mid + (e.value > 0 ? a.high - a.mid : a.mid - a.low) * std::clamp(e.value, -1.f, 1.f), sample);
  return true;
}

void AutoPlay::takeAdvance(int sample, int len) {
  if (!take.live()) return;
  const double secs = len / sr_;
  // Values in steps are heard as steps; others glide over the jumps between MIDI's 128.
  if (take.arm.step > 0) take.heard = take.value;
  else take.heard += (take.value - take.heard) * (1.f - static_cast<float>(std::exp(-secs / 0.005)));
  if (!take.on) { take.wait = std::max(0.0, take.wait - secs); return; }
  AutoLane l;
  // Its key was let go, or the pattern changed under it.
  if (type_ != take.from || !lane(take.from, take.lane, sample, l) || !l.used || !l.gate || l.serial != take.serial || l.pattern != take.pattern) { takeEnd(take.pos); return; }
  take.pos = std::max(take.pos, l.pos);
  take.still += secs;
  take.told += secs;
  // Once round, a hand holding still would wipe out what it just did.
  if (take.still > 0.25 && take.pos >= take.start + take.loop) { takeEnd(std::max(take.start + take.loop, take.moved)); return; }
  if (take.told >= 0.02) takeTell(AutomationMove::Kind::Move, take.pos);
}

void AutoPlay::positions(float* out, float* keys, int n) const {
  std::fill(out, out + n, -1.f);
  std::fill(keys, keys + n, -1.f);
  uint64_t below = UINT64_MAX;
  for (int k = 0; k < n; ++k) {
    AutoLane best, l;
    bool any = false;
    for (int i = 0; i < lanes(type_); ++i)
      if (lane(type_, i, frames_, l) && l.used && l.serial < below && (!any || l.serial > best.serial)) { best = l; any = true; }
    if (!any) return;
    below = best.serial;
    out[k] = static_cast<float>(best.pos);
    keys[k] = static_cast<float>(best.key);
  }
}

}  // namespace sk::detail
