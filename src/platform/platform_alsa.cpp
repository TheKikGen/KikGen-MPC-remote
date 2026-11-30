// ALSA audio sink (Linux).  Blocking writes; underruns are recovered.
#include <alsa/asoundlib.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include "platform/platform.h"

#if defined(MPC_WITH_ALSA)

namespace plat {
namespace {

class AlsaSink : public AudioSink {
 public:
  ~AlsaSink() override { close(); }

  bool open(uint32_t rate, uint8_t channels, std::string& error) override {
    close();
    int rc = snd_pcm_open(&pcm_, "default", SND_PCM_STREAM_PLAYBACK, 0);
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
    snd_pcm_uframes_t period = 1024;
    snd_pcm_hw_params_set_period_size_near(pcm_, params, &period, nullptr);
    snd_pcm_uframes_t buffer = period * 4;
    snd_pcm_hw_params_set_buffer_size_near(pcm_, params, &buffer);
    rc = snd_pcm_hw_params(pcm_, params);
    if (rc < 0) {
      error = snd_strerror(rc);
      close();
      return false;
    }
    snd_pcm_prepare(pcm_);
    rate_ = r;
    channels_ = channels;
    return true;
  }

  void write(const int16_t* interleaved, size_t frames) override {
    if (!pcm_ || frames == 0) return;
    const int16_t* data = interleaved;
    std::vector<int16_t> converted;
    if (channels_ == 2 && frames > 0) {
      // The caller always provides the stream channel count; ALSA was opened
      // with the same count, so no conversion is needed.
    }
    size_t offset = 0;
    int attempts = 0;
    while (offset < frames && attempts < 4) {
      snd_pcm_sframes_t n =
          snd_pcm_writei(pcm_, data + offset * size_t(channels_), frames - offset);
      if (n < 0) {
        snd_pcm_recover(pcm_, int(n), 1);
        ++attempts;
        continue;
      }
      offset += size_t(n);
    }
  }

  void close() override {
    if (pcm_) {
      snd_pcm_drain(pcm_);
      snd_pcm_close(pcm_);
      pcm_ = nullptr;
    }
  }

  float peakDb() override { return -100.0f; }

 private:
  snd_pcm_t* pcm_ = nullptr;
  unsigned rate_ = 48000;
  uint8_t channels_ = 2;
};

}  // namespace

AudioSink* AudioSink::create() { return new AlsaSink(); }

}  // namespace plat

#endif  // MPC_WITH_ALSA
