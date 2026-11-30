// In-process mock server implementing the reconstructed protocol.  Used by the
// integration tests and by tools/mock_server_main.cpp for manual GUI testing.
#pragma once

#include <cstdint>
#include <string>

namespace mock {

struct Config {
  std::string password = "secret";
  uint16_t version = 2;
  std::string refuseReason;  // non-empty: refuse the login with this text
  bool control = true;
  bool audio = true;
  int width = 320;
  int height = 200;
  int frames = 30;           // 0 = serve until stop()
  int frameIntervalMs = 20;
  int corruptAtFrame = -1;   // inject an invalid update at that frame index
  int tileKind = 2;          // 0 = raw RGB, 2 = JPEG, 3 = solid colour
  bool badServerProof = false;
  bool badDescription = false;
  bool neverDescribe = false;
};

class Server {
 public:
  Server();
  ~Server();

  bool start(const Config& config);  // binds 127.0.0.1 on an ephemeral port
  void stop();

  uint16_t port() const;
  int framesSent() const;
  int acks() const;
  int inputs() const;
  int pongs() const;
  std::string lastInput() const;

 private:
  struct Impl;
  Impl* impl_;
};

}  // namespace mock
