#include "app/viewer_app.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include "app/theme.h"
#include "core/audio_codec.h"
#include "core/image.h"

namespace ui {
namespace {

constexpr int kToolbarHeight = 52;
constexpr int kStatusHeight = 26;

std::string maskText(const std::string& s) { return std::string(s.size(), '*'); }

std::string windowTitle() {
  return std::string("MPC Remote Screen Viewer ") + MPC_APP_VERSION;
}

std::string formatRate(double kbps) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%.1f kbit/s", kbps);
  return buf;
}

std::string timestamp(const char* fmt) {
  std::time_t t = std::time(nullptr);
  std::tm tm;
#if defined(_WIN32)
  localtime_s(&tm, &t);
#else
  localtime_r(&t, &tm);
#endif
  char buf[64];
  std::strftime(buf, sizeof(buf), fmt, &tm);
  return buf;
}

float normalizedDb(float db) {
  float v = (db + 60.0f) / 60.0f;
  return v < 0 ? 0 : (v > 1 ? 1 : v);
}

}  // namespace

ViewerApp::ViewerApp() : client_(*this) {
  const char* envPath = std::getenv("MPC_SETTINGS_PATH");
  std::string path = envPath && *envPath ? std::string(envPath) : mpc::defaultSettingsPath();
  settings_.load(path);
  host_.setText(settings_.host);
  port_.setText(std::to_string(settings_.port));
  control_ = settings_.controlOn;
  {
    const char* envPath = std::getenv("MPC_SETTINGS_PATH");
    settingsPath_ = envPath && *envPath ? std::string(envPath) : mpc::defaultSettingsPath();
  }
  logAudio("settings file: " + settingsPath_);
  audio_ = settings_.audioOn;
  scaleFit_ = !settings_.actualSize;
  showPassword_ = false;
  volume_ = settings_.volume;
}

ViewerApp::~ViewerApp() {
  client_.stop();
  recorder_.abort();
  closeAudioSinkLocked();
}

// ---------------------------------------------------------------------------
// Client callbacks (worker thread)
// ---------------------------------------------------------------------------

void ViewerApp::onState(mpc::ClientState state, const std::string& detail) {
  plat::LockGuard lock(mu_);
  state_ = state;
  if (state == mpc::ClientState::Connecting) {
    message_ = detail;
    messageColor_ = theme::kTextDim;
  } else if (state == mpc::ClientState::Connected) {
    message_ = "Connected";
    messageColor_ = theme::kAccentGreen;
  } else {
    message_ = detail;
    messageColor_ = theme::kAccent;
    control_ = false;
    audio_ = false;
    haveAudioFormat_ = false;
    closeAudioSinkLocked();  // mu_ is already held by onState
    if (recording_) {
      recorder_.close();
      recording_ = false;
    }
  }
  messageUntil_ = plat::nowMs() + 8000;
}

void ViewerApp::onDescription(const mpc::ScreenDescription& desc) {
  plat::LockGuard lock(mu_);
  desc_ = desc;
  haveDescription_ = true;
  frame_.setPixelFormat(desc.code);
  frame_.resize(desc.width, desc.height);
  panX_ = panY_ = 0;
  mpc::RecentHost entry;
  entry.host = host_.text;
  entry.port = uint16_t(std::atoi(port_.text.c_str()));
  if (entry.port == 0) entry.port = mpc::kDefaultPort;
  entry.model = desc.name;
  settings_.rememberHost(entry);
  saveSettings();
  if (pendingRecord_ && !recording_) {
    std::string error;
    if (recorder_.open(recordPath_, desc.width, desc.height, 30, error)) {
      if (haveAudioFormat_) recorder_.setAudioFormat(audioFormat_.rate, audioFormat_.channels);
      recording_ = true;
      recordedFrames_ = 0;
      recordingStartMs_ = plat::nowMs();
    }
    pendingRecord_ = false;
  }
}

void ViewerApp::onUpdate(const mpc::Update& update) {
  plat::LockGuard lock(mu_);
  std::string error;
  if (!frame_.apply(update, error)) {
    message_ = error.empty() ? "Corrupt screen update" : error;
    messageColor_ = theme::kAccent;
    messageUntil_ = plat::nowMs() + 8000;
    return;
  }
  ++framesApplied_;
  lastFrameMs_ = plat::nowMs();
  if (framesApplied_ == 0 && frame_.lastSkippedTiles() > 0) {
    std::string kinds;
    for (int k = 0; k < 6; ++k) {
      if (frame_.lastKindMask() & (1u << k)) {
        if (!kinds.empty()) kinds += ",";
        kinds += std::to_string(k);
      }
    }
    message_ = "Screen updates received but no tile could be decoded (kinds: " + kinds +
               "). Run with --trace for details.";
    messageColor_ = theme::kAccent;
    messageUntil_ = plat::nowMs() + 15000;
  }
  if (trace_ && frame_.lastSkippedTiles() > 0) {
    std::fprintf(stderr, "update: %d tile(s) not decodable [%s]\n",
                 frame_.lastSkippedTiles(), frame_.lastSkipReason().c_str());
  }
  if (recording_ && recordedFrames_ < 100000) {
    std::vector<uint8_t> rgb;
    frame_.copyRgb(rgb);
    if (!rgb.empty()) {
      recorder_.addFrame(rgb.data(), 85);
      ++recordedFrames_;
    }
  }
}

void ViewerApp::onAudioFormat(const mpc::AudioFormat& format) {
  plat::LockGuard lock(mu_);
  const bool first = !haveAudioFormat_;
  audioFormat_ = format;
  haveAudioFormat_ = true;
  decoder_.setFormat(format);
  if (recording_) recorder_.setAudioFormat(format.rate, format.channels);
  if (audio_) updateAudioSink();
  if (first) {
    logAudio("device announced audio format " + std::to_string(format.format) + " at " +
             std::to_string(format.rate) + " Hz, " + std::to_string(format.channels) + " channels");
    audioRequestMs_ = 0;
    audioRequestTries_ = 0;
  }
  if (audio_ && first && sinkOpen_)
    setMessage("Playing the device's audio", theme::kAccentGreen);
}

void ViewerApp::onAudioStatus(const std::string& a, const std::string& b,
                              const std::string& c) {
  plat::LockGuard lock(mu_);
  audioStatus_[0] = a;
  audioStatus_[1] = b;
  audioStatus_[2] = c;
}

void ViewerApp::onAudio(const mpc::AudioFormat& format, mpc::ByteView data) {
  plat::LockGuard lock(mu_);
  if (!haveAudioFormat_) {
    audioFormat_ = format;
    decoder_.setFormat(format);
    haveAudioFormat_ = true;
  }
  std::vector<int16_t> pcm;
  if (!decoder_.decode(data, pcm) || pcm.empty()) return;
  if (audio_) {
    updateAudioSink();
    if (sink_) {
      for (auto& sample : pcm) {
        int v = int(float(sample) * float(volume_));
        sample = int16_t(v < -32768 ? -32768 : (v > 32767 ? 32767 : v));
      }
      uint8_t channels = audioFormat_.channels ? audioFormat_.channels : 1;
      const size_t frames = pcm.size() / channels;
      // The pump feeds the device from its own thread: the network thread must
      // never block on a slow audio device.
      if (pump_) {
        pump_->push(pcm.data(), frames);
      } else {
        sink_->write(pcm.data(), frames);
      }
      static bool loggedFirstFrame = false;
      if (!loggedFirstFrame) {
        loggedFirstFrame = true;
        logAudio("first audio frame written to the sink (" + std::to_string(pcm.size()) +
                 " samples)");
        std::fprintf(stderr, "audio: first frame %zu samples (%u Hz, %u ch)\n", pcm.size(),
                     unsigned(audioFormat_.rate),
                     unsigned(audioFormat_.channels ? audioFormat_.channels : 1));
      }
      float peak = mpc::peakDb(pcm.data(), pcm.size());
      if (peak > peakDb_) peakDb_ = peak;
    }
  }
  if (recording_ && haveAudioFormat_) {
    uint8_t channels = audioFormat_.channels ? audioFormat_.channels : 1;
    recorder_.addAudio(pcm.data(), pcm.size() / channels);
  }
}

