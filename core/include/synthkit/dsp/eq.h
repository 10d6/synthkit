#pragma once

// A stereo parametric EQ (API.md §8c): a high-pass and a low-pass (12, 24 or
// 48 dB per octave, Butterworth) and three bells. Every stage is a
// zero-delay-feedback state-variable filter (Simper's "SVF" form), which stays
// clean while its settings move, so the knobs can be turned (or modulated)
// while it plays. Settings glide to new values over about 20 ms.
//
// Off is at the ends: the high-pass at kEqLowCutOff Hz or below and the
// low-pass at kEqHighCutOff Hz or above aren't there at all, and a bell at
// 0 dB passes the sound exactly. So an Eq at its defaults changes nothing.

#include <cmath>

#include "synthkit/dsp/util.h"

namespace sk::dsp {

inline constexpr float kEqLowCutOff = 20.f;      // the high-pass at or below this: off
inline constexpr float kEqHighCutOff = 20000.f;  // the low-pass at or above this: off
inline constexpr int kEqBands = 3;
inline constexpr float kEqMaxGainDb = 18.f;

// Slopes, as `lowCutSlope` / `highCutSlope`: 0 = 12, 1 = 24, 2 = 48 dB/oct.
inline constexpr int kEqSlopes = 3;
inline const char* const kEqSlopeNames[kEqSlopes] = {"12 dB/oct", "24 dB/oct", "48 dB/oct"};

class Eq {
 public:
  struct Band {
    float freqHz = 1000;
    float gainDb = 0;     // -18 … +18; 0 is no change
    float q = 0.7f;       // 0.3 (wide) … 12 (narrow)
  };
  struct Settings {
    float lowCutHz = kEqLowCutOff;     // the high-pass (20 … 5000; 20 = off)
    int lowCutSlope = 1;
    float highCutHz = kEqHighCutOff;   // the low-pass (100 … 20000; 20000 = off)
    int highCutSlope = 1;
    Band band[kEqBands] = {{120.f, 0.f, 0.7f}, {1000.f, 0.f, 0.7f}, {6000.f, 0.f, 0.7f}};
  };

  void prepare(float sampleRate) {
    sr_ = sampleRate;
    // The settings glide one step per kStep samples, reaching ~63% in 20 ms.
    glide_ = 1.f - std::exp(-static_cast<float>(kStep) / (0.02f * sr_));
    started_ = false;
    reset();
  }
  // Silences the filters' memory (the settings stay).
  void reset() {
    for (auto& s : stages_) s.ic1[0] = s.ic1[1] = s.ic2[0] = s.ic2[1] = 0;
  }
  // The settings as they are now (gliding toward the last ones given).
  const Settings& current() const { return cur_; }

  // In place, stereo. Real-time safe.
  void process(const Settings& target, float* left, float* right, int frames) {
    if (!started_) { cur_ = sanitize(target); started_ = true; design(); }
    const Settings t = sanitize(target);
    for (int at = 0; at < frames; at += kStep) {
      if (step(t)) design();
      const int n = std::min(kStep, frames - at);
      for (int i = 0; i < n; ++i) {
        float l = left[at + i], r = right[at + i];
        for (int s = 0; s < count_; ++s) {
          l = run_[s]->run(0, l);
          r = run_[s]->run(1, r);
        }
        left[at + i] = l;
        right[at + i] = r;
      }
    }
  }

