#include <cmath>
#include <vector>

#include "core/juce_resampler.h"
#include "test_util.h"

using namespace mpc;

TEST(ratio_one_is_bit_exact) {
  // At a ratio of exactly 1.0 the JUCE algorithm copies the samples, which is
  // the case the device runs in when its rate matches the stream.
  JuceResampler rs;
  rs.prepare(2);
  rs.setRatio(1.0);
  std::vector<int16_t> in(512 * 2);
  for (size_t i = 0; i < in.size(); ++i) in[i] = int16_t(int(i * 37) % 60000 - 30000);
  std::vector<int16_t> out;
  rs.process(in.data(), rs.inputFramesFor(512), 512, out);
  CHECK_EQ(out.size(), size_t(512 * 2));
  for (size_t i = 0; i < out.size(); ++i) CHECK_EQ(int(out[i]), int(in[i]));
}

TEST(upsampling_keeps_frequency_and_level) {
  // 1 kHz at 44.1 kHz to 48 kHz, through blocks, must stay 1 kHz and keep its
  // level; the low-pass of the resampler must not chew the signal.
  const double srcRate = 44100.0, dstRate = 48000.0, f = 1000.0;
  const double ratio = srcRate / dstRate;
  JuceResampler rs;
  rs.prepare(2);
  rs.setRatio(ratio);
  const size_t outFrames = 1024;
  const size_t inFrames = rs.inputFramesFor(outFrames);
  std::vector<int16_t> in(inFrames * 2), out;
  double phase = 0.0, maxAbs = 0.0;
  long n = 0;
  int crossings = 0;
  bool prevNeg = false;
  for (int block = 0; block < 200; ++block) {
    for (size_t i = 0; i < inFrames; ++i) {
      const double v = 0.7 * std::sin(phase);
      in[i * 2] = int16_t(v * 32767);
      in[i * 2 + 1] = int16_t(v * 32767);
      phase += 2.0 * M_PI * f / srcRate;
    }
    rs.process(in.data(), inFrames, outFrames, out);
    for (size_t i = 0; i < out.size(); i += 2) {
      const double v = double(out[i]) / 32767.0;
      maxAbs = std::max(maxAbs, std::fabs(v));
      const bool neg = v < 0;
      if (n > 0 && neg != prevNeg) ++crossings;
      prevNeg = neg;
      ++n;
    }
  }
  CHECK(maxAbs > 0.6 && maxAbs < 0.8);
  const double seconds = double(n) / dstRate;
  const double measured = double(crossings) / 2.0 / seconds;
  CHECK(measured > 990.0 && measured < 1010.0);
}

TEST_MAIN()
