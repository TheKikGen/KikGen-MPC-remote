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

  // Decodes one audio payload into interleaved int16 samples at format().rate.
  // The IMA ADPCM block layout is documented in docs/PROTOCOL.md (assumed).
  bool decode(ByteView payload, std::vector<int16_t>& out);

 private:
  AudioFormat format_;
  std::vector<int> imaIndex_;
  std::vector<int> imaPrev_;
};

// Peak level over an interleaved buffer, in dBFS (-100 for silence).
float peakDb(const int16_t* samples, size_t count);

// Test/utility helper: encode PCM16 into the assumed IMA ADPCM block layout.
std::vector<uint8_t> encodeImaAdpcm(const int16_t* interleaved, size_t frames, int channels);

}  // namespace mpc
