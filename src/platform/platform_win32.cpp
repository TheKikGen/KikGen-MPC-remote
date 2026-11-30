// Win32 backend for the platform layer: threads, sockets, paths, WASAPI audio
// and a GDI window presenting the software canvas.
#include "core/resampler.h"
#include "platform/platform.h"

#if defined(_WIN32)

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601  // Windows 7: GetTickCount64, WASAPI, known folders
#endif
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <process.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>

// Emit the COM interface/class GUIDs used below in this translation unit
// (MinGW's libuuid does not export the WASAPI ones).
#include <initguid.h>

#include <audioclient.h>
#include <mmdeviceapi.h>

#ifndef AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
#define AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM 0x80000000
#endif
#ifndef AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY
#define AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY 0x08000000
#endif
#include <functiondiscoverykeys_devpkey.h>
#include <propvarutil.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

namespace plat {
namespace {

std::wstring widen(const std::string& s) {
  if (s.empty()) return L"";
  int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), nullptr, 0);
  std::wstring w(size_t(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), &w[0], n);
  return w;
}

std::string narrow(const std::wstring& w) {
  if (w.empty()) return "";
  int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr);
  std::string s(size_t(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), &s[0], n, nullptr, nullptr);
  return s;
}

// KSDATAFORMAT_SUBTYPE_IEEE_FLOAT (WAVE_FORMAT_IEEE_FLOAT as a GUID); MinGW
// declares it but does not export the symbol from libuuid.
const GUID kFloatSubtype = {0x00000003,
                            0x0000,
                            0x0010,
                            {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};

void createDirectories(const std::wstring& path) {
  std::wstring cur;
  for (size_t i = 0; i < path.size(); ++i) {
    cur.push_back(path[i]);
    if (path[i] == L'\\' || i + 1 == path.size()) {
      if (cur.size() > 3) CreateDirectoryW(cur.c_str(), nullptr);
    }
  }
}

}  // namespace

uint64_t nowMs() {
  static LONGLONG frequency = 0;
  if (frequency == 0) {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    frequency = f.QuadPart ? f.QuadPart : 1;
  }
  LARGE_INTEGER counter;
  QueryPerformanceCounter(&counter);
  return uint64_t(counter.QuadPart * 1000 / frequency);
}
void sleepMs(int ms) { ::Sleep(DWORD(ms < 0 ? 0 : ms)); }

Mutex::Mutex() {
  auto* cs = new CRITICAL_SECTION;
  InitializeCriticalSection(cs);
  impl_ = cs;
}
Mutex::~Mutex() {
  if (impl_) {
    DeleteCriticalSection(static_cast<CRITICAL_SECTION*>(impl_));
    delete static_cast<CRITICAL_SECTION*>(impl_);
  }
}
void Mutex::lock() { EnterCriticalSection(static_cast<CRITICAL_SECTION*>(impl_)); }
void Mutex::unlock() { LeaveCriticalSection(static_cast<CRITICAL_SECTION*>(impl_)); }

RecursiveMutex::RecursiveMutex() {
  auto* cs = new CRITICAL_SECTION;
  InitializeCriticalSection(cs);
  impl_ = cs;
}
RecursiveMutex::~RecursiveMutex() {
  if (impl_) {
    DeleteCriticalSection(static_cast<CRITICAL_SECTION*>(impl_));
    delete static_cast<CRITICAL_SECTION*>(impl_);
  }
}
void RecursiveMutex::lock() { EnterCriticalSection(static_cast<CRITICAL_SECTION*>(impl_)); }
void RecursiveMutex::unlock() { LeaveCriticalSection(static_cast<CRITICAL_SECTION*>(impl_)); }

// ------------------------------------------------------------------ thread
namespace {
unsigned __stdcall threadTrampoline(void* arg) {
  static_cast<Thread*>(arg)->invokeRun();
  return 0;
}
}  // namespace

Thread::~Thread() { join(); }

void Thread::start() {
  if (handle_) return;
  unsigned id = 0;
  handle_ = reinterpret_cast<void*>(_beginthreadex(nullptr, 0, threadTrampoline, this, 0, &id));
}

