// Sample-rate converter for the audio path.
//
// The design follows the resampler of the original application: pull
// `round (numSamples * ratio) + 3` input frames, run them through a 2-pole
// state-variable low-pass whose cutoff follows the ratio (before the
// interpolation when down-sampling, after it when up-sampling), then interpolate
// linearly with the carried sub-sample offset. At a ratio of exactly 1.0 the
// samples are copied untouched, which is the bit-exact case used when the device
// runs at the stream rate.
#pragma once

#include <cmath>
#include <cstddef>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#ifndef M_SQRT2
#define M_SQRT2 1.41421356237309504880
#endif
#include <cstdint>
#include <vector>

namespace mpc {

class Resampler {
 public:
  struct FilterState {
    double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
  };

  void prepare(size_t channels) {
    channels_ = channels ? channels : 1;
    filters_.assign(channels_, FilterState{});
    reset();
    createLowPass(ratio_);
    lastRatio_ = ratio_;
  }

  void reset() {
    subSampleOffset_ = 0.0;
    consumedFrames_ = 0;
    for (auto& f : filters_) f = FilterState{};
  }

  void setRatio(double samplesInPerOutputSample) {
    if (samplesInPerOutputSample > 0.0) ratio_ = samplesInPerOutputSample;
  }

  double ratio() const { return ratio_; }

  // Input frames consumed by the last process() call. The caller must retain
  // the remaining input frames and present them again at the start of the next
  // call; otherwise the overlap of the final interpolation is lost and every
  // block boundary clicks.
  size_t consumedFrames() const { return consumedFrames_; }

  // Number of input frames this resampler will consume for `outputFrames`.
  size_t inputFramesFor(size_t outputFrames) const {
    return size_t(std::llround(double(outputFrames) * ratio_)) + 3;
  }

  // Converts `input` (exactly inputFramesFor(outputFrames) frames, interleaved
  // int16) into `outputFrames` interleaved int16 frames. Works in float
  // internally, at the resolution the original uses.
  void process(const int16_t* input, size_t inputFrames, size_t outputFrames,
               std::vector<int16_t>& out) {
    out.clear();
    consumedFrames_ = 0;
    if (channels_ == 0) channels_ = 1;
    if (std::fabs(ratio_ - lastRatio_) > 1e-6) {
      createLowPass(ratio_);
      lastRatio_ = ratio_;
    }

    // The audio path works in float; keep that resolution here.
    const size_t needed = outputFrames * channels_;
    scratch_.resize(inputFrames * channels_);
    for (size_t i = 0; i < inputFrames * channels_; ++i) scratch_[i] = float(input[i]) / 32768.0f;

    if (ratio_ > 1.0001)
      for (size_t c = 0; c < channels_; ++c) applyFilter(&scratch_[c], inputFrames, filters_[c]);

    out.resize(needed);
    std::vector<float> dest(needed, 0.0f);
    if (inputFrames < 2) {
      // Nothing to interpolate: repeat the frame, a starved block is silence.
      for (size_t i = 0; i < outputFrames; ++i)
        for (size_t c = 0; c < channels_; ++c)
          dest[i * channels_ + c] = inputFrames ? scratch_[c] : 0.0f;
    } else {
      size_t pos = 0;                       // current input frame
      size_t next = 1;                      // its follower
      double offset = subSampleOffset_;     // fractional position in [0,1)
      for (size_t m = 0; m < outputFrames; ++m) {
        const float alpha = float(offset);
        for (size_t c = 0; c < channels_; ++c) {
          const float a = scratch_[pos * channels_ + c];
          const float b = scratch_[next * channels_ + c];
          dest[m * channels_ + c] = a + alpha * (b - a);
        }
        offset += ratio_;
        while (offset >= 1.0) {
          ++pos;
          if (pos >= inputFrames) pos = inputFrames - 1;  // clamped at the end
          next = pos + 1 < inputFrames ? pos + 1 : pos;
          offset -= 1.0;
        }
      }
      subSampleOffset_ = offset;
      consumedFrames_ = pos;
    }

    if (ratio_ < 0.9999)
      for (size_t c = 0; c < channels_; ++c) applyFilter(&dest[c], outputFrames, filters_[c]);
    else if (ratio_ <= 1.0001 && outputFrames > 0)
      for (size_t c = 0; c < channels_; ++c) keepFilterStoked(dest, outputFrames, c, filters_[c]);

    for (size_t i = 0; i < needed; ++i) {
      const float v = dest[i] * 32768.0f;
      out[i] = int16_t(v < -32768.0f ? -32768.0f : (v > 32767.0f ? 32767.0f : v));
    }
  }

 private:
  void keepFilterStoked(const std::vector<float>& buffer, size_t numSamples, size_t c,
                        FilterState& fs) {
    const float* last = &buffer[(numSamples - 1) * channels_ + c];
    if (numSamples > 1) {
      fs.y2 = fs.x2 = double(*(last - channels_));
    } else {
      fs.y2 = fs.y1;
      fs.x2 = fs.x1;
    }
    fs.y1 = fs.x1 = double(*last);
  }

  void createLowPass(double frequencyRatio) {
    const double proportionalRate = (frequencyRatio > 1.0) ? 0.5 / frequencyRatio : 0.5 * frequencyRatio;
    const double n = 1.0 / std::tan(M_PI * std::max(0.001, proportionalRate));
    const double nSquared = n * n;
    const double c1 = 1.0 / (1.0 + M_SQRT2 * n + nSquared);
    setFilterCoefficients(c1, c1 * 2.0, c1, 1.0, c1 * 2.0 * (1.0 - nSquared),
                          c1 * (1.0 - M_SQRT2 * n + nSquared));
  }

  void setFilterCoefficients(double c1, double c2, double c3, double c4, double c5, double c6) {
    const double a = 1.0 / c4;
    coefficients_[0] = c1 * a;
    coefficients_[1] = c2 * a;
    coefficients_[2] = c3 * a;
    coefficients_[3] = c4 * a;
    coefficients_[4] = c5 * a;
    coefficients_[5] = c6 * a;
  }

  void applyFilter(float* samples, size_t num, FilterState& fs) {
    while (num-- > 0) {
      const double in = double(*samples);
      double out = coefficients_[0] * in + coefficients_[1] * fs.x1 + coefficients_[2] * fs.x2 -
                   coefficients_[4] * fs.y1 - coefficients_[5] * fs.y2;
      if (!(out < -1.0e-8 || out > 1.0e-8)) out = 0;  // flush denormals
      fs.x2 = fs.x1;
      fs.x1 = in;
      fs.y2 = fs.y1;
      fs.y1 = out;
      *samples++ = float(out);
    }
  }

  size_t channels_ = 2;
  double ratio_ = 1.0;
  double lastRatio_ = 1.0;
  double subSampleOffset_ = 0.0;
  size_t consumedFrames_ = 0;
  double coefficients_[6] = {0, 0, 0, 0, 0, 0};
  std::vector<FilterState> filters_;
  std::vector<float> scratch_;
};

}  // namespace mpc
