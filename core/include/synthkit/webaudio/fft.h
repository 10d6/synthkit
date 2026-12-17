// A small complex FFT (radix-2, in place) used by the Web Audio blocks:
// PeriodicWave builds its tables with it and Convolver runs on it (through
// RealFft). Sizes are powers of two. Tables are built in prepare(); transforms
// never allocate.
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace sk::wa::detail {

class Fft {
 public:
  void prepare(int size) {
    n_ = size;
    bits_ = 0;
    while ((1 << bits_) < n_) ++bits_;
    // Twiddles stage by stage, in the order the butterflies read them: the
    // stage with half-length h at [h, 2h). Each angle is computed exactly as
    // a single table of n/2 would have it (2πi/n, i = k·n/2h), so transforms
    // are bit for bit what they were with the strided table.
    cos_.assign(static_cast<std::size_t>(n_ > 1 ? n_ : 1), 0.f);
    sin_.assign(static_cast<std::size_t>(n_ > 1 ? n_ : 1), 0.f);
    for (int h = 1; h < n_; h <<= 1) {
      const int step = n_ / (2 * h);
      for (int k = 0; k < h; ++k) {
        const int i = k * step;
        const double a = 2.0 * 3.14159265358979323846 * i / n_;
        cos_[static_cast<std::size_t>(h + k)] = static_cast<float>(std::cos(a));
        sin_[static_cast<std::size_t>(h + k)] = static_cast<float>(std::sin(a));
      }
    }
    rev_.resize(static_cast<std::size_t>(n_));
    for (int i = 0; i < n_; ++i) {
      uint32_t r = 0;
      for (int b = 0; b < bits_; ++b) r |= ((static_cast<uint32_t>(i) >> b) & 1u) << (bits_ - 1 - b);
      rev_[static_cast<std::size_t>(i)] = r;
    }
  }
  int size() const { return n_; }

  // X[k] = sum x[n] e^(-2πikn/N) (forward) or e^(+2πikn/N) (inverse, unscaled).
  void transform(float* re, float* im, bool inverse) const {
    const std::size_t n = static_cast<std::size_t>(n_);
    for (std::size_t i = 0; i < n; ++i) {
      const std::size_t j = rev_[i];
      if (j > i) {
        std::swap(re[i], re[j]);
        std::swap(im[i], im[j]);
      }
    }
    const float sign = inverse ? 1.f : -1.f;
    for (std::size_t half = 1; half < n; half <<= 1) {
      const float* cw = cos_.data() + half;
      const float* sw = sin_.data() + half;
      for (std::size_t s = 0; s < n; s += 2 * half) {
        float* ar = re + s;
        float* ai = im + s;
        float* br = ar + half;
        float* bi = ai + half;
        for (std::size_t k = 0; k < half; ++k) {
          const float wr = cw[k], wi = sign * sw[k];
          const float tr = br[k] * wr - bi[k] * wi;
          const float ti = br[k] * wi + bi[k] * wr;
          br[k] = ar[k] - tr;
          bi[k] = ai[k] - ti;
          ar[k] += tr;
          ai[k] += ti;
        }
      }
    }
  }

 private:
  int n_ = 0, bits_ = 0;
  std::vector<float> cos_, sin_;
  std::vector<uint32_t> rev_;
};

// The FFT of N real samples, done as an N/2-point complex FFT (the even samples
// as the real part, the odd as the imaginary) and a split. A real signal's
// spectrum is Hermitian, so only bins 0..N/2 are kept: half the work and half
// the memory of a complex FFT of the same signal. N is a power of two, ≥ 4.
class RealFft {
 public:
  void prepare(int size) {
    n_ = size;
    const int h = size / 2;
    fft_.prepare(h);
    wr_.resize(static_cast<std::size_t>(h + 1));
    wi_.resize(static_cast<std::size_t>(h + 1));
    for (int k = 0; k <= h; ++k) {   // e^(-2πik/N)
      const double a = 2.0 * 3.14159265358979323846 * k / size;
      wr_[static_cast<std::size_t>(k)] = static_cast<float>(std::cos(a));
      wi_[static_cast<std::size_t>(k)] = static_cast<float>(-std::sin(a));
    }
  }
  int size() const { return n_; }
  int bins() const { return n_ / 2 + 1; }

  // x: N real samples (read only). re, im: N/2 + 1 bins out, X[k] = sum x[n] e^(-2πikn/N).
  void forward(const float* x, float* re, float* im) const {
    const int h = n_ / 2;
    for (int m = 0; m < h; ++m) {
      re[m] = x[2 * m];
      im[m] = x[2 * m + 1];
    }
    fft_.transform(re, im, false);
    // Z = E + iO (E, O the spectra of the even and odd samples); X[k] = E[k] + W^k O[k].
    const float z0r = re[0], z0i = im[0];
    re[0] = z0r + z0i;
    im[0] = 0;
    re[h] = z0r - z0i;
    im[h] = 0;
    for (int k = 1, j = h - 1; k <= j; ++k, --j) {
      const float ar = re[k], ai = im[k], br = re[j], bi = im[j];
      // E[k] = (Z[k] + conj Z[h-k]) / 2, O[k] = (Z[k] - conj Z[h-k]) / 2i; the same for j = h-k
      const float ekr = 0.5f * (ar + br), eki = 0.5f * (ai - bi);
      const float okr = 0.5f * (ai + bi), oki = -0.5f * (ar - br);
      const float ejr = ekr, eji = -eki, ojr = okr, oji = -oki;   // E, O at j: conjugates (real inputs)
      const float wkr = wr_[static_cast<std::size_t>(k)], wki = wi_[static_cast<std::size_t>(k)];
      const float wjr = wr_[static_cast<std::size_t>(j)], wji = wi_[static_cast<std::size_t>(j)];
      re[k] = ekr + (okr * wkr - oki * wki);
      im[k] = eki + (okr * wki + oki * wkr);
      re[j] = ejr + (ojr * wjr - oji * wji);
      im[j] = eji + (ojr * wji + oji * wjr);
    }
  }

  // re, im: bins 0..N/2 of a Hermitian spectrum (overwritten). x: N real samples out, unscaled
  // (N × the signal, as a complex inverse FFT of the full spectrum gives).
  void inverse(float* re, float* im, float* x) const {
    const int h = n_ / 2;
    // E[k] = X[k] + conj X[h-k], O[k] = (X[k] - conj X[h-k]) W^-k (each 2× the true E, O); Z = E + iO.
    const float x0 = re[0], xh = re[h];
    re[0] = x0 + xh;
    im[0] = x0 - xh;
    for (int k = 1, j = h - 1; k <= j; ++k, --j) {
      const float ar = re[k], ai = im[k], br = re[j], bi = im[j];
      const float ekr = ar + br, eki = ai - bi;
      const float dkr = ar - br, dki = ai + bi;   // X[k] - conj X[j]
      const float wkr = wr_[static_cast<std::size_t>(k)], wki = -wi_[static_cast<std::size_t>(k)];   // W^-k
      const float okr = dkr * wkr - dki * wki, oki = dkr * wki + dki * wkr;
      // at j: E[j] = conj E[k], X[j] - conj X[k] = -conj(X[k] - conj X[j])
      const float ejr = ekr, eji = -eki;
      const float djr = -dkr, dji = dki;
      const float wjr = wr_[static_cast<std::size_t>(j)], wji = -wi_[static_cast<std::size_t>(j)];
      const float ojr = djr * wjr - dji * wji, oji = djr * wji + dji * wjr;
      re[k] = ekr - oki;
      im[k] = eki + okr;
      re[j] = ejr - oji;
      im[j] = eji + ojr;
    }
    fft_.transform(re, im, true);
    for (int m = 0; m < h; ++m) {
      x[2 * m] = re[m];
      x[2 * m + 1] = im[m];
    }
  }

 private:
  int n_ = 0;
  Fft fft_;
  std::vector<float> wr_, wi_;
};

}  // namespace sk::wa::detail
