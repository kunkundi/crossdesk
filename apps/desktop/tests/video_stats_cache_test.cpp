#include "common/filesystem_utf8.h"
#include "gui/runtime/net_traffic_stats_cache.h"
#include "gui/runtime/received_video_stats.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <string>

namespace {

bool Expect(bool condition, const char* message) {
  if (condition) return true;
  std::cerr << "FAIL: " << message << '\n';
  return false;
}

}  // namespace

int main() {
  using namespace std::chrono_literals;
  using crossdesk::gui_detail::NetTrafficStatsCache;
  using crossdesk::gui_detail::ReceivedVideoStats;

  bool ok = true;
  const std::string non_ascii_path = "folder/远程文件.dat";
  const auto native_path = crossdesk::PathFromUtf8(non_ascii_path);
  ok &= Expect(crossdesk::PathToUtf8(native_path) == non_ascii_path &&
                   crossdesk::PathFromUtf8(crossdesk::PathToUtf8(native_path)) == native_path,
               "filesystem UTF-8 conversion should preserve non-ASCII paths");

  NetTrafficStatsCache network;
  auto now = NetTrafficStatsCache::Clock::time_point{} + 100s;
  MiniRtcNetTrafficStats report{};
  report.rtt_ms = 42;
  network.Store(report, now);
  auto history = network.RttHistoryAt(now);
  ok &= Expect(history.size() == NetTrafficStatsCache::kRttHistorySeconds,
               "RTT history should expose a fixed 30-second window");
  ok &= Expect(history.back().valid && history.back().rtt_ms == 42,
               "valid RTT should appear in the newest time slot");
  ok &= Expect(!history.front().valid,
               "unobserved RTT intervals should remain explicit gaps");

  report.rtt_ms = -1;
  now += 1s;
  network.Store(report, now);
  history = network.RttHistoryAt(now);
  ok &= Expect(!history.back().valid && history[history.size() - 2].valid,
               "invalid reports should leave a gap without erasing prior samples");

  now += 30s;
  history = network.RttHistoryAt(now);
  ok &= Expect(std::none_of(history.begin(), history.end(),
                            [](const auto& sample) { return sample.valid; }),
               "samples outside the rolling window should expire");
  network.ResetLatency();
  history = network.RttHistoryAt(now);
  ok &= Expect(std::none_of(history.begin(), history.end(),
                            [](const auto& sample) { return sample.valid; }),
               "a route reset should start a new RTT segment");

  ReceivedVideoStats received;
  auto frame_time = ReceivedVideoStats::Clock::time_point{} + 100s;
  received.Record(1920, 1080, frame_time, 18.5);
  auto snapshot = received.Get(frame_time);
  ok &= Expect(snapshot.receive_decode_wall_ms &&
                   std::abs(*snapshot.receive_decode_wall_ms - 18.5) < 0.01,
               "receive-to-decode wall time should be exposed when available");
  snapshot = received.Get(frame_time + 3s);
  ok &= Expect(!snapshot.receive_decode_wall_ms,
               "receive-to-decode wall time should expire without fresh frames");
  received.Reset();
  snapshot = received.Get(frame_time);
  ok &= Expect(!snapshot.receive_decode_wall_ms,
               "disconnect reset should clear receive-to-decode wall time");

  return ok ? 0 : 1;
}