  // The EQ's response at `hz`, in dB, as it will be once settled: for tests,
  // and the same formula the page's EQ curve draws.
  static float responseDb(const Settings& in, float hz, float sampleRate) {
    const Settings s = sanitize(in);
    double re = 1, im = 0;   // the product of every stage's H(e^jw)
    auto mul = [&](double ar, double ai) { const double r = re * ar - im * ai; im = re * ai + im * ar; re = r; };
    auto stage = [&](int kind, float fc, float q, float gainDb) {
      double ar, ai;
      response(kind, fc, q, gainDb, hz, sampleRate, ar, ai);
      mul(ar, ai);
    };
    if (s.lowCutHz > kEqLowCutOff) for (int k = 0; k < kSlopeStages[s.lowCutSlope]; ++k) stage(kHigh, s.lowCutHz, kButterQ[s.lowCutSlope][k], 0);
    if (s.highCutHz < kEqHighCutOff) for (int k = 0; k < kSlopeStages[s.highCutSlope]; ++k) stage(kLow, s.highCutHz, kButterQ[s.highCutSlope][k], 0);
    for (const Band& b : s.band) stage(kBell, b.freqHz, b.q, b.gainDb);
    const double m = std::sqrt(re * re + im * im);
    return m > 1e-9 ? static_cast<float>(20.0 * std::log10(m)) : -180.f;
  }

  // Limits every setting to its range (non-finite values take the defaults).
  static Settings sanitize(const Settings& in) {
    Settings s;
    auto fin = [](float v, float d) { return std::isfinite(v) ? v : d; };
    s.lowCutHz = clamp(fin(in.lowCutHz, kEqLowCutOff), kEqLowCutOff, 5000.f);
    s.highCutHz = clamp(fin(in.highCutHz, kEqHighCutOff), 100.f, kEqHighCutOff);
    s.lowCutSlope = std::min(std::max(in.lowCutSlope, 0), kEqSlopes - 1);
    s.highCutSlope = std::min(std::max(in.highCutSlope, 0), kEqSlopes - 1);
    for (int b = 0; b < kEqBands; ++b) {
      s.band[b].freqHz = clamp(fin(in.band[b].freqHz, s.band[b].freqHz), 20.f, 20000.f);
      s.band[b].gainDb = clamp(fin(in.band[b].gainDb, 0.f), -kEqMaxGainDb, kEqMaxGainDb);
      s.band[b].q = clamp(fin(in.band[b].q, 0.7f), 0.3f, 12.f);
    }
    return s;
  }

 private:
  static constexpr int kStep = 16;
  static constexpr int kLow = 0, kHigh = 1, kBell = 2;
  static constexpr int kSlopeStages[kEqSlopes] = {1, 2, 4};
  static constexpr float kButterQ[kEqSlopes][4] = {
      {0.70710678f, 0, 0, 0}, {0.54119610f, 1.30656296f, 0, 0}, {0.50979558f, 0.60134489f, 0.89997622f, 2.56291545f}};
  static constexpr int kMaxStages = 4 + 4 + kEqBands;

  struct Stage {
    float a1 = 1, a2 = 0, a3 = 0, m0 = 1, m1 = 0, m2 = 0;
    float ic1[2] = {0, 0}, ic2[2] = {0, 0};
    float run(int c, float x) {
      const float v3 = x - ic2[c];
      const float v1 = a1 * ic1[c] + a2 * v3;
      const float v2 = ic2[c] + a2 * ic1[c] + a3 * v3;
      ic1[c] = flushDenormal(2.f * v1 - ic1[c]);
      ic2[c] = flushDenormal(2.f * v2 - ic2[c]);
      return m0 * x + m1 * v1 + m2 * v2;
    }
    void set(int kind, float fc, float q, float gainDb, float sr) {
      const float g = std::tan(kPi * clamp(fc, 10.f, sr * 0.49f) / sr);
      float k = 1.f / q;
      float A2 = 1;
      if (kind == kBell) { A2 = std::pow(10.f, gainDb / 20.f); k = 1.f / (q * std::sqrt(A2)); }
      a1 = 1.f / (1.f + g * (g + k));
      a2 = g * a1;
      a3 = g * a2;
      if (kind == kLow) { m0 = 0; m1 = 0; m2 = 1; }
      else if (kind == kHigh) { m0 = 1; m1 = -k; m2 = -1; }
      else { m0 = 1; m1 = k * (A2 - 1.f); m2 = 0; }
    }
  };

