#include <atomic>
#include <functional>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#include "core/client.h"
#include "mock_server.h"
#include "test_util.h"

using namespace mpc;

namespace {

struct Capture : ClientListener {
  std::mutex mu;
  std::condition_variable cv;
  ClientState state = ClientState::Disconnected;
  std::string detail;
  ScreenDescription desc;
  int descCount = 0;
  int updates = 0;
  int audioFormatCount = 0;
  int audioChunks = 0;
  size_t audioBytes = 0;
  double lastRtt = 0;
  AudioFormat format;

  void onState(ClientState s, const std::string& d) override {
    std::lock_guard<std::mutex> lock(mu);
    state = s;
    detail = d;
    cv.notify_all();
  }
  void onDescription(const ScreenDescription& d) override {
    std::lock_guard<std::mutex> lock(mu);
    desc = d;
    ++descCount;
    cv.notify_all();
  }
  void onUpdate(const Update& u) override {
    std::lock_guard<std::mutex> lock(mu);
    ++updates;
    cv.notify_all();
  }
  void onAudioFormat(const AudioFormat& f) override {
    std::lock_guard<std::mutex> lock(mu);
    format = f;
    ++audioFormatCount;
    cv.notify_all();
  }
  void onAudio(const AudioFormat& f, ByteView data) override {
    std::lock_guard<std::mutex> lock(mu);
    format = f;
    ++audioChunks;
    audioBytes += data.size;
    cv.notify_all();
  }
  void onRtt(double ms) override {
    std::lock_guard<std::mutex> lock(mu);
    lastRtt = ms;
  }

  // Waits for a terminal state carrying a message (the initial state is
  // Disconnected with an empty detail).
  bool waitDisconnected(int timeoutMs = 5000) {
    return waitFor([&] { return state == ClientState::Disconnected && !detail.empty(); },
                   timeoutMs);
  }

  bool waitFor(const std::function<bool()>& pred, int timeoutMs = 5000) {
    std::unique_lock<std::mutex> lock(mu);
    return cv.wait_for(lock, std::chrono::milliseconds(timeoutMs), pred);
  }
};

}  // namespace

TEST(handshake_and_streaming) {
  mock::Config cfg;
  cfg.password = "secret";
  cfg.frames = 20;
  cfg.frameIntervalMs = 10;
  mock::Server server;
  CHECK(server.start(cfg));

  Capture cap;
  ScreenClient client(cap);
  ClientConfig cc;
  cc.host = "127.0.0.1";
  cc.port = server.port();
  cc.password = "secret";
  cc.maxFps = 15;
  client.start(cc);

  CHECK(cap.waitFor([&] { return cap.updates > 0; }));
  CHECK(cap.waitFor([&] { return cap.updates >= 5; }));
  CHECK_EQ(int(cap.state), int(ClientState::Connected));
  CHECK_EQ(int(cap.desc.width), 320);
  CHECK_EQ(int(cap.desc.height), 200);
  CHECK(cap.desc.name == "MPC Mock");
  CHECK_EQ(int(cap.desc.control), 1);

  // Input travels client -> server.
  client.sendInput(encodeInputMove(11, 22, 1));
  CHECK(cap.waitFor([&] { return server.inputs() > 0; }, 3000));
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  CHECK(server.lastInput().find("x=11 y=22") != std::string::npos);

  // Audio is announced and delivered.
  CHECK(cap.waitFor([&] { return cap.audioFormatCount > 0; }));
  CHECK(cap.waitFor([&] { return cap.audioChunks > 0; }));
  CHECK_EQ(cap.format.rate, 48000u);
  CHECK_EQ(int(cap.format.channels), 2);

  // Acknowledgements reached the server.
  CHECK(cap.waitFor([&] { return server.acks() > 0; }));

  client.stop();
  server.stop();
  CHECK(server.framesSent() > 0);
}

TEST(raw_tiles_are_decoded) {
  mock::Config cfg;
  cfg.password = "secret";
  cfg.frames = 12;
  cfg.frameIntervalMs = 10;
  cfg.tileKind = 0;  // uncompressed RGB888 instead of JPEG
  mock::Server server;
  CHECK(server.start(cfg));

  Capture cap;
  ScreenClient client(cap);
  ClientConfig cc;
  cc.host = "127.0.0.1";
  cc.port = server.port();
  cc.password = "secret";
  client.start(cc);
  CHECK(cap.waitFor([&] { return cap.updates > 0; }));
  CHECK_EQ(int(cap.state), int(ClientState::Connected));
  CHECK(cap.desc.code == 0x18);
  client.stop();
  server.stop();
}

TEST(wrong_password_is_refused) {
  mock::Config cfg;
  cfg.password = "right";
  cfg.frames = 0;
  mock::Server server;
  CHECK(server.start(cfg));

  Capture cap;
  ScreenClient client(cap);
  ClientConfig cc;
  cc.host = "127.0.0.1";
  cc.port = server.port();
  cc.password = "wrong";
  client.start(cc);
  CHECK(cap.waitDisconnected());
  CHECK(cap.detail.find("Refused:") != std::string::npos);
  CHECK(cap.detail.find("authentication failed") != std::string::npos);
  CHECK(cap.detail.find("Please check the password.") != std::string::npos);
  client.stop();
  server.stop();
}

TEST(protocol_version_is_checked) {
  mock::Config cfg;
  cfg.version = 3;
  cfg.frames = 0;
  mock::Server server;
  CHECK(server.start(cfg));

  Capture cap;
  ScreenClient client(cap);
  ClientConfig cc;
  cc.host = "127.0.0.1";
  cc.port = server.port();
  cc.password = "secret";
  client.start(cc);
  CHECK(cap.waitDisconnected());
  CHECK(cap.detail.find("Incompatible protocol version") == 0);
  CHECK(cap.detail.find("server reports 3") != std::string::npos);
  client.stop();
  server.stop();
}

TEST(server_must_prove_the_password) {
  mock::Config cfg;
  cfg.badServerProof = true;
  cfg.frames = 0;
  mock::Server server;
  CHECK(server.start(cfg));

  Capture cap;
  ScreenClient client(cap);
  ClientConfig cc;
  cc.host = "127.0.0.1";
  cc.port = server.port();
  cc.password = "secret";
  client.start(cc);
  CHECK(cap.waitDisconnected());
  CHECK(cap.detail.find("could not prove it knows the password") != std::string::npos);
  client.stop();
  server.stop();
}

TEST(corrupt_update_is_rejected) {
  mock::Config cfg;
  cfg.frames = 0;
  cfg.corruptAtFrame = 3;
  cfg.frameIntervalMs = 10;
  mock::Server server;
  CHECK(server.start(cfg));

  Capture cap;
  ScreenClient client(cap);
  ClientConfig cc;
  cc.host = "127.0.0.1";
  cc.port = server.port();
  cc.password = "secret";
  client.start(cc);
  CHECK(cap.waitDisconnected());
  CHECK(cap.detail.find("Corrupt screen update") == 0);
  CHECK(cap.detail.find("kind 9") != std::string::npos);
  client.stop();
  server.stop();
}

TEST_MAIN()
