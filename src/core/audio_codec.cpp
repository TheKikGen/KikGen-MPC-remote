#include "core/audio_codec.h"

#include <cmath>
#include <cstring>

namespace mpc {
namespace {

const int kIndexTable[8] = {-1, -1, -1, -1, 2, 4, 6, 8};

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
  index += kIndexTable[nibble & 7];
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
  index += kIndexTable[nibble & 7];
  if (index < 0) index = 0;
  if (index > 88) index = 88;
  return nibble | sign;
}

// Reads 21 bits of a lossless residual escape value, least significant bit
// first. The player reads these bits in three 7-bit groups.
bool readEscape(uint32_t& bits, const uint8_t* data, size_t totalBits, size_t& bitPos) {
  uint32_t value = 0;
  for (int i = 0; i < 21; ++i) {
    if (bitPos >= totalBits) return false;
    value |= uint32_t((data[bitPos >> 3] >> (bitPos & 7)) & 1) << i;
    ++bitPos;
  }
  bits = value;
  return true;
}

// Codec 2: independent per-channel subframes. The coding is FLAC-like but has
// its own one-byte header and u16 payload length:
//   bit 7      0x80 = raw int16 samples, no prediction
//   bits 4..5  predictor order (0..3)
//   bits 0..3  Rice parameter (0..15)
// The Rice quotient is written as unary ones followed by a zero (the inverse
// of the conventional Rice convention). A quotient of 24 is followed by a
// 21-bit escape value instead of a terminator.
bool decodeLossless(ByteView data, int channels, uint16_t frames, std::vector<int16_t>& out) {
  if (channels < 1 || frames == 0) return false;
  out.assign(size_t(frames) * size_t(channels), 0);
  std::vector<int16_t> channel(static_cast<size_t>(frames));
  size_t pos = 0;

  for (int c = 0; c < channels; ++c) {
    if (data.size - pos < 3) return false;
    const uint8_t header = data[pos];
    const uint16_t length = uint16_t(data[pos + 1]) | (uint16_t(data[pos + 2]) << 8);
    pos += 3;
    if (data.size - pos < length) return false;
    const uint8_t* chunk = data.data + pos;
    pos += length;

    if ((header & 0x40) != 0) return false;
    if ((header & 0x80) != 0) {
      if (header != 0x80 || length != uint32_t(frames) * 2u) return false;
      for (uint16_t i = 0; i < frames; ++i) {
        channel[i] = int16_t(uint16_t(chunk[size_t(i) * 2]) |
                             (uint16_t(chunk[size_t(i) * 2 + 1]) << 8));
      }
    } else {
      const int order = (header >> 4) & 3;
      const int rice = header & 0x0f;
      if (frames <= order || length < order * 2) return false;
      for (int i = 0; i < order; ++i) {
        channel[size_t(i)] = int16_t(uint16_t(chunk[size_t(i) * 2]) |
                                     (uint16_t(chunk[size_t(i) * 2 + 1]) << 8));
      }

      const uint8_t* bits = chunk + size_t(order) * 2;
      const size_t bitBytes = size_t(length) - size_t(order) * 2;
      const size_t totalBits = bitBytes * 8;
      size_t bitPos = 0;
      for (uint32_t i = uint32_t(order); i < frames; ++i) {
        uint32_t quotient = 0;
        for (;;) {
          if (bitPos >= totalBits) return false;
          const uint32_t bit = (bits[bitPos >> 3] >> (bitPos & 7)) & 1;
          ++bitPos;
          if (bit == 0) break;
          ++quotient;
          if (quotient == 24) break;
        }

        uint32_t coded = 0;
        if (quotient == 24) {
          if (!readEscape(coded, bits, totalBits, bitPos)) return false;
        } else {
          uint32_t remainder = 0;
          for (int n = 0; n < rice; ++n) {
            if (bitPos >= totalBits) return false;
            remainder |= uint32_t((bits[bitPos >> 3] >> (bitPos & 7)) & 1) << n;
            ++bitPos;
          }
          coded = (quotient << rice) | remainder;
        }

        int predictor = 0;
        if (order == 1) {
          predictor = channel[i - 1];
        } else if (order == 2) {
          predictor = 2 * int(channel[i - 1]) - int(channel[i - 2]);
        } else if (order == 3) {
          predictor = 3 * (int(channel[i - 1]) - int(channel[i - 2])) + int(channel[i - 3]);
        }
        const int residual = int(coded >> 1) ^ -int(coded & 1);
        const int value = predictor + residual;
        if (value < -32768 || value > 32767) return false;
        channel[i] = int16_t(value);
      }
      if (((bitPos + 7) >> 3) != bitBytes) return false;
    }

    for (uint16_t i = 0; i < frames; ++i) {
      out[size_t(i) * size_t(channels) + size_t(c)] = channel[i];
    }
  }
  return pos == data.size;
}

}  // namespace