void Thread::join() {
  if (!handle_) return;
  WaitForSingleObject(reinterpret_cast<HANDLE>(handle_), INFINITE);
  CloseHandle(reinterpret_cast<HANDLE>(handle_));
  handle_ = nullptr;
}

bool Thread::running() const { return handle_ != nullptr; }

// ------------------------------------------------------------------ socket
Socket::~Socket() { close(); }

void Socket::close() {
  if (fd_ >= 0) {
    closesocket(SOCKET(fd_));
    fd_ = -1;
  }
}

void Socket::shutdownSocket() {
  if (fd_ >= 0) ::shutdown(SOCKET(fd_), SD_BOTH);
}

bool Socket::connectTo(const std::string& host, uint16_t port, int timeoutMs,
                       std::string& error) {
  static bool started = false;
  if (!started) {
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
      error = "WSAStartup failed";
      return false;
    }
    started = true;
  }
  close();
  addrinfo hints;
  std::memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  char portStr[16];
  std::snprintf(portStr, sizeof(portStr), "%u", unsigned(port));
  addrinfo* res = nullptr;
  if (getaddrinfo(host.c_str(), portStr, &hints, &res) != 0 || !res) {
    error = "unknown host";
    return false;
  }
  bool ok = false;
  for (addrinfo* ai = res; ai && !ok; ai = ai->ai_next) {
    SOCKET s = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (s == INVALID_SOCKET) continue;
    u_long nonBlocking = 1;
    ioctlsocket(s, FIONBIO, &nonBlocking);
    int rc = ::connect(s, ai->ai_addr, int(ai->ai_addrlen));
    if (rc == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) {
      fd_set writeSet;
      FD_ZERO(&writeSet);
      FD_SET(s, &writeSet);
      timeval tv;
      tv.tv_sec = timeoutMs / 1000;
      tv.tv_usec = (timeoutMs % 1000) * 1000;
      rc = ::select(0, nullptr, &writeSet, nullptr, &tv);
      if (rc > 0) {
        int soError = 0;
        int len = sizeof(soError);
        getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&soError), &len);
        rc = soError == 0 ? 0 : SOCKET_ERROR;
        if (rc != 0) error = "connection refused";
      } else {
        error = "timeout";
        rc = SOCKET_ERROR;
      }
    }
    if (rc == 0) {
      nonBlocking = 0;
      ioctlsocket(s, FIONBIO, &nonBlocking);
      BOOL noDelay = TRUE;
      setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));
      fd_ = s;
      ok = true;
    } else {
      closesocket(s);
    }
  }
  freeaddrinfo(res);
  if (!ok && error.empty()) error = "connection failed";
  return ok;
}

int Socket::recvSome(void* buffer, size_t capacity, int timeoutMs) {
  if (fd_ < 0) return -1;
  fd_set readSet;
  FD_ZERO(&readSet);
  FD_SET(SOCKET(fd_), &readSet);
  timeval tv;
  tv.tv_sec = timeoutMs / 1000;
  tv.tv_usec = (timeoutMs % 1000) * 1000;
  int r = ::select(0, &readSet, nullptr, nullptr, &tv);
  if (r == 0) return 0;
  if (r < 0) return -1;
  int n = ::recv(SOCKET(fd_), static_cast<char*>(buffer), int(capacity), 0);
  if (n == 0) return -1;
  if (n == SOCKET_ERROR) {
    int e = WSAGetLastError();
    return (e == WSAEWOULDBLOCK || e == WSAEINTR) ? 0 : -1;
  }
  return n;
}

bool Socket::sendAll(const void* data, size_t size) {
  if (fd_ < 0) return false;
  const char* p = static_cast<const char*>(data);
  size_t sent = 0;
  while (sent < size) {
    int n = ::send(SOCKET(fd_), p + sent, int(size - sent), 0);
    if (n <= 0) {
      if (n == SOCKET_ERROR && WSAGetLastError() == WSAEINTR) continue;
      return false;
    }
    sent += size_t(n);
  }
  return true;
}

