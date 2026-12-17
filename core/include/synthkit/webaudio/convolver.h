// ConvolverNode: exact (zero-latency) convolution with an impulse response,
// with Web Audio's normalisation and channel routing.
//
// The response is split into a short head, convolved directly, and then
// partitions of 64, 256, 1024 and 4096 samples convolved with FFTs. Work is
// done one sample at a time, with an FFT step whenever a partition's worth of
// input has arrived, so the most work in any one sample is one forward and one
// inverse 8192-point real FFT (well under a millisecond) — fine on the audio thread.
//
// The signals are real, so spectra are kept as bins 0..N/2 only (RealFft): the
// multiply-adds, the FFTs and the stored spectra are each half what a complex
// FFT of the same block would need.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <memory>
#include <vector>

#include "synthkit/webaudio/fft.h"

namespace sk::wa {

namespace detail {

// One channel: x convolved with h, with no latency. The response (its head and
// partition spectra) is read-only once loaded and held by a shared pointer, so
// convolvers can share one (share()); each keeps its own input and output state.
class PartitionedConvolver {
 public:
  void load(const float* h, int length, float scale) {
    auto imp = std::make_shared<Impulse>();
    // The head, oldest tap first (it meets the input history in time order),
    // padded with zeros to kHead taps so the loop is always the same length.
    if (length > 0) {
      imp->head.assign(static_cast<std::size_t>(kHead), 0.f);
      const int nh = std::min(length, kHead);
      for (int k = 0; k < nh; ++k) imp->head[static_cast<std::size_t>(kHead - 1 - k)] = flushSubnormal(h[k] * scale);
    }
    int offset = kHead;
    // Partition sizes and how far each level reaches (each starts at an
    // offset at least its own size, which hides its one-block latency).
    struct Plan { int n, upTo; };
    const Plan plans[] = {{64, 512}, {256, 2048}, {1024, 8192}, {4096, 1 << 30}};
    int ringNeed = 1;
    std::vector<float> block;
    for (const Plan& p : plans) {
      if (offset >= length) break;
      const int end = std::min(length, p.upTo);
      LevelResponse lv;
      lv.n = p.n;
      lv.offset = offset;
      lv.parts = (end - offset + p.n - 1) / p.n;
      lv.fft.prepare(2 * p.n);
      const std::size_t bins = static_cast<std::size_t>(p.n + 1);
      lv.hre.assign(bins * static_cast<std::size_t>(lv.parts), 0.f);
      lv.him.assign(bins * static_cast<std::size_t>(lv.parts), 0.f);
      block.assign(static_cast<std::size_t>(2 * p.n), 0.f);
      for (int m = 0; m < lv.parts; ++m) {
        float* re = lv.hre.data() + bins * static_cast<std::size_t>(m);
        float* im = lv.him.data() + bins * static_cast<std::size_t>(m);
        for (int i = 0; i < p.n; ++i) {
          const int t = offset + m * p.n + i;
          block[static_cast<std::size_t>(i)] = t < length ? h[t] * scale : 0.f;
        }
        lv.fft.forward(block.data(), re, im);
        // A response's quiet stretches can leave subnormal bins, which make every multiply
        // with them slow on many CPUs (and in the browser, which can't flush them). Below
        // 1e-38 they're nothing to hear.
        for (std::size_t k = 0; k < bins; ++k) {
          re[k] = flushSubnormal(re[k]);
          im[k] = flushSubnormal(im[k]);
        }
      }
      ringNeed = std::max(ringNeed, offset + 2 * p.n + 1);
      imp->levels.push_back(std::move(lv));
      offset = end;
    }
    imp->ring = 1;
    while (imp->ring < ringNeed) imp->ring <<= 1;
    attach(std::move(imp));
  }

  // Uses another convolver's response (shared, not copied), with fresh state.
  // Allocates the state: not on the audio thread.
  void share(const PartitionedConvolver& other) { attach(other.imp_); }

