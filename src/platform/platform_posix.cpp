// POSIX implementation of the platform layer (Linux and other Unix-like hosts).
//
// The window backend lives in platform_x11.cpp and the audio backend in
// platform_alsa.cpp; this file provides time, threads, sockets and paths and
// fallbacks when those backends are not compiled in.
#include <pthread.h>

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <thread>
#include <unistd.h>

#include "platform/platform.h"

namespace plat {

uint64_t nowMs() {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return uint64_t(ts.tv_sec) * 1000u + uint64_t(ts.tv_nsec / 1000000);
}

void sleepMs(int ms) {
  if (ms <= 0) return;
  struct timespec ts;
  ts.tv_sec = ms / 1000;
  ts.tv_nsec = (ms % 1000) * 1000000L;
  nanosleep(&ts, nullptr);
}

Mutex::Mutex() {
  auto* m = new pthread_mutex_t;
  pthread_mutex_init(m, nullptr);
  impl_ = m;
}
Mutex::~Mutex() {
  if (impl_) {
    pthread_mutex_destroy(static_cast<pthread_mutex_t*>(impl_));
    delete static_cast<pthread_mutex_t*>(impl_);
  }
}
void Mutex::lock() { pthread_mutex_lock(static_cast<pthread_mutex_t*>(impl_)); }
void Mutex::unlock() { pthread_mutex_unlock(static_cast<pthread_mutex_t*>(impl_)); }

RecursiveMutex::RecursiveMutex() {
  auto* m = new pthread_mutex_t;
  pthread_mutexattr_t attr;
  pthread_mutexattr_init(&attr);
  pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
  pthread_mutex_init(m, &attr);
  pthread_mutexattr_destroy(&attr);
  impl_ = m;
}
RecursiveMutex::~RecursiveMutex() {
  if (impl_) {
    pthread_mutex_destroy(static_cast<pthread_mutex_t*>(impl_));
    delete static_cast<pthread_mutex_t*>(impl_);
  }
}
void RecursiveMutex::lock() { pthread_mutex_lock(static_cast<pthread_mutex_t*>(impl_)); }
void RecursiveMutex::unlock() { pthread_mutex_unlock(static_cast<pthread_mutex_t*>(impl_)); }

Thread::~Thread() { join(); }

void Thread::start() {
  if (impl_) return;
  impl_ = new std::thread([this]() { run(); });
}

void Thread::join() {
  auto* t = static_cast<std::thread*>(impl_);
  if (!t) return;
  if (t->joinable()) t->join();
  delete t;
  impl_ = nullptr;
}

bool Thread::running() const { return impl_ != nullptr; }

// ------------------------------------------------------------------ socket
Socket::~Socket() { close(); }

void Socket::close() {
  if (fd_ >= 0) {
    ::close(int(fd_));
    fd_ = -1;
  }
}

void Socket::shutdownSocket() {
  if (fd_ >= 0) ::shutdown(int(fd_), SHUT_RDWR);
}

bool Socket::connectTo(const std::string& host, uint16_t port, int timeoutMs,
                       std::string& error) {
  close();
  struct addrinfo hints;
  std::memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  char portStr[16];
  std::snprintf(portStr, sizeof(portStr), "%u", unsigned(port));

  struct addrinfo* res = nullptr;
  int rc = ::getaddrinfo(host.c_str(), portStr, &hints, &res);
  if (rc != 0 || !res) {
    error = "unknown host";
    return false;
  }

  bool ok = false;
  for (struct addrinfo* ai = res; ai && !ok; ai = ai->ai_next) {
    int fd = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (fd < 0) continue;
    int flags = ::fcntl(fd, F_GETFL, 0);
    ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    int r = ::connect(fd, ai->ai_addr, ai->ai_addrlen);
    if (r < 0 && errno == EINPROGRESS) {
      fd_set wfds;
      FD_ZERO(&wfds);
      FD_SET(fd, &wfds);
      struct timeval tv;
      tv.tv_sec = timeoutMs / 1000;
      tv.tv_usec = (timeoutMs % 1000) * 1000;
      r = ::select(fd + 1, nullptr, &wfds, nullptr, &tv);
      if (r > 0) {
        int soErr = 0;
        socklen_t len = sizeof(soErr);
        ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &soErr, &len);
        r = soErr == 0 ? 0 : -1;
        if (r != 0) error = std::strerror(soErr);
      } else {
        error = "timeout";
        r = -1;
      }
    } else if (r == 0) {
      r = 0;
    } else {
      error = std::strerror(errno);
    }
    if (r == 0) {
      ::fcntl(fd, F_SETFL, flags);
      int one = 1;
      ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
      fd_ = fd;
      ok = true;
    } else {
      ::close(fd);
    }
  }
  ::freeaddrinfo(res);
  if (!ok && error.empty()) error = "connection failed";
  return ok;
}

