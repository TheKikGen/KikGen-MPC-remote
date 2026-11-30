// Wire audio decoding: PCM 16-bit and IMA ADPCM (4-bit), plus level metering.
#pragma once

#include <cstdint>
#include <vector>

#include "core/protocol.h"

namespace mpc {

class AudioDecoder {
 public:
  void reset();
  void setFormat(const AudioFormat& format);
  AudioFormat format() const { return format_; }

  // Decodes one audio payload into interleaved int16 samples at format().rate:
  // PCM 16-bit, IMA ADPCM and the FLAC-based "Lossless" format (see
  // docs/PROTOCOL.md for the packet layout).
  bool decode(ByteView payload, std::vector<int16_t>& out);

 private:
  bool decodeFlac(ByteView payload, std::vector<int16_t>& out);

  AudioFormat format_;
  std::vector<int> imaIndex_;
  std::vector<int> imaPrev_;
  uint32_t flacFrame_ = 0;
};

// Peak level over an interleaved buffer, in dBFS (-100 for silence).
float peakDb(const int16_t* samples, size_t count);

// Test/utility helper: encode PCM16 into the assumed IMA ADPCM block layout.
std::vector<uint8_t> encodeImaAdpcm(const int16_t* interleaved, size_t frames, int channels);

}  // namespace mpc