// ------------------------------------------------------------------- paths
std::string joinPath(const std::string& a, const std::string& b) {
  if (a.empty()) return b;
  if (a.back() == '\\' || a.back() == '/') return a + b;
  return a + "\\" + b;
}

std::string configDir() {
  wchar_t buffer[MAX_PATH] = {0};
  if (FAILED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, buffer))) return "";
  std::wstring dir = std::wstring(buffer) + L"\\kikgen-mpc-remote";
  createDirectories(dir);
  return narrow(dir);
}

std::string executableDir() {
  wchar_t buffer[MAX_PATH] = {0};
  const DWORD n = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
  if (n == 0 || n >= MAX_PATH) return "";
  std::string path = narrow(std::wstring(buffer, n));
  const size_t slash = path.find_last_of("\\/");
  return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

std::string tempDir() {
  wchar_t buffer[MAX_PATH] = {0};
  const DWORD n = GetTempPathW(MAX_PATH, buffer);
  if (n == 0 || n > MAX_PATH) return "";
  std::string path = narrow(std::wstring(buffer, n));
  while (!path.empty() && (path.back() == '\\' || path.back() == '/')) path.pop_back();
  return path;
}

std::string desktopDir() {
  wchar_t buffer[MAX_PATH] = {0};
  if (FAILED(SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY, nullptr, 0, buffer))) return "";
  return narrow(buffer);
}

// ------------------------------------------------------------------- audio
namespace {

// COM is a per-thread apartment: initialise once per thread and never call
// CoUninitialize (the sink can be opened on the network thread and closed from
// the UI thread, which used to unbalance the wrong apartment).
bool ensureComInitialised() {
  static thread_local int state = 0;  // 0 unknown, 1 ready, -1 unavailable
  if (state != 0) return state > 0;
  const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  state = (SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE) ? 1 : -1;
  return state > 0;
}

std::string hex(uint32_t v) {
  char buf[16];
  std::snprintf(buf, sizeof(buf), "%08x", v);
  return buf;
}

HRESULT openAudioClient(const std::string& deviceId, IAudioClient** out) {
  *out = nullptr;
  IMMDeviceEnumerator* enumerator = nullptr;
  if (FAILED(CoCreateInstance(CLSID_MMDeviceEnumerator, nullptr, CLSCTX_ALL,
                              IID_IMMDeviceEnumerator,
                              reinterpret_cast<void**>(&enumerator))))
    return E_FAIL;
  IMMDevice* device = nullptr;
  HRESULT hr = S_OK;
  if (!deviceId.empty()) hr = enumerator->GetDevice(widen(deviceId).c_str(), &device);
  if (deviceId.empty() || FAILED(hr) || !device) {
    if (device) {
      device->Release();
      device = nullptr;
    }
    hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
  }
  enumerator->Release();
  if (FAILED(hr) || !device) return FAILED(hr) ? hr : E_FAIL;
  hr = device->Activate(IID_IAudioClient, CLSCTX_ALL, nullptr,
                        reinterpret_cast<void**>(out));
  device->Release();
  return hr;
}

class WasapiSink : public AudioSink {
 public:
  ~WasapiSink() override { close(); }

