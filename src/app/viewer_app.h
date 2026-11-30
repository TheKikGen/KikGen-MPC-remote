// The viewer application: UI, state machine and glue (no framework).
#pragma once

#include <memory>
#include <atomic>
#include <string>
#include <vector>

#include "app/canvas.h"
#include "app/text_edit.h"
#include "core/audio_codec.h"
#include "core/audio_pump.h"
#include "core/resampler.h"
#include "core/client.h"
#include "core/image.h"
#include "core/mov_recorder.h"
#include "core/settings.h"
#include "platform/platform.h"

namespace ui {

struct AppOptions {
  std::string host;
  std::string password;
  uint16_t port = 0;  // 0: use settings/desktop default
  bool havePort = false;
  bool audio = false;
  bool control = false;
  bool headless = false;
  bool showHelp = false;
  bool trace = false;
  bool probe = false;
  bool connectOnStart = false;
  std::string initialPanel;  // "settings", "info", "about" (testing/automation)
  int frames = 0;         // headless: stop after N frames (0 = 10)
  int timeoutMs = 20000;  // headless overall timeout
  std::string screenshotPath;
  // Renders the UI once, offscreen, and writes it as a PNG (documentation and
  // regression checks; no window is opened).
  std::string uiSnapshotPath;
  int uiWidth = 1180;
  int uiHeight = 760;
  std::string recordPath;
};

struct Rect {
  int x = 0, y = 0, w = 0, h = 0;
  bool contains(int px, int py) const {
    return px >= x && py >= y && px < x + w && py < y + h;
  }
  bool valid() const { return w > 0 && h > 0; }
};

class ViewerApp : public mpc::ClientListener {
 public:
  using TextEdit = ui::TextEdit;

  ViewerApp();
  ~ViewerApp() override;

  int run(const AppOptions& options);

  // ClientListener
  void onState(mpc::ClientState state, const std::string& detail) override;
  void onDescription(const mpc::ScreenDescription& desc) override;
  void onUpdate(const mpc::Update& update) override;
  void onAudioFormat(const mpc::AudioFormat& format) override;
  void onAudioStatus(const std::string& a, const std::string& b,
                     const std::string& c) override;
  void onAudio(const mpc::AudioFormat& format, mpc::ByteView data) override;
  void onRtt(double ms) override;

 private:
  enum class Panel { None, Settings, DeviceInfo, About };
  enum class Focus { None, Host, Port, Password };
  enum class Widget {
    None,
    HostField,
    HostArrow,
    PortField,
    PasswordField,
    PasswordToggle,
    Connect,
    Control,
    Scale,
    FullScreen,
    Info,
    Screenshot,
    Record,
    Audio,
    SettingsButton,
    PanelClose,
    PanelArea,
    RecentList,
  };

  struct Layout {
    Rect toolbar, hostField, hostArrow, portField, passwordField, passwordToggle;
    Rect connect, control, scale, fullscreen, info, screenshot, record, audio, settings;
    Rect video, statusBar, panel, panelClose;
    Rect recentList;
    int recentItemHeight = 0;
  };

  // UI
  Layout layoutFor(int width, int height) const;
  void render();
  void handleEvent(const plat::Event& event);
  void drawButton(Canvas& c, const Rect& r, const std::string& label, bool active, bool enabled,
                  bool greenWhenActive = true);
  void drawField(Canvas& c, const Rect& r, const TextEdit& edit, bool focused, bool masked,
                 const std::string& placeholder);
  int measureText(const std::string& s) const;
  TextEdit* focusedEdit();
  void setFocus(Focus f, int clickX = -1);
  void drawToolbar(Canvas& c, const Layout& l);
  void drawVideo(Canvas& c, const Layout& l);
  void drawStatusBar(Canvas& c, const Layout& l);
  void drawPanel(Canvas& c, const Layout& l);
  void drawRecentHosts(Canvas& c, const Layout& l);

