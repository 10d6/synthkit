#pragma once
// The metronome's sounds and timing (internal; settings in
// synthkit/metronome.h). Sounds are built in prepare (it allocates);
// render() only copies samples, so it's real-time safe.
#include <synthkit/dsp/rng.h>
#include <synthkit/metronome.h>
#include <synthkit/transport.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <vector>

namespace sk {

class Metronome {
  static constexpr double kTau = 6.283185307179586;   // 2 pi (the usual macro isn't standard C++)
 public:
  void prepare(double sampleRate) {
    sr_ = sampleRate;
    const int len = static_cast<int>(0.12 * sampleRate);
    for (int s = 0; s < kMetronomeSoundCount; ++s)
      for (int a = 0; a < 2; ++a) build(table_[s][a], s, a == 1, len);
    pos_ = -1;
    lastClick_ = -1e9;
  }

  // Any thread; in effect from the next block.
  void set(const MetronomeSettings& s) {
    sound_.store(std::clamp(s.sound, 0, kMetronomeSoundCount - 1), std::memory_order_relaxed);
    gain_.store(std::pow(10.f, std::clamp(s.volumeDb, -40.f, 0.f) / 20.f), std::memory_order_relaxed);
    accent_.store(s.accent, std::memory_order_relaxed);
    on_.store(s.on, std::memory_order_relaxed);
    settings_ = s;
  }
  MetronomeSettings get() const { return settings_; }

  // Adds clicks for `n` samples starting at the transport's `t.beat` (playing
  // at `samplesPerBeat`) to l and r, which it zeroes first. False when it
  // wrote nothing (no click sounding), so the caller can skip the mix.
  bool render(float* l, float* r, int n, const Transport& t, double samplesPerBeat) {
    if (sr_ <= 0) return false;
    const bool on = on_.load(std::memory_order_relaxed);
    if (!on) pos_ = -1;                       // off: silent at once
    const bool clicking = on && t.playing && samplesPerBeat > 0;
    if (!clicking && pos_ < 0) return false;
    std::fill(l, l + n, 0.f);
    std::fill(r, r + n, 0.f);
    const float gain = gain_.load(std::memory_order_relaxed);
    // The meter's beat: a quarter in x/4, an eighth in x/8; the bar's first is accented.
    const double unit = 4.0 / std::max(1, t.timeSigDen);
    const int perBar = std::max(1, t.timeSigNum);
    double nextBeat = 1e300;
    long long k = 0;
    if (clicking) {
      // A beat up to a sample before this block counts too: rounding may have left it
      // just past the last block's end. (lastClick_ stops it clicking twice.)
      const double oneSample = 1.0 / (samplesPerBeat * unit);
      k = static_cast<long long>(std::ceil((t.beat - t.barStart) / unit - oneSample));
      nextBeat = t.barStart + static_cast<double>(k) * unit;
    }
    const double end = t.beat + n / samplesPerBeat;
    for (int i = 0; i < n;) {
      int until = n;
      if (clicking && nextBeat < end - 1e-9) until = std::clamp(static_cast<int>(std::llround((nextBeat - t.beat) * samplesPerBeat)), i, n);
      if (pos_ >= 0) {
        const std::vector<float>& tab = table_[sound_now_][accent_now_ ? 1 : 0];
        const int m = std::min(until - i, static_cast<int>(tab.size()) - pos_);
        for (int j = 0; j < m; ++j) {
          const float v = tab[static_cast<std::size_t>(pos_ + j)] * gain;
          l[i + j] += v;
          r[i + j] += v;
        }
        pos_ += m;
        if (pos_ >= static_cast<int>(tab.size())) pos_ = -1;
        i += m;
        if (i < until) continue;
      } else {
        i = until;
      }
      if (clicking && until < n && nextBeat < end - 1e-9) {
        // A beat lands here. (A beat seen twice, across a jump in the
        // transport, still clicks once.)
        if (nextBeat - lastClick_ > 0.5 * unit || nextBeat < lastClick_) {
          pos_ = 0;
          sound_now_ = sound_.load(std::memory_order_relaxed);
          const long long inBar = ((k % perBar) + perBar) % perBar;
          accent_now_ = inBar == 0 && accent_.load(std::memory_order_relaxed);
          lastClick_ = nextBeat;
        }
        ++k;
        nextBeat = t.barStart + static_cast<double>(k) * unit;
      }
    }
    if (!clicking) lastClick_ = -1e9;   // stopped: the next start clicks on its first beat
    return true;
  }