  bool open(uint32_t rate, uint8_t channels, std::string& error,
            const std::string& deviceId, uint32_t bufferFrames) override {
    close();
    if (!ensureComInitialised()) {
      error = "cannot initialise COM";
      return false;
    }
    HRESULT hr = openAudioClient(deviceId, &client_);
    if (FAILED(hr) || !client_) {
      error = deviceId.empty() ? "no default output device" : "output device not found";
      close();
      return false;
    }
    // Ask the engine to convert from the stream format to the mix format
    // (Windows 10+). Its sample-rate converter is far better than anything we
    // could run per packet, so the stream is then passed through untouched.
    WAVEFORMATEX clientFormat{};
    clientFormat.wFormatTag = WAVE_FORMAT_PCM;
    clientFormat.nChannels = WORD(channels ? channels : 2);
    clientFormat.nSamplesPerSec = rate ? rate : 44100;
    clientFormat.wBitsPerSample = 16;
    clientFormat.nBlockAlign = WORD(clientFormat.nChannels * 2);
    clientFormat.nAvgBytesPerSec = clientFormat.nSamplesPerSec * clientFormat.nBlockAlign;
    clientFormat.cbSize = 0;
    const REFERENCE_TIME wanted = bufferFrames
                                      ? REFERENCE_TIME(double(bufferFrames) * 10000000.0 /
                                                       double(clientFormat.nSamplesPerSec))
                                      : REFERENCE_TIME(2000000);
    HRESULT converted = client_->Initialize(
        AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY, wanted, 0,
        &clientFormat, nullptr);
    if (SUCCEEDED(converted)) {
      mixFormat_ = nullptr;
      float_ = false;
      autoConverted_ = true;
      sourceChannels_ = clientFormat.nChannels;
      sourceRate_ = clientFormat.nSamplesPerSec;
      mixChannels_ = clientFormat.nChannels;
      mixBits_ = 16;
      deviceRate_ = 0;  // the engine converts, we must not
      if (FAILED(client_->GetService(IID_IAudioRenderClient,
                                     reinterpret_cast<void**>(&render_)))) {
        error = "no render client";
        close();
        return false;
      }
      const HRESULT started = client_->Start();
      if (FAILED(started)) {
        error = "cannot start audio client (0x" + hex(uint32_t(started)) + ")";
        close();
        return false;
      }
      running_ = true;
      std::fprintf(stderr, "audio: WASAPI engine converts %u Hz -> mix (%u channels)\n",
                   unsigned(sourceRate_), unsigned(mixChannels_));
      return true;
    }

    WAVEFORMATEX* mix = nullptr;
    if (FAILED(client_->GetMixFormat(&mix)) || !mix) {
      error = "cannot read mix format";
      close();
      return false;
    }
    // Kept until close(): WASAPI needs this block for the whole session and
    // the sink reads its rate and sample width while writing.
    mixFormat_ = mix;
    float_ = false;
    if (mixFormat_->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
      auto* ext = reinterpret_cast<WAVEFORMATEXTENSIBLE*>(mixFormat_);
      if (IsEqualGUID(ext->SubFormat, kFloatSubtype)) float_ = true;
    } else if (mixFormat_->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
      float_ = true;
    }
    if (!float_ && mixFormat_->wBitsPerSample != 16 && mixFormat_->wBitsPerSample != 24 &&
        mixFormat_->wBitsPerSample != 32) {
      error = "unsupported device format (" + std::to_string(mixFormat_->wBitsPerSample) + " bits)";
      close();
      return false;
    }
    // bufferFrames is expressed at the sink rate; 100-ns units for WASAPI.
    const REFERENCE_TIME bufferDuration =
        bufferFrames ? REFERENCE_TIME(double(bufferFrames) * 10000000.0 / double(rate ? rate : 48000))
                     : REFERENCE_TIME(2000000);
    HRESULT init = client_->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, bufferDuration, 0, mixFormat_,
                                       nullptr);
    if (init == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED) {
      // Shared mode wants a buffer aligned on the engine period.
      UINT32 aligned = 0;
      if (SUCCEEDED(client_->GetBufferSize(&aligned)) && aligned) {
        const REFERENCE_TIME period = REFERENCE_TIME(double(aligned) * 10000000.0 /
                                                     double(mixFormat_->nSamplesPerSec));
        client_->Release();
        client_ = nullptr;
        if (SUCCEEDED(openAudioClient(deviceId, &client_)))
          init = client_->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, period, 0, mixFormat_, nullptr);
      }
    }
    if (FAILED(init)) {
      error = "cannot initialise audio client (0x" + hex(uint32_t(init)) + ")";
      close();
      return false;
    }
    if (FAILED(client_->GetService(IID_IAudioRenderClient,
                                   reinterpret_cast<void**>(&render_)))) {
      error = "no render client";
      close();
      return false;
    }
    sourceChannels_ = channels ? channels : 1;
    sourceRate_ = rate ? rate : 44100;
    mixChannels_ = mixFormat_->nChannels ? mixFormat_->nChannels : 2;
    deviceRate_ = mixFormat_->nSamplesPerSec ? mixFormat_->nSamplesPerSec : sourceRate_;
    mixBits_ = mixFormat_->wBitsPerSample ? mixFormat_->wBitsPerSample : 16;
    resampler_.prepare(size_t(channels ? channels : 2));
    if (deviceRate_ != sourceRate_)
      std::fprintf(stderr, "audio: WASAPI device runs at %u Hz, resampling from %u Hz\n",
                   unsigned(deviceRate_), unsigned(sourceRate_));
    HRESULT started = client_->Start();
    if (FAILED(started)) {
      error = "cannot start audio client (0x" + hex(uint32_t(started)) + ")";
      close();
      return false;
    }
    running_ = true;
    return true;
  }

  void write(const int16_t* interleaved, size_t frames) override {
    if (!running_ || !client_ || !render_ || frames == 0) return;
    const int16_t* src = interleaved;
    size_t srcFrames = frames;
    if (deviceRate_ && deviceRate_ != sourceRate_) {
      const double ratio = double(sourceRate_) / double(deviceRate_);
      resampler_.setRatio(ratio);
      const size_t outFrames = size_t(double(frames) / ratio);
      if (!outFrames) return;
      resampler_.process(interleaved, frames, outFrames, scratch_);
      if (scratch_.empty()) return;
      src = scratch_.data();
      srcFrames = scratch_.size() / size_t(sourceChannels_);
    }
    size_t offset = 0;
    int stalls = 0;
    while (offset < srcFrames && stalls < 50) {
      UINT32 padding = 0;
      client_->GetCurrentPadding(&padding);
      UINT32 bufferFrames = 0;
      if (FAILED(client_->GetBufferSize(&bufferFrames))) break;
      UINT32 available = bufferFrames > padding ? bufferFrames - padding : 0;
      if (available == 0) {
        Sleep(2);
        ++stalls;
        continue;
      }
      size_t take = std::min<size_t>(available, srcFrames - offset);
      BYTE* data = nullptr;
      if (FAILED(render_->GetBuffer(UINT32(take), &data))) break;
      const size_t bytesPerSample = size_t(mixBits_) / 8;
      for (size_t i = 0; i < take; ++i) {
        float peak = 0;
        for (int c = 0; c < int(mixChannels_); ++c) {
          const size_t sc = size_t(c) < size_t(sourceChannels_) ? size_t(c) : 0;
          const int16_t v = src[(offset + i) * size_t(sourceChannels_) + sc];
          const float f = float(v) / 32768.0f;
          if (std::fabs(f) > peak) peak = std::fabs(f);
          BYTE* dst = data + ((offset + i) * size_t(mixChannels_) + size_t(c)) * bytesPerSample;
          if (float_ || mixBits_ == 32) {
            if (float_) {
              reinterpret_cast<float*>(dst)[0] = f;
            } else {
              reinterpret_cast<int32_t*>(dst)[0] = int32_t(v) << 16;
            }
          } else if (mixBits_ == 16) {
            reinterpret_cast<int16_t*>(dst)[0] = v;
          } else if (mixBits_ == 24) {  // packed 24-bit
            const int32_t s24 = int32_t(v) << 8;
            dst[0] = BYTE(s24 & 0xFF);
            dst[1] = BYTE((s24 >> 8) & 0xFF);
            dst[2] = BYTE((s24 >> 16) & 0xFF);
          } else {  // 32-bit integer container
            reinterpret_cast<int32_t*>(dst)[0] = int32_t(v) << 16;
          }
        }
        if (peak > peak_) peak_ = peak;
      }
      render_->ReleaseBuffer(UINT32(take), 0);
      offset += take;
    }
  }

  void close() override {
    running_ = false;
    if (client_) client_->Stop();
    if (render_) {
      render_->Release();
      render_ = nullptr;
    }
    if (client_) {
      client_->Release();
      client_ = nullptr;
    }
    if (mixFormat_) {
      CoTaskMemFree(mixFormat_);
      mixFormat_ = nullptr;
    }
  }

  uint32_t deviceRate() const override { return autoConverted_ ? 0 : deviceRate_; }

  float peakDb() override {
    float p = peak_;
    peak_ = 0.0f;
    if (p <= 0.0001f) return -100.0f;
    float db = 20.0f * std::log10(p);
    return db < -100.0f ? -100.0f : db;
  }

 private:
  IAudioClient* client_ = nullptr;
  IAudioRenderClient* render_ = nullptr;
  WAVEFORMATEX* mixFormat_ = nullptr;
  bool float_ = false;
  uint32_t sourceRate_ = 44100;
  uint32_t deviceRate_ = 44100;
  uint32_t mixBits_ = 16;
  bool autoConverted_ = false;
  mpc::Resampler resampler_;
  std::vector<int16_t> scratch_;
  bool running_ = false;
  int sourceChannels_ = 2;
  int mixChannels_ = 2;
  float peak_ = 0.0f;
};

}  // namespace

