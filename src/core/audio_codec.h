// Wire audio decoding, matching the protocol of the original 1.5.0 player.
//
// One 0x0F payload is:
//   u64  timestamp (stream frame position)
//   u16  frame count (1..8192)
//   ...  codec payload for that many frames
//
// Codec 0 is interleaved signed 16-bit PCM. Codec 1 is IMA ADPCM with a
// four-byte (predictor, step index, reserved) header per channel followed by
// channel-interleaved nibbles. Codec 2 is the player's lossless subframe format.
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

  // Decodes one complete 0x0F payload into interleaved int16 samples at
  // format().rate.
  bool decode(ByteView payload, std::vector<int16_t>& out);

 private:
  AudioFormat format_;
};

// Peak level over an interleaved buffer, in dBFS (-100 for silence).
float peakDb(const int16_t* samples, size_t count);

// Test/utility helper: encode PCM16 into the player's IMA ADPCM layout.
std::vector<uint8_t> encodeImaAdpcm(const int16_t* interleaved, size_t frames, int channels);

}  // namespace mpc