  // Actions
  void doConnect();
  void doDisconnect();
  void toggleControl();
  void toggleAudio();
  void toggleScale();
  void toggleFullscreen();
  void takeScreenshot();
  void toggleRecording();
  void openSettings();
  void saveSettings();

  // Helpers
  void setMessage(const std::string& text, uint32_t color, int ms = 5000);
  void appendHistory();
  bool deviceCoords(int px, int py, const Layout& l, int& dx, int& dy) const;
  void clampPan(const Layout& l);
  void updateAudioSink();
  void refreshAudioDevices();
  void logAudio(const std::string& text) const;
  void closeAudioSinkLocked();  // caller holds mu_
  void selectAudioDevice(const std::string& id);
  int sinkRate() const;
  std::string defaultScreenshotName() const;
  std::string defaultRecordingName() const;

  // Headless
  int runHeadless(const AppOptions& options);
  int runProbe(const AppOptions& options);

  // State
  mutable plat::RecursiveMutex mu_;
  mpc::Settings settings_;
  mpc::ScreenClient client_;
  mpc::FrameBuffer frame_;
  mpc::AudioDecoder decoder_;
  mpc::MovRecorder recorder_;
  std::unique_ptr<plat::AudioSink> sink_;
  std::unique_ptr<plat::WindowHost> window_;
  Canvas canvas_;

  mpc::ClientState state_ = mpc::ClientState::Disconnected;
  mpc::ScreenDescription desc_;
  bool haveDescription_ = false;
  mpc::AudioFormat audioFormat_;
  bool haveAudioFormat_ = false;
  std::string audioStatus_[3];
  std::string message_ = "Enter the device's address";
  uint32_t messageColor_ = 0xff9a9ea4u;
  uint64_t messageUntil_ = 0;

  TextEdit host_;
  TextEdit port_;
  TextEdit pass_;
  uint64_t caretBlinkMs_ = 0;
  bool showPassword_ = false;
  bool control_ = false;
  bool audio_ = false;
  bool scaleFit_ = true;
  bool fullscreen_ = false;
  bool recording_ = false;
  bool sinkOpen_ = false;
  std::string audioError_;
  std::vector<plat::AudioDeviceInfo> audioDevices_;
  bool audioDevicesLoaded_ = false;
  int audioDeviceScroll_ = 0;
  std::unique_ptr<mpc::AudioPump> pump_;
  uint32_t deviceRate_ = 0;  // rate reported by the sink, 0 when unknown
  bool trace_ = false;
  bool pendingRecord_ = false;
  std::string recordPath_;
  Panel panel_ = Panel::None;
  bool recentOpen_ = false;
  Focus focus_ = Focus::None;
  int caret_ = 0;
  int panX_ = 0, panY_ = 0;
  bool dragging_ = false;
  int dragButton_ = 0;
  int buttonsDown_ = 0;

  int mouseX_ = 0, mouseY_ = 0;
  int lastMouseX_ = 0, lastMouseY_ = 0;
  Widget pressed_ = Widget::None;
  Widget hover_ = Widget::None;

  uint64_t lastFrameMs_ = 0;
  uint64_t recordingStartMs_ = 0;
  uint64_t lastSinkAttemptMs_ = 0;
  uint64_t audioRequestMs_ = 0;
  int audioRequestTries_ = 0;
  std::string settingsPath_;
  int framesApplied_ = 0;
  int recordedFrames_ = 0;
  double volume_ = 1.0;
  float peakDb_ = -100.0f;      // peak since the last history sample
  float shownPeakDb_ = -100.0f;  // last value, for the panel and status bar
  uint64_t peakResetMs_ = 0;

  struct Sample {
    float fps = 0, kbps = 0, rtt = 0, quality = 0, audioDb = -100;
  };
  std::vector<Sample> history_;
  uint64_t lastHistoryMs_ = 0;
  bool running_ = true;
};

}  // namespace ui
