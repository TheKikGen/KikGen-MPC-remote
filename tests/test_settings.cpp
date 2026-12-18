#include <cstdio>

#include "core/settings.h"
#include "test_util.h"

using namespace mpc;

TEST(settings_roundtrip) {
  Settings s;
  s.host = "192.168.1.50";
  s.port = 7447;
  s.showPresses = true;
  s.showPort = true;
  s.showStats = true;
  s.showAudioMeter = false;
  s.actualSize = true;
  s.audioOn = true;
  s.controlOn = true;
  s.audioDevice = "Built-in Audio Analog Stereo";
  s.volume = 0.625f;
  RecentHost a;
  a.host = "mpc.local";
  a.port = 7447;
  a.model = "MPC Live";
  a.serial = "SN-001";
  a.firmware = "3.4.1";
  s.recentHosts.push_back(a);
  RecentHost b;
  b.host = "[fe80::1]";
  b.port = 1234;
  b.model = "MPC X";
  s.recentHosts.push_back(b);

  CHECK(s.save("/tmp/mpc_settings_test.ini"));
  Settings r;
  CHECK(r.load("/tmp/mpc_settings_test.ini"));
  CHECK(r.host == s.host);
  CHECK_EQ(int(r.port), 7447);
  CHECK_EQ(r.showPresses, true);
  CHECK_EQ(r.showPort, true);
  CHECK_EQ(r.showStats, true);
  CHECK_EQ(r.showAudioMeter, false);
  CHECK_EQ(r.actualSize, true);
  CHECK_EQ(r.audioOn, true);
  CHECK_EQ(r.controlOn, true);
  CHECK(r.audioDevice == s.audioDevice);
  CHECK(r.volume > 0.62f && r.volume < 0.63f);
  CHECK_EQ(r.recentHosts.size(), size_t(2));
  CHECK(r.recentHosts[0].model == "MPC Live");
  CHECK(r.recentHosts[0].firmware == "3.4.1");
  CHECK(r.recentHosts[1].host == "[fe80::1]");
  CHECK_EQ(int(r.recentHosts[1].port), 1234);
  std::remove("/tmp/mpc_settings_test.ini");
}

TEST(settings_defaults_and_unknown_file) {
  Settings r;
  CHECK(!r.load("/tmp/does-not-exist-mpc.ini"));
  CHECK_EQ(int(r.port), 7447);
  CHECK_EQ(r.showAudioMeter, true);
  CHECK_EQ(r.recentHosts.size(), size_t(0));
  CHECK(r.volume > 0.99f);
}

TEST(settings_escapes_newlines) {
  Settings s;
  s.host = "line1\nline2";
  s.audioDevice = "a\\b\tc";
  CHECK(s.save("/tmp/mpc_escape_test.ini"));
  Settings r;
  CHECK(r.load("/tmp/mpc_escape_test.ini"));
  CHECK(r.host == "line1\nline2");
  CHECK(r.audioDevice == "a\\b\tc");
  std::remove("/tmp/mpc_escape_test.ini");
}

TEST(recent_hosts_are_deduplicated_and_bounded) {
  Settings s;
  for (int i = 0; i < 12; ++i) {
    RecentHost h;
    h.host = "host" + std::to_string(i);
    h.port = 7447;
    s.rememberHost(h, 8);
  }
  CHECK_EQ(s.recentHosts.size(), size_t(8));
  CHECK(s.recentHosts[0].host == "host11");
  RecentHost again;
  again.host = "host5";
  again.port = 7447;
  s.rememberHost(again, 8);
  CHECK_EQ(s.recentHosts.size(), size_t(8));
  CHECK(s.recentHosts[0].host == "host5");
}

TEST_MAIN()