  void reset() {
    std::fill(hist_.begin(), hist_.end(), 0.f);
    std::fill(out_.begin(), out_.end(), 0.f);
    for (auto& lv : levels_) {
      std::fill(lv.xre.begin(), lv.xre.end(), 0.f);
      std::fill(lv.xim.begin(), lv.xim.end(), 0.f);
      std::fill(lv.in.begin(), lv.in.end(), 0.f);
      lv.fill = 0;
      lv.slot = 0;
    }
  }

  float process(float x) {
    // Direct head: the history is kept twice over, back to back, so the last kHead
    // inputs are always one contiguous run (oldest first) — a plain dot product.
    hist_[static_cast<std::size_t>(histPos_)] = x;
    hist_[static_cast<std::size_t>(histPos_ + kHead)] = x;
    float y = 0;
    const std::vector<float>& head = imp_->head;
    if (!head.empty()) {
      const float* hp = head.data();
      const float* xp = hist_.data() + histPos_ + 1;
      float acc[8] = {};
      for (int k = 0; k < kHead; k += 8)
        for (int j = 0; j < 8; ++j) acc[j] += hp[k + j] * xp[k + j];
      y = ((acc[0] + acc[4]) + (acc[1] + acc[5])) + ((acc[2] + acc[6]) + (acc[3] + acc[7]));
    }
    histPos_ = (histPos_ + 1) & (kHead - 1);

    const std::size_t mask = static_cast<std::size_t>(imp_->ring - 1);
    y += out_[static_cast<std::size_t>(pos_) & mask];
    out_[static_cast<std::size_t>(pos_) & mask] = 0;

    for (std::size_t l = 0; l < levels_.size(); ++l) {
      Level& lv = levels_[l];
      const LevelResponse& r = imp_->levels[l];
      lv.in[static_cast<std::size_t>(lv.fill++)] = x;
      if (lv.fill == r.n) { runLevel(r, lv, mask); lv.fill = 0; }
    }
    ++pos_;
    return y;
  }

  bool empty() const { return !imp_ || imp_->head.empty(); }

 private:
  static constexpr int kHead = 64;

  static float flushSubnormal(float v) { return std::fabs(v) < std::numeric_limits<float>::min() ? 0.f : v; }

  struct LevelResponse {   // read-only once built
    int n = 0, offset = 0, parts = 0;
    RealFft fft;                   // 2n points
    std::vector<float> hre, him;   // partition spectra, n + 1 bins each
  };
  struct Impulse {
    std::vector<float> head;   // kHead taps, oldest first; empty for an empty response
    std::vector<LevelResponse> levels;
    int ring = 1;
  };
  struct Level {   // this convolver's state for one level
    int fill = 0, slot = 0;
    std::vector<float> xre, xim;   // recent input spectra (frequency-domain delay line)
    std::vector<float> in;         // 2n: this block's input, then n zeros (never written)
    std::vector<float> wre, wim;   // n + 1 bins: the summed products
    std::vector<float> y;          // 2n: their inverse
  };

  void attach(std::shared_ptr<const Impulse> imp) {
    imp_ = std::move(imp);
    if (!imp_) imp_ = std::make_shared<const Impulse>();
    hist_.assign(static_cast<std::size_t>(2 * kHead), 0.f);
    histPos_ = 0;
    levels_.clear();
    for (const LevelResponse& r : imp_->levels) {
      const std::size_t bins = static_cast<std::size_t>(r.n + 1);
      Level lv;
      lv.xre.assign(bins * static_cast<std::size_t>(r.parts), 0.f);
      lv.xim.assign(bins * static_cast<std::size_t>(r.parts), 0.f);
      lv.in.assign(static_cast<std::size_t>(2 * r.n), 0.f);
      lv.wre.assign(bins, 0.f);
      lv.wim.assign(bins, 0.f);
      lv.y.assign(static_cast<std::size_t>(2 * r.n), 0.f);
      levels_.push_back(std::move(lv));
    }
    out_.assign(static_cast<std::size_t>(imp_->ring), 0.f);
    pos_ = 0;
  }

