#include "core/client.h"

#include <atomic>
#include <cstdio>
#include <cstring>

#include "platform/platform.h"

namespace mpc {

struct ScreenClient::Impl : plat::Thread {
  explicit Impl(ClientListener& l) : listener(l) {}
  ~Impl() override { stopRequested = true; }

  ClientListener& listener;

  std::atomic<bool> stopRequested{false};
  std::atomic<bool> finished{false};
  std::atomic<bool> connectedFlag{false};

  mutable plat::Mutex configMu;
  ClientConfig config;

  plat::Mutex sendMu;
  plat::Socket socket;
  std::vector<uint8_t> rx;

  std::atomic<bool> control{false};
  std::atomic<bool> audio{false};
  std::atomic<int> maxFps{0};

  mutable plat::Mutex statsMu;
  ClientStats statsData;

  uint8_t key[32] = {0};
  uint8_t nonce[kNonceLen] = {0};
  AudioFormat audioFormat;
  uint64_t lastPingSent = 0;
  uint64_t bytesSinceTick = 0;
  uint64_t lastStatsTick = 0;
  uint64_t updatesSinceTick = 0;

  void run() override;
  bool attempt(std::string& error);
  bool sendRaw(const std::vector<uint8_t>& packet);
  void setState(ClientState s, const std::string& detail);
  ClientStats snapshot() const;
  void updateRate();
  void tracePacket(const char* dir, const std::vector<uint8_t>& raw);
  enum class Wait { Ok, Timeout, Closed, Bad };
  Wait waitPacket(Packet& out, int timeoutMs);
};

void ScreenClient::Impl::setState(ClientState s, const std::string& detail) {
  connectedFlag = (s == ClientState::Connected);
  listener.onState(s, detail);
}

void ScreenClient::Impl::tracePacket(const char* dir, const std::vector<uint8_t>& raw) {
  bool enabled = false;
  {
    plat::LockGuard lock(configMu);
    enabled = config.trace;
  }
  if (!enabled) return;
  std::fprintf(stderr, "%s len=%zu data=", dir, raw.size());
  size_t shown = raw.size() < 64 ? raw.size() : 64;
  for (size_t i = 0; i < shown; ++i) std::fprintf(stderr, "%02x", raw[i]);
  if (shown < raw.size()) std::fprintf(stderr, "...");
  std::fprintf(stderr, "\n");
}

bool ScreenClient::Impl::sendRaw(const std::vector<uint8_t>& packet) {
  tracePacket("tx", packet);
  plat::LockGuard lock(sendMu);
  if (!socket.valid()) return false;
  return socket.sendAll(packet.data(), packet.size());
}

ClientStats ScreenClient::Impl::snapshot() const {
  plat::LockGuard lock(statsMu);
  return statsData;
}

void ScreenClient::Impl::updateRate() {
  uint64_t now = plat::nowMs();
  if (lastStatsTick == 0) {
    lastStatsTick = now;
    return;
  }
  uint64_t dt = now - lastStatsTick;
  if (dt < 1000) return;
  plat::LockGuard lock(statsMu);
  statsData.fps = uint32_t(updatesSinceTick * 1000 / dt);
  statsData.kbps = double(bytesSinceTick) * 8.0 / double(dt);
  statsData.updates += updatesSinceTick;
  updatesSinceTick = 0;
  bytesSinceTick = 0;
  lastStatsTick = now;
}

ScreenClient::Impl::Wait ScreenClient::Impl::waitPacket(Packet& out, int timeoutMs) {
  uint64_t deadline = plat::nowMs() + uint64_t(timeoutMs);
  size_t offset = 0;
  for (;;) {
    FrameResult r = decodePacket(rx, offset, out);
    if (r == FrameResult::Ok) {
      if (out.op != 0) {
        bool tracing = false;
        {
          plat::LockGuard lock(configMu);
          tracing = config.trace;
        }
        if (tracing) {
          std::vector<uint8_t> raw = encodePacket(out.op, ByteView(out.payload));
          tracePacket("rx", raw);
        }
      }
      rx.erase(rx.begin(), rx.begin() + long(offset));
      plat::LockGuard lock(statsMu);
      size_t total = out.payload.size() + kPacketHeaderSize;
      statsData.bytesIn += total;
      bytesSinceTick += total;
      return Wait::Ok;
    }
    if (r == FrameResult::Error) return Wait::Bad;
    if (stopRequested) return Wait::Closed;
    if (plat::nowMs() >= deadline) return Wait::Timeout;

    uint8_t chunk[65536];
    int n = socket.recvSome(chunk, sizeof(chunk), 200);
    if (n < 0) return Wait::Closed;
    if (n > 0) rx.insert(rx.end(), chunk, chunk + n);
  }
}

bool ScreenClient::Impl::attempt(std::string& error) {
  ClientConfig cfg;
  {
    plat::LockGuard lock(configMu);
    cfg = config;
  }

  setState(ClientState::Connecting, "Connecting to " + cfg.host);
  {
    plat::LockGuard lock(sendMu);
    socket.close();
  }
  rx.clear();
  std::string connectError;
  if (!socket.connectTo(cfg.host, cfg.port, cfg.ioTimeoutMs, connectError)) {
    error = "Cannot connect to " + cfg.host +
            ". Check the address and that the remote-screen service is running and not "
            "blocked by a firewall.";
    if (!connectError.empty()) error += " (" + connectError + ")";
    return false;
  }

  deriveAuthKey(cfg.password, key);
  randomNonce(nonce);

  Packet p;
  switch (waitPacket(p, cfg.ioTimeoutMs)) {
    case Wait::Ok:
      break;
    case Wait::Closed:
      error = "Connection lost during login";
      return false;
    case Wait::Timeout:
      error = "No answer to login";
      return false;
    case Wait::Bad:
      error = "The server did not respond like a remote-screen service";
      return false;
  }
  if (p.op != kOpHello) {
    error = "The server did not respond like a remote-screen service";
    return false;
  }
  Hello hello;
  if (!parseHello(ByteView(p.payload), hello)) {
    error = "The server did not respond like a remote-screen service";
    return false;
  }
  if (hello.version != kProtocolVersion) {
    error = "Incompatible protocol version (server reports " +
            std::to_string(unsigned(hello.version)) +
            ", this build implements 2)";
    return false;
  }

  if (!sendRaw(encodePacket(
          kOpLogin, ByteView(encodeLoginPayload(key, hello.challenge, nonce))))) {
    error = "Connection lost during login";
    return false;
  }
  switch (waitPacket(p, cfg.ioTimeoutMs)) {
    case Wait::Ok:
      break;
    case Wait::Closed:
      error = "Connection lost during login";
      return false;
    case Wait::Timeout:
      error = "No answer to login";
      return false;
    case Wait::Bad:
      error = "bad response";
      return false;
  }
  if (p.op == kOpRefuse) {
    std::string reason;
    parseLengthPrefixedString(ByteView(p.payload), reason);
    error = "Refused: " + reason;
    if (reason.find("authentication failed") != std::string::npos)
      error += "\nPlease check the password.";
    return false;
  }
  if (p.op != kOpLoginOk) {
    error = "bad response";
    return false;
  }
  uint8_t serverProof[kProofLen];
  std::string loginMessage;
  LoginReply reply = parseLoginReply(ByteView(p.payload), serverProof, loginMessage);
  if (reply == LoginReply::Message) {
    error = "Login failed: " + loginMessage;
    return false;
  }
  if (reply != LoginReply::Ok) {
    error = "bad response";
    return false;
  }
  uint8_t expected[kProofLen];
  makeServerProof(key, hello.challenge, nonce, expected);
  if (!constantTimeEqual(serverProof, expected, kProofLen)) {
    error = "The server could not prove it knows the password - not connecting";
    return false;
  }

  switch (waitPacket(p, cfg.ioTimeoutMs)) {
    case Wait::Ok:
      break;
    case Wait::Bad:
      error = "Bad screen description";
      return false;
    default:
      error = "No screen description received";
      return false;
  }
  if (p.op != kOpScreenDesc) {
    error = "No screen description received";
    return false;
  }
  ScreenDescription desc;
  if (!parseScreenDescription(ByteView(p.payload), desc)) {
    error = "Bad screen description";
    return false;
  }
  listener.onDescription(desc);
  setState(ClientState::Connected, "Connected");

  // The captured original sends neither 0x07 nor 0x08 after login: it only
  // acknowledges screen updates.  Keep the stream untouched until asked.
  lastPingSent = plat::nowMs();
  sendRaw(encodePing(int64_t(lastPingSent)));
  sendRaw(encodeClientState(audio.load()));

  while (!stopRequested) {
    uint64_t now = plat::nowMs();
    if (now - lastPingSent >= 1000) {
      lastPingSent = now;
      if (!sendRaw(encodePing(int64_t(now)))) {
        error = "Connection lost";
        return false;
      }
    }
    Wait w = waitPacket(p, 500);
    if (w == Wait::Timeout) {
      updateRate();
      continue;
    }
    if (w == Wait::Closed) {
      error = "Connection lost";
      return false;
    }
    if (w == Wait::Bad) {
      error = "The server did not respond like a remote-screen service";
      return false;
    }
    switch (p.op) {
      case kOpScreenUpdate: {
        Update u;
        std::string detail;
        if (!parseUpdate(ByteView(p.payload), u, &detail)) {
          error = "Corrupt screen update";
          if (!detail.empty()) error += " (" + detail + ")";
          return false;
        }
        {
          plat::LockGuard lock(statsMu);
          statsData.lastSeq = u.seq;
          statsData.quality = u.flags;
          ++updatesSinceTick;
        }
        listener.onUpdate(u);
        sendRaw(encodeAck(u));
        break;
      }
      case kOpScreenDesc: {
        ScreenDescription d2;
        if (parseScreenDescription(ByteView(p.payload), d2)) {
          desc = d2;
          listener.onDescription(d2);
        }
        break;
      }
      case kOpPing: {
        int64_t stamp = 0;
        if (parsePing(ByteView(p.payload), stamp)) sendRaw(encodePong(stamp));
        break;
      }
      case kOpPong: {
        int64_t stamp = 0;
        if (parsePing(ByteView(p.payload), stamp)) {
          double rtt = double(int64_t(plat::nowMs()) - stamp);
          {
            plat::LockGuard lock(statsMu);
            statsData.rttMs = rtt;
          }
          listener.onRtt(rtt);
        }
        break;
      }
      case kOpAudioFormat: {
        AudioFormat f;
        if (parseAudioFormat(ByteView(p.payload), f)) {
          audioFormat = f;
          listener.onAudioFormat(f);
        }
        break;
      }
      case kOpAudioStatus: {
        std::string a, b, c;
        if (parseAudioStatus(ByteView(p.payload), a, b, c)) listener.onAudioStatus(a, b, c);
        break;
      }
      case kOpAudioData:
        listener.onAudio(audioFormat, ByteView(p.payload));
        break;
      case kOpRefuse: {
        std::string reason;
        parseLengthPrefixedString(ByteView(p.payload), reason);
        error = "Server closed the connection: " + reason;
        return false;
      }
      default:
        break;
    }
    updateRate();
  }
  error = "Connection lost";
  return false;
}

void ScreenClient::Impl::run() {
  int attempts = 0;
  std::string lastError;
  while (!stopRequested) {
    ++attempts;
    std::string error;
    bool ok = attempt(error);
    connectedFlag = false;
    {
      plat::LockGuard lock(sendMu);
      socket.shutdownSocket();
      socket.close();
    }
    if (stopRequested) break;
    if (ok) continue;

    lastError = error;
    ClientConfig cfg;
    {
      plat::LockGuard lock(configMu);
      cfg = config;
    }
    const bool firstFailure = (attempts == 1);
    const bool cannotConnect = error.compare(0, 17, "Cannot connect to ") == 0;
    if (firstFailure && cannotConnect && cfg.retryFirstAttempt) {
      setState(ClientState::Connecting, "Connecting to " + cfg.host);
      for (int i = 0; i < 20 && !stopRequested; ++i) plat::sleepMs(100);
      continue;
    }
    setState(ClientState::Disconnected, lastError);
    break;
  }
  if (!stopRequested) setState(ClientState::Disconnected, lastError);
  finished = true;
}

ScreenClient::ScreenClient(ClientListener& listener) : impl_(new Impl(listener)) {}
ScreenClient::~ScreenClient() {
  stop();
  delete impl_;
}

void ScreenClient::start(const ClientConfig& config) {
  impl_->stopRequested = true;
  {
    plat::LockGuard lock(impl_->sendMu);
    impl_->socket.shutdownSocket();
  }
  impl_->join();
  impl_->stopRequested = false;
  impl_->finished = false;
  {
    plat::LockGuard lock(impl_->configMu);
    impl_->config = config;
  }
  impl_->control = config.control;
  impl_->audio = config.audio;
  impl_->maxFps = config.maxFps;
  {
    plat::LockGuard lock(impl_->statsMu);
    impl_->statsData = ClientStats{};
  }
  impl_->start();
}

void ScreenClient::stop() {
  if (!impl_) return;
  impl_->stopRequested = true;
  {
    plat::LockGuard lock(impl_->sendMu);
    impl_->socket.shutdownSocket();
  }
  impl_->join();
}

bool ScreenClient::running() const { return impl_ && !impl_->finished.load(); }

void ScreenClient::setControlEnabled(bool on) {
  impl_->control = on;
  // The captured original announces the state change with a type-7 record.
  impl_->sendRaw(encodeInputEnable());
}

void ScreenClient::setAudioEnabled(bool on) {
  impl_->audio = on;
  impl_->sendRaw(encodeClientState(on));
}

void ScreenClient::setMaxFps(int fps) {
  impl_->maxFps = fps;
  impl_->sendRaw(encodePacket(kOpClientHello, ByteView()));
  // Parameters are only sent when the user changes them (the original does not
  // send them during a plain session).
  impl_->sendRaw(encodeStreamParams(fps, 0x1f));
}

void ScreenClient::sendInput(const std::vector<uint8_t>& packet) {
  impl_->sendRaw(packet);
}

ClientStats ScreenClient::stats() const { return impl_->snapshot(); }

}  // namespace mpc
