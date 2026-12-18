#include "mock_server.h"

#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <random>
#include <cmath>
#include <ctime>
#include <cstring>
#include <mutex>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "core/protocol.h"
#include "stb/stb_image_write.h"

using namespace mpc;

namespace mock {
namespace {

struct JpegSink {
  std::vector<uint8_t> bytes;
};

void jpegWrite(void* context, void* data, int size) {
  JpegSink* sink = static_cast<JpegSink*>(context);
  const uint8_t* p = static_cast<const uint8_t*>(data);
  sink->bytes.insert(sink->bytes.end(), p, p + size);
}

std::vector<uint8_t> encodeJpeg(const std::vector<uint8_t>& rgb, int w, int h, int quality) {
  JpegSink sink;
  stbi_write_jpg_to_func(jpegWrite, &sink, w, h, 3, rgb.data(), quality);
  return sink.bytes;
}

bool sendAllFd(int fd, const void* data, size_t size) {
  const uint8_t* p = static_cast<const uint8_t*>(data);
  size_t sent = 0;
  while (sent < size) {
    ssize_t n = ::send(fd, p + sent, size - sent, MSG_NOSIGNAL);
    if (n <= 0) return false;
    sent += size_t(n);
  }
  return true;
}

bool sendPacket(int fd, uint8_t op, const std::vector<uint8_t>& payload) {
  std::vector<uint8_t> raw = encodePacket(op, ByteView(payload));
  return sendAllFd(fd, raw.data(), raw.size());
}

enum class ReadResult { Ok, Timeout, Closed, Bad };

ReadResult readPacket(int fd, std::vector<uint8_t>& acc, Packet& out, int timeoutMs) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  uint64_t deadline = uint64_t(ts.tv_sec) * 1000 + uint64_t(ts.tv_nsec / 1000000) + uint64_t(timeoutMs);
  size_t offset = 0;
  for (;;) {
    FrameResult r = decodePacket(acc, offset, out);
    if (r == FrameResult::Ok) {
      acc.erase(acc.begin(), acc.begin() + long(offset));
      return ReadResult::Ok;
    }
    if (r == FrameResult::Error) return ReadResult::Bad;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t now = uint64_t(ts.tv_sec) * 1000 + uint64_t(ts.tv_nsec / 1000000);
    if (now >= deadline) return ReadResult::Timeout;
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(fd, &rfds);
    struct timeval tv;
    tv.tv_sec = 0;
    tv.tv_usec = 5000;
    int sel = ::select(fd + 1, &rfds, nullptr, nullptr, &tv);
    if (sel < 0) return ReadResult::Closed;
    if (sel == 0) continue;
    uint8_t chunk[65536];
    ssize_t n = ::recv(fd, chunk, sizeof(chunk), 0);
    if (n <= 0) return ReadResult::Closed;
    acc.insert(acc.end(), chunk, chunk + n);
  }
}

}  // namespace

struct Server::Impl {
  Config cfg;
  int listenFd = -1;
  uint16_t boundPort = 0;
  std::thread worker;
  std::atomic<bool> stopRequested{false};
  std::atomic<int> frames{0};
  std::atomic<int> ackCount{0};
  std::atomic<int> inputCount{0};
  int inputEvents = 0;
  std::atomic<int> pongCount{0};
  mutable std::mutex mu;
  std::string lastInputText;

  void run();
  void serve(int fd);
};

void Server::Impl::run() {
  while (!stopRequested) {
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(listenFd, &rfds);
    struct timeval tv;
    tv.tv_sec = 0;
    tv.tv_usec = 50000;
    int sel = ::select(listenFd + 1, &rfds, nullptr, nullptr, &tv);
    if (sel <= 0) continue;
    int fd = ::accept(listenFd, nullptr, nullptr);
    if (fd < 0) continue;
    serve(fd);
    ::close(fd);
    if (cfg.frames != 0) break;  // single connection for finite runs
  }
}

