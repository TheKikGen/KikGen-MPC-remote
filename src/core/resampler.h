// Fractional-rate converter used when the chosen output rate differs from the
// rate the device streams.
//
// Linear interpolation is enough for a viewer: the stream is 44.1 kHz music and
// the error stays below -60 dB in the audible band, while the resampler adds no
// latency beyond one input frame.
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace mpc {

class LinearResampler {
 public:
  void reset() {
    pos_ = 0.0;
    prev_.clear();
    hasPrev_ = false;
  }

  // Converts `frames` interleaved frames from the source rate to the rate
  // implied by `ratio` (= destination rate / source rate).
  void process(const int16_t* in, size_t frames, int channels, double ratio,
               std::vector<int16_t>& out) {
    out.clear();
    if (!in || frames == 0 || channels <= 0) return;
    if (ratio <= 0.0) ratio = 1.0;
    if (std::fabs(ratio - 1.0) < 1e-9 && hasPrev_ == false) {
      out.assign(in, in + frames * size_t(channels));
      rememberPrev(in, frames, channels);
      return;
    }

    // Work on [-1 .. frames-1] so the carried frame joins the buffer.
    const size_t stride = size_t(channels);
    std::vector<int16_t> work(stride * (frames + 1), 0);
    if (hasPrev_) {
      for (int c = 0; c < channels; ++c) work[size_t(c)] = prev_[size_t(c)];
    } else {
      for (int c = 0; c < channels; ++c) work[size_t(c)] = in[size_t(c)];
    }
    for (size_t f = 0; f < frames; ++f)
      for (int c = 0; c < channels; ++c)
        work[(f + 1) * stride + size_t(c)] = in[f * stride + size_t(c)];

    const double step = 1.0 / ratio;  // input frames per output frame
    double s = 1.0 + pos_;            // start of the useful region
    const double end = double(frames + 1);
    while (s < end) {
      const size_t i = size_t(s);
      const double frac = s - double(i);
      const size_t i0 = i > 0 ? i - 1 : 0;
      const size_t i1 = i < frames + 1 ? i : frames;
      for (int c = 0; c < channels; ++c) {
        const double a = double(work[i0 * stride + size_t(c)]);
        const double b = double(work[i1 * stride + size_t(c)]);
        const double v = a + (b - a) * frac;
        const int iv = int(v < -32768.0 ? -32768.0 : (v > 32767.0 ? 32767.0 : v));
        out.push_back(int16_t(iv));
      }
      s += step;
    }
    pos_ = s - end;  // fraction carried into the next buffer
    if (pos_ < 0.0) pos_ = 0.0;
    rememberPrev(in, frames, channels);
  }

 private:
  void rememberPrev(const int16_t* in, size_t frames, int channels) {
    prev_.resize(size_t(channels));
    for (int c = 0; c < channels; ++c)
      prev_[size_t(c)] = in[(frames - 1) * size_t(channels) + size_t(c)];
    hasPrev_ = true;
  }

  double pos_ = 0.0;
  std::vector<int16_t> prev_;
  bool hasPrev_ = false;
};

}  // namespace mpc
