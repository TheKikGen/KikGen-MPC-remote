#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

#include "audio_flac_fixture.h"
#include "core/audio_codec.h"
#include "core/bytes.h"
#include "test_util.h"

using namespace mpc;

namespace {

// Every 0x0F payload starts with an 8-byte stream position and a u16 frame
// count, then the codec payload. This is the framing of viewer 1.5.0.
std::vector<uint8_t> audioPacket(uint64_t timestamp, uint16_t frames,
                                 const std::vector<uint8_t>& body) {
  Writer w;
  w.u64(timestamp);
  w.u16(frames);
  w.bytes(ByteView(body));
  return w.data();
}

AudioFormat format(uint32_t rate, uint8_t channels, uint8_t codec) {
  AudioFormat f;
  f.rate = rate;
  f.channels = channels;
  f.format = codec;
  f.valid = true;
  return f;
}

}  // namespace

TEST(pcm16_passthrough) {
  AudioFormat f = format(48000, 2, 0);
  AudioDecoder dec;
  dec.setFormat(f);

  const int16_t samples[6] = {100, -100, 2000, -2000, 32767, -32768};
  Writer body;
  for (int16_t sample : samples) body.u16(uint16_t(sample));
  const std::vector<uint8_t> wire = audioPacket(0x0102030405060708ULL, 3, body.data());

  std::vector<int16_t> out;
  CHECK(dec.decode(ByteView(wire), out));
  CHECK_EQ(out.size(), size_t(6));
  for (int i = 0; i < 6; ++i) CHECK_EQ(int(out[size_t(i)]), int(samples[i]));

  // A byte count that does not match the declared frame count is rejected.
  std::vector<uint8_t> odd = wire;
  odd.pop_back();
  CHECK(!dec.decode(ByteView(odd), out));

  // The old "2-byte counter" layout is not a valid packet.
  Writer legacy;
  legacy.u16(0x6b80);
  for (int16_t sample : samples) legacy.u16(uint16_t(sample));
  CHECK(!dec.decode(ByteView(legacy.data()), out));
}

TEST(pcm16_uses_the_declared_frame_count) {
  AudioFormat f = format(44100, 2, 0);
  AudioDecoder dec;
  dec.setFormat(f);

  // A packet whose header says 2 frames but which carries 3 must be rejected.
  Writer body;
  for (int i = 0; i < 6; ++i) body.u16(uint16_t(1000 + i));
  std::vector<uint8_t> wire = audioPacket(1234, 2, body.data());
  std::vector<int16_t> out;
  CHECK(!dec.decode(ByteView(wire), out));
}

TEST(pcm16_44100_device_packet) {
  // The Force/MPC packet seen in the field: 44100 Hz stereo, 384 frames in a
  // 1546-byte payload. The old 2-byte-counter decoder produced 772 samples;
  // the correct count is 768.
  AudioFormat f = format(44100, 2, 0);
  AudioDecoder dec;
  dec.setFormat(f);
  Writer body;
  for (int i = 0; i < 384 * 2; ++i) body.u16(uint16_t((i * 37) % 60000));
  const std::vector<uint8_t> wire = audioPacket(22680192, 384, body.data());
  CHECK_EQ(wire.size(), size_t(10 + 384 * 2 * 2));
  std::vector<int16_t> out;
  CHECK(dec.decode(ByteView(wire), out));
  CHECK_EQ(out.size(), size_t(768));
}

TEST(ima_adpcm_exact_layout) {
  AudioFormat f = format(48000, 2, 1);
  AudioDecoder dec;
  dec.setFormat(f);

  // Two channels, three frames. The header carries the first (predictor)
  // frame. Nibbles are interleaved by frame: frame 1 channel 0, frame 1
  // channel 1, frame 2 channel 0, frame 2 channel 1.
  std::vector<uint8_t> body = {
      0xe8, 0x03, 0x00, 0x00,  // channel 0: predictor 1000, index 0
      0x18, 0xfc, 0x00, 0x00,  // channel 1: predictor -1000, index 0
      0x40,                    // nibbles: 0, 4
      0x00,                    // nibbles: 0, 0
  };
  const std::vector<uint8_t> wire = audioPacket(7, 3, body);
  std::vector<int16_t> out;
  CHECK(dec.decode(ByteView(wire), out));
  const int expected[6] = {1000, -1000, 1000, -993, 1000, -992};
  CHECK_EQ(out.size(), size_t(6));
  for (int i = 0; i < 6; ++i) CHECK_EQ(int(out[size_t(i)]), expected[i]);
}

TEST(ima_adpcm_roundtrip) {
  AudioFormat f = format(48000, 2, 1);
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
  const std::vector<uint8_t> body = encodeImaAdpcm(pcm.data(), size_t(frames), 2);
  const std::vector<uint8_t> wire = audioPacket(1234, uint16_t(frames), body);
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
  const std::vector<uint8_t> monoBody = encodeImaAdpcm(monoPcm.data(), monoPcm.size(), 1);
  const std::vector<uint8_t> monoWire = audioPacket(0, 256, monoBody);
  CHECK(dec.decode(ByteView(monoWire), out));
  CHECK_EQ(out.size(), monoPcm.size());
}

TEST(lossless_is_decoded_bit_exactly) {
  // Real payloads from a Force: 10-byte packet header followed by one
  // predictive/Rice subframe per channel.
  AudioFormat f = format(44100, 2, 2);
  AudioDecoder dec;
  dec.setFormat(f);
  std::vector<int16_t> out;
  struct Packet {
    const uint8_t* data;
    size_t size;
    int frames;
    int first[4];
  } packets[] = {
      {mpc_test::kFlacPayload0, mpc_test::kFlacPayload0Size, 256, {13745, 13748, 13727, 13730}},
      {mpc_test::kFlacPayload1, mpc_test::kFlacPayload1Size, 256, {-23684, -23690, -23098, -23105}},
      {mpc_test::kFlacPayload2, mpc_test::kFlacPayload2Size, 384, {5104, 5115, 5184, 5190}},
      {mpc_test::kFlacPayload3, mpc_test::kFlacPayload3Size, 384, {4858, 4855, 4885, 4887}},
  };
  for (const Packet& p : packets) {
    CHECK(dec.decode(ByteView(p.data, p.size), out));
    CHECK_EQ(out.size(), size_t(p.frames) * 2);
    for (int i = 0; i < 4; ++i) CHECK_EQ(int(out[size_t(i)]), p.first[i]);
    int peak = 0;
    for (int16_t v : out) peak = std::max(peak, std::abs(int(v)));
    CHECK(peak > 1000);  // real audio, not silence
  }
}

TEST(lossless_rejects_truncated_packet) {
  AudioFormat f = format(48000, 2, 2);
  AudioDecoder dec;
  dec.setFormat(f);
  std::vector<int16_t> out;
  std::vector<uint8_t> wire(8, 0x5a);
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
