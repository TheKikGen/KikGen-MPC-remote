#include "core/settings.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <sstream>

#include "platform/platform.h"

namespace mpc {
namespace {

std::string escape(const std::string& in) {
  std::string out;
  out.reserve(in.size());
  for (char c : in) {
    switch (c) {
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\t': out += "\\t"; break;
      case '\r': out += "\\r"; break;
      case ';': out += "\\;"; break;
      default: out += c;
    }
  }
  return out;
}

std::string unescape(const std::string& in) {
  std::string out;
  out.reserve(in.size());
  for (size_t i = 0; i < in.size(); ++i) {
    if (in[i] == '\\' && i + 1 < in.size()) {
      char n = in[++i];
      if (n == 'n') out += '\n';
      else if (n == 't') out += '\t';
      else if (n == 'r') out += '\r';
      else out += n;
    } else {
      out += in[i];
    }
  }
  return out;
}

bool parseBool(const std::string& s) { return s == "1" || s == "true" || s == "yes"; }

// Splits on `sep`, ignoring separators that are backslash-escaped, and keeps
// the escapes in place (each field is unescaped afterwards).
std::vector<std::string> splitRaw(const std::string& in, char sep) {
  std::vector<std::string> out;
  std::string cur;
  for (size_t i = 0; i < in.size(); ++i) {
    if (in[i] == '\\' && i + 1 < in.size()) {
      cur += in[i];
      cur += in[++i];
    } else if (in[i] == sep) {
      out.push_back(cur);
      cur.clear();
    } else {
      cur += in[i];
    }
  }
  out.push_back(cur);
  return out;
}

}  // namespace

bool Settings::load(const std::string& path) {
  FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) return false;
  std::string all;
  char buf[4096];
  size_t n;
  while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) all.append(buf, n);
  std::fclose(f);

  std::map<std::string, std::string> kv;
  std::istringstream in(all);
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#' || line[0] == ';') continue;
    size_t eq = line.find('=');
    if (eq == std::string::npos) continue;
    kv[line.substr(0, eq)] = unescape(line.substr(eq + 1));
  }

  auto getStr = [&](const char* key, std::string& out) {
    auto it = kv.find(key);
    if (it != kv.end()) out = it->second;
  };
  auto getBool = [&](const char* key, bool& out) {
    auto it = kv.find(key);
    if (it != kv.end()) out = parseBool(it->second);
  };

  getStr("host", host);
  auto itPort = kv.find("port");
  if (itPort != kv.end()) {
    int v = std::atoi(itPort->second.c_str());
    if (v > 0 && v < 65536) port = uint16_t(v);
  }
  getBool("showPresses", showPresses);
  getBool("showPort", showPort);
  getBool("showStats", showStats);
  getBool("showAudioMeter", showAudioMeter);
  getBool("audioOn", audioOn);
  getBool("controlOn", controlOn);
  getBool("actualSize", actualSize);
  getStr("audioDevice", audioDevice);
  auto itRate = kv.find("audioDeviceRate");
  if (itRate != kv.end()) {
    const int v = std::atoi(itRate->second.c_str());
    if (v == 0 || (v >= 8000 && v <= 192000)) audioRate = v;
  }
  auto itBuffer = kv.find("audioDeviceBufferSize");
  if (itBuffer != kv.end()) {
    const int v = std::atoi(itBuffer->second.c_str());
    if (v >= 0 && v <= 16384) audioBufferFrames = v;
  }
  auto itVol = kv.find("volume");
  if (itVol != kv.end()) {
    float v = float(std::atof(itVol->second.c_str()));
    volume = v < 0 ? 0 : (v > 1 ? 1 : v);
  }

  recentHosts.clear();
  auto itHosts = kv.find("recentHosts");
  if (itHosts != kv.end()) {
    std::vector<std::string> entries = splitRaw(itHosts->second, ';');
    for (const std::string& entry : entries) {
      if (entry.empty()) continue;
      std::vector<std::string> fields;
      std::string field;
      std::istringstream fs(entry);
      while (std::getline(fs, field, '\t')) fields.push_back(field);
      if (fields.size() < 2) continue;
      RecentHost h;
      h.host = fields[0];
      h.port = uint16_t(std::atoi(fields[1].c_str()));
      if (h.port == 0) h.port = kDefaultPort;
      if (fields.size() > 2) h.model = fields[2];
      if (fields.size() > 3) h.serial = fields[3];
      if (fields.size() > 4) h.firmware = fields[4];
      if (!h.host.empty()) recentHosts.push_back(h);
    }
  }
  return true;
}

