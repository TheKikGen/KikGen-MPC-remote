// Decouples the network thread from the audio device.
//
// The client thread only appends decoded frames to a ring buffer; a dedicated
// thread feeds the sink. That removes the blocking write from the socket path,
// absorbs the jitter of the packets and, because the fill level is fed back
// into the resampling ratio, keeps a slow clock difference between the device
// and the stream from draining or overflowing the buffer over time.
#pragma once

#include <algorithm>
#include <atomic>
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
    if (running_) return;
    stop_ = false;
    running_ = true;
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
    const double nominalRatio = streamRate_ ? double(streamRate_) / double(sinkRate_ ? sinkRate_ : streamRate_)
                                            : 1.0;
    resampler_.prepare(size_t(channels_));
    resampler_.setRatio(nominalRatio);
    std::vector<int16_t> chunk;
    std::vector<int16_t> pulled;
    std::vector<int16_t> window;

    while (!stop_) {
      // Fill level drives a slow ratio trim (a few hundred ppm) so the ring
      // cannot drift away over minutes; inside the dead band the nominal ratio
      // is used, which at 44.1 kHz to 44.1 kHz means untouched samples.
      size_t level = 0;
      {
        plat::LockGuard lock(mu_);
        level = count_;
      }
      double ratio = nominalRatio;
      if (targetFrames_ > 0) {
        const double error = double(level) - double(targetFrames_);
        const double band = double(targetFrames_) * 0.10;
        if (error > band)
          ratio = nominalRatio * 1.0002;
        else if (error < -band)
          ratio = nominalRatio * 0.9998;
      }
      resampler_.setRatio(ratio);

      const size_t outFrames = kStepFrames;
      const size_t want = resampler_.inputFramesFor(outFrames);
      size_t carryFrames = carry_.size() / size_t(channels_);
      if (carryFrames > want) {
        carry_.erase(carry_.begin(),
                     carry_.begin() + std::ptrdiff_t((carryFrames - want) * size_t(channels_)));
        carryFrames = want;
      }
      const size_t need = want - carryFrames;

      pulled.clear();
      if (need > 0) {
        bool enough = false;
        {
          plat::LockGuard lock(mu_);
          enough = count_ >= need;
          if (enough) {
            pulled.resize(need * size_t(channels_));
            for (size_t i = 0; i < need; ++i) {
              const size_t src = read_ * size_t(channels_);
              for (size_t c = 0; c < size_t(channels_); ++c)
                pulled[i * size_t(channels_) + c] = ring_[src + c];
              read_ = (read_ + 1) % capacityFrames_;
              --count_;
            }
          }
        }
        if (!enough) {
          // Keep the overlap for the next attempt; never drop frames just
          // because the producer has not delivered the next packet yet.
          plat::sleepMs(1);
          continue;
        }
      }

      window.clear();
      window.reserve(want * size_t(channels_));
      window.insert(window.end(), carry_.begin(), carry_.end());
      window.insert(window.end(), pulled.begin(), pulled.end());
      if (window.size() != want * size_t(channels_)) continue;

      float peak = 0.0f;
      for (int16_t v : window) {
        const float f = v < 0 ? float(-v) / 32768.0f : float(v) / 32768.0f;
        if (f > peak) peak = f;
      }
      {
        plat::LockGuard lock(mu_);
        if (peak > peak_) peak_ = peak;
      }

      resampler_.process(window.data(), want, outFrames, chunk);
      const size_t consumed = std::min(want, resampler_.consumedFrames());
      carry_.assign(window.begin() + std::ptrdiff_t(consumed * size_t(channels_)),
                    window.end());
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
  std::vector<int16_t> carry_;
  size_t read_ = 0;
  size_t write_ = 0;
  size_t count_ = 0;
  size_t dropped_ = 0;
  uint64_t lastSpliceMs_ = 0;
  float peak_ = 0.0f;
  std::atomic<bool> stop_{false};
  std::atomic<bool> running_{false};
  bool dumpChecked_ = false;
  std::string dumpPath_;
  FILE* dumpFile_ = nullptr;
  Resampler resampler_;
};

}  // namespace mpc
