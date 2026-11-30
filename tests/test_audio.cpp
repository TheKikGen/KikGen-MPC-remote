#include <cmath>
#include <cstdlib>

#include "core/audio_codec.h"
#include "test_util.h"

using namespace mpc;

TEST(pcm16_passthrough) {
  AudioFormat f;
  f.rate = 48000;
  f.channels = 2;
  f.format = 0;
  AudioDecoder dec;
  dec.setFormat(f);

  int16_t samples[6] = {100, -100, 2000, -2000, 32767, -32768};
  std::vector<uint8_t> wire;
  for (int i = 0; i < 6; ++i) {
    wire.push_back(uint8_t(uint16_t(samples[i]) & 0xff));
    wire.push_back(uint8_t(uint16_t(samples[i]) >> 8));
  }
  std::vector<int16_t> out;
  CHECK(dec.decode(ByteView(wire), out));
  CHECK_EQ(out.size(), size_t(6));
  for (int i = 0; i < 6; ++i) CHECK_EQ(int(out[size_t(i)]), int(samples[i]));

  // Odd byte count is rejected.
  wire.pop_back();
  CHECK(!dec.decode(ByteView(wire), out));
}

TEST(ima_adpcm_roundtrip) {
  AudioFormat f;
  f.rate = 48000;
  f.channels = 2;
  f.format = 1;
  AudioDecoder dec;
  dec.setFormat(f);

  const int frames = 512;
  std::vector<int16_t> pcm(size_t(frames) * 2);
  for (int i = 0; i < frames; ++i) {
    double t = double(i) / 48000.0;
    int16_t v = int16_t(12000.0 * std::sin(2.0 * 3.14159265358979 * 440.0 * t));
    pcm[size_t(i) * 2] = v;
    pcm[size_t(i) * 2 + 1] = int16_t(-v / 2);
  }
  std::vector<uint8_t> wire = encodeImaAdpcm(pcm.data(), size_t(frames), 2);
  std::vector<int16_t> out;
  CHECK(dec.decode(ByteView(wire), out));
  CHECK_EQ(out.size(), pcm.size());

  double err = 0;
  for (size_t i = 0; i < pcm.size(); ++i) err += std::abs(int(out[i]) - int(pcm[i]));
  err /= double(pcm.size());
  CHECK(err < 900.0);  // 4-bit ADPCM quantization

  // Mono is handled as well.
  AudioFormat mono = f;
  mono.channels = 1;
  dec.setFormat(mono);
  std::vector<int16_t> monoPcm(256);
  for (int i = 0; i < 256; ++i) monoPcm[size_t(i)] = int16_t(i * 100);
  wire = encodeImaAdpcm(monoPcm.data(), monoPcm.size(), 1);
  CHECK(dec.decode(ByteView(wire), out));
  CHECK_EQ(out.size(), monoPcm.size());
}

TEST(lossless_is_announced_but_not_decoded) {
  AudioFormat f;
  f.rate = 48000;
  f.channels = 2;
  f.format = 2;
  AudioDecoder dec;
  dec.setFormat(f);
  std::vector<int16_t> out;
  std::vector<uint8_t> wire(64, 0x5a);
  CHECK(!dec.decode(ByteView(wire), out));
}

TEST(peak_meter) {
  int16_t silence[8] = {0};
  CHECK(peakDb(silence, 8) <= -99.0f);
  int16_t half[2] = {16384, -16384};
  float db = peakDb(half, 2);
  CHECK(db > -6.1f && db < -6.0f);
  int16_t full[2] = {32767, 0};
  CHECK(peakDb(full, 2) > -0.01f);
}

TEST_MAIN()
