#pragma once

#include <cmath>

namespace sk::dsp {

// One-pole smoothing towards a target. `ms` is the time to cover ~63%.
class Smoother {
 public:
  void prepare(float sampleRate, float ms) {
    sr_ = sampleRate;
    setTime(ms);
  }
  void setTime(float ms) { coef_ = ms <= 0 ? 0.f : std::exp(-1.f / (ms * 0.001f * sr_)); }
  void setTarget(float t) { target_ = t; }
  void reset(float v) { value_ = target_ = v; }
  float next() {
    value_ = target_ + (value_ - target_) * coef_;
    return value_;
  }
  // Advance n samples in one step (for control-rate use).
  float advance(int n) {
    value_ = target_ + (value_ - target_) * std::pow(coef_, static_cast<float>(n));
    if (std::fabs(value_ - target_) < 1e-7f) value_ = target_;
    return value_;
  }
  float value() const { return value_; }
  float target() const { return target_; }

 private:
  float sr_ = 48000, coef_ = 0, value_ = 0, target_ = 0;
};

// An effect's on/off (its power parameter, and the A/B bypass: API.md §8),
// without a click: a short linear fade of what the effect adds. Starts on.
//   fx.set(ctx.on(delayOn) && !ctx.fxBypassed());
//   if (fx.stopped()) clear the effect's memory (it's silent now)
//   if (fx.active()) run it, scaling its wet signal by fx.next() per sample
// At full on, next() is exactly 1, so an effect sounds as it did without one.
class FxSwitch {
 public:
  void prepare(float sampleRate, float fadeMs = 10) {
    step_ = fadeMs <= 0 ? 1.f : 1.f / (fadeMs * 0.001f * sampleRate);
    reset(true);
  }
  void reset(bool on) { on_ = on; gain_ = on ? 1.f : 0.f; stopped_ = false; }
  void set(bool on) { on_ = on; }
  bool on() const { return on_; }
  // Run the effect this block: on, or still fading out.
  bool active() const { return on_ || gain_ > 0; }
  float gain() const { return gain_; }
  float next() {
    if (on_) {
      if (gain_ < 1) gain_ = gain_ + step_ < 1 ? gain_ + step_ : 1.f;
    } else if (gain_ > 0) {
      gain_ -= step_;
      if (gain_ <= 0) { gain_ = 0; stopped_ = true; }
    }
    return gain_;
  }
  // Advance a whole block when the effect isn't run (off and silent: a no-op).
  void skip(int frames) { for (int i = 0; i < frames && active() && gain_ != (on_ ? 1.f : 0.f); ++i) next(); }
  // True once, the first time it's asked after a fade out ended: clear the effect's memory.
  bool stopped() {
    const bool s = stopped_;
    stopped_ = false;
    return s;
  }

 private:
  float step_ = 1, gain_ = 1;
  bool on_ = true, stopped_ = false;
};

}  // namespace sk::dsp
