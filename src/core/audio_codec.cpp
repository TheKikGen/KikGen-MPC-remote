#include "core/audio_codec.h"

#include <cstring>

#include "dr_flac.h"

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
  if (format_.format == 0) {
    // PCM 16-bit little-endian, interleaved, behind a 2-byte counter.
    if (payload.size <= 2) return false;
    const uint8_t* p = payload.data + 2;
    const size_t bytes = payload.size - 2;
    if (bytes % 2) return false;
    size_t count = bytes / 2;
    out.resize(count);
    for (size_t i = 0; i < count; ++i) {
      out[i] = int16_t(p[2 * i] | (p[2 * i + 1] << 8));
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
  if (format_.format == 2) {
    // The client asks for PCM (see encodeClientState); a device that ignores
    // the request and streams "lossless" would otherwise play garbage.
    return decodeFlac(payload, out);
  }
  return false;
}

namespace {

uint8_t flacCrc8(const uint8_t* data, size_t size) {
  uint8_t crc = 0;
  for (size_t i = 0; i < size; ++i) {
    crc ^= data[i];
    for (int b = 0; b < 8; ++b) crc = uint8_t((crc & 0x80) ? (crc << 1) ^ 0x07 : (crc << 1));
  }
  return crc;
}

uint16_t flacCrc16(const uint8_t* data, size_t size) {
  uint16_t crc = 0;
  for (size_t i = 0; i < size; ++i) {
    crc ^= uint16_t(data[i]) << 8;
    for (int b = 0; b < 8; ++b)
      crc = uint16_t((crc & 0x8000) ? (crc << 1) ^ 0x8005 : (crc << 1));
  }
  return crc;
}

void appendUtf8Number(std::vector<uint8_t>& out, uint32_t value) {
  if (value < 0x80) {
    out.push_back(uint8_t(value));
  } else if (value < 0x800) {
    out.push_back(uint8_t(0xC0 | (value >> 6)));
    out.push_back(uint8_t(0x80 | (value & 0x3F)));
  } else if (value < 0x10000) {
    out.push_back(uint8_t(0xE0 | (value >> 12)));
    out.push_back(uint8_t(0x80 | ((value >> 6) & 0x3F)));
    out.push_back(uint8_t(0x80 | (value & 0x3F)));
  } else {
    out.push_back(uint8_t(0xF0 | (value >> 18)));
    out.push_back(uint8_t(0x80 | ((value >> 12) & 0x3F)));
    out.push_back(uint8_t(0x80 | ((value >> 6) & 0x3F)));
    out.push_back(uint8_t(0x80 | (value & 0x3F)));
  }
}

}  // namespace

bool AudioDecoder::decodeFlac(ByteView payload, std::vector<int16_t>& out) {
  // Packet layout (see docs/PROTOCOL.md):
  //   u32 sample counter, u32 flags, u16 frames, u16 unknown, FLAC subframe data
  constexpr size_t kHeader = 12;
  if (payload.size <= kHeader + 2) return false;
  uint16_t frames = uint16_t(payload.data[8] | (payload.data[9] << 8));
  if (frames == 0) return false;

  // Rebuild a one-frame FLAC stream: marker, STREAMINFO, frame, so the decoder
  // sees a self-contained unit and no frame numbering has to line up.
  std::vector<uint8_t> stream;
  stream.reserve(kHeader + payload.size + 64);
  stream.insert(stream.end(), {'f', 'L', 'a', 'C'});
  stream.push_back(0x80);  // last metadata block, STREAMINFO
  stream.insert(stream.end(), {0x00, 0x00, 0x22});
  const size_t blockSize = frames;
  stream.push_back(uint8_t(blockSize >> 8));
  stream.push_back(uint8_t(blockSize & 0xFF));
  stream.push_back(uint8_t(blockSize >> 8));
  stream.push_back(uint8_t(blockSize & 0xFF));
  stream.insert(stream.end(), 6, 0x00);  // min/max frame size unknown
  const uint64_t packed = (uint64_t(format_.rate ? format_.rate : 44100) << 44) |
                          (uint64_t(0) << 41) |  // mono: the device sends one subframe
                          (uint64_t(15) << 36);  // 16 bits per sample
  for (int i = 7; i >= 0; --i) stream.push_back(uint8_t((packed >> (i * 8)) & 0xFF));
  stream.insert(stream.end(), 16, 0x00);  // MD5 unknown

  // Frame header: sync, fixed blocking, explicit 16-bit block size, 44.1 kHz,
  // mono, 16-bit.
  const size_t headerStart = stream.size();
  stream.push_back(0xFF);
  stream.push_back(0xF8);
  stream.push_back(uint8_t((7 << 4) | 9));  // block size code 7, sample rate 44100
  stream.push_back(uint8_t(4 << 1));        // mono, 16-bit
  appendUtf8Number(stream, flacFrame_++);
  stream.push_back(uint8_t((blockSize - 1) >> 8));
  stream.push_back(uint8_t((blockSize - 1) & 0xFF));
  stream.push_back(flacCrc8(stream.data() + headerStart, stream.size() - headerStart));

  const size_t bodyStart = stream.size();
  stream.insert(stream.end(), payload.data + kHeader, payload.data + payload.size);
  const uint16_t crc = flacCrc16(stream.data() + headerStart, stream.size() - bodyStart +
                                                                   (bodyStart - headerStart));
  stream.push_back(uint8_t(crc >> 8));
  stream.push_back(uint8_t(crc & 0xFF));

  drflac* flac = drflac_open_memory(stream.data(), stream.size(), nullptr);
  if (!flac) return false;
  std::vector<int16_t> mono;
  mono.resize(size_t(frames));
  drflac_uint64 got = drflac_read_pcm_frames_s16(flac, frames, mono.data());
  drflac_close(flac);
  if (got == 0) return false;

  // The device announces two channels but sends one subframe; duplicate it.
  const int channels = format_.channels > 1 ? 2 : 1;
  out.resize(size_t(got) * size_t(channels));
  for (size_t i = 0; i < size_t(got); ++i)
    for (int c = 0; c < channels; ++c) out[i * size_t(channels) + size_t(c)] = mono[i];
  return true;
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