void AudioDecoder::reset() {}

void AudioDecoder::setFormat(const AudioFormat& format) {
  format_ = format;
}

bool AudioDecoder::decode(ByteView payload, std::vector<int16_t>& out) {
  out.clear();
  const int channels = int(format_.channels);
  if (channels < 1 || channels > 8) return false;

  Reader r(payload);
  r.u64();  // stream frame position, used by the player's clock recovery
  const uint16_t frames = r.u16();
  if (!r.ok() || frames < 1 || frames > 8192) return false;
  const ByteView data = r.rest();

  // The original validates the payload size before decoding anything.
  if (format_.format == 0) {
    if (data.size != size_t(frames) * size_t(channels) * 2) return false;
  } else if (format_.format == 1) {
    const size_t nibbles = size_t(frames - 1) * size_t(channels);
    const size_t expected = size_t(channels) * 4 + (nibbles + 1) / 2;
    if (data.size != expected) return false;
  } else if (format_.format == 2) {
    const size_t maxBytes = size_t(frames) * 2 * size_t(channels) + size_t(channels) * 3;
    if (data.size < size_t(channels) * 3 || data.size > maxBytes) return false;
  } else {
    return false;
  }

  if (format_.format == 0) {  // PCM 16-bit little-endian, interleaved
    const size_t count = size_t(frames) * size_t(channels);
    out.resize(count);
    for (size_t i = 0; i < count; ++i) {
      out[i] = int16_t(data[2 * i] | (data[2 * i + 1] << 8));
    }
    return true;
  }

  if (format_.format == 1) {  // IMA ADPCM: per-channel header, interleaved nibbles
    std::vector<int> predictor(static_cast<size_t>(channels));
    std::vector<int> index(static_cast<size_t>(channels));
    out.assign(size_t(frames) * size_t(channels), 0);
    for (int c = 0; c < channels; ++c) {
      const uint8_t* p = data.data + size_t(c) * 4;
      predictor[size_t(c)] = int(int16_t(uint16_t(p[0] | (p[1] << 8))));
      index[size_t(c)] = p[2];
      if (index[size_t(c)] > 88) return false;
      out[size_t(c)] = int16_t(predictor[size_t(c)]);
    }

    const uint8_t* nibbles = data.data + size_t(channels) * 4;
    size_t n = 0;
    for (uint32_t frame = 1; frame < frames; ++frame) {
      for (int c = 0; c < channels; ++c, ++n) {
        const uint8_t byte = nibbles[n >> 1];
        const int nibble = (n & 1) ? (byte >> 4) : (byte & 15);
        out[size_t(frame) * size_t(channels) + size_t(c)] =
            imaStep(nibble, predictor[size_t(c)], index[size_t(c)]);
      }
    }
    return true;
  }

  return decodeLossless(data, channels, frames, out);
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
  const size_t nibbles = (frames - 1) * size_t(channels);
  const size_t nibbleBytes = (nibbles + 1) / 2;
  out.assign(headerBytes + nibbleBytes, 0);

  std::vector<int> predictor(size_t(channels), 0), index(size_t(channels), 0);
  for (int c = 0; c < channels; ++c) {
    predictor[size_t(c)] = interleaved[c];
    size_t base = size_t(c) * 4;
    out[base] = uint8_t(uint16_t(interleaved[c]) & 0xff);
    out[base + 1] = uint8_t(uint16_t(interleaved[c]) >> 8);
    out[base + 2] = 0;
    out[base + 3] = 0;
  }

  uint8_t* nibblesOut = out.data() + headerBytes;
  size_t n = 0;
  for (size_t frame = 1; frame < frames; ++frame) {
    for (int c = 0; c < channels; ++c, ++n) {
      const int nibble = imaEncodeSample(interleaved[frame * size_t(channels) + size_t(c)],
                                         predictor[size_t(c)], index[size_t(c)]);
      if (n & 1)
        nibblesOut[n / 2] = uint8_t(nibblesOut[n / 2] | (nibble << 4));
      else
        nibblesOut[n / 2] = uint8_t(nibblesOut[n / 2] | nibble);
    }
  }
  return out;
}

}  // namespace mpc