int Socket::recvSome(void* buffer, size_t capacity, int timeoutMs) {
  if (fd_ < 0) return -1;
  fd_set rfds;
  FD_ZERO(&rfds);
  FD_SET(int(fd_), &rfds);
  struct timeval tv;
  tv.tv_sec = timeoutMs / 1000;
  tv.tv_usec = (timeoutMs % 1000) * 1000;
  int r = ::select(int(fd_) + 1, &rfds, nullptr, nullptr, &tv);
  if (r == 0) return 0;
  if (r < 0) return errno == EINTR ? 0 : -1;
  ssize_t n = ::recv(int(fd_), buffer, capacity, 0);
  if (n == 0) return -1;
  if (n < 0) return (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) ? 0 : -1;
  return int(n);
}

bool Socket::sendAll(const void* data, size_t size) {
  if (fd_ < 0) return false;
  const uint8_t* p = static_cast<const uint8_t*>(data);
  size_t sent = 0;
  while (sent < size) {
    ssize_t n = ::send(int(fd_), p + sent, size - sent, MSG_NOSIGNAL);
    if (n <= 0) {
      if (n < 0 && (errno == EINTR)) continue;
      return false;
    }
    sent += size_t(n);
  }
  return true;
}

// ------------------------------------------------------------------- paths
namespace {
std::string envOr(const char* name, const char* fallback) {
  const char* v = ::getenv(name);
  return (v && *v) ? std::string(v) : std::string(fallback);
}
void mkdirs(const std::string& path) {
  std::string cur;
  for (size_t i = 0; i < path.size(); ++i) {
    cur.push_back(path[i]);
    if (path[i] == '/' || i + 1 == path.size()) {
      if (cur.size() > 1) ::mkdir(cur.c_str(), 0755);
    }
  }
}
}  // namespace

std::string joinPath(const std::string& a, const std::string& b) {
  if (a.empty()) return b;
  if (!a.empty() && a.back() == '/') return a + b;
  return a + "/" + b;
}

std::string configDir() {
#if defined(__APPLE__)
  std::string base = joinPath(envOr("HOME", "."), "Library/Application Support");
#else
  std::string base = envOr("XDG_CONFIG_HOME", "");
  if (base.empty()) base = joinPath(envOr("HOME", "."), ".config");
#endif
  std::string dir = joinPath(base, "kikgen-mpc-remote");
  mkdirs(dir);
  return dir;
}

std::string executableDir() {
#if defined(__APPLE__)
  char buf[4096] = {0};
  uint32_t size = sizeof(buf);
  if (_NSGetExecutablePath(buf, &size) != 0) return "";
  char resolved[PATH_MAX] = {0};
  if (!realpath(buf, resolved)) return "";
  std::string path(resolved);
#else
  char buf[4096] = {0};
  const ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
  if (n <= 0) return "";
  std::string path(buf, size_t(n));
#endif
  const size_t slash = path.find_last_of('/');
  return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

std::string tempDir() { return "/tmp"; }

std::string desktopDir() {
  std::string home = envOr("HOME", ".");
  std::string desktop = joinPath(home, "Desktop");
  if (::access(desktop.c_str(), W_OK) == 0) return desktop;
  return home;
}

}  // namespace plat

// -------------------------------------------------------- fallback outputs
// The window backend is platform specific: X11 on Linux, Cocoa on macOS.
#if !defined(MPC_WITH_X11) && !defined(MPC_WITH_COCOA)
namespace plat {
namespace {
class NullWindow : public WindowHost {
 public:
  bool open(int, int, const std::string&) override { return false; }
  bool poll(Event&) override { return false; }
  bool shouldClose() const override { return true; }
  void present(const uint32_t*, int, int) override {}
  void setTitle(const std::string&) override {}
  void toggleFullscreen() override {}
  int width() const override { return 0; }
  int height() const override { return 0; }
};
}  // namespace
WindowHost* WindowHost::create() { return new NullWindow(); }
}  // namespace plat
#endif

#if !defined(MPC_WITH_ALSA) && !defined(MPC_WITH_COREAUDIO)
namespace plat {
namespace {
class NullAudioSink : public AudioSink {
 public:
  bool open(uint32_t, uint8_t, std::string&, const std::string& = std::string(),
            uint32_t = 0) override {
    return true;
  }
  void write(const int16_t*, size_t) override {}
  void close() override {}
  float peakDb() override { return -100.0f; }
};
}  // namespace
AudioSink* AudioSink::create() { return new NullAudioSink(); }
std::vector<AudioDeviceInfo> listAudioDevices() {
  return {{"", "System default"}};
}
}  // namespace plat
#endif
