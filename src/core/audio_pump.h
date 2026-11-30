// Decouples the network thread from the audio device.
//
// The client thread only appends decoded frames to a ring buffer; a dedicated
// thread feeds the sink. That removes the blocking write from the socket path,
// absorbs the jitter of the packets and, because the fill level is fed back
// into the resampling ratio, keeps a slow clock difference between the device
// and the stream from draining or overflowing the buffer over time.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "core/resampler.h"
#include "platform/platform.h"

namespace mpc {

class AudioPump : public plat::Thread {
 public:
  // The sink must outlive the pump; it is opened by the caller.
  AudioPump(plat::AudioSink* sink, uint32_t sinkRate, uint32_t streamRate, uint8_t channels,
            size_t capacityFrames = 48000)
      : sink_(sink),
        sinkRate_(sinkRate ? sinkRate : 44100),
        streamRate_(streamRate ? streamRate : 44100),
        channels_(channels ? channels : 1),
        capacityFrames_(capacityFrames) {
    ring_.assign(capacityFrames_ * size_t(channels_), 0);
  }

  ~AudioPump() override { stop(); }

  void startPump() {
    stop_ = false;
    start();
  }

  void stop() {
    if (!running_) return;
    stop_ = true;
    join();
    running_ = false;
  }

  // Called from the network thread; never blocks for long.
  void push(const int16_t* interleaved, size_t frames) {
    if (!interleaved || frames == 0) return;
    plat::LockGuard lock(mu_);
    for (size_t i = 0; i < frames; ++i) {
      if (count_ == capacityFrames_) {  // full: drop the oldest frame
        read_ = (read_ + 1) % capacityFrames_;
        --count_;
        ++dropped_;
      }
      const size_t dst = (write_ * size_t(channels_));
      for (size_t c = 0; c < size_t(channels_); ++c) ring_[dst + c] = interleaved[i * channels_ + c];
      write_ = (write_ + 1) % capacityFrames_;
      ++count_;
    }
  }

  size_t bufferedFrames() const {
    plat::LockGuard lock(mu_);
    return count_;
  }

  // Peak since the previous call, linear 0..1.
  float takePeak() {
    plat::LockGuard lock(mu_);
    const float p = peak_;
    peak_ = 0.0f;
    return p;
  }

  void setTargetFill(size_t frames) { targetFrames_ = frames; }

  // MPC_PUMP_DUMP=file.raw writes exactly what reaches the device, which makes
  // the chain verifiable offline (duration, gaps, discontinuities).
  void dump(const std::vector<int16_t>& data) {
    if (!dumpChecked_) {
      dumpChecked_ = true;
      if (const char* path = std::getenv("MPC_PUMP_DUMP")) dumpPath_ = path;
      if (!dumpPath_.empty()) dumpFile_ = std::fopen(dumpPath_.c_str(), "wb");
    }
    if (dumpFile_) std::fwrite(data.data(), sizeof(int16_t), data.size(), dumpFile_);
  }

 private:
  void run() override {
    running_ = true;
    const double ratio = double(sinkRate_) / double(streamRate_);
    std::vector<int16_t> chunk;
    (void)ratio;

    while (!stop_) {
      // Clock drift: when the ring slowly fills or empties, one frame is
      // dropped or repeated (a 20 microsecond splice, at most four times a
      // second) instead of letting the buffer run dry later on.
      size_t level = 0;
      {
        plat::LockGuard lock(mu_);
        level = count_;
      }
      int splice = 0;  // +1 drop a frame, -1 repeat one
      if (targetFrames_ > 0) {
        const uint64_t now = plat::nowMs();
        if (now - lastSpliceMs_ > 250) {
          const int64_t error = int64_t(level) - int64_t(targetFrames_);
          if (error > int64_t(targetFrames_ / 4)) {
            splice = 1;
            lastSpliceMs_ = now;
          } else if (error < -int64_t(targetFrames_ / 4)) {
            splice = -1;
            lastSpliceMs_ = now;
          }
        }
      }

      // Only real audio is written: injecting silence here would fill the
      // device queue with gaps and chop the sound.
      std::vector<int16_t> block;
      size_t got = 0;
      {
        plat::LockGuard lock(mu_);
        got = count_ < kStepFrames ? count_ : kStepFrames;
        if (got) {
          block.resize(got * size_t(channels_));
          for (size_t i = 0; i < got; ++i) {
            if (splice > 0 && i == got - 1 && count_ > 1) {  // drop this frame
              read_ = (read_ + 1) % capacityFrames_;
              --count_;
            }
            const size_t src = read_ * size_t(channels_);
            for (size_t c = 0; c < size_t(channels_); ++c)
              block[i * size_t(channels_) + c] = ring_[src + c];
            read_ = (read_ + 1) % capacityFrames_;
            --count_;
          }
        }
      }
      if (!got) {
        plat::sleepMs(1);  // nothing to play yet; the device buffer covers it
        continue;
      }

      float peak = 0.0f;
      for (int16_t v : block) {
        const float f = v < 0 ? float(-v) / 32768.0f : float(v) / 32768.0f;
        if (f > peak) peak = f;
      }
      {
        plat::LockGuard lock(mu_);
        if (peak > peak_) peak_ = peak;
      }

      resampler_.process(block.data(), got, int(channels_), ratio, chunk);
      if (!chunk.empty()) {
        dump(chunk);
        sink_->write(chunk.data(), chunk.size() / size_t(channels_));
      }
    }
  }

  plat::AudioSink* sink_ = nullptr;
  uint32_t sinkRate_ = 44100;
  uint32_t streamRate_ = 44100;
  uint8_t channels_ = 2;
  size_t capacityFrames_ = 48000;
  size_t targetFrames_ = 9600;  // 200 ms of audio
  static constexpr size_t kStepFrames = 512;
  mutable plat::Mutex mu_;
  std::vector<int16_t> ring_;
  size_t read_ = 0;
  size_t write_ = 0;
  size_t count_ = 0;
  size_t dropped_ = 0;
  uint64_t lastSpliceMs_ = 0;
  float peak_ = 0.0f;
  bool stop_ = false;
  bool running_ = false;
  bool dumpChecked_ = false;
  std::string dumpPath_;
  FILE* dumpFile_ = nullptr;
  LinearResampler resampler_;
};

}  // namespace mpc
