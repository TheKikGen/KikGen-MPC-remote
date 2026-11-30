// Standalone mock remote-screen server for manual testing of the viewer.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <chrono>

#include "mock_server.h"

int main(int argc, char** argv) {
  mock::Config cfg;
  cfg.frames = 0;  // serve forever
  cfg.frameIntervalMs = 33;
  for (int i = 1; i < argc; ++i) {
    const char* a = argv[i];
    auto next = [&]() -> const char* { return (i + 1 < argc) ? argv[++i] : ""; };
    if (!std::strcmp(a, "--password")) cfg.password = next();
    else if (!std::strcmp(a, "--port")) { /* ephemeral only */ next(); }
    else if (!std::strcmp(a, "--frames")) cfg.frames = std::atoi(next());
    else if (!std::strcmp(a, "--fps")) {
      int fps = std::atoi(next());
      if (fps > 0) cfg.frameIntervalMs = 1000 / fps;
    } else if (!std::strcmp(a, "--width")) cfg.width = std::atoi(next());
    else if (!std::strcmp(a, "--height")) cfg.height = std::atoi(next());
    else if (!std::strcmp(a, "--tile-kind")) cfg.tileKind = std::atoi(next());
    else if (!std::strcmp(a, "--no-audio")) cfg.audio = false;
    else if (!std::strcmp(a, "--view-only")) cfg.control = false;
    else if (!std::strcmp(a, "--help")) {
      std::printf(
          "mock_server [--password P] [--frames N] [--fps N] [--width W] [--height H]\n"
          "            [--tile-kind 0|1|2|3] [--no-audio] [--view-only]\n"
          "Prints the listening port, then serves the reconstructed protocol.\n");
      return 0;
    }
  }
  mock::Server server;
  if (!server.start(cfg)) {
    std::fprintf(stderr, "cannot listen\n");
    return 1;
  }
  std::printf("port=%u\n", unsigned(server.port()));
  std::fflush(stdout);
  for (;;) {
    std::this_thread::sleep_for(std::chrono::seconds(1));
    if (cfg.frames != 0 && server.framesSent() >= cfg.frames) break;
  }
  server.stop();
  return 0;
}
