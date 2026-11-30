// Fractional-rate converter used when the output rate differs from the rate the
// device streams.
//
// Catmull-Rom cubic interpolation over four neighbouring samples: the same
// family as the interpolator the original application uses through JUCE, and
// far cleaner than linear interpolation on the high frequencies (a 15 kHz tone
// keeps its level instead of being smeared into aliases).
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace mpc {

class Resampler {
 public:
  void reset() {
    nextPos_ = 0.0;
    blockStart_ = 0.0;
    prev1_.clear();
    prev2_.clear();
    hasPrev_ = false;
  }

  // Converts `frames` interleaved frames, where ratio = destination / source.
  void process(const int16_t* in, size_t frames, int channels, double ratio,
               std::vector<int16_t>& out) {
    out.clear();
    if (!in || frames == 0 || channels <= 0) return;
    if (!(ratio > 0.0) || !std::isfinite(ratio)) ratio = 1.0;

    const size_t stride = size_t(channels);
    // Two carried frames at the front, two repeats at the back, so the cubic
    // stencil always has its four taps inside the buffer.
    std::vector<int16_t> work(stride * (frames + 4), 0);
    for (size_t c = 0; c < stride; ++c) {
      work[c] = hasPrev_ ? prev2_[c] : in[c];
      work[stride + c] = hasPrev_ ? prev1_[c] : in[c];
    }
    for (size_t f = 0; f < frames; ++f)
      for (size_t c = 0; c < stride; ++c) work[(f + 2) * stride + c] = in[f * stride + c];
    for (size_t c = 0; c < stride; ++c) {
      work[(frames + 2) * stride + c] = in[(frames - 1) * stride + c];
      work[(frames + 3) * stride + c] = in[(frames - 1) * stride + c];
    }

    const double step = 1.0 / ratio;  // source frames per output frame
    // Positions are absolute in the source stream: no carry to lose, so a block
    // boundary cannot skip or repeat a sample.
    double local = nextPos_ - blockStart_;
    while (local < double(frames)) {
      // The first output of a block can fall *before* its first input frame
      // (it then interpolates the carried frames), so shift into the padded
      // buffer where index 0 is frame -2.
      const double lp = local + 2.0;
      const size_t i = size_t(lp);
      const double t = lp - double(i);
      nextPos_ += step;
      local = nextPos_ - blockStart_;
      const size_t base = i * stride;  // p1 sits at this padded index
      for (size_t c = 0; c < stride; ++c) {
        const double p0 = double(work[base + c - stride]);
        const double p1 = double(work[base + c]);
        const double p2 = double(work[base + c + stride]);
        const double p3 = double(work[base + c + 2 * stride]);
        const double a = -0.5 * p0 + 1.5 * p1 - 1.5 * p2 + 0.5 * p3;
        const double b = p0 - 2.5 * p1 + 2.0 * p2 - 0.5 * p3;
        const double d = -0.5 * p0 + 0.5 * p2;
        const double v = ((a * t + b) * t + d) * t + p1;
        const int iv = int(v < -32768.0 ? -32768.0 : (v > 32767.0 ? 32767.0 : v));
        out.push_back(int16_t(iv));
      }
    }
    blockStart_ += double(frames);

    prev2_.resize(stride);
    prev1_.resize(stride);
    for (size_t c = 0; c < stride; ++c) {
      if (frames >= 2) {
        prev2_[c] = in[(frames - 2) * stride + c];
        prev1_[c] = in[(frames - 1) * stride + c];
      } else {
        prev2_[c] = in[c];
        prev1_[c] = in[c];
      }
    }
    hasPrev_ = true;
  }

 private:
  double nextPos_ = 0.0;    // absolute source position of the next output
  double blockStart_ = 0.0;  // absolute source position of in[0]
  std::vector<int16_t> prev1_;
  std::vector<int16_t> prev2_;
  bool hasPrev_ = false;
};

// Kept so older call sites keep compiling.
using LinearResampler = Resampler;

}  // namespace mpc
