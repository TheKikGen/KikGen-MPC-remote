// Linux audio output.
//
// ALSA is tried first (the "default" PCM, then a few common names, then the
// device chosen in the settings).  When no ALSA PCM can be opened — WSL and
// some containers only ship the PulseAudio client libraries — the PulseAudio
// backend is used instead, loaded at run time.

#include <alsa/asoundlib.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "core/resampler.h"
#include "platform/platform.h"
#include "platform/platform_pulse.h"

#if defined(MPC_WITH_ALSA)

namespace plat {
namespace {

// ALSA prints a line per failed PCM name; the app reports its own error.
void quietAlsaError(const char*, int, const char*, int, const char*, ...) {}

class AlsaPcm {
 public:
  ~AlsaPcm() { close(); }

  bool open(const std::string& name, uint32_t rate, uint8_t channels, std::string& error,
            uint32_t bufferFrames, unsigned& negotiatedRate) {
    close();
    int rc = snd_pcm_open(&pcm_, name.c_str(), SND_PCM_STREAM_PLAYBACK, 0);
    if (rc < 0) {
      error = snd_strerror(rc);
      pcm_ = nullptr;
      return false;
    }
    snd_pcm_hw_params_t* params = nullptr;
    snd_pcm_hw_params_alloca(&params);
    snd_pcm_hw_params_any(pcm_, params);
    snd_pcm_hw_params_set_access(pcm_, params, SND_PCM_ACCESS_RW_INTERLEAVED);
    snd_pcm_hw_params_set_format(pcm_, params, SND_PCM_FORMAT_S16_LE);
    snd_pcm_hw_params_set_channels(pcm_, params, channels);
    unsigned int r = rate;
    snd_pcm_hw_params_set_rate_near(pcm_, params, &r, nullptr);
    snd_pcm_uframes_t buffer = bufferFrames ? snd_pcm_uframes_t(bufferFrames) : 4096;
    snd_pcm_hw_params_set_buffer_size_near(pcm_, params, &buffer);
    snd_pcm_uframes_t period = buffer / 4 ? buffer / 4 : 256;
    snd_pcm_hw_params_set_period_size_near(pcm_, params, &period, nullptr);
    rc = snd_pcm_hw_params(pcm_, params);
    if (rc < 0) {
      error = snd_strerror(rc);
      close();
      return false;
    }
    snd_pcm_prepare(pcm_);
    rate_ = r;
    negotiatedRate = r;
    channels_ = channels;
    return true;
  }

  void write(const int16_t* interleaved, size_t frames) {
    if (!pcm_ || frames == 0) return;
    size_t offset = 0;
    int attempts = 0;
    while (offset < frames && attempts < 4) {
      snd_pcm_sframes_t n = snd_pcm_writei(pcm_, interleaved + offset * size_t(channels_),
                                          frames - offset);
      if (n < 0) {
        snd_pcm_recover(pcm_, int(n), 1);
        ++attempts;
        continue;
      }
      offset += size_t(n);
    }
  }

  void close() {
    if (pcm_) {
      snd_pcm_drain(pcm_);
      snd_pcm_close(pcm_);
      pcm_ = nullptr;
    }
  }

  bool isOpen() const { return pcm_ != nullptr; }

 private:
  snd_pcm_t* pcm_ = nullptr;
  unsigned rate_ = 48000;
  uint8_t channels_ = 2;
};

// Tries ALSA devices in order, then PulseAudio; remembers what worked.
class LinuxSink : public AudioSink {
 public:
  ~LinuxSink() override { close(); }

  bool open(uint32_t rate, uint8_t channels, std::string& error,
            const std::string& device, uint32_t bufferFrames) override {
    close();
    std::vector<std::string> candidates;
    if (device == "pulse") {
      if (openPulse(rate, channels, error, device, bufferFrames)) return true;
      candidates.push_back("default");
    } else {
      if (!device.empty()) candidates.push_back(device);
      for (const char* name : {"default", "pulse", "sysdefault", "hw:0,0"}) {
        if (device != name) candidates.push_back(name);
      }
    }

    std::string firstError;
    snd_lib_error_set_handler(&quietAlsaError);
    for (const std::string& name : candidates) {
      std::string why;
      unsigned negotiated = 0;
      if (alsa_.open(name, rate, channels, why, bufferFrames, negotiated)) {
        snd_lib_error_set_handler(nullptr);
        error.clear();
        used_ = name;
        sourceRate_ = rate ? rate : 44100;
        deviceRate_ = negotiated ? negotiated : sourceRate_;
        channels_ = channels ? channels : 1;
        resampler_.reset();
        std::fprintf(stderr, "audio: opened ALSA PCM '%s' (%s)\n", name.c_str(),
                     aux_info(name).c_str());
        return true;
      }
      if (firstError.empty()) firstError = name + ": " + why;
    }
    snd_lib_error_set_handler(nullptr);
    if (openPulse(rate, channels, error, device, bufferFrames)) return true;
    error = firstError.empty() ? error : firstError + "; " + error;
    return false;
  }

