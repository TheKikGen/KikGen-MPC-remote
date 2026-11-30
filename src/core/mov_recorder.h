// QuickTime (.mov) recorder: Motion JPEG video + 16-bit PCM audio.
// Mirrors VideoRecorder of the original (same atoms, same 'jpeg'/'sowt' codecs).
#pragma once

#include <cstdint>
#include <string>

namespace mpc {

class MovRecorder {
 public:
  MovRecorder();
  ~MovRecorder();

  bool open(const std::string& path, int width, int height, int fps, std::string& error);
  bool setAudioFormat(uint32_t sampleRate, uint8_t channels);
  void addFrame(const uint8_t* rgb, int jpegQuality);
  void addAudio(const int16_t* interleaved, size_t frames);
  bool close();
  void abort();

  bool isOpen() const;
  uint32_t frameCount() const;

 private:
  struct Impl;
  Impl* impl_;
};

}  // namespace mpc