void Server::Impl::serve(int fd) {
  std::vector<uint8_t> acc;
  Packet p;

  // 1. Greeting: "RSCR" magic, version at offset 4, then a 16-byte challenge.
  uint8_t challenge[kNonceLen];
  {
    std::random_device rd;
    for (size_t i = 0; i < kNonceLen; ++i) challenge[i] = uint8_t(rd());
  }
  if (!sendPacket(fd, kOpHello, encodeHello(cfg.version, challenge))) return;

  // 2. Login.
  if (readPacket(fd, acc, p, 8000) != ReadResult::Ok || p.op != kOpLogin) return;
  if (p.payload.size() < kNonceLen + kProofLen) return;
  uint8_t nonce[kNonceLen];
  std::memcpy(nonce, p.payload.data(), kNonceLen);
  uint8_t key[32];
  deriveAuthKey(cfg.password, key);
  uint8_t expected[kProofLen];
  makeClientProof(key, challenge, nonce, expected);
  if (!constantTimeEqual(p.payload.data() + kNonceLen, expected, kProofLen)) {
    Writer w;
    w.string8("authentication failed");
    sendPacket(fd, kOpRefuse, w.data());
    return;
  }
  if (!cfg.refuseReason.empty()) {
    Writer w;
    w.string8(cfg.refuseReason);
    sendPacket(fd, kOpRefuse, w.data());
    return;
  }
  {
    uint8_t proof[kProofLen];
    makeServerProof(key, challenge, nonce, proof);
    if (cfg.badServerProof) proof[0] ^= 0xff;
    // Tag byte 1 announces "proof follows"; the original accepts only that.
    std::vector<uint8_t> payload;
    payload.push_back(1);
    payload.insert(payload.end(), proof, proof + kProofLen);
    if (!sendPacket(fd, kOpLoginOk, payload)) return;
  }

  // 3. Screen description.
  if (cfg.neverDescribe) {
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    return;
  }
  {
    Writer w;
    w.u16(uint16_t(cfg.width));
    w.u16(uint16_t(cfg.height));
    w.u8(0x18);
    for (int i = 0; i < 6; ++i) w.u8(uint8_t(0x02 + i));
    w.string8("MPC Mock");
    w.u8(30);
    w.u8(7);
    w.u8(cfg.control ? 1 : 0);
    std::vector<uint8_t> payload = w.data();
    if (cfg.badDescription) payload.resize(5);  // truncated
    if (!sendPacket(fd, kOpScreenDesc, payload)) return;
  }

  // 4. Audio announcement.
  if (cfg.audio) {
    Writer f;
    f.u32(48000);
    f.u8(2);
    f.u8(0);
    sendPacket(fd, kOpAudioFormat, f.data());
    Writer s;
    s.string8("PCM 16-bit");
    s.string8("48000 Hz, 2 channels");
    s.string8("playing");
    sendPacket(fd, kOpAudioStatus, s.data());
  }

  // 5. Frames, audio and request handling.
  std::vector<uint8_t> rgb(size_t(cfg.width) * size_t(cfg.height) * 3);
  const int halfW = cfg.width / 2;
  std::vector<uint8_t> tileRGB(size_t(halfW) * size_t(cfg.height) * 3);
  int frameIndex = 0;
  uint64_t nextFrame = 0;
  int audioPhase = 0;

  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  nextFrame = uint64_t(ts.tv_sec) * 1000 + uint64_t(ts.tv_nsec / 1000000);

  while (!stopRequested) {
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t now = uint64_t(ts.tv_sec) * 1000 + uint64_t(ts.tv_nsec / 1000000);
    if (now >= nextFrame) {
      nextFrame += uint64_t(cfg.frameIntervalMs);
      ++frameIndex;

      if (cfg.corruptAtFrame == frameIndex) {
        Writer w;
        w.u16(uint16_t(frameIndex));
        w.u16(1);
        w.u8(0);
        w.u16(1);
        w.u16(0);
        w.u16(0);
        w.u16(8);
        w.u16(8);
        w.u8(9);  // invalid kind
        w.u8(0);
        w.u32(0);
        if (!sendPacket(fd, kOpScreenUpdate, w.data())) return;
      } else {
        // Two tiles (left and right half), each a JPEG of the current frame.
        for (int x = 0; x < cfg.width; ++x) {
          for (int y = 0; y < cfg.height; ++y) {
            uint8_t* p3 = &rgb[(size_t(y) * cfg.width + x) * 3];
            int bar = (frameIndex * 4) % cfg.width;
            uint8_t v = uint8_t(32 + (x * 200) / cfg.width);
            if (std::abs(x - bar) < 6) v = 240;
            p3[0] = v;
            p3[1] = uint8_t(y * 255 / cfg.height);
            p3[2] = uint8_t(128 + 64 * ((x / 16 + y / 16) & 1));
          }
        }
        Writer w;
        w.u16(uint16_t(frameIndex & 0xffff));
        w.u16(uint16_t(frameIndex));
        w.u8(uint8_t(frameIndex % 32));
        w.u16(2);
        for (int t = 0; t < 2; ++t) {
          for (int y = 0; y < cfg.height; ++y) {
            std::memcpy(&tileRGB[size_t(y) * halfW * 3],
                        &rgb[(size_t(y) * cfg.width + t * halfW) * 3], size_t(halfW) * 3);
          }
          std::vector<uint8_t> body;
          if (cfg.tileKind == 0) {
            body = tileRGB;  // raw RGB888
          } else if (cfg.tileKind == 3) {
            body = {uint8_t(40 + t * 60), uint8_t(120), 200};  // solid colour
          } else {
            body = encodeJpeg(tileRGB, halfW, cfg.height, 80);
          }
          w.u16(uint16_t(t * halfW));
          w.u16(0);
          w.u16(uint16_t(halfW));
          w.u16(uint16_t(cfg.height));
          w.u8(uint8_t(cfg.tileKind));
          w.u8(0);
          w.u32(uint32_t(body.size()));
          w.bytes(ByteView(body));
        }
        if (!sendPacket(fd, kOpScreenUpdate, w.data())) return;
        ++frames;
      }

      if (cfg.audio && (frameIndex & 1) == 0) {
        Writer a;
        const int sampleRate = 48000;
        const int samples = sampleRate / 50;  // 20 ms
        // u64 stream position and u16 frame count, as in the 1.5.0 player.
        a.u64(uint64_t(audioPhase));
        a.u16(uint16_t(samples));
        for (int i = 0; i < samples; ++i) {
          double t = double(audioPhase + i) / sampleRate;
          int16_t v = int16_t(std::sin(2.0 * 3.14159265358979 * 440.0 * t) * 8000);
          a.u16(uint16_t(v));
          a.u16(uint16_t(v));
        }
        audioPhase += samples;
        sendPacket(fd, kOpAudioData, a.data());
      }

      if (cfg.frames != 0 && frameIndex >= cfg.frames) {
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        return;
      }
    }

    ReadResult r = readPacket(fd, acc, p, 1);
    if (r == ReadResult::Closed) return;
    if (r != ReadResult::Ok) continue;
    switch (p.op) {
      case kOpUpdateAck:
        ++ackCount;
        break;
      case kOpPing: {
        int64_t stamp = 0;
        if (parsePing(ByteView(p.payload), stamp)) {
          Writer w;
          w.i64(stamp);
          sendPacket(fd, kOpPong, w.data());
        }
        break;
      }
      case kOpPong:
        ++pongCount;
        break;
      case kOpInput: {
        ++inputCount;
        std::string text = "input";
        if (!p.payload.empty()) {
          // u8 count, then count 8-byte records.
          if (p.payload.size() < 1 || p.payload.size() != size_t(1 + 8 * p.payload[0])) {
            text = "input malformed size=" + std::to_string(p.payload.size());
          } else if (p.payload.size() >= 9) {
            uint16_t x = uint16_t(p.payload[3] | (p.payload[4] << 8));
            uint16_t y = uint16_t(p.payload[5] | (p.payload[6] << 8));
            text = "type=" + std::to_string(int(p.payload[1])) +
                   " buttons=" + std::to_string(int(p.payload[2])) +
                   " x=" + std::to_string(x) + " y=" + std::to_string(y);
            inputEvents = int(p.payload[0]);
          }
        }
        std::lock_guard<std::mutex> lock(mu);
        lastInputText = text;
        break;
      }
      default:
        break;
    }
  }
}