  // H(e^jw) of one stage: the analogue prototype at s = j·tan(πf/fs)/tan(πfc/fs).
  static void response(int kind, float fc, float q, float gainDb, float hz, float sr, double& re, double& im) {
    const double g = std::tan(static_cast<double>(kPi) * std::min(std::max(static_cast<double>(fc), 10.0), sr * 0.49) / sr);
    const double w = std::tan(static_cast<double>(kPi) * std::min(static_cast<double>(hz), sr * 0.4999) / sr) / g;
    double k = 1.0 / q, A2 = 1;
    if (kind == kBell) { A2 = std::pow(10.0, gainDb / 20.0); k = 1.0 / (q * std::sqrt(A2)); }
    // Denominator: 1 - w² + j·k·w.
    const double dr = 1 - w * w, di = k * w;
    double nr, ni;
    if (kind == kLow) { nr = 1; ni = 0; }
    else if (kind == kHigh) { nr = -w * w; ni = 0; }
    else { nr = 1 - w * w; ni = k * A2 * w; }
    const double d = dr * dr + di * di;
    re = (nr * dr + ni * di) / d;
    im = (ni * dr - nr * di) / d;
  }

  // Moves the current settings toward t; true if anything changed.
  bool step(const Settings& t) {
    bool moved = false;
    auto go = [&](float& c, float target, bool logScale) {
      if (c == target) return;
      moved = true;
      if (logScale) c = std::exp(std::log(c) + (std::log(target) - std::log(c)) * glide_);
      else c += (target - c) * glide_;
      if (std::fabs(c - target) <= (logScale ? target * 1e-4f : 1e-3f)) c = target;
    };
    go(cur_.lowCutHz, t.lowCutHz, true);
    go(cur_.highCutHz, t.highCutHz, true);
    if (cur_.lowCutSlope != t.lowCutSlope || cur_.highCutSlope != t.highCutSlope) {
      cur_.lowCutSlope = t.lowCutSlope;
      cur_.highCutSlope = t.highCutSlope;
      moved = true;
    }
    for (int b = 0; b < kEqBands; ++b) {
      go(cur_.band[b].freqHz, t.band[b].freqHz, true);
      go(cur_.band[b].gainDb, t.band[b].gainDb, false);
      go(cur_.band[b].q, t.band[b].q, true);
    }
    return moved;
  }

  // The stages for the current settings. A stage keeps its memory while its
  // settings move; one that comes or goes (a cut turned on or off, a slope
  // changed) starts or ends from its own state.
  void design() {
    int n = 0;
    bool used[kMaxStages] = {};
    auto add = [&](int kind, float fc, float q, float gain, int slot) {
      Stage& s = stages_[slot];
      if (!live_[slot]) s.ic1[0] = s.ic1[1] = s.ic2[0] = s.ic2[1] = 0;   // coming in: from silence, not old memory
      s.set(kind, fc, q, gain, sr_);
      used[slot] = true;
      run_[n++] = &s;
    };
    // Fixed slots, so a stage's memory stays with it: 0-3 high-pass, 4-7 low-pass, 8-10 bells.
    if (cur_.lowCutHz > kEqLowCutOff)
      for (int k = 0; k < kSlopeStages[cur_.lowCutSlope]; ++k) add(kHigh, cur_.lowCutHz, kButterQ[cur_.lowCutSlope][k], 0, k);
    if (cur_.highCutHz < kEqHighCutOff)
      for (int k = 0; k < kSlopeStages[cur_.highCutSlope]; ++k) add(kLow, cur_.highCutHz, kButterQ[cur_.highCutSlope][k], 0, 4 + k);
    for (int b = 0; b < kEqBands; ++b) add(kBell, cur_.band[b].freqHz, cur_.band[b].q, cur_.band[b].gainDb, 8 + b);
    for (int i = 0; i < kMaxStages; ++i) live_[i] = used[i];
    count_ = n;
  }

  Stage stages_[kMaxStages];
  Stage* run_[kMaxStages] = {};   // the stages in use, in order: process() runs these
  bool live_[kMaxStages] = {};
  int count_ = 0;
  Settings cur_;
  float sr_ = 48000, glide_ = 0.5f;
  bool started_ = false;
};

}  // namespace sk::dsp
