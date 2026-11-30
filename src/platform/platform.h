// Thin platform layer: no framework, one implementation per OS.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace plat {

// ---------------------------------------------------------------- base
uint64_t nowMs();

// Mutexes are platform-provided: MinGW builds with the win32 thread model do
// not provide std::mutex, and the app needs the same code on both platforms.
class Mutex {
 public:
  Mutex();
  ~Mutex();
  void lock();
  void unlock();
  Mutex(const Mutex&) = delete;
  Mutex& operator=(const Mutex&) = delete;

 private:
  void* impl_ = nullptr;
};

class RecursiveMutex {
 public:
  RecursiveMutex();
  ~RecursiveMutex();
  void lock();
  void unlock();
  RecursiveMutex(const RecursiveMutex&) = delete;
  RecursiveMutex& operator=(const RecursiveMutex&) = delete;

 private:
  void* impl_ = nullptr;
};

class LockGuard {
 public:
  explicit LockGuard(Mutex& m) : mutex_(&m) { mutex_->lock(); }
  explicit LockGuard(RecursiveMutex& m) : recursive_(&m) { recursive_->lock(); }
  ~LockGuard() {
    if (mutex_) mutex_->unlock();
    if (recursive_) recursive_->unlock();
  }
  LockGuard(const LockGuard&) = delete;
  LockGuard& operator=(const LockGuard&) = delete;

 private:
  Mutex* mutex_ = nullptr;
  RecursiveMutex* recursive_ = nullptr;
};
void sleepMs(int ms);

class Thread {
 public:
  virtual ~Thread();
  void start();
  void join();
  bool running() const;

  // Platform trampoline entry point.
  void invokeRun() { run(); }

 protected:
  virtual void run() = 0;

 private:
#ifdef _WIN32
  void* handle_ = nullptr;
#else
  void* impl_ = nullptr;
#endif
};

// ------------------------------------------------------------------ net
class Socket {
 public:
  Socket() = default;
  ~Socket();
  Socket(const Socket&) = delete;
  Socket& operator=(const Socket&) = delete;

  bool connectTo(const std::string& host, uint16_t port, int timeoutMs, std::string& error);
  // Returns bytes read, 0 on timeout, -1 on close/error.
  int recvSome(void* buffer, size_t capacity, int timeoutMs);
  bool sendAll(const void* data, size_t size);
  void shutdownSocket();
  void close();
  bool valid() const { return fd_ >= 0; }

 private:
  long long fd_ = -1;
};

// ---------------------------------------------------------------- paths
std::string configDir();   // created on demand, may be empty on failure
std::string executableDir();  // directory holding the running binary, may be empty
std::string tempDir();        // scratch directory, may be empty
std::string desktopDir();
std::string joinPath(const std::string& a, const std::string& b);

// ---------------------------------------------------------------- audio
// One selectable output.  `id` is what settings store and what open() receives;
// `name` is what the interface shows.
struct AudioDeviceInfo {
  std::string id;
  std::string name;
};

// Outputs offered by the platform, most useful first.  The list always holds at
// least one entry (the system default, empty id).
std::vector<AudioDeviceInfo> listAudioDevices();

class AudioSink {
 public:
  virtual ~AudioSink() {}
  // `device` empty means "system default"; otherwise one of the ids returned by
  // listAudioDevices(). `bufferFrames` is the requested output buffer in frames
  // (0 keeps the platform default); it trades latency against robustness.
  virtual bool open(uint32_t rate, uint8_t channels, std::string& error,
                    const std::string& device = std::string(),
                    uint32_t bufferFrames = 0) = 0;
  virtual void write(const int16_t* interleaved, size_t frames) = 0;
  virtual void close() = 0;
  virtual float peakDb() = 0;  // peak since previous call, dBFS
  // Rate the hardware actually runs at (0 when unknown). When it differs from
  // the rate passed to open(), the sink is resampling internally.
  virtual uint32_t deviceRate() const { return 0; }
  static AudioSink* create();  // platform default; never null (null sink fallback)
};

// --------------------------------------------------------------- window
struct Event {
  enum Type {
    EventNone,
    MouseMoveEvent,
    MouseDownEvent,
    MouseUpEvent,
    MouseDoubleEvent,
    WheelEvent,
    KeyDownEvent,
    KeyUpEvent,
    TextInputEvent,
    ResizeEvent,
    CloseEvent
  } type = EventNone;
  int x = 0, y = 0;
  int button = 0;
  int dx = 0, dy = 0;
  int key = 0;
  uint32_t mods = 0;  // 1 shift, 2 ctrl, 4 alt, 8 meta
  std::string text;
};

enum Key {
  kKeyNone = 0,
  kKeyEscape = 0x1000,
  kKeyEnter,
  kKeyTab,
  kKeyBackspace,
  kKeyDelete,
  kKeyLeft,
  kKeyRight,
  kKeyUp,
  kKeyDown,
  kKeyHome,
  kKeyEnd,
  kKeyPageUp,
  kKeyPageDown,
  kKeyF1,
  kKeyF11 = kKeyF1 + 10,
  kKeyF12 = kKeyF1 + 11,
};

class WindowHost {
 public:
  virtual ~WindowHost() {}
  virtual bool open(int width, int height, const std::string& title) = 0;
  virtual bool poll(Event& event) = 0;  // false when the queue is empty
  virtual bool shouldClose() const = 0;
  virtual void present(const uint32_t* argb, int width, int height) = 0;
  virtual void setTitle(const std::string& title) = 0;
  virtual void toggleFullscreen() = 0;
  virtual int width() const = 0;
  virtual int height() const = 0;
  static WindowHost* create();  // may return a window that fails to open
};

}  // namespace plat