 private:
  // The sounds, peak-normalised: the accent at -6 dBFS, the others 3 dB under it.
  void build(std::vector<float>& tab, int sound, bool accent, int len) {
    tab.assign(static_cast<std::size_t>(len), 0.f);
    dsp::Rng rng(0x5eed + static_cast<uint64_t>(sound * 2 + accent));
    const double sr = sr_;
    float hp1 = 0, hpx = 0, hp2 = 0, hpx2 = 0;
    for (int i = 0; i < len; ++i) {
      const double t = i / sr;
      double v = 0;
      switch (sound) {
        case 0: {   // Click: a short tick, a burst of noise and a high blip
          const double f = accent ? 4200 : 3000;
          v = 0.55 * (rng.uniform() * 2 - 1) * std::exp(-t / 0.0006) + 0.9 * std::sin(kTau * f * t) * std::exp(-t / 0.0022);
          break;
        }
        case 1: {   // Woodblock: three decaying modes of a hollow block, struck
          const double f = accent ? 1250 : 900;
          v = std::sin(kTau * f * t) * std::exp(-t / 0.030) + 0.5 * std::sin(kTau * f * 2.67 * t) * std::exp(-t / 0.012) +
              0.25 * std::sin(kTau * f * 4.1 * t) * std::exp(-t / 0.006) + 0.3 * (rng.uniform() * 2 - 1) * std::exp(-t / 0.0005);
          break;
        }
        case 2: {   // Beep: a sine, faded in and out
          const double f = accent ? 1600 : 1000, dur = 0.05;
          const double fade = std::min({1.0, t / 0.002, std::max(0.0, (dur - t) / 0.004)});
          v = t < dur ? std::sin(kTau * f * t) * fade : 0;
          break;
        }
        default: {  // Hi-hat: bright noise, closed (longer when accented)
          const double x = rng.uniform() * 2 - 1;
          const float a = static_cast<float>(std::exp(-kTau * 6000 / sr));   // two one-pole high-passes
          hp1 = a * (hp1 + static_cast<float>(x) - hpx);
          hpx = static_cast<float>(x);
          hp2 = a * (hp2 + hp1 - hpx2);
          hpx2 = hp1;
          v = hp2 * std::exp(-t / (accent ? 0.040 : 0.022));
          break;
        }
      }
      if (i < static_cast<int>(0.0002 * sr)) v *= i / (0.0002 * sr);   // no click from the very first sample
      tab[static_cast<std::size_t>(i)] = static_cast<float>(v);
    }
    // Trim the silent tail, then normalise.
    float peak = 0;
    int last = 0;
    for (int i = 0; i < len; ++i) {
      peak = std::max(peak, std::fabs(tab[static_cast<std::size_t>(i)]));
    }
    for (int i = 0; i < len; ++i)
      if (std::fabs(tab[static_cast<std::size_t>(i)]) > peak * 1e-4f) last = i;
    tab.resize(static_cast<std::size_t>(last + 1));
    const float to = accent ? 0.5f : 0.354f;
    for (auto& v : tab) v *= peak > 0 ? to / peak : 0.f;
  }

  double sr_ = 0;
  std::vector<float> table_[kMetronomeSoundCount][2];
  std::atomic<bool> on_{false}, accent_{true};
  std::atomic<int> sound_{0};
  std::atomic<float> gain_{0.5f};
  MetronomeSettings settings_;
  int pos_ = -1, sound_now_ = 0;
  bool accent_now_ = false;
  double lastClick_ = -1e9;
};

}  // namespace sk
