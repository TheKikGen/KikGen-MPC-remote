// macOS audio output backend (CoreAudio, AudioToolbox's AudioQueue).
//
// A queue of a few small PCM buffers is kept alive; write() fills the next free
// one and enqueues it. When the device has no free buffer the samples are
// dropped, which is what a viewer wants (keep latency low rather than grow a
// backlog).

#if defined(MPC_WITH_COREAUDIO)

#include <AudioToolbox/AudioToolbox.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

#include "platform/platform.h"

namespace plat {
namespace {

constexpr int kBufferCount = 4;
constexpr size_t kFramesPerBuffer = 1024;

class CoreAudioSink : public AudioSink {
 public:
  ~CoreAudioSink() override { close(); }

  bool open(uint32_t rate, uint8_t channels, std::string& error,
            const std::string& device, uint32_t bufferFrames) override {
    (void)device;  // AudioQueue always follows the system output device
    close();
    if (rate == 0) rate = 48000;
    if (channels == 0) channels = 2;
    rate_ = rate;
    channels_ = channels;

    AudioStreamBasicDescription format{};
    format.mSampleRate = double(rate_);
    format.mFormatID = kAudioFormatLinearPCM;
    format.mFormatFlags = kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked;
    format.mBytesPerPacket = UInt32(2 * channels_);
    format.mFramesPerPacket = 1;
    format.mBytesPerFrame = UInt32(2 * channels_);
    format.mChannelsPerFrame = channels_;
    format.mBitsPerChannel = 16;

    OSStatus status = AudioQueueNewOutput(&format, &CoreAudioSink::onBuffer, this, nullptr, nullptr,
                                         0, &queue_);
    if (status != noErr || !queue_) {
      error = "AudioQueueNewOutput failed (" + std::to_string(int(status)) + ")";
      queue_ = nullptr;
      return false;
    }

    buffers_.resize(kBufferCount);
    free_.assign(kBufferCount, true);
    for (int i = 0; i < kBufferCount; ++i) {
      const size_t framesPerBuffer = bufferFrames ? size_t(bufferFrames) : size_t(kFramesPerBuffer);
      bufferBytes_ = UInt32(framesPerBuffer * size_t(2) * size_t(channels_));
      status = AudioQueueAllocateBuffer(queue_, bufferBytes_, &buffers_[size_t(i)]);
      if (status != noErr) {
        error = "AudioQueueAllocateBuffer failed (" + std::to_string(int(status)) + ")";
        close();
        return false;
      }
    }
    status = AudioQueueStart(queue_, nullptr);
    if (status != noErr) {
      error = "AudioQueueStart failed (" + std::to_string(int(status)) + ")";
      close();
      return false;
    }
    open_ = true;
    return true;
  }

  void write(const int16_t* interleaved, size_t frames) override {
    if (!open_ || !queue_ || !interleaved || frames == 0) return;
    const size_t frameBytes = size_t(2) * size_t(channels_);
    // Track the peak here so the meter keeps working without a callback.
    for (size_t i = 0; i < frames * size_t(channels_); ++i) {
      const float v = std::fabs(float(interleaved[i]) / 32768.0f);
      if (v > peak_) peak_ = v;
    }
    size_t offset = 0;
    while (offset < frames) {
      int slot = -1;
      {
        LockGuard lock(mu_);
        for (int i = 0; i < int(free_.size()); ++i) {
          if (free_[size_t(i)]) {
            slot = i;
            free_[size_t(i)] = false;
            break;
          }
        }
      }
      if (slot < 0) return;  // no free buffer: drop the rest
      const size_t chunk = std::min(frames - offset, kFramesPerBuffer);
      AudioQueueBufferRef buffer = buffers_[size_t(slot)];
      std::memcpy(buffer->mAudioData, interleaved + offset * size_t(channels_),
                  chunk * frameBytes);
      buffer->mAudioDataByteSize = UInt32(chunk * frameBytes);
      if (AudioQueueEnqueueBuffer(queue_, buffer, 0, nullptr) != noErr) {
        LockGuard lock(mu_);
        free_[size_t(slot)] = true;
        return;
      }
      offset += chunk;
    }
  }

  void close() override {
    if (queue_) {
      AudioQueueStop(queue_, true);
      AudioQueueDispose(queue_, true);
      queue_ = nullptr;
    }
    buffers_.clear();
    free_.clear();
    open_ = false;
  }

  float peakDb() override {
    float peak = peak_;
    peak_ = 0.0f;
    if (peak <= 0.0001f) return -100.0f;
    return 20.0f * std::log10(peak);
  }

 private:
  static void onBuffer(void* user, AudioQueueRef queue, AudioQueueBufferRef buffer) {
    auto* self = static_cast<CoreAudioSink*>(user);
    if (!self || !queue) return;
    for (size_t i = 0; i < self->buffers_.size(); ++i) {
      if (self->buffers_[i] == buffer) {
        LockGuard lock(self->mu_);
        self->free_[i] = true;
        break;
      }
    }
  }

  AudioQueueRef queue_ = nullptr;
  std::vector<AudioQueueBufferRef> buffers_;
  std::vector<bool> free_;
  Mutex mu_;
  uint32_t rate_ = 48000;
  uint8_t channels_ = 2;
  UInt32 bufferBytes_ = 0;
  float peak_ = 0.0f;
  bool open_ = false;
};

}  // namespace

AudioSink* AudioSink::create() { return new CoreAudioSink(); }

std::vector<AudioDeviceInfo> listAudioDevices() {
  // AudioQueue plays to the current system output; CoreAudio's device list
  // would need AudioObjectGetPropertyData, which is not wired up yet.
  return {{"", "System output"}};
}

}  // namespace plat

#endif  // MPC_WITH_COREAUDIO
