// Remote-screen client: one worker thread owns the socket and the protocol
// state machine (mirrors ScreenConnection::Thread of the original).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/protocol.h"
#include "platform/platform.h"

namespace mpc {

enum class ClientState { Disconnected, Connecting, Connected };

struct ClientConfig {
  std::string host;
  uint16_t port = kDefaultPort;
  std::string password;
  bool audio = false;
  bool control = false;
  int maxFps = 0;            // 0 = leave the server default
  uint8_t quality = 0x1f;    // value observed in the original 0x08 packet
  int ioTimeoutMs = 8000;
  bool retryFirstAttempt = true;
  bool trace = false;  // hex-dump every packet to stderr
};

struct ClientStats {
  uint64_t bytesIn = 0;
  uint64_t updates = 0;
  uint32_t lastSeq = 0;
  double rttMs = 0;
  uint8_t quality = 0;
  uint32_t fps = 0;
  double kbps = 0;
};

class ClientListener {
 public:
  virtual ~ClientListener() {}
  virtual void onState(ClientState state, const std::string& detail) = 0;
  virtual void onDescription(const ScreenDescription& desc) = 0;
  virtual void onUpdate(const Update& update) {}
  virtual void onAudioFormat(const AudioFormat& format) {}
  virtual void onAudioStatus(const std::string& a, const std::string& b,
                             const std::string& c) {}
  virtual void onAudio(const AudioFormat& format, ByteView data) {}
  virtual void onRtt(double ms) {}
};

class ScreenClient {
 public:
  explicit ScreenClient(ClientListener& listener);
  ~ScreenClient();

  void start(const ClientConfig& config);
  void stop();
  bool running() const;

  // Thread-safe out-of-band senders used by the UI.
  void setControlEnabled(bool on);
  void setAudioEnabled(bool on);
  void setMaxFps(int fps);
  void sendInput(const std::vector<uint8_t>& packet);

  ClientStats stats() const;

 private:
  struct Impl;
  Impl* impl_;
};

}  // namespace mpc