std::vector<AudioDeviceInfo> listAudioDevices() {
  std::vector<AudioDeviceInfo> out;
  out.push_back({"", "System default"});
  if (!ensureComInitialised()) return out;
  IMMDeviceEnumerator* enumerator = nullptr;
  if (FAILED(CoCreateInstance(CLSID_MMDeviceEnumerator, nullptr, CLSCTX_ALL,
                              IID_IMMDeviceEnumerator,
                              reinterpret_cast<void**>(&enumerator)))) {
    return out;
  }
  IMMDeviceCollection* collection = nullptr;
  if (SUCCEEDED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &collection)) &&
      collection) {
    UINT count = 0;
    collection->GetCount(&count);
    for (UINT i = 0; i < count; ++i) {
      IMMDevice* device = nullptr;
      if (FAILED(collection->Item(i, &device)) || !device) continue;
      LPWSTR id = nullptr;
      std::string name = "Output device";
      if (SUCCEEDED(device->GetId(&id)) && id) {
        IPropertyStore* store = nullptr;
        if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &store)) && store) {
          PROPVARIANT value;
          PropVariantInit(&value);
          if (SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &value)) &&
              value.vt == VT_LPWSTR && value.pwszVal) {
            name = narrow(value.pwszVal);
          }
          PropVariantClear(&value);
          store->Release();
        }
        out.push_back({narrow(id), name});
        CoTaskMemFree(id);
      }
      device->Release();
    }
    collection->Release();
  }
  enumerator->Release();
  return out;
}

