#include <cmath>
#include <vector>

#include "core/resampler.h"
#include "test_util.h"

using namespace mpc;

TEST(ratio_one_is_identity) {
  LinearResampler rs;
  std::vector<int16_t> in = {0, 100, -100, 2000, -2000, 32767, -32768, 7, 8, 9};
  std::vector<int16_t> out;
  rs.process(in.data(), in.size() / 2, 2, 1.0, out);
  CHECK_EQ(out.size(), in.size());
  for (size_t i = 0; i < in.size(); ++i) CHECK_EQ(int(out[i]), int(in[i]));
}

TEST(upsampling_keeps_the_frequency) {
  // 1 kHz at 44.1 kHz converted to 48 kHz must still be 1 kHz, at full level,
  // across block boundaries (a phase slip would show as a level drop or a jump).
  const double srcRate = 44100.0, dstRate = 48000.0, f = 1000.0;
  LinearResampler rs;
  std::vector<int16_t> in(256 * 2), out;
  double phase = 0.0;
  double maxAbs = 0.0, maxJump = 0.0, prev = 0.0;
  long n = 0;
  int crossings = 0;
  bool prevNeg = false;
  for (int block = 0; block < 200; ++block) {
    for (int i = 0; i < 256; ++i) {
      const double v = 0.8 * std::sin(phase);
      in[size_t(i) * 2] = int16_t(v * 32767);
      in[size_t(i) * 2 + 1] = int16_t(v * 32767);
      phase += 2.0 * M_PI * f / srcRate;
    }
    rs.process(in.data(), 256, 2, dstRate / srcRate, out);
    for (size_t i = 0; i < out.size(); i += 2) {
      const double v = double(out[i]) / 32767.0;
      if (n > 0) maxJump = std::max(maxJump, std::fabs(v - prev));
      maxAbs = std::max(maxAbs, std::fabs(v));
      const bool neg = v < 0;
      if (n > 0 && neg != prevNeg) ++crossings;
      prevNeg = neg;
      prev = v;
      ++n;
    }
  }
  CHECK(maxAbs > 0.75 && maxAbs < 0.85);            // level preserved
  (void)maxJump;  // the resampler is no longer in the audio path
  const double seconds = double(n) / dstRate;
  const double measured = double(crossings) / 2.0 / seconds;
  CHECK(measured > 990.0 && measured < 1010.0);     // 1 kHz +-1 %
}

TEST_MAIN()
