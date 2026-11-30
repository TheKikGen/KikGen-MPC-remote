// Entry point: argument parsing only, the application lives in ViewerApp.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#include <shlobj.h>
#include <shellapi.h>

namespace {

// A GUI build has no console, so a crash leaves nothing behind. This handler
// writes the exception code and the faulting address to crash.log next to the
// settings; the address minus the module base is a stable RVA to look up.
LONG WINAPI crashHandler(EXCEPTION_POINTERS* info) {
  std::wstring path;
  // Prefer the folder of the executable (portable), fall back to %APPDATA%.
  wchar_t exe[MAX_PATH] = {0};
  const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
  if (n > 0 && n < MAX_PATH) {
    std::wstring dir(exe, n);
    const size_t slash = dir.find_last_of(L"\\/");
    if (slash != std::wstring::npos) path = dir.substr(0, slash) + L"\\crash.log";
  }
  HANDLE file = INVALID_HANDLE_VALUE;
  if (!path.empty())
    file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                       FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    // The executable folder can be read-only: fall back to %APPDATA% then %TEMP%.
    wchar_t dir[MAX_PATH] = {0};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, dir))) {
      std::wstring base = std::wstring(dir) + L"\\kikgen-mpc-remote";
      CreateDirectoryW(base.c_str(), nullptr);
      file = CreateFileW((base + L"\\crash.log").c_str(), FILE_APPEND_DATA, FILE_SHARE_READ,
                         nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
  }
  if (file == INVALID_HANDLE_VALUE) {
    wchar_t tmp[MAX_PATH] = {0};
    if (GetTempPathW(MAX_PATH, tmp) > 0)
      file = CreateFileW((std::wstring(tmp) + L"\\kikgen-mpc-remote-crash.log").c_str(),
                         FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL, nullptr);
  }
  if (file != INVALID_HANDLE_VALUE) {
    const DWORD code = info && info->ExceptionRecord ? info->ExceptionRecord->ExceptionCode : 0;
    const DWORD64 addr =
        info && info->ExceptionRecord ? DWORD64(info->ExceptionRecord->ExceptionAddress) : 0;
    const DWORD64 base = DWORD64(GetModuleHandleW(nullptr));
    const unsigned long long rva = addr - base;
    char line[256];
    const int n = wsprintfA(line,
                            "code=0x%08lx addr=0x%p base=0x%p rva_hi=0x%08lx rva_lo=0x%08lx\r\n",
                            code, reinterpret_cast<void*>(addr), reinterpret_cast<void*>(base),
                            static_cast<unsigned long>(rva >> 32),
                            static_cast<unsigned long>(rva & 0xFFFFFFFFull));
    DWORD written = 0;
    WriteFile(file, line, DWORD(n), &written, nullptr);
    CloseHandle(file);
  }
  return EXCEPTION_EXECUTE_HANDLER;
}

void installCrashHandler() {
  SetUnhandledExceptionFilter(&crashHandler);
}

}  // namespace
#else
namespace {
void installCrashHandler() {}
}  // namespace
#endif
#include "app/viewer_app.h"

namespace {

void printUsage(const char* argv0) {
  std::printf(
      "kikgen-mpc-remote (clean-room native rebuild)\n"
      "usage: %s [options] [host]\n"
      "  --host HOST          device address (default: last used)\n"
      "  --port PORT          TCP port (default: 7447)\n"
      "  --password PASS      device password (or REMOTE_SCREEN_PASSWORD)\n"
      "  --audio              start with audio enabled\n"
      "  --control            start with remote control enabled\n"
      "  --headless           run without a window (automation/tests)\n"
      "  --probe              connect, print the greeting/packets, exit\n"
      "  --trace              hex-dump every packet on stderr\n"
      "  --frames N           headless: stop after N frames (default 10)\n"
      "  --timeout MS         headless: overall timeout (default 20000)\n"
      "  --screenshot PATH    headless: save the last frame as PNG\n"
      "  --record PATH        headless: record the received frames to .mov\n"
      "  --help               show this help\n",
      argv0);
}

std::vector<std::string> argumentsFrom(int argc, char** argv) {
  std::vector<std::string> out;
  for (int i = 1; i < argc; ++i) out.emplace_back(argv[i]);
  return out;
}

}  // namespace

int runApp(const std::vector<std::string>& args) {
  installCrashHandler();
  ui::AppOptions options;
  for (size_t i = 0; i < args.size(); ++i) {
    const std::string& a = args[i];
    auto next = [&](std::string& target) {
      if (i + 1 < args.size()) target = args[++i];
    };
    if (a == "--help" || a == "-h") {
      printUsage("kikgen-mpc-remote");
      return 0;
    } else if (a == "--host") {
      next(options.host);
    } else if (a == "--port") {
      std::string v;
      next(v);
      options.port = uint16_t(std::atoi(v.c_str()));
      options.havePort = options.port != 0;
    } else if (a == "--password") {
      next(options.password);
    } else if (a == "--connect") {
      options.connectOnStart = true;
    } else if (a == "--panel") {
      next(options.initialPanel);
    } else if (a == "--audio") {
      options.audio = true;
    } else if (a == "--control") {
      options.control = true;
    } else if (a == "--trace") {
      options.trace = true;
    } else if (a == "--probe") {
      options.probe = true;
    } else if (a == "--headless") {
      options.headless = true;
    } else if (a == "--frames") {
      std::string v;
      next(v);
      options.frames = std::atoi(v.c_str());
    } else if (a == "--timeout") {
      std::string v;
      next(v);
      options.timeoutMs = std::atoi(v.c_str());
    } else if (a == "--screenshot") {
      next(options.screenshotPath);
    } else if (a == "--ui-snapshot") {
      next(options.uiSnapshotPath);
    } else if (a == "--ui-size") {
      std::string v;
      next(v);
      int w = 0, h = 0;
      if (std::sscanf(v.c_str(), "%dx%d", &w, &h) == 2 && w >= 320 && h >= 240) {
        options.uiWidth = w;
        options.uiHeight = h;
      }
    } else if (a == "--record") {
      next(options.recordPath);
    } else if (!a.empty() && a[0] != '-') {
      options.host = a;
    } else {
      std::fprintf(stderr, "unknown option: %s\n", a.c_str());
      printUsage("kikgen-mpc-remote");
      return 2;
    }
  }
  if (options.password.empty()) {
    const char* env = std::getenv("REMOTE_SCREEN_PASSWORD");
    if (env) options.password = env;
  }
  ui::ViewerApp app;
  return app.run(options);
}

int main(int argc, char** argv) { return runApp(argumentsFrom(argc, argv)); }

#if defined(_WIN32)
// GUI subsystem entry point: converts the wide command line to UTF-8 arguments.
int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) {
  int argc = 0;
  LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &argc);
  std::vector<std::string> args;
  if (wargv) {
    for (int i = 1; i < argc; ++i) {
      int n = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, nullptr, 0, nullptr, nullptr);
      std::string s(size_t(n > 0 ? n - 1 : 0), '\0');
      if (n > 1) WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, &s[0], n, nullptr, nullptr);
      args.push_back(s);
    }
    LocalFree(wargv);
  }
  return runApp(args);
}
#endif