AudioSink* AudioSink::create() { return new WasapiSink(); }

// ------------------------------------------------------------------ window
namespace {

const wchar_t kWndClass[] = L"MPCRemoteScreenViewerWindow";

class Win32Window;

Win32Window* g_window = nullptr;

int keyFromVirtual(WPARAM vk) {
  if (vk >= VK_F1 && vk <= VK_F12) return kKeyF1 + int(vk - VK_F1);
  switch (vk) {
    case VK_ESCAPE: return kKeyEscape;
    case VK_RETURN: return kKeyEnter;
    case VK_TAB: return kKeyTab;
    case VK_BACK: return kKeyBackspace;
    case VK_DELETE: return kKeyDelete;
    case VK_LEFT: return kKeyLeft;
    case VK_RIGHT: return kKeyRight;
    case VK_UP: return kKeyUp;
    case VK_DOWN: return kKeyDown;
    case VK_HOME: return kKeyHome;
    case VK_END: return kKeyEnd;
    case VK_PRIOR: return kKeyPageUp;
    case VK_NEXT: return kKeyPageDown;
    default: break;
  }
  if (vk >= 'A' && vk <= 'Z') return int(vk - 'A' + 'a');
  if (vk >= '0' && vk <= '9') return int(vk);
  if (vk == VK_OEM_COMMA) return ',';
  if (vk == VK_OEM_PERIOD) return '.';
  if (vk == VK_SPACE) return ' ';
  return 0;
}

int modsFromWin() {
  int mods = 0;
  if (GetKeyState(VK_SHIFT) & 0x8000) mods |= 1;
  if (GetKeyState(VK_CONTROL) & 0x8000) mods |= 2;
  if (GetKeyState(VK_MENU) & 0x8000) mods |= 4;
  return mods;
}

class Win32Window : public WindowHost {
 public:
  bool open(int width, int height, const std::string& title) override {
    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc;
    std::memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &Win32Window::wndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(RGB(13, 14, 16));
    wc.lpszClassName = kWndClass;
    RegisterClassExW(&wc);
    g_window = this;
    hwnd_ = CreateWindowExW(0, kWndClass, widen(title).c_str(), WS_OVERLAPPEDWINDOW,
                            CW_USEDEFAULT, CW_USEDEFAULT, width, height, nullptr, nullptr,
                            instance, nullptr);
    if (!hwnd_) return false;
    ShowWindow(hwnd_, SW_SHOW);
    UpdateWindow(hwnd_);
    return true;
  }

