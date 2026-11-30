// PulseAudio output backend, loaded at run time.
//
// Linux systems reach PulseAudio (or PipeWire's Pulse server) through the ALSA
// "pulse" plugin, which is often missing — WSL only ships the client libraries,
// for example.  To keep the build free of a hard dependency and still play
// sound on those systems, libpulse-simple is opened with dlopen() and the few
// entry points we need are resolved by name.  PULSE_SERVER is honoured by the
// library itself.

#include <dlfcn.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

#include "platform/platform.h"

#if defined(MPC_WITH_ALSA) && !defined(_WIN32) && !defined(__APPLE__)

namespace plat {
namespace {

// Minimal ABI-compatible view of the libpulse-simple types we use.
extern "C" {
struct pa_simple;
struct pa_buffer_attr {
  uint32_t maxlength;
  uint32_t tlength;
  uint32_t prebuf;
  uint32_t minreq;
  uint32_t fragsize;
};

typedef enum {
  PA_STREAM_NODIRECTION = 0,
  PA_STREAM_PLAYBACK = 1,
  PA_STREAM_RECORD = 2,
  PA_STREAM_UPLOAD = 3
} pa_stream_direction_t;

typedef enum {
  PA_SAMPLE_U8 = 0,
  PA_SAMPLE_ALAW = 1,
  PA_SAMPLE_ULAW = 2,
  PA_SAMPLE_S16LE = 3,
  PA_SAMPLE_S16BE = 4,
  PA_SAMPLE_FLOAT32LE = 5,
  PA_SAMPLE_FLOAT32BE = 6
} pa_sample_format_t;

struct pa_sample_spec {
  pa_sample_format_t format;
  uint32_t rate;
  uint8_t channels;
};
}  // extern "C"

using PaSimpleNew = pa_simple* (*)(const char*, const char*, pa_stream_direction_t, const char*,
                                   const char*, const pa_sample_spec*, const void*, const void*,
                                   int*);
using PaSimpleWrite = int (*)(pa_simple*, const void*, size_t, int*);
using PaSimpleDrain = int (*)(pa_simple*, int*);
using PaSimpleFree = void (*)(pa_simple*);
using PaStrError = const char* (*)(int);

struct PulseApi {
  void* handle = nullptr;
  PaSimpleNew simpleNew = nullptr;
  PaSimpleWrite write = nullptr;
  PaSimpleDrain drain = nullptr;
  PaSimpleFree simpleFree = nullptr;
  PaStrError strError = nullptr;

  bool load() {
    if (handle) return true;
    static const char* names[] = {"libpulse-simple.so.0", "libpulse-simple.so"};
    for (const char* name : names) {
      handle = dlopen(name, RTLD_NOW | RTLD_LOCAL);
      if (handle) break;
    }
    if (!handle) return false;
    simpleNew = reinterpret_cast<PaSimpleNew>(dlsym(handle, "pa_simple_new"));
    write = reinterpret_cast<PaSimpleWrite>(dlsym(handle, "pa_simple_write"));
    drain = reinterpret_cast<PaSimpleDrain>(dlsym(handle, "pa_simple_drain"));
    simpleFree = reinterpret_cast<PaSimpleFree>(dlsym(handle, "pa_simple_free"));
    strError = reinterpret_cast<PaStrError>(dlsym(handle, "pa_strerror"));
    if (!simpleNew || !write || !simpleFree || !strError) {
      dlclose(handle);
      handle = nullptr;
      simpleNew = nullptr;
      write = nullptr;
      drain = nullptr;
      simpleFree = nullptr;
      strError = nullptr;
      return false;
    }
    return true;
  }
};

PulseApi& pulseApi() {
  static PulseApi api;
  return api;
}

class PulseSink : public AudioSink {
 public:
  ~PulseSink() override { close(); }

  bool open(uint32_t rate, uint8_t channels, std::string& error,
            const std::string& device, uint32_t bufferFrames) override {
    close();
    PulseApi& api = pulseApi();
    if (!api.load()) {
      error = "libpulse-simple not found";
      return false;
    }
    pa_sample_spec spec{};
    spec.format = PA_SAMPLE_S16LE;
    spec.rate = rate ? rate : 48000;
    spec.channels = channels ? channels : 2;
    const char* sink = (device == "pulse" || device.empty()) ? nullptr : device.c_str();
    int err = 0;
    // The buffer attribute is in bytes; tlength is the target latency.
    pa_buffer_attr attr{};
    pa_buffer_attr* attrPtr = nullptr;
    if (bufferFrames > 0) {
      const uint32_t tlength = bufferFrames * spec.channels * 2u;
      attr.maxlength = tlength * 4u;
      attr.tlength = tlength;
      attr.prebuf = uint32_t(-1);
      attr.minreq = uint32_t(-1);
      attr.fragsize = uint32_t(-1);
      attrPtr = &attr;
    }
    simple_ = api.simpleNew(nullptr, "kikgen-mpc-remote", PA_STREAM_PLAYBACK, sink,
                            "remote screen", &spec, nullptr, attrPtr, &err);
    if (!simple_) {
      error = api.strError ? api.strError(err) : "pulse open failed";
      return false;
    }
    channels_ = spec.channels;
    return true;
  }

  void write(const int16_t* interleaved, size_t frames) override {
    if (!simple_ || !interleaved || frames == 0) return;
    PulseApi& api = pulseApi();
    int err = 0;
    const size_t bytes = frames * size_t(channels_) * sizeof(int16_t);
    api.write(simple_, interleaved, bytes, &err);
    for (size_t i = 0; i < frames * size_t(channels_); ++i) {
      const float v = interleaved[i] < 0 ? float(-interleaved[i]) / 32768.0f
                                         : float(interleaved[i]) / 32768.0f;
      if (v > peak_) peak_ = v;
    }
  }

  void close() override {
    if (simple_) {
      PulseApi& api = pulseApi();
      int err = 0;
      if (api.drain) api.drain(simple_, &err);
      api.simpleFree(simple_);
      simple_ = nullptr;
    }
  }

  float peakDb() override {
    const float peak = peak_;
    peak_ = 0.0f;
    if (peak <= 0.0001f) return -100.0f;
    return 20.0f * float(std::log10(double(peak)));
  }

 private:
  pa_simple* simple_ = nullptr;
  uint8_t channels_ = 2;
  float peak_ = 0.0f;
};

}  // namespace

bool pulseAvailable() {
  // Probed once: creating a stream is cheap but not free, and the answer does
  // not change during a session.
  static int cached = -1;
  if (cached >= 0) return cached != 0;
  PulseApi& api = pulseApi();
  if (!api.load()) {
    cached = 0;
    return false;
  }
  // A server must answer: try to create a tiny stream and dispose of it.
  pa_sample_spec spec{};
  spec.format = PA_SAMPLE_S16LE;
  spec.rate = 48000;
  spec.channels = 2;
  int err = 0;
  pa_simple* probe =
      api.simpleNew(nullptr, "kikgen-mpc-remote-probe", PA_STREAM_PLAYBACK, nullptr, "probe",
                    &spec, nullptr, nullptr, &err);
  if (!probe) {
    cached = 0;
    return false;
  }
  api.simpleFree(probe);
  cached = 1;
  return true;
}

AudioSink* createPulseSink() { return new PulseSink(); }

}  // namespace plat

#endif  // MPC_WITH_ALSA && !_WIN32 && !__APPLE__