  void write(const int16_t* interleaved, size_t frames) override {
    if (pulse_) {
      pulse_->write(interleaved, frames);
      return;
    }
    if (deviceRate_ && deviceRate_ != sourceRate_ && channels_) {
      const double ratio = double(sourceRate_) / double(deviceRate_);
      resampler_.setRatio(ratio);
      const size_t outFrames = size_t(double(frames) / ratio);
      if (outFrames) {
        resampler_.process(interleaved, frames, outFrames, scratch_);
        if (!scratch_.empty()) alsa_.write(scratch_.data(), scratch_.size() / size_t(channels_));
      }
      return;
    }
    alsa_.write(interleaved, frames);
  }

  void close() override {
    alsa_.close();
    if (pulse_) {
      pulse_->close();
      pulse_.reset();
    }
  }

  float peakDb() override {
    if (pulse_) return pulse_->peakDb();
    return -100.0f;
  }

  uint32_t deviceRate() const override { return pulse_ ? 0 : deviceRate_; }

 private:
  bool openPulse(uint32_t rate, uint8_t channels, std::string& error,
                 const std::string& device, uint32_t bufferFrames) {
    if (!pulseAvailable()) {
      error = "PulseAudio is not available";
      return false;
    }
    pulse_.reset(createPulseSink());
    if (!pulse_) {
      error = "cannot create the PulseAudio sink";
      return false;
    }
    if (!pulse_->open(rate, channels, error, device == "pulse" ? "pulse" : "", bufferFrames)) {
      pulse_.reset();
      return false;
    }
    std::fprintf(stderr, "audio: opened PulseAudio (PULSE_SERVER=%s)\n",
                 std::getenv("PULSE_SERVER") ? std::getenv("PULSE_SERVER") : "default");
    return true;
  }

  static std::string aux_info(const std::string& name) {
    snd_pcm_t* probe = nullptr;
    if (snd_pcm_open(&probe, name.c_str(), SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK) < 0) {
      return "no extra info";
    }
    snd_pcm_info_t* info = nullptr;
    snd_pcm_info_alloca(&info);
    std::string out = "ALSA";
    if (snd_pcm_info(probe, info) == 0) {
      out = std::string(snd_pcm_info_get_name(info)) + ", " +
            snd_pcm_info_get_id(info);
    }
    snd_pcm_close(probe);
    return out;
  }

  AlsaPcm alsa_;
  std::unique_ptr<AudioSink> pulse_;
  uint32_t sourceRate_ = 44100;
  uint32_t deviceRate_ = 44100;
  uint8_t channels_ = 2;
  mpc::Resampler resampler_;
  std::vector<int16_t> scratch_;
  std::string used_;
};

}  // namespace

std::vector<AudioDeviceInfo> listAudioDevices() {
  std::vector<AudioDeviceInfo> out;
  out.push_back({"", "System default"});

  void** hints = nullptr;
  if (snd_device_name_hint(-1, "pcm", &hints) == 0 && hints) {
    for (void** hint = hints; *hint; ++hint) {
      char* name = snd_device_name_get_hint(*hint, "NAME");
      char* desc = snd_device_name_get_hint(*hint, "DESC");
      char* ioid = snd_device_name_get_hint(*hint, "IOID");
      const bool output = ioid == nullptr;  // NULL means both directions
      if (name && output) {
        const std::string id(name);
        const std::string lower = id;
        const bool skip = id == "null" || lower.rfind("null", 0) == 0 || id == "default";
        if (!skip && std::none_of(out.begin(), out.end(),
                                  [&](const AudioDeviceInfo& d) { return d.id == id; })) {
          std::string label = desc ? std::string(desc) : id;
          const size_t newline = label.find('\n');
          if (newline != std::string::npos) label = label.substr(0, newline);
          if (label.empty()) label = id;
          out.push_back({id, label + "  (" + id + ")"});
        }
      }
      if (name) std::free(name);
      if (desc) std::free(desc);
      if (ioid) std::free(ioid);
    }
    snd_device_name_free_hint(hints);
  }

  if (pulseAvailable()) {
    const bool present = std::any_of(out.begin(), out.end(),
                                     [](const AudioDeviceInfo& d) { return d.id == "pulse"; });
    if (!present) out.push_back({"pulse", "PulseAudio (system mixer)"});
  }
  return out;
}

AudioSink* AudioSink::create() { return new LinuxSink(); }

}  // namespace plat

#endif  // MPC_WITH_ALSA