  bool poll(Event& event) override {
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
    plat::LockGuard lock(mu_);
    if (queue_.empty()) return false;
    event = queue_.front();
    queue_.pop_front();
    return true;
  }

  bool shouldClose() const override { return closeRequested_; }

  void present(const uint32_t* argb, int width, int height) override {
    if (!hwnd_) return;
    RECT rc;
    GetClientRect(hwnd_, &rc);
    int cw = rc.right - rc.left;
    int ch = rc.bottom - rc.top;
    if (cw <= 0 || ch <= 0) return;
    if (!dib_ || dibWidth_ != cw || dibHeight_ != ch) {
      if (dib_) DeleteObject(dib_);
      BITMAPINFO info;
      std::memset(&info, 0, sizeof(info));
      info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
      info.bmiHeader.biWidth = cw;
      info.bmiHeader.biHeight = -ch;  // top-down
      info.bmiHeader.biPlanes = 1;
      info.bmiHeader.biBitCount = 32;
      info.bmiHeader.biCompression = BI_RGB;
      HDC screen = GetDC(hwnd_);
      dib_ = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &dibBits_, nullptr, 0);
      ReleaseDC(hwnd_, screen);
      dibDc_ = CreateCompatibleDC(nullptr);
      SelectObject(dibDc_, dib_);
      dibWidth_ = cw;
      dibHeight_ = ch;
    }
    auto* dst = static_cast<uint32_t*>(dibBits_);
    if (cw == width && ch == height) {
      for (int i = 0; i < cw * ch; ++i) dst[i] = argb[i] & 0x00ffffffu;
    } else {
      for (int y = 0; y < ch; ++y) {
        int sy = y * height / std::max(1, ch);
        for (int x = 0; x < cw; ++x) {
          int sx = x * width / std::max(1, cw);
          dst[size_t(y) * cw + x] = argb[size_t(sy) * width + sx] & 0x00ffffffu;
        }
      }
    }
    HDC dc = GetDC(hwnd_);
    BitBlt(dc, 0, 0, cw, ch, dibDc_, 0, 0, SRCCOPY);
    ReleaseDC(hwnd_, dc);
  }

  void setTitle(const std::string& title) override {
    if (hwnd_) SetWindowTextW(hwnd_, widen(title).c_str());
  }

