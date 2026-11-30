#include "core/audio_codec.h"

#include <cmath>
#include <cstring>

namespace mpc {
namespace {

const int kIndexTable[16] = {-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8};

const int kStepTable[89] = {
    7,     8,     9,     10,    11,    12,    13,    14,    16,    17,    19,   21,
    23,    25,    28,    31,    34,    37,    41,    45,    50,    55,    60,   66,
    73,    80,    88,    97,    107,   118,   130,   143,   157,   173,   190,  209,
    230,   253,   279,   307,   337,   371,   408,   449,   494,   544,   598,  658,
    724,   796,   876,   963,   1060,  1166,  1282,  1411,  1552,  1707,  1878, 2066,
    2272,  2499,  2749,  3024,  3327,  3660,  4026,  4428,  4871,  5358,  5894, 6484,
    7132,  7845,  8630,  9493,  10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350,
    22385, 24623, 27086, 29794, 32767};

inline int16_t clamp16(int v) { return int16_t(v < -32768 ? -32768 : (v > 32767 ? 32767 : v)); }

int16_t imaStep(int nibble, int& predictor, int& index) {
  int step = kStepTable[index];
  int diff = step >> 3;
  if (nibble & 1) diff += step >> 2;
  if (nibble & 2) diff += step >> 1;
  if (nibble & 4) diff += step;
  if (nibble & 8) diff = -diff;
  predictor = clamp16(predictor + diff);
  index += kIndexTable[nibble & 15];
  if (index < 0) index = 0;
  if (index > 88) index = 88;
  return int16_t(predictor);
}

int imaEncodeSample(int16_t sample, int& predictor, int& index) {
  int step = kStepTable[index];
  int diff = sample - predictor;
  int sign = 0;
  if (diff < 0) {
    sign = 8;
    diff = -diff;
  }
  int nibble = 0;
  int vpdiff = step >> 3;
  if (diff >= step) {
    nibble |= 4;
    diff -= step;
    vpdiff += step;
  }
  if (diff >= (step >> 1)) {
    nibble |= 2;
    diff -= step >> 1;
    vpdiff += step >> 1;
  }
  if (diff >= (step >> 2)) {
    nibble |= 1;
    vpdiff += step >> 2;
  }
  predictor = clamp16(predictor + (sign ? -vpdiff : vpdiff));
  index += kIndexTable[nibble];
  if (index < 0) index = 0;
  if (index > 88) index = 88;
  return nibble | sign;
}

}  // namespace

void AudioDecoder::reset() {
  imaIndex_.clear();
  imaPrev_.clear();
}

void AudioDecoder::setFormat(const AudioFormat& format) {
  format_ = format;
  imaIndex_.assign(format.channels ? format.channels : 1, 0);
  imaPrev_.assign(format.channels ? format.channels : 1, 0);
}

bool AudioDecoder::decode(ByteView payload, std::vector<int16_t>& out) {
  out.clear();
  const int channels = int(format_.channels);
  if (channels < 1) return false;
  if (format_.format == 0) {  // PCM 16-bit little-endian, interleaved
    if (payload.size % 2) return false;
    size_t count = payload.size / 2;
    out.resize(count);
    for (size_t i = 0; i < count; ++i) {
      out[i] = int16_t(payload.data[2 * i] | (payload.data[2 * i + 1] << 8));
    }
    return true;
  }
  if (format_.format == 1) {  // IMA ADPCM, interleaved nibbles per channel block
    const size_t headerBytes = size_t(channels) * 4;
    if (payload.size <= headerBytes) return false;
    const size_t nibbleBytes = payload.size - headerBytes;
    if (nibbleBytes % size_t(channels) != 0) return false;
    const size_t perChannelBytes = nibbleBytes / size_t(channels);
    const size_t frames = perChannelBytes * 2;
    out.assign(frames * size_t(channels), 0);
    for (int c = 0; c < channels; ++c) {
      const uint8_t* p = payload.data + size_t(c) * 4;
      int predictor = int(int16_t(uint16_t(p[0] | (p[1] << 8))));
      int index = p[2];
      if (index > 88) index = 88;
      const uint8_t* nib = payload.data + headerBytes + size_t(c) * perChannelBytes;
      for (size_t i = 0; i < frames; ++i) {
        uint8_t byte = nib[i / 2];
        int n = (i & 1) ? (byte >> 4) : (byte & 15);
        out[i * size_t(channels) + size_t(c)] = imaStep(n, predictor, index);
      }
    }
    return true;
  }
  // format 2 ("lossless") is announced by devices but its framing is unknown.
  return false;
}

float peakDb(const int16_t* samples, size_t count) {
  int peak = 0;
  for (size_t i = 0; i < count; ++i) {
    int v = samples[i] < 0 ? -int(samples[i]) : int(samples[i]);
    if (v > peak) peak = v;
  }
  if (peak <= 0) return -100.0f;
  float db = 20.0f * std::log10(float(peak) / 32768.0f);
  return db < -100.0f ? -100.0f : db;
}

std::vector<uint8_t> encodeImaAdpcm(const int16_t* interleaved, size_t frames, int channels) {
  std::vector<uint8_t> out;
  if (channels < 1 || frames == 0) return out;
  const size_t headerBytes = size_t(channels) * 4;
  const size_t perChannelBytes = (frames + 1) / 2;
  out.assign(headerBytes + size_t(channels) * perChannelBytes, 0);

  std::vector<int> predictor(size_t(channels), 0), index(size_t(channels), 0);
  for (int c = 0; c < channels; ++c) {
    predictor[size_t(c)] = interleaved[c];
    size_t base = size_t(c) * 4;
    out[base] = uint8_t(uint16_t(interleaved[c]) & 0xff);
    out[base + 1] = uint8_t(uint16_t(interleaved[c]) >> 8);
    out[base + 2] = 0;
    out[base + 3] = 0;
  }
  for (int c = 0; c < channels; ++c) {
    uint8_t* block = out.data() + headerBytes + size_t(c) * perChannelBytes;
    for (size_t i = 0; i < frames; ++i) {
      int n = imaEncodeSample(interleaved[i * size_t(channels) + size_t(c)],
                              predictor[size_t(c)], index[size_t(c)]);
      if (i & 1)
        block[i / 2] = uint8_t(block[i / 2] | (n << 4));
      else
        block[i / 2] = uint8_t(block[i / 2] | n);
    }
  }
  return out;
}

}  // namespace mpc