void ViewerApp::onRtt(double ms) {
  plat::LockGuard lock(mu_);
  if (history_.empty()) return;
  history_.back().rtt = float(ms);
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

void ViewerApp::setMessage(const std::string& text, uint32_t color, int ms) {
  message_ = text;
  messageColor_ = color;
  messageUntil_ = plat::nowMs() + uint64_t(ms);
}

void ViewerApp::saveSettings() {
  settings_.host = host_.text;
  settings_.port = uint16_t(std::atoi(port_.text.c_str()));
  if (settings_.port == 0) settings_.port = mpc::kDefaultPort;
  settings_.controlOn = control_;
  settings_.audioOn = audio_;
  settings_.actualSize = !scaleFit_;
  settings_.volume = float(volume_);
  const char* envPath = std::getenv("MPC_SETTINGS_PATH");
  std::string path = envPath && *envPath ? std::string(envPath) : mpc::defaultSettingsPath();
  settings_.save(path);
}

void ViewerApp::logAudio(const std::string& text) const {
  std::vector<std::string> dirs;
  std::string dir = settingsPath_;
  const size_t slash = dir.find_last_of("/\\");
  if (slash != std::string::npos) dir.resize(slash);
  if (!dir.empty()) dirs.push_back(dir);
  const std::string user = plat::configDir();
  if (!user.empty()) dirs.push_back(user);
  const std::string tmp = plat::tempDir();
  if (!tmp.empty()) dirs.push_back(tmp);

  const std::string line = timestamp("%Y-%m-%d %H:%M:%S") + " " + text + "\n";
  for (const std::string& d : dirs) {
    const std::string path = plat::joinPath(d, "audio.log");
    FILE* f = std::fopen(path.c_str(), "a");
    if (!f) continue;
    std::fputs(line.c_str(), f);
    std::fclose(f);
    return;  // one copy is enough
  }
}

void ViewerApp::closeAudioSinkLocked() {
  if (pump_) {
    pump_->stop();
    pump_.reset();
  }
  if (sink_) {
    sink_->close();
    sink_.reset();
  }
  sinkOpen_ = false;
}

void ViewerApp::refreshAudioDevices() {
  audioDevices_ = plat::listAudioDevices();
  audioDevicesLoaded_ = true;
  // Keep the selection valid even if the device disappeared.
  const bool found = std::any_of(audioDevices_.begin(), audioDevices_.end(),
                                 [&](const plat::AudioDeviceInfo& d) {
                                   return d.id == settings_.audioDevice;
                                 });
  if (!found) settings_.audioDevice.clear();
}

void ViewerApp::selectAudioDevice(const std::string& id) {
  settings_.audioDevice = id;
  saveSettings();
  {
    plat::LockGuard lock(mu_);
    closeAudioSinkLocked();
    lastSinkAttemptMs_ = 0;
    audioError_.clear();
    if (audio_) updateAudioSink();
  }
  if (audio_ && !sinkOpen_) {
    setMessage(audioError_.empty() ? "Cannot open that audio output" : audioError_,
               theme::kAccent, 8000);
    return;
  }
  const std::string name = id.empty() ? "system default" : id;
  setMessage(audio_ ? "Audio output: " + name : "Audio output saved: " + name,
             theme::kAccentGreen);
}

int ViewerApp::sinkRate() const {
  if (settings_.audioRate > 0) return settings_.audioRate;
  return int(audioFormat_.rate ? audioFormat_.rate : 44100);
}

void ViewerApp::updateAudioSink() {
  if (!haveAudioFormat_ || sinkOpen_) return;
  if (!sink_) sink_.reset(plat::AudioSink::create());
  if (!sink_) return;
  uint64_t now = plat::nowMs();
  if (now - lastSinkAttemptMs_ < 1500) return;
  lastSinkAttemptMs_ = now;
  std::string error;
  const uint8_t channels = audioFormat_.channels ? audioFormat_.channels : 1;
  uint32_t feedRate = uint32_t(sinkRate());
  sinkOpen_ = sink_->open(feedRate, channels, error, settings_.audioDevice,
                          uint32_t(settings_.audioBufferFrames));
  // When the hardware insists on another rate (WASAPI shared mode uses the mix
  // format), reopen at that rate and let the pump convert to it.
  if (sinkOpen_) {
    const uint32_t hardware = sink_->deviceRate();
    if (hardware && hardware != feedRate) {
      sink_->close();
      sinkOpen_ = sink_->open(hardware, channels, error, settings_.audioDevice,
                              uint32_t(settings_.audioBufferFrames));
      if (sinkOpen_) {
        deviceRate_ = hardware;
        feedRate = hardware;
      }
    } else if (hardware) {
      deviceRate_ = hardware;
    }
  }
  if (!sinkOpen_) {
    audioError_ = error.empty() ? "audio output unavailable" : error;
    logAudio("sink failed: " + audioError_);
    std::fprintf(stderr, "audio: cannot open '%s': %s\n",
                 settings_.audioDevice.empty() ? "default" : settings_.audioDevice.c_str(),
                 audioError_.c_str());
  } else {
    audioError_.clear();
    if (pump_) {
      pump_->stop();
      pump_.reset();
    }
    const uint8_t channels = audioFormat_.channels ? audioFormat_.channels : 1;
    const uint32_t streamRate = audioFormat_.rate ? audioFormat_.rate : 44100;
    // When the sink accepted the stream rate (the WASAPI engine through
    // AUTOCONVERTPCM, PulseAudio/PipeWire on its side, the ALSA plug layer),
    // the pump ratio is exactly 1.0 and the samples pass untouched. When the
    // device insisted on another rate, the pump is the single resampling stage.
    pump_.reset(new mpc::AudioPump(sink_.get(), feedRate, streamRate, channels));
    pump_->setTargetFill(size_t(streamRate) / 5);  // 200 ms of slack
    pump_->startPump();
    std::fprintf(stderr,
                 "audio: playing through '%s' at %u Hz (stream %u Hz, %u channels, buffer %s)%s\n",
                 settings_.audioDevice.empty() ? "default" : settings_.audioDevice.c_str(),
                 unsigned(feedRate), unsigned(audioFormat_.rate),
                 unsigned(audioFormat_.channels ? audioFormat_.channels : 1),
                 settings_.audioBufferFrames > 0
                     ? (std::to_string(settings_.audioBufferFrames) + " frames").c_str()
                     : "default",
                 feedRate != streamRate ? " [resampled]" : "");
  }
}

std::string ViewerApp::defaultScreenshotName() const {
  return plat::joinPath(plat::desktopDir(), "remote-screen-" + timestamp("%Y%m%d-%H%M%S") + ".png");
}

std::string ViewerApp::defaultRecordingName() const {
  return plat::joinPath(plat::desktopDir(), "Remote Screen " + timestamp("%Y-%m-%d %H.%M.%S") + ".mov");
}

void ViewerApp::appendHistory() {
  plat::LockGuard lock(mu_);
  uint64_t now = plat::nowMs();
  if (audio_ && !haveAudioFormat_ && audioRequestMs_) {
    if (audioRequestTries_ < 4 && now - audioRequestMs_ > 2000) {
      audioRequestTries_ += 1;
      audioRequestMs_ = now;
      client_.setAudioEnabled(true);  // ask again: login-time requests get lost
      logAudio("requesting the audio format again (attempt " +
               std::to_string(audioRequestTries_) + ")");
    } else if (audioRequestTries_ >= 4 && now - audioRequestMs_ > 6000) {
      audioRequestMs_ = 0;
      setMessage("The device is not sharing audio", theme::kAccent, 8000);
      logAudio("no audio format after 4 requests");
    }
  }
  if (lastHistoryMs_ && now - lastHistoryMs_ < 500) return;
  lastHistoryMs_ = now;
  mpc::ClientStats s = client_.stats();
  Sample sample;
  sample.fps = float(s.fps);
  sample.kbps = float(s.kbps);
  sample.rtt = float(s.rttMs);
  sample.quality = float(s.quality);
  sample.audioDb = peakDb_;
  shownPeakDb_ = peakDb_;
  peakDb_ = -100.0f;
  history_.push_back(sample);
  if (history_.size() > 240) history_.erase(history_.begin());
}

// ---------------------------------------------------------------------------
// Actions
// ---------------------------------------------------------------------------

void ViewerApp::doConnect() {
  focus_ = Focus::None;
  if (state_ == mpc::ClientState::Connected || state_ == mpc::ClientState::Connecting) {
    doDisconnect();
    return;
  }
  if (host_.text.empty()) {
    setMessage("Enter the device's address", theme::kAccent);
    return;
  }
  mpc::ClientConfig cfg;
  cfg.host = host_.text;
  int port = std::atoi(port_.text.c_str());
  cfg.port = uint16_t(port > 0 && port < 65536 ? port : mpc::kDefaultPort);
  cfg.password = pass_.text;
  cfg.audio = audio_;
  cfg.control = control_;
  cfg.maxFps = 0;
  cfg.trace = trace_;
  client_.start(cfg);
}

void ViewerApp::doDisconnect() {
  client_.stop();
  // Drop the last picture so the "no connection" watermark comes back, as in
  // the original interface.
  frame_.resize(0, 0);
  plat::LockGuard lock(mu_);
  haveDescription_ = false;
  desc_ = mpc::ScreenDescription{};
  state_ = mpc::ClientState::Disconnected;
  message_ = "Disconnected";
  messageColor_ = theme::kTextDim;
  messageUntil_ = plat::nowMs() + 5000;
  control_ = false;
  audio_ = false;
  haveDescription_ = false;
  closeAudioSinkLocked();  // mu_ is held by doDisconnect
  if (recording_) {
    recorder_.close();
    recording_ = false;
  }
}

void ViewerApp::toggleControl() {
  if (state_ != mpc::ClientState::Connected) {
    setMessage("Remote control is off: connect to the device first", theme::kTextDim);
    return;
  }
  if (!desc_.control && !control_) {
    setMessage("This device is view only: it does not accept remote control", theme::kAccent);
    return;
  }
  control_ = !control_;
  client_.setControlEnabled(control_);
  settings_.controlOn = control_;
  saveSettings();
  if (control_) {
    setMessage("Remote control ON: your mouse, touch and keyboard go to the device. F12 stops it.",
               theme::kAccentGreen);
  } else {
    setMessage("Remote control off", theme::kTextDim);
  }
}

void ViewerApp::toggleAudio() {
  if (state_ != mpc::ClientState::Connected) {
    setMessage("Play the device's audio here (connect first)", theme::kTextDim);
    return;
  }
  // The audio format is only announced once the device has been asked for its
  // audio, so this must not refuse to enable audio when no format is known yet.
  audio_ = !audio_;
  client_.setAudioEnabled(audio_);
  settings_.audioOn = audio_;
  saveSettings();
  logAudio(std::string("audio toggled ") + (audio_ ? "on" : "off") + ", requesting format mask 0x01");
  if (audio_) {
    if (haveAudioFormat_) {
      updateAudioSink();
      setMessage("Playing the device's audio", theme::kAccentGreen);
    } else {
      audioRequestMs_ = plat::nowMs();
      audioRequestTries_ = 0;
      setMessage("Asking the device for its audio...", theme::kAccent);
    }
  } else {
    {
      plat::LockGuard lock(mu_);
      closeAudioSinkLocked();
    }
    setMessage("Audio off", theme::kTextDim);
  }
}

void ViewerApp::toggleScale() {
  scaleFit_ = !scaleFit_;
  settings_.actualSize = !scaleFit_;
  saveSettings();
  panX_ = panY_ = 0;
}

void ViewerApp::toggleFullscreen() {
  if (window_) window_->toggleFullscreen();
  fullscreen_ = !fullscreen_;
}

void ViewerApp::takeScreenshot() {
  if (!frame_.valid()) {
    setMessage("No screen to capture yet", theme::kAccent);
    return;
  }
  std::string path = defaultScreenshotName();
  if (frame_.savePng(path)) {
    setMessage("Saved screenshot: " + path, theme::kAccentGreen, 8000);
    std::printf("screenshot=%s\n", path.c_str());
  } else {
    setMessage("Could not save a screenshot to " + path, theme::kAccent, 8000);
  }
}

void ViewerApp::toggleRecording() {
  if (recording_) {
    recorder_.close();
    recording_ = false;
    setMessage("Saved recording: " + recordPath_, theme::kAccentGreen, 8000);
    return;
  }
  if (!frame_.valid()) {
    setMessage("There is no screen to record yet", theme::kAccent);
    return;
  }
  std::string path = defaultRecordingName();
  std::string error;
  int fps = 30;
  if (!recorder_.open(path, frame_.width(), frame_.height(), fps, error)) {
    setMessage("Cannot record: " + error, theme::kAccent, 8000);
    return;
  }
  recordPath_ = path;
  if (haveAudioFormat_) recorder_.setAudioFormat(audioFormat_.rate, audioFormat_.channels);
  recording_ = true;
  recordedFrames_ = 0;
  recordingStartMs_ = plat::nowMs();
  setMessage("Recording to " + path +
                 (audio_ ? "" : "  -  without sound (switch the audio button on to include it)"),
             theme::kAccentYellow, 8000);
}

void ViewerApp::openSettings() { panel_ = Panel::Settings; }

// ---------------------------------------------------------------------------
// Layout
// ---------------------------------------------------------------------------

ViewerApp::Layout ViewerApp::layoutFor(int w, int h) const {
  Layout l;
  l.toolbar = {0, 0, w, kToolbarHeight};
  l.statusBar = {0, h - kStatusHeight, w, kStatusHeight};
  l.video = {0, kToolbarHeight, w, h - kToolbarHeight - kStatusHeight};

  const bool connected = state_ == mpc::ClientState::Connected;
  int x = 12;
  l.hostField = {x, 12, connected ? 320 : 230, 28};
  x += l.hostField.w;
  l.hostArrow = {x, 12, 22, 28};
  x += l.hostArrow.w + 8;
  if (settings_.showPort || !connected) {
    l.portField = {x, 12, 64, 28};
    x += l.portField.w + 8;
  }
  if (!connected) {
    l.passwordField = {x, 12, 150, 28};
    x += l.passwordField.w;
    l.passwordToggle = {x, 12, 64, 28};
    x += l.passwordToggle.w + 10;
  } else {
    x += 2;
  }

  auto button = [&](int width) {
    Rect r{x, 12, width, 28};
    x += width + 6;
    return r;
  };
  l.connect = button(104);
  l.control = button(78);
  l.scale = button(64);
  l.fullscreen = button(64);
  l.settings = button(60);
  l.info = button(34);
  l.screenshot = button(44);
  l.record = button(44);
  l.audio = button(40);

  int panelW = std::min(640, w - 80);
  int panelH = panel_ == Panel::DeviceInfo ? std::min(470, h - 160) : 300;
  if (panel_ == Panel::Settings) panelH = std::min(500, h - 90);
  l.panel = {(w - panelW) / 2, (h - panelH) / 2, panelW, panelH};
  l.panelClose = {l.panel.x + l.panel.w - 40, l.panel.y + 10, 30, 26};

  l.recentItemHeight = 30;
  l.recentList = {l.hostField.x, l.hostField.y + l.hostField.h + 2, std::max(320, l.hostField.w),
                  int(settings_.recentHosts.size()) * l.recentItemHeight + 6};
  return l;
}

// ---------------------------------------------------------------------------
// Drawing
// ---------------------------------------------------------------------------

void ViewerApp::drawButton(Canvas& c, const Rect& r, const std::string& label, bool active,
                           bool enabled, bool greenWhenActive) {
  bool hovered = r.contains(mouseX_, mouseY_) && enabled;
  bool pressed = pressed_ != Widget::None && r.contains(mouseX_, mouseY_);
  uint32_t activeColor = greenWhenActive ? theme::kAccentGreen : theme::kAccent;
  uint32_t bg = !enabled ? theme::kButtonDisabled
                         : (active ? activeColor : (pressed ? theme::kButtonActive
                                                            : (hovered ? theme::kButtonHover
                                                                       : theme::kButton)));
  c.fillRoundRect(r.x, r.y, r.w, r.h, 7, bg);
  uint32_t fg = !enabled ? theme::kTextFaint : (active ? 0xffffffffu : theme::kText);
  int tw = c.textWidth(label, 1.7f);
  c.text(r.x + (r.w - tw) / 2, r.y + (r.h - c.textHeight(1.7f)) / 2 + 1, label, fg, 1.7f);
}

int ViewerApp::measureText(const std::string& s) const {
  return canvas_.textWidth(s, 1.6f);
}

ViewerApp::TextEdit* ViewerApp::focusedEdit() {
  switch (focus_) {
    case Focus::Host: return &host_;
    case Focus::Port: return &port_;
    case Focus::Password: return &pass_;
    default: return nullptr;
  }
}

void ViewerApp::setFocus(Focus f, int clickX) {
  focus_ = f;
  caretBlinkMs_ = plat::nowMs();
  TextEdit* edit = focusedEdit();
  if (!edit) return;
  if (clickX >= 0) {
    edit->caret = edit->indexFromX(clickX, [this](const std::string& v) { return measureText(v); });
  } else {
    edit->caret = edit->size();
  }
  edit->blinkResetMs = caretBlinkMs_;
}

void ViewerApp::drawField(Canvas& c, const Rect& r, const TextEdit& edit, bool focused,
                          bool masked, const std::string& placeholder) {
  c.fillRoundRect(r.x, r.y, r.w, r.h, 7, theme::kFieldBg);
  if (focused) c.strokeRect(r.x, r.y, r.w, r.h, theme::kSelection, 1);

  const int innerX = r.x + 8;
  const int innerW = r.w - 16;
  const int textY = r.y + (r.h - c.textHeight(1.6f)) / 2 + 1;
  if (innerW <= 0) return;

  const std::string shown = masked ? maskText(edit.text) : edit.text;
  const int scroll = focused ? edit.scrollPx : 0;
  c.setClipRect(innerX, r.y + 2, innerW, r.h - 4);
  if (shown.empty() && !focused) {
    c.text(innerX, textY, placeholder, theme::kTextFaint, 1.6f);
  } else {
    c.text(innerX - scroll, textY, shown, theme::kText, 1.6f);
  }

  if (focused) {
    const int caretX = innerX + edit.caretX([this](const std::string& v) { return measureText(v); }) -
                       scroll;
    bool visible = ((plat::nowMs() - caretBlinkMs_) / 500) % 2 == 0;
    if (visible && caretX >= innerX && caretX <= innerX + innerW) {
      c.fillRect(caretX, r.y + 6, 2, r.h - 12, theme::kText);
    }
  }
  c.resetClip();
}

void ViewerApp::drawToolbar(Canvas& c, const Layout& l) {
  c.fillRect(0, 0, canvas_.width(), kToolbarHeight, theme::kToolbar);
  c.fillRect(0, kToolbarHeight - 1, canvas_.width(), 1, theme::kPanelEdge);

  drawField(c, l.hostField, host_, focus_ == Focus::Host, false, "device IP or name");
  c.fillRoundRect(l.hostArrow.x, l.hostArrow.y, l.hostArrow.w, l.hostArrow.h, 7,
                  l.hostArrow.contains(mouseX_, mouseY_) ? theme::kButtonHover : theme::kButton);
  c.line(l.hostArrow.x + 8, l.hostArrow.y + 13, l.hostArrow.x + 11, l.hostArrow.y + 17,
         theme::kText, 1);
  c.line(l.hostArrow.x + 11, l.hostArrow.y + 17, l.hostArrow.x + 14, l.hostArrow.y + 13,
         theme::kText, 1);

  if (l.portField.valid()) {
    drawField(c, l.portField, port_, focus_ == Focus::Port, false, "port");
  }
  if (l.passwordField.valid()) {
    drawField(c, l.passwordField, pass_, focus_ == Focus::Password, !showPassword_,
              "optional password");
    drawButton(c, l.passwordToggle, showPassword_ ? "Hide" : "Show", false, true);
  }

  const bool connected = state_ == mpc::ClientState::Connected;
  drawButton(c, l.connect, connected ? "Disconnect" : "Connect", false, true);
  drawButton(c, l.control, "Control", control_, connected);
  drawButton(c, l.scale, "Scale", scaleFit_, true);
  drawButton(c, l.fullscreen, "Full", fullscreen_, true);
  drawButton(c, l.settings, "Setup", false, true);
  drawButton(c, l.info, "?", false, true);
  drawButton(c, l.screenshot, "PNG", false, frame_.valid());
  drawButton(c, l.record, "REC", recording_, frame_.valid(), false);
  drawButton(c, l.audio, "AUD", audio_, connected);
}

void ViewerApp::drawVideo(Canvas& c, const Layout& l) {
  const Rect& v = l.video;
  c.fillRect(v.x, v.y, v.w, v.h, 0xff000000u);

  std::vector<uint8_t> rgb;
  frame_.copyRgb(rgb);
  const int fw = frame_.width();
  const int fh = frame_.height();

  if (fw <= 0 || fh <= 0) {
    // No picture: the diagonal brand watermark the original shows when no
    // device is connected, plus a "No connection" badge in the middle.
    static std::vector<uint32_t> pattern;
    static int patternW = 0, patternH = 0;
    if (patternW != v.w || patternH != v.h) {
      Canvas scratch;
      scratch.resize(v.w, v.h);
      scratch.fillWatermark(0, 0, v.w, v.h, "The KikGen Labs", 0xff171718u, 0xff2f2f33u, 22.0f,
                            2.3f, 250, 62);
      pattern.assign(scratch.pixels(), scratch.pixels() + size_t(v.w) * size_t(v.h));
      patternW = v.w;
      patternH = v.h;
    }
    for (int row = 0; row < v.h; ++row) {
      std::memcpy(c.pixels() + size_t(v.y + row) * size_t(c.width()) + size_t(v.x),
                  pattern.data() + size_t(row) * size_t(v.w), size_t(v.w) * sizeof(uint32_t));
    }

    const int cx = v.x + v.w / 2;
    const int cy = v.y + v.h / 2;
    const int radius = 104;
    for (int i = 0; i < 3; ++i)
      c.fillCircle(cx, cy, radius - i, 0xff6d6d70u);
    c.fillCircle(cx, cy, radius - 3, 0xff171718u);
    for (int i = 0; i < 3; ++i) {
      c.line(cx - 40, cy - 40, cx + 40, cy + 40, 0xff6d6d70u, 1);
      c.line(cx - 40, cy + 40, cx + 40, cy - 40, 0xff6d6d70u, 1);
    }
    const char* label = "No connection";
    const int tw = c.textWidth(label, 2.4f);
    c.text(cx - tw / 2, cy + radius - 6, label, 0xff8a8a8eu, 2.4f);
    if (plat::nowMs() < messageUntil_ && !message_.empty()) {
      const int mw = c.textWidth(message_, 1.7f);
      c.text(cx - mw / 2, cy + radius + 36, message_, messageColor_, 1.7f);
    }
    return;
  }

  // drawFit/drawActual expect a dense buffer; the video rectangle is full width,
  // so it can be written in place, otherwise a temporary buffer is used.
  static std::vector<uint32_t> scratch;
  const bool dense = (v.x == 0 && v.w == c.width());
  uint32_t* dst = dense ? (c.pixels() + size_t(v.y) * c.width()) : nullptr;
  if (!dense) scratch.resize(size_t(v.w) * size_t(v.h));
  uint32_t* target = dense ? dst : scratch.data();

  if (scaleFit_) {
    mpc::FrameBuffer::drawFit(rgb.data(), fw, fh, target, v.w, v.h, 0xff000000u);
  } else {
    mpc::FrameBuffer::drawActual(rgb.data(), fw, fh, target, v.w, v.h, panX_, panY_, 0xff000000u);
  }
  if (!dense) {
    for (int y = 0; y < v.h; ++y) {
      uint32_t* row = c.pixels() + size_t(v.y + y) * c.width() + v.x;
      std::memcpy(row, scratch.data() + size_t(y) * v.w, size_t(v.w) * sizeof(uint32_t));
    }
  }

  if (plat::nowMs() < messageUntil_ && !message_.empty()) {
    int tw = c.textWidth(message_, 1.7f);
    int mx = v.x + (v.w - tw) / 2;
    c.fillRoundRect(mx - 14, v.y + 14, tw + 28, 30, 8, 0xcc000000u);
    c.text(mx, v.y + 21, message_, messageColor_, 1.7f);
  }
  if (recording_) {
    c.fillCircle(v.x + v.w - 28, v.y + 28, 8, theme::kAccent);
    c.text(v.x + v.w - 60, v.y + 22, "REC", theme::kAccent, 1.6f);
  }
}

void ViewerApp::drawStatusBar(Canvas& c, const Layout& l) {
  const Rect& s = l.statusBar;
  c.fillRect(s.x, s.y, s.w, s.h, theme::kToolbar);
  c.fillRect(s.x, s.y, s.w, 1, theme::kPanelEdge);
  std::string left;
  uint32_t color = theme::kTextDim;
  if (state_ == mpc::ClientState::Connected && settings_.showStats) {
    mpc::ClientStats st = client_.stats();
    char buf[160];
    std::snprintf(buf, sizeof(buf), "%.1f fps   %.1f kbit/s   Q %u   RTT %.0f ms   %s", double(st.fps),
                  st.kbps, unsigned(st.quality), st.rttMs, control_ ? "CONTROL" : "");
    left = buf;
    if (control_) color = theme::kAccent;
  } else if (!message_.empty()) {
    left = message_;
    color = plat::nowMs() < messageUntil_ ? messageColor_ : theme::kTextFaint;
  }
  c.text(10, s.y + 6, left, color, 1.6f);

  // Audio level meter on the right.
  if (settings_.showAudioMeter && (audio_ || recording_)) {
    int meterW = 120, meterH = 10;
    int mx = s.x + s.w - meterW - 60;
    int my = s.y + (s.h - meterH) / 2;
    c.fillRoundRect(mx, my, meterW, meterH, 4, theme::kFieldBg);
    float level = normalizedDb(peakDb_);
    uint32_t color2 = level > 0.9f ? theme::kMeterHot
                                   : (level > 0.7f ? theme::kMeterMid : theme::kMeterLow);
    c.fillRoundRect(mx + 1, my + 1, int((meterW - 2) * level), meterH - 2, 3, color2);
    char db[24];
    std::snprintf(db, sizeof(db), "%.0f dB", double(shownPeakDb_));
    c.text(mx + meterW + 8, s.y + 6, db, theme::kTextFaint, 1.4f);
  }
}

void ViewerApp::drawRecentHosts(Canvas& c, const Layout& l) {
  if (!recentOpen_) return;
  const Rect& r = l.recentList;
  c.fillRoundRect(r.x, r.y, r.w, r.h, 8, 0xf01c1e22u);
  c.strokeRect(r.x, r.y, r.w, r.h, theme::kPanelEdge, 1);
  if (settings_.recentHosts.empty()) {
    c.text(r.x + 10, r.y + 10, "No recent hosts", theme::kTextFaint, 1.6f);
    return;
  }
  for (size_t i = 0; i < settings_.recentHosts.size(); ++i) {
    const mpc::RecentHost& h = settings_.recentHosts[i];
    int y = r.y + 3 + int(i) * l.recentItemHeight;
    if (y + l.recentItemHeight > r.y + r.h) break;
    bool hovered = mouseX_ >= r.x && mouseX_ < r.x + r.w && mouseY_ >= y &&
                   mouseY_ < y + l.recentItemHeight;
    if (hovered) c.fillRect(r.x + 1, y, r.w - 2, l.recentItemHeight, theme::kButtonHover);
    std::string label = h.host + (h.port != mpc::kDefaultPort ? ":" + std::to_string(h.port) : "");
    if (!h.model.empty()) label += "   " + h.model;
    c.text(r.x + 10, y + 7, label, theme::kText, 1.5f);
  }
}

void ViewerApp::drawPanel(Canvas& c, const Layout& l) {
  if (panel_ == Panel::None) return;
  // Dim the background.
  c.fillRect(0, kToolbarHeight, c.width(), c.height() - kToolbarHeight, 0x99000000u);
  const Rect& p = l.panel;
  c.fillRoundRect(p.x, p.y, p.w, p.h, 18, theme::kPanel);
  c.strokeRect(p.x, p.y, p.w, p.h, theme::kPanelEdge, 1);

  std::string title;
  if (panel_ == Panel::Settings) title = "Settings";
  else if (panel_ == Panel::DeviceInfo) title = "Device Information";
  else title = "About";
  c.text(p.x + 24, p.y + 18, title, theme::kText, 2.2f);
  bool closeHover = l.panelClose.contains(mouseX_, mouseY_);
  c.fillRoundRect(l.panelClose.x, l.panelClose.y, l.panelClose.w, l.panelClose.h, 7,
                  closeHover ? theme::kButtonHover : theme::kButton);
  c.text(l.panelClose.x + 10, l.panelClose.y + 4, "x", theme::kText, 2.0f);

  int y = p.y + 64;
  auto row = [&](const std::string& label, const std::string& value, uint32_t color) {
    c.text(p.x + 24, y, label, theme::kTextDim, 1.7f);
    c.text(p.x + 250, y, value, color, 1.7f);
    y += 28;
  };
  auto checkRow = [&](const std::string& label, bool value) {
    c.fillRoundRect(p.x + 24, y, 18, 18, 4, theme::kFieldBg);
    c.strokeRect(p.x + 24, y, 18, 18, theme::kPanelEdge, 1);
    if (value) {
      c.line(p.x + 28, y + 9, p.x + 32, y + 14, theme::kAccentGreen, 2);
      c.line(p.x + 32, y + 14, p.x + 39, y + 3, theme::kAccentGreen, 2);
    }
    c.text(p.x + 54, y, label, theme::kText, 1.7f);
    y += 30;
  };

  if (panel_ == Panel::Settings) {
    checkRow("Show mouse presses on screen", settings_.showPresses);
    checkRow("Show connection information", settings_.showStats);
    checkRow("Show port number", settings_.showPort);
    checkRow("Show volume and level meter", settings_.showAudioMeter);
    y += 8;
    c.text(p.x + 24, p.y + 196, "Audio output", theme::kTextDim, 1.7f);
    const int rowH = 22, visibleRows = 4;
    const int listTop = p.y + 218;
    if (!audioDevicesLoaded_) refreshAudioDevices();
    const int maxScroll = std::max(0, int(audioDevices_.size()) - visibleRows);
    if (audioDeviceScroll_ > maxScroll) audioDeviceScroll_ = maxScroll;
    if (audioDeviceScroll_ < 0) audioDeviceScroll_ = 0;
    for (int i = 0; i < visibleRows; ++i) {
      const int index = audioDeviceScroll_ + i;
      if (index >= int(audioDevices_.size())) break;
      const plat::AudioDeviceInfo& d = audioDevices_[size_t(index)];
      const Rect row{p.x + 24, listTop + i * rowH, p.w - 48, rowH - 1};
      const bool selected = d.id == settings_.audioDevice;
      const bool hovered = row.contains(mouseX_, mouseY_);
      if (selected || hovered)
        c.fillRoundRect(row.x, row.y, row.w, row.h, 5,
                        selected ? theme::kButtonActive : theme::kButtonHover);
      if (selected) {
        c.fillCircle(row.x + 10, row.y + row.h / 2, 3, theme::kAccentGreen);
      }
      c.text(row.x + 22, row.y + 3, d.name, selected ? theme::kText : theme::kTextDim, 1.5f);
    }
    if (maxScroll > 0) {
      std::string hint = "scroll for more (" + std::to_string(audioDevices_.size()) + " outputs)";
      c.text(p.x + 24, listTop + visibleRows * rowH + 2, hint, theme::kTextFaint, 1.3f);
    }
    if (!audioError_.empty()) {
      c.text(p.x + 24, p.y + 306, ("Audio error: " + audioError_).c_str(), theme::kAccent, 1.4f);
    }
    // Output sample rate (the original stores it in audioDeviceRate).
    {
      const Rect row{p.x + 24, p.y + 326, p.w - 48, 22};
      const bool hovered = row.contains(mouseX_, mouseY_);
      if (hovered) c.fillRoundRect(row.x, row.y, row.w, row.h, 5, theme::kButtonHover);
      c.text(row.x + 8, row.y + 3, "Sample rate", theme::kTextDim, 1.5f);
      std::string value;
      if (settings_.audioRate > 0) {
        value = std::to_string(settings_.audioRate) + " Hz";
        if (haveAudioFormat_ && uint32_t(settings_.audioRate) != audioFormat_.rate)
          value += " (resampled)";
      } else {
        value = "follow the stream";
        if (haveAudioFormat_ && audioFormat_.rate)
          value += " (" + std::to_string(audioFormat_.rate) + " Hz)";
      }
      c.text(row.x + 150, row.y + 3, value, theme::kText, 1.5f);
      c.text(row.x + row.w - 16, row.y + 3, ">", theme::kTextFaint, 1.5f);
    }
    // Output buffer (the original stores it in audioDeviceBufferSize).
    {
      const Rect row{p.x + 24, p.y + 354, p.w - 48, 22};
      const bool hovered = row.contains(mouseX_, mouseY_);
      if (hovered) c.fillRoundRect(row.x, row.y, row.w, row.h, 5, theme::kButtonHover);
      c.text(row.x + 8, row.y + 3, "Buffer (latency)", theme::kTextDim, 1.5f);
      std::string value = settings_.audioBufferFrames > 0
                              ? std::to_string(settings_.audioBufferFrames) + " frames"
                              : "device default";
      if (settings_.audioBufferFrames > 0 && sinkRate() > 0) {
        char ms[32];
        std::snprintf(ms, sizeof(ms), "  (%.1f ms)",
                      double(settings_.audioBufferFrames) * 1000.0 / double(sinkRate()));
        value += ms;
      }
      c.text(row.x + 150, row.y + 3, value, theme::kText, 1.5f);
      c.text(row.x + row.w - 16, row.y + 3, ">", theme::kTextFaint, 1.5f);
    }
    c.text(p.x + 24, p.y + 386, "Volume (mouse wheel on the meter)", theme::kTextDim, 1.5f);
    c.fillRoundRect(p.x + 24, p.y + 408, 300, 8, 4, theme::kFieldBg);
    c.fillRoundRect(p.x + 24, p.y + 408, int(300 * volume_), 8, 4, theme::kAccent);
    char volText[16];
    std::snprintf(volText, sizeof(volText), "%d%%", int(volume_ * 100.0 + 0.5));
    c.text(p.x + 334, p.y + 402, volText, theme::kTextFaint, 1.4f);
  } else if (panel_ == Panel::DeviceInfo) {
    row("Device", haveDescription_ ? desc_.name : "unknown", theme::kText);
    if (haveDescription_) {
      row("Screen size", std::to_string(desc_.width) + " x " + std::to_string(desc_.height) + " pixels",
          theme::kText);
      row("Accepts control", desc_.control ? "yes" : "no (view only)", theme::kText);
    } else {
      row("Screen size", "unknown", theme::kTextFaint);
      row("Accepts control", "unknown", theme::kTextFaint);
    }
    row("Protocol version", "2", theme::kText);
    mpc::ClientStats st = client_.stats();
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.1f fps", double(st.fps));
    row("Frame rate", buf, theme::kText);
    std::snprintf(buf, sizeof(buf), "%.1f kbit/s", st.kbps);
    row("Video data rate", buf, theme::kText);
    std::snprintf(buf, sizeof(buf), "%.0f ms", st.rttMs);
    row("Round-trip time", buf, theme::kText);
    std::snprintf(buf, sizeof(buf), "Q %u (0 is best)", unsigned(st.quality));
    row("Quality level", buf, theme::kText);
    std::string formatText = "not offered by the device";
    if (haveAudioFormat_) {
      if (!audioStatus_[0].empty()) {
        formatText = audioStatus_[0];
      } else {
        switch (audioFormat_.format) {
          case 0: formatText = "PCM 16-bit"; break;
          case 1: formatText = "IMA ADPCM"; break;
          case 2: formatText = "Lossless"; break;
          default: formatText = "format " + std::to_string(audioFormat_.format); break;
        }
      }
    }
    row("Audio format", formatText, haveAudioFormat_ ? theme::kText : theme::kTextFaint);
    std::snprintf(buf, sizeof(buf), "%.0f dB", double(shownPeakDb_));
    row("Audio level (peak)", buf, theme::kText);

    // Two-minute history: frame rate (green) and data rate (yellow).
    int gx = p.x + 24, gy = p.y + p.h - 110, gw = p.w - 48, gh = 80;
    c.fillRoundRect(gx, gy, gw, gh, 8, theme::kFieldBg);
    if (history_.size() > 1) {
      float maxFps = 1, maxKbps = 1;
      for (auto& s : history_) {
        maxFps = std::max(maxFps, s.fps);
        maxKbps = std::max(maxKbps, s.kbps);
      }
      int prevX = gx, prevY = gy + gh;
      for (size_t i = 0; i < history_.size(); ++i) {
        int px = gx + int(double(i) / double(history_.size() - 1) * (gw - 2));
        int py = gy + gh - 2 - int(history_[i].fps / maxFps * (gh - 6));
        if (i) c.line(prevX, prevY, px, py, theme::kMeterLow, 1);
        prevX = px;
        prevY = py;
      }
      prevX = gx;
      prevY = gy + gh;
      for (size_t i = 0; i < history_.size(); ++i) {
        int px = gx + int(double(i) / double(history_.size() - 1) * (gw - 2));
        int py = gy + gh - 2 - int(history_[i].kbps / maxKbps * (gh - 6));
        if (i) c.line(prevX, prevY, px, py, theme::kAccentYellow, 1);
        prevX = px;
        prevY = py;
      }
    }
    c.text(gx + 6, gy + 4, "frame rate / data rate - 2 min", theme::kTextFaint, 1.3f);
  } else {
    y = p.y + 70;
    c.text(p.x + 24, y, "MPC Remote Screen Viewer", theme::kText, 2.2f);
    y += 40;
    c.text(p.x + 24, y, std::string("Version ") + MPC_APP_VERSION + "  (clean-room rebuild)",
           theme::kTextDim, 1.7f);
    y += 26;
    c.text(p.x + 24, y, "Independent reimplementation, native C++", theme::kTextDim, 1.7f);
    y += 26;
    c.text(p.x + 24, y, "Protocol v2 - default port 7447 - HMAC-SHA256 auth", theme::kTextDim, 1.5f);
    y += 26;
    c.text(p.x + 24, y, "F11 full screen   F12 control   P screenshot   Ctrl+, settings",
           theme::kTextDim, 1.5f);
  }
}

void ViewerApp::render() {
  plat::LockGuard lock(mu_);
  // Without a window the canvas size was chosen by the caller (--ui-snapshot),
  // so it is kept as-is instead of falling back to a default.
  int w = window_ ? window_->width() : canvas_.width();
  int h = window_ ? window_->height() : canvas_.height();
  if (w <= 0) w = 1100;
  if (h <= 0) h = 720;
  if (canvas_.width() != w || canvas_.height() != h) canvas_.resize(w, h);
  canvas_.clear(theme::kWindowBg);

  Layout l = layoutFor(w, h);
  drawToolbar(canvas_, l);
  drawVideo(canvas_, l);
  drawStatusBar(canvas_, l);
  drawRecentHosts(canvas_, l);
  drawPanel(canvas_, l);
}

// ---------------------------------------------------------------------------
// Events
// ---------------------------------------------------------------------------

bool ViewerApp::deviceCoords(int px, int py, const Layout& l, int& dx, int& dy) const {
  const int fw = frame_.width();
  const int fh = frame_.height();
  if (fw <= 0 || fh <= 0 || l.video.w <= 0 || l.video.h <= 0) return false;
  if (scaleFit_) {
    double scale = std::min(double(l.video.w) / fw, double(l.video.h) / fh);
    int offX = int((l.video.w - fw * scale) / 2);
    int offY = int((l.video.h - fh * scale) / 2);
    dx = int((px - l.video.x - offX) / scale);
    dy = int((py - l.video.y - offY) / scale);
  } else {
    dx = px - l.video.x - panX_;
    dy = py - l.video.y - panY_;
  }
  return dx >= 0 && dy >= 0 && dx < fw && dy < fh;
}

void ViewerApp::clampPan(const Layout& l) {
  int fw = frame_.width();
  int fh = frame_.height();
  if (fw <= 0 || fh <= 0) return;
  int minX = std::min(0, l.video.w - fw);
  int minY = std::min(0, l.video.h - fh);
  panX_ = std::max(minX, std::min(0, panX_));
  panY_ = std::max(minY, std::min(0, panY_));
}

void ViewerApp::handleEvent(const plat::Event& e) {
  Layout l = window_ ? layoutFor(window_->width(), window_->height()) : Layout{};

  switch (e.type) {
    case plat::Event::MouseMoveEvent: {
      lastMouseX_ = mouseX_;
      lastMouseY_ = mouseY_;
      mouseX_ = e.x;
      mouseY_ = e.y;
      if (dragging_ && !control_ && !scaleFit_) {
        panX_ += e.x - lastMouseX_;
        panY_ += e.y - lastMouseY_;
        clampPan(l);
      } else if (control_ && state_ == mpc::ClientState::Connected && l.video.contains(e.x, e.y)) {
        int dx = 0, dy = 0;
        if (deviceCoords(e.x, e.y, l, dx, dy)) {
          client_.sendInput(mpc::encodeInputMove(uint16_t(dx), uint16_t(dy), uint8_t(buttonsDown_)));
        }
      }
      break;
    }
    case plat::Event::MouseDownEvent: {
      mouseX_ = e.x;
      mouseY_ = e.y;
      if (panel_ != Panel::None) {
        if (l.panelClose.contains(e.x, e.y)) {
          panel_ = Panel::None;
        } else if (panel_ == Panel::Settings && l.panel.contains(e.x, e.y)) {
          const int y = l.panel.y + 64;
          const int rowH = 22, visibleRows = 4;
          const int listTop = l.panel.y + 218;
          if (e.y >= y && e.y < y + 30) {
            settings_.showPresses = !settings_.showPresses;
            saveSettings();
          } else if (e.y >= y + 30 && e.y < y + 60) {
            settings_.showStats = !settings_.showStats;
            saveSettings();
          } else if (e.y >= y + 60 && e.y < y + 90) {
            settings_.showPort = !settings_.showPort;
            saveSettings();
          } else if (e.y >= y + 90 && e.y < y + 120) {
            settings_.showAudioMeter = !settings_.showAudioMeter;
            saveSettings();
          } else if (e.y >= listTop && e.y < listTop + visibleRows * rowH) {
            const int index = audioDeviceScroll_ + (e.y - listTop) / rowH;
            if (index >= 0 && index < int(audioDevices_.size())) {
              const std::string id = audioDevices_[size_t(index)].id;
              if (id != settings_.audioDevice) selectAudioDevice(id);
            }
          } else if (e.y >= l.panel.y + 326 && e.y < l.panel.y + 350) {
            static const int kRates[] = {0, 44100, 48000, 96000};
            int index = 0;
            for (int i = 0; i < 4; ++i)
              if (kRates[i] == settings_.audioRate) index = i;
            settings_.audioRate = kRates[(index + 1) % 4];
            saveSettings();
            {
              plat::LockGuard lock(mu_);
              closeAudioSinkLocked();
              lastSinkAttemptMs_ = 0;
              if (audio_) updateAudioSink();
            }
          } else if (e.y >= l.panel.y + 354 && e.y < l.panel.y + 378) {
            static const int kBuffers[] = {0, 256, 512, 1024, 2048, 4096};
            int index = 0;
            for (int i = 0; i < 6; ++i)
              if (kBuffers[i] == settings_.audioBufferFrames) index = i;
            settings_.audioBufferFrames = kBuffers[(index + 1) % 6];
            saveSettings();
            {
              plat::LockGuard lock(mu_);
              closeAudioSinkLocked();
              lastSinkAttemptMs_ = 0;
              if (audio_) updateAudioSink();
            }
          } else if (e.y >= l.panel.y + 394 && e.y < l.panel.y + 428) {
            // Clicking the volume bar sets the level directly.
            const int rel = std::max(0, std::min(300, e.x - (l.panel.x + 24)));
            volume_ = double(rel) / 300.0;
            saveSettings();
          }
        }
        break;
      }

      if (recentOpen_) {
        if (l.recentList.contains(e.x, e.y)) {
          int index = (e.y - l.recentList.y - 3) / l.recentItemHeight;
          if (index >= 0 && size_t(index) < settings_.recentHosts.size()) {
            const mpc::RecentHost& h = settings_.recentHosts[size_t(index)];
            host_.setText(h.host);
            port_.setText(std::to_string(h.port));
            pass_.clear();
          }
          recentOpen_ = false;
          break;
        }
        recentOpen_ = false;
      }

      auto clickInto = [&](Focus f, const Rect& r, TextEdit& edit) {
        setFocus(f, e.x - (r.x + 8) + edit.scrollPx);
        edit.ensureVisible(r.w - 16,
                           [this](const std::string& v) { return measureText(v); });
      };
      if (l.hostField.contains(e.x, e.y)) {
        clickInto(Focus::Host, l.hostField, host_);
      } else if (l.hostArrow.contains(e.x, e.y)) {
        focus_ = Focus::None;
        recentOpen_ = !recentOpen_;
      } else if (l.portField.valid() && l.portField.contains(e.x, e.y)) {
        clickInto(Focus::Port, l.portField, port_);
      } else if (l.passwordField.valid() && l.passwordField.contains(e.x, e.y)) {
        clickInto(Focus::Password, l.passwordField, pass_);
      } else if (l.passwordToggle.valid() && l.passwordToggle.contains(e.x, e.y)) {
        focus_ = Focus::None;
        showPassword_ = !showPassword_;
      } else if (l.connect.contains(e.x, e.y)) {
        focus_ = Focus::None;
        doConnect();
      } else if (l.control.contains(e.x, e.y)) {
        toggleControl();
      } else if (l.scale.contains(e.x, e.y)) {
        toggleScale();
      } else if (l.fullscreen.contains(e.x, e.y)) {
        toggleFullscreen();
      } else if (l.settings.contains(e.x, e.y)) {
        openSettings();
      } else if (l.info.contains(e.x, e.y)) {
        panel_ = Panel::DeviceInfo;
      } else if (l.screenshot.contains(e.x, e.y)) {
        takeScreenshot();
      } else if (l.record.contains(e.x, e.y)) {
        toggleRecording();
      } else if (l.audio.contains(e.x, e.y)) {
        toggleAudio();
      } else if (l.video.contains(e.x, e.y) && state_ == mpc::ClientState::Connected) {
        if (control_) {
          int dx = 0, dy = 0;
          if (deviceCoords(e.x, e.y, l, dx, dy)) {
            dragButton_ = e.button;
            buttonsDown_ |= (1 << e.button);
            client_.sendInput(mpc::encodeInputButton(uint16_t(dx), uint16_t(dy),
                                                     uint8_t(e.button), true));
            dragging_ = true;
          }
        } else if (!scaleFit_) {
          dragging_ = true;
        } else {
          setMessage("Remote control is off: click the Control button (or press F12) to enable it",
                     theme::kAccent, 5000);
        }
      }
      break;
    }
    case plat::Event::MouseUpEvent: {
      mouseX_ = e.x;
      mouseY_ = e.y;
      if (dragging_) {
        if (control_ && state_ == mpc::ClientState::Connected) {
          int dx = 0, dy = 0;
          if (deviceCoords(e.x, e.y, l, dx, dy)) {
            client_.sendInput(mpc::encodeInputButton(uint16_t(dx), uint16_t(dy),
                                                     uint8_t(dragButton_), false));
          }
        }
        buttonsDown_ &= ~(1 << dragButton_);
        dragging_ = false;
      }
      break;
    }
    case plat::Event::WheelEvent: {
      if (state_ == mpc::ClientState::Connected && control_ && l.video.contains(mouseX_, mouseY_)) {
        int vx = 0, vy = 0;
        if (deviceCoords(mouseX_, mouseY_, l, vx, vy)) {
          client_.sendInput(mpc::encodeInputWheel(uint16_t(vx), uint16_t(vy), int16_t(e.dy)));
        }
      } else if (!scaleFit_ && l.video.contains(mouseX_, mouseY_)) {
        panY_ -= e.dy * 40;
        clampPan(l);
      } else if (panel_ == Panel::Settings && l.panel.contains(mouseX_, mouseY_) &&
                 mouseY_ >= l.panel.y + 218 &&
                 mouseY_ < l.panel.y + 218 + 4 * 22) {
        // Scroll the output list.
        audioDeviceScroll_ -= e.dy;
        saveSettings();
      } else if (panel_ == Panel::Settings && l.panel.contains(mouseX_, mouseY_) &&
                 mouseY_ >= l.panel.y + 340 && mouseY_ < l.panel.y + 390) {
        // Wheel up (dy = +1) is louder.
        if (std::getenv("MPC_DEBUG_WHEEL"))
          std::fprintf(stderr, "wheel dy=%d volume=%.2f at %d,%d\n", e.dy, volume_, mouseX_,
                       mouseY_);
        volume_ = std::max(0.0, std::min(1.0, volume_ + e.dy * 0.02));
        saveSettings();
      } else if (settings_.showAudioMeter && l.statusBar.contains(mouseX_, mouseY_)) {
        // Wheel up (dy = +1) is louder.
        if (std::getenv("MPC_DEBUG_WHEEL"))
          std::fprintf(stderr, "wheel dy=%d volume=%.2f at %d,%d\n", e.dy, volume_, mouseX_,
                       mouseY_);
        volume_ = std::max(0.0, std::min(1.0, volume_ + e.dy * 0.02));
        saveSettings();
      }
      break;
    }
    case plat::Event::KeyDownEvent: {
      const bool ctrl = (e.mods & 2) != 0;
      if (e.key == plat::kKeyF11) {
        toggleFullscreen();
        return;
      }
      if (e.key == plat::kKeyF12) {
        toggleControl();
        return;
      }
      if (e.key == plat::kKeyEscape) {
        if (fullscreen_) {
          toggleFullscreen();
        } else if (panel_ != Panel::None) {
          panel_ = Panel::None;
        } else if (recentOpen_) {
          recentOpen_ = false;
        } else if (focus_ != Focus::None) {
          focus_ = Focus::None;
        }
        return;
      }
      if (ctrl && (e.key == ',' || e.key == ';')) {
        openSettings();
        return;
      }
      if (ctrl && (e.key == 'r' || e.key == 'R')) {
        toggleRecording();
        return;
      }
      if (TextEdit* edit = focusedEdit()) {
        bool changed = false;
        if (e.key == plat::kKeyLeft) changed = edit->moveLeft();
        else if (e.key == plat::kKeyRight) changed = edit->moveRight();
        else if (e.key == plat::kKeyHome) { edit->moveHome(); changed = true; }
        else if (e.key == plat::kKeyEnd) { edit->moveEnd(); changed = true; }
        else if (e.key == plat::kKeyBackspace) changed = edit->backspace();
        else if (e.key == plat::kKeyDelete) changed = edit->deleteForward();
        else if (e.key == plat::kKeyEnter) {
          focus_ = Focus::None;
          doConnect();
          return;
        } else if (e.key == plat::kKeyTab) {
          Focus next = Focus::Host;
          if (focus_ == Focus::Host) next = l.portField.valid() ? Focus::Port : Focus::Password;
          else if (focus_ == Focus::Port) next = Focus::Password;
          else next = Focus::Host;
          setFocus(next);
          return;
        } else if (e.key == plat::kKeyEscape) {
          focus_ = Focus::None;
          return;
        }
        if (changed) {
          caretBlinkMs_ = plat::nowMs();
          const Rect& r = focus_ == Focus::Host ? l.hostField
                          : focus_ == Focus::Port ? l.portField
                                                  : l.passwordField;
          edit->ensureVisible(r.w - 16, [this](const std::string& v) { return measureText(v); });
        }
        return;
      }
      if (state_ == mpc::ClientState::Connected && control_) {
        if (e.key < 0x1000) {
          if (e.key >= 0x20 && e.key <= 0x7e) {
            client_.sendInput(mpc::encodeInputText(std::string(1, char(e.key))));
          } else {
            client_.sendInput(mpc::encodeInputKey(uint16_t(e.key), true, uint8_t(e.mods)));
          }
        }
      } else if (e.key == 'p' || e.key == 'P') {
        takeScreenshot();
      }
      break;
    }
    case plat::Event::KeyUpEvent: {
      if (state_ == mpc::ClientState::Connected && control_ && e.key < 0x1000) {
        client_.sendInput(mpc::encodeInputKey(uint16_t(e.key), false, uint8_t(e.mods)));
      }
      break;
    }
    case plat::Event::TextInputEvent: {
      if (TextEdit* edit = focusedEdit()) {
        std::string filtered;
        for (char ch : e.text) {
          if (focus_ == Focus::Port && (ch < '0' || ch > '9')) continue;
          if (static_cast<unsigned char>(ch) < 0x20) continue;
          filtered.push_back(ch);
        }
        const int limit = focus_ == Focus::Host ? 255 : (focus_ == Focus::Port ? 5 : 128);
        while (edit->size() + int(filtered.size()) > limit && !filtered.empty())
          filtered.pop_back();
        if (!filtered.empty() && edit->insert(filtered)) {
          caretBlinkMs_ = plat::nowMs();
          const Layout& ll = l;
          const Rect& r = focus_ == Focus::Host ? ll.hostField
                          : focus_ == Focus::Port ? ll.portField
                                                  : ll.passwordField;
          edit->ensureVisible(r.w - 16,
                              [this](const std::string& v) { return measureText(v); });
        }
        return;
      }
      if (state_ == mpc::ClientState::Connected && control_ && !e.text.empty()) {
        client_.sendInput(mpc::encodeInputText(e.text));
      }
      break;
    }
    case plat::Event::ResizeEvent:
      canvas_.resize(e.x, e.y);
      break;
    case plat::Event::CloseEvent:
      running_ = false;
      break;
    default:
      break;
  }
}

// ---------------------------------------------------------------------------
// Headless mode
// ---------------------------------------------------------------------------

int ViewerApp::runHeadless(const AppOptions& options) {
  host_.setText(options.host.empty() ? settings_.host : options.host);
  if (options.havePort) port_.setText(std::to_string(options.port));
  pass_.setText(options.password);
  audio_ = options.audio;
  control_ = options.control;
  if (host_.text.empty()) {
    std::fprintf(stderr, "headless: no host given\n");
    return 2;
  }
  mpc::ClientConfig cfg;
  cfg.host = host_.text;
  int port = std::atoi(port_.text.c_str());
  cfg.port = uint16_t(port > 0 && port < 65536 ? port : mpc::kDefaultPort);
  cfg.password = pass_.text;
  cfg.audio = audio_;
  cfg.control = control_;
  cfg.trace = options.trace;
  if (!options.recordPath.empty()) {
    recordPath_ = options.recordPath;
    pendingRecord_ = true;
  }
  client_.start(cfg);

  const int wantFrames = options.frames > 0 ? options.frames : 10;
  uint64_t deadline = plat::nowMs() + uint64_t(options.timeoutMs);
  int lastSeen = -1;
  bool sawAttempt = false;
  while (plat::nowMs() < deadline) {
    {
      plat::LockGuard lock(mu_);
      if (framesApplied_ >= wantFrames) break;
      if (state_ != mpc::ClientState::Disconnected) sawAttempt = true;
      if (framesApplied_ != lastSeen) {
        lastSeen = framesApplied_;
        deadline = plat::nowMs() + uint64_t(options.timeoutMs);
      }
      // Stop on a terminal error, but not on the initial "Disconnected" state.
      if (sawAttempt && state_ == mpc::ClientState::Disconnected && framesApplied_ == 0) break;
      if (haveDescription_ && state_ == mpc::ClientState::Disconnected) break;
    }
    plat::sleepMs(5);
  }
  plat::sleepMs(60);  // let the last frame land

  int exitCode = 0;
  {
    plat::LockGuard lock(mu_);
    if (!options.screenshotPath.empty()) {
      if (!frame_.savePng(options.screenshotPath)) exitCode = 1;
    }
    if (!options.recordPath.empty()) {
      if (recording_) {
        recorder_.close();
        recording_ = false;
      }
      if (recorder_.frameCount() == 0) exitCode = 1;
    }
  }

  client_.stop();

  plat::LockGuard lock(mu_);
  std::printf("connected=%d\n", state_ == mpc::ClientState::Connected ? 1 : 0);
  std::printf("frames=%d\n", framesApplied_);
  std::printf("width=%d\n", desc_.width);
  std::printf("height=%d\n", desc_.height);
  std::printf("name=%s\n", desc_.name.c_str());
  if (!options.screenshotPath.empty()) std::printf("screenshot=%s\n", options.screenshotPath.c_str());
  if (!options.recordPath.empty()) std::printf("recording=%s\n", options.recordPath.c_str());
  if (!message_.empty()) std::printf("message=%s\n", message_.c_str());
  if (framesApplied_ == 0) exitCode = 1;
  return exitCode;
}

int ViewerApp::runProbe(const AppOptions& options) {
  // Connects, dumps the greeting and a couple of packets, then exits.  Used to
  // compare a real device against the reconstructed specification.
  host_.setText(options.host.empty() ? settings_.host : options.host);
  if (options.havePort) port_.setText(std::to_string(options.port));
  int port = std::atoi(port_.text.c_str());
  if (port <= 0 || port > 65535) port = mpc::kDefaultPort;
  plat::Socket socket;
  std::string error;
  std::printf("connecting to %s:%d\n", host_.text.c_str(), port);
  if (!socket.connectTo(host_.text, uint16_t(port), 5000, error)) {
    std::printf("connect failed: %s\n", error.c_str());
    return 1;
  }
  std::vector<uint8_t> buffer;
  uint64_t deadline = plat::nowMs() + 5000;
  int printed = 0;
  while (printed < 3 && plat::nowMs() < deadline) {
    size_t offset = 0;
    mpc::Packet packet;
    mpc::FrameResult r = mpc::decodePacket(buffer, offset, packet);
    if (r == mpc::FrameResult::Ok) {
      buffer.erase(buffer.begin(), buffer.begin() + long(offset));
      std::printf("packet op=0x%02x len=%zu\n  hex=", packet.op, packet.payload.size());
      size_t shown = packet.payload.size() < 64 ? packet.payload.size() : 64;
      for (size_t i = 0; i < shown; ++i) std::printf("%02x", packet.payload[i]);
      std::printf("\n");
      if (packet.op == mpc::kOpHello) {
        mpc::Hello hello;
        if (mpc::parseHello(mpc::ByteView(packet.payload), hello)) {
          std::printf("  greeting: magic=RSCR version=%u field6=%u challenge=",
                      unsigned(hello.version), unsigned(hello.field6));
          for (int i = 0; i < 16; ++i) std::printf("%02x", hello.challenge[i]);
          std::printf("\n");
        } else {
          std::printf("  greeting: no RSCR magic / too short\n");
        }
      }
      ++printed;
      continue;
    }
    if (r == mpc::FrameResult::Error) {
      std::printf("framing error (unexpected opcode/length)\n");
      return 1;
    }
    uint8_t chunk[4096];
    int n = socket.recvSome(chunk, sizeof(chunk), 500);
    if (n < 0) {
      std::printf("connection closed after %d packet(s)\n", printed);
      return printed > 0 ? 0 : 1;
    }
    if (n > 0) buffer.insert(buffer.end(), chunk, chunk + n);
  }
  socket.close();
  if (printed == 0) {
    std::printf("no packet received\n");
    return 1;
  }
  return 0;
}

int ViewerApp::run(const AppOptions& options) {
  trace_ = options.trace;
  // Offscreen UI snapshot: render once at the requested size and write a PNG.
  if (!options.uiSnapshotPath.empty()) {
    if (options.havePort) port_.setText(std::to_string(options.port));
    if (!options.host.empty()) host_.setText(options.host);
    if (!options.password.empty()) pass_.setText(options.password);
    if (options.audio) audio_ = true;
    if (options.control) control_ = true;
    if (options.initialPanel == "settings") panel_ = Panel::Settings;
    else if (options.initialPanel == "info") panel_ = Panel::DeviceInfo;
    else if (options.initialPanel == "about") panel_ = Panel::About;
    canvas_.resize(options.uiWidth, options.uiHeight);
    render();
    return canvas_.savePng(options.uiSnapshotPath) ? 0 : 1;
  }
  if (options.probe) return runProbe(options);
  if (options.headless) return runHeadless(options);

  window_.reset(plat::WindowHost::create());
  if (!window_) {
    std::fprintf(stderr, "no window backend available\n");
    return 2;
  }
  if (!window_->open(1180, 760, windowTitle())) {
    std::fprintf(stderr, "cannot open window\n");
    return 2;
  }
  if (options.havePort) port_.setText(std::to_string(options.port));
  if (!options.host.empty()) host_.setText(options.host);
  if (!options.password.empty()) pass_.setText(options.password);
  if (options.audio) audio_ = true;
  if (options.control) control_ = true;
  if (options.initialPanel == "settings") panel_ = Panel::Settings;
  else if (options.initialPanel == "info") panel_ = Panel::DeviceInfo;
  else if (options.initialPanel == "about") panel_ = Panel::About;
  if (options.connectOnStart) doConnect();

  while (running_ && !window_->shouldClose()) {
    plat::Event e;
    while (window_->poll(e)) handleEvent(e);
    appendHistory();
    render();
    window_->present(canvas_.pixels(), canvas_.width(), canvas_.height());
    plat::sleepMs(8);
  }
  saveSettings();
  client_.stop();
  if (recording_) recorder_.close();
  return 0;
}

}  // namespace ui
