// Persistent settings, same keys as the original PropertiesFile.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/protocol.h"

namespace mpc {

struct RecentHost {
  std::string host;
  uint16_t port = kDefaultPort;
  std::string model;
  std::string serial;
  std::string firmware;
};

struct Settings {
  std::string host;
  uint16_t port = kDefaultPort;
  std::vector<RecentHost> recentHosts;
  bool showPresses = false;
  bool showPort = false;
  bool showStats = false;
  bool showAudioMeter = true;
  std::string audioDevice;
  // Output sample rate; 0 follows the rate the device streams.
  int audioRate = 0;
  // Output buffer size in frames; 0 keeps the platform default.
  int audioBufferFrames = 0;
  bool audioOn = false;
  bool controlOn = false;
  bool actualSize = false;
  float volume = 1.0f;

  bool load(const std::string& path);
  bool save(const std::string& path) const;

  // Adds or refreshes an entry, most recent first, bounded.
  void rememberHost(const RecentHost& entry, size_t maxEntries = 8);
};

std::string defaultSettingsPath();

}  // namespace mpc