  void toggleFullscreen() override {
    if (!hwnd_) return;
    fullscreen_ = !fullscreen_;
    if (fullscreen_) {
      savedStyle_ = GetWindowLongPtrW(hwnd_, GWL_STYLE);
      GetWindowRect(hwnd_, &savedRect_);
      MONITORINFO mi = {sizeof(mi)};
      if (GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTOPRIMARY), &mi)) {
        SetWindowLongPtrW(hwnd_, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(hwnd_, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                     mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED);
      }
    } else {
      SetWindowLongPtrW(hwnd_, GWL_STYLE, savedStyle_);
      SetWindowPos(hwnd_, nullptr, savedRect_.left, savedRect_.top,
                   savedRect_.right - savedRect_.left, savedRect_.bottom - savedRect_.top,
                   SWP_FRAMECHANGED);
    }
  }

  int width() const override {
    RECT rc;
    if (hwnd_ && GetClientRect(hwnd_, &rc)) return rc.right - rc.left;
    return 1180;
  }
  int height() const override {
    RECT rc;
    if (hwnd_ && GetClientRect(hwnd_, &rc)) return rc.bottom - rc.top;
    return 760;
  }

  void push(const Event& e) {
    plat::LockGuard lock(mu_);
    queue_.push_back(e);
  }

  void closeRequested() { closeRequested_ = true; }

 private:
  static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Win32Window* self = g_window;
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
    Event e;
    switch (msg) {
      case WM_CLOSE:
        self->closeRequested();
        e.type = Event::CloseEvent;
        self->push(e);
        return 0;
      case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
      case WM_MOUSEMOVE:
        e.type = Event::MouseMoveEvent;
        e.x = GET_X_LPARAM(lp);
        e.y = GET_Y_LPARAM(lp);
        self->push(e);
        return 0;
      case WM_LBUTTONDOWN:
      case WM_RBUTTONDOWN:
      case WM_MBUTTONDOWN:
        e.type = Event::MouseDownEvent;
        e.x = GET_X_LPARAM(lp);
        e.y = GET_Y_LPARAM(lp);
        e.button = msg == WM_LBUTTONDOWN ? 0 : (msg == WM_RBUTTONDOWN ? 1 : 2);
        e.mods = uint32_t(modsFromWin());
        self->push(e);
        return 0;
      case WM_LBUTTONUP:
      case WM_RBUTTONUP:
      case WM_MBUTTONUP:
        e.type = Event::MouseUpEvent;
        e.x = GET_X_LPARAM(lp);
        e.y = GET_Y_LPARAM(lp);
        e.button = msg == WM_LBUTTONUP ? 0 : (msg == WM_RBUTTONUP ? 1 : 2);
        e.mods = uint32_t(modsFromWin());
        self->push(e);
        return 0;
      case WM_MOUSEWHEEL: {
        POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(hwnd, &pt);
        e.type = Event::WheelEvent;
        e.x = pt.x;
        e.y = pt.y;
        e.dy = GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA;
        self->push(e);
        return 0;
      }
      case WM_KEYDOWN: {
        e.type = Event::KeyDownEvent;
        e.key = keyFromVirtual(wp);
        e.mods = uint32_t(modsFromWin());
        self->push(e);
        return 0;
      }
      case WM_KEYUP: {
        e.type = Event::KeyUpEvent;
        e.key = keyFromVirtual(wp);
        e.mods = uint32_t(modsFromWin());
        self->push(e);
        return 0;
      }
      case WM_CHAR: {
        wchar_t wc = wchar_t(wp);
        if (wc >= 0x20 && wc != 0x7f) {
          e.type = Event::TextInputEvent;
          e.text = narrow(std::wstring(1, wc));
          self->push(e);
        }
        return 0;
      }
      case WM_SIZE:
        e.type = Event::ResizeEvent;
        e.x = LOWORD(lp);
        e.y = HIWORD(lp);
        self->push(e);
        return 0;
      case WM_ERASEBKGND:
        return 1;
      default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
  }

  HWND hwnd_ = nullptr;
  HDC dibDc_ = nullptr;
  HBITMAP dib_ = nullptr;
  void* dibBits_ = nullptr;
  int dibWidth_ = 0, dibHeight_ = 0;
  bool closeRequested_ = false;
  bool fullscreen_ = false;
  LONG_PTR savedStyle_ = 0;
  RECT savedRect_ = {0, 0, 0, 0};
  plat::Mutex mu_;
  std::deque<Event> queue_;
};

}  // namespace

WindowHost* WindowHost::create() { return new Win32Window(); }

}  // namespace plat

#endif  // _WIN32