Server::Server() : impl_(new Impl()) {}
Server::~Server() {
  stop();
  delete impl_;
}

bool Server::start(const Config& config) {
  impl_->cfg = config;
  int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return false;
  int one = 1;
  ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  sockaddr_in addr;
  std::memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = 0;
  if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    ::close(fd);
    return false;
  }
  if (::listen(fd, 4) != 0) {
    ::close(fd);
    return false;
  }
  socklen_t len = sizeof(addr);
  ::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len);
  impl_->listenFd = fd;
  impl_->boundPort = ntohs(addr.sin_port);
  impl_->worker = std::thread([this]() { impl_->run(); });
  return true;
}

void Server::stop() {
  impl_->stopRequested = true;
  if (impl_->listenFd >= 0) {
    ::shutdown(impl_->listenFd, SHUT_RDWR);
    ::close(impl_->listenFd);
    impl_->listenFd = -1;
  }
  if (impl_->worker.joinable()) impl_->worker.join();
}

uint16_t Server::port() const { return impl_->boundPort; }
int Server::framesSent() const { return impl_->frames.load(); }
int Server::acks() const { return impl_->ackCount.load(); }
int Server::inputs() const { return impl_->inputCount.load(); }
int Server::pongs() const { return impl_->pongCount.load(); }

std::string Server::lastInput() const {
  std::lock_guard<std::mutex> lock(impl_->mu);
  return impl_->lastInputText;
}

}  // namespace mock