bool Settings::save(const std::string& path) const {
  FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) return false;
  std::string out;
  out += "# kikgen-mpc-remote settings\n";
  out += "host=" + escape(host) + "\n";
  out += "port=" + std::to_string(port) + "\n";
  std::string hosts;
  for (size_t i = 0; i < recentHosts.size(); ++i) {
    const RecentHost& h = recentHosts[i];
    if (i) hosts += ";";
    hosts += escape(h.host) + "\t" + std::to_string(h.port) + "\t" + escape(h.model) + "\t" +
             escape(h.serial) + "\t" + escape(h.firmware);
  }
  if (!hosts.empty()) out += "recentHosts=" + hosts + "\n";
  out += std::string("showPresses=") + (showPresses ? "1" : "0") + "\n";
  out += std::string("showPort=") + (showPort ? "1" : "0") + "\n";
  out += std::string("showStats=") + (showStats ? "1" : "0") + "\n";
  out += std::string("showAudioMeter=") + (showAudioMeter ? "1" : "0") + "\n";
  out += std::string("audioOn=") + (audioOn ? "1" : "0") + "\n";
  out += std::string("controlOn=") + (controlOn ? "1" : "0") + "\n";
  out += std::string("actualSize=") + (actualSize ? "1" : "0") + "\n";
  out += "audioDevice=" + escape(audioDevice) + "\n";
  char vol[32];
  std::snprintf(vol, sizeof(vol), "%.3f", double(volume));
  out += std::string("volume=") + vol + "\n";
  out += "audioDeviceRate=" + std::to_string(audioRate) + "\n";
  out += "audioDeviceBufferSize=" + std::to_string(audioBufferFrames) + "\n";
  bool ok = std::fwrite(out.data(), 1, out.size(), f) == out.size();
  std::fclose(f);
  return ok;
}

void Settings::rememberHost(const RecentHost& entry, size_t maxEntries) {
  RecentHost e = entry;
  if (e.port == 0) e.port = kDefaultPort;
  recentHosts.erase(
      std::remove_if(recentHosts.begin(), recentHosts.end(),
                     [&](const RecentHost& h) {
                       return h.host == e.host && h.port == e.port;
                     }),
      recentHosts.end());
  recentHosts.insert(recentHosts.begin(), e);
  if (recentHosts.size() > maxEntries) recentHosts.resize(maxEntries);
}

namespace {

bool fileExists(const std::string& path) {
  FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) return false;
  std::fclose(f);
  return true;
}

bool directoryWritable(const std::string& dir) {
  if (dir.empty()) return false;
  const std::string probe = plat::joinPath(dir, ".kikgen-write-test");
  FILE* f = std::fopen(probe.c_str(), "wb");
  if (!f) return false;
  std::fclose(f);
  std::remove(probe.c_str());
  return true;
}

}  // namespace

std::string defaultSettingsPath() {
  // MPC_SETTINGS_PATH lets the automated checks pick a private settings file.
  if (const char* override = std::getenv("MPC_SETTINGS_PATH"))
    if (*override) return std::string(override);

  // Portable by default: the settings live next to the executable, so a copy of
  // the folder keeps its host, password and audio choices. An existing file in
  // the per-user directory still wins (no settings lost on upgrade), and an
  // unwritable directory (Program Files, a read-only mount) falls back to it.
  const std::string exeDir = plat::executableDir();
  const std::string portable = exeDir.empty()
                                   ? std::string()
                                   : plat::joinPath(exeDir, "RemoteScreenViewer.settings");
  const std::string user = plat::joinPath(plat::configDir(), "RemoteScreenViewer.settings");
  if (!portable.empty() && fileExists(portable)) return portable;
  if (directoryWritable(exeDir)) {
    // Move an existing per-user configuration next to the executable so the
    // host, password and audio choices survive the change of location.
    if (fileExists(user)) {
      FILE* in = std::fopen(user.c_str(), "rb");
      FILE* out = in ? std::fopen(portable.c_str(), "wb") : nullptr;
      if (out) {
        char buffer[4096];
        size_t n = 0;
        while ((n = std::fread(buffer, 1, sizeof(buffer), in)) > 0)
          std::fwrite(buffer, 1, n, out);
        std::fclose(out);
      }
      if (in) std::fclose(in);
    }
    return portable;
  }
  return user;
}

}  // namespace mpc