  // A block of n inputs has arrived (the last at sample pos_). Its block
  // started at pos_ - n + 1; contributions start `offset` later.
  void runLevel(const LevelResponse& r, Level& lv, std::size_t mask) {
    const std::size_t bins = static_cast<std::size_t>(r.n + 1);
    lv.slot = (lv.slot + 1) % r.parts;
    float* xr = lv.xre.data() + bins * static_cast<std::size_t>(lv.slot);
    float* xi = lv.xim.data() + bins * static_cast<std::size_t>(lv.slot);
    r.fft.forward(lv.in.data(), xr, xi);

    float* wr = lv.wre.data();
    float* wi = lv.wim.data();
    std::fill(wr, wr + bins, 0.f);
    std::fill(wi, wi + bins, 0.f);
    for (int m = 0; m < r.parts; ++m) {
      const int s = (lv.slot - m + r.parts) % r.parts;
      const float* ar = lv.xre.data() + bins * static_cast<std::size_t>(s);
      const float* ai = lv.xim.data() + bins * static_cast<std::size_t>(s);
      const float* br = r.hre.data() + bins * static_cast<std::size_t>(m);
      const float* bi = r.him.data() + bins * static_cast<std::size_t>(m);
      for (std::size_t k = 0; k < bins; ++k) {
        wr[k] += ar[k] * br[k] - ai[k] * bi[k];
        wi[k] += ar[k] * bi[k] + ai[k] * br[k];
      }
    }
    r.fft.inverse(wr, wi, lv.y.data());
    const std::size_t len = static_cast<std::size_t>(2 * r.n);
    const float inv = 1.f / static_cast<float>(len);
    const long start = pos_ - r.n + 1 + r.offset;
    for (std::size_t i = 0; i < len; ++i) out_[static_cast<std::size_t>(start + static_cast<long>(i)) & mask] += lv.y[i] * inv;
  }

  std::shared_ptr<const Impulse> imp_;   // null until load() or share()
  std::vector<float> hist_, out_;
  int histPos_ = 0;
  long pos_ = 0;
  std::vector<Level> levels_;
};

}  // namespace detail

class Convolver {
 public:
  // Sets the impulse response (1 or 2 channels) — the node's `buffer`, with
  // its `normalize` flag (default true, as in Web Audio). This allocates:
  // call it from prepare() or another non-audio thread before audio runs,
  // like loading a sample. sampleRate is the response's own rate, which Web
  // Audio's normalisation uses.
  void setImpulse(const float* const* channels, int numChannels, int length, double sampleRate, bool normalize = true) {
    numChannels = std::clamp(numChannels, 1, 2);
    float scale = 1;
    if (normalize && length > 0) {
      float power = 0;
      for (int c = 0; c < numChannels; ++c) {
        float p = 0;
        for (int i = 0; i < length; ++i) p += channels[c][i] * channels[c][i];
        power += p;
      }
      power = std::sqrt(power / static_cast<float>(numChannels * length));
      if (!std::isfinite(power) || power < 0.000125f) power = 0.000125f;
      scale = 1 / power * std::pow(10.f, -58 * 0.05f);
      if (sampleRate > 0) scale *= static_cast<float>(44100 / sampleRate);
    }
    stereoIr_ = numChannels == 2;
    for (int c = 0; c < 2; ++c) ch_[c].load(channels[std::min(c, numChannels - 1)], length, scale);
  }
  // Uses another convolver's response, shared rather than copied (it's
  // read-only), with fresh state of its own: many convolvers of one response
  // cost one response's memory and one setImpulse. Allocates the state: call it
  // where setImpulse may be called.
  void shareImpulse(const Convolver& other) {
    stereoIr_ = other.stereoIr_;
    for (int c = 0; c < 2; ++c) ch_[c].share(other.ch_[c]);
  }
  void reset() { ch_[0].reset(); ch_[1].reset(); }

  // Stereo in, stereo out (left with the first response channel, right with
  // the second, or both with a mono response).
  void process(float& l, float& r) {
    l = ch_[0].process(l);
    r = ch_[1].process(r);
  }
  // Mono in: with a stereo response, out comes stereo; with a mono one, l == r.
  void processMono(float in, float& l, float& r) {
    l = ch_[0].process(in);
    r = stereoIr_ ? ch_[1].process(in) : l;
  }

 private:
  detail::PartitionedConvolver ch_[2];
  bool stereoIr_ = false;
};

}  // namespace sk::wa
