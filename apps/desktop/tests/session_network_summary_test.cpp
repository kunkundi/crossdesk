#include <chrono>
#include <iostream>
#include <limits>

#include "runtime/net_traffic_stats_cache.h"
#include "runtime/session_network_summary.h"

using namespace crossdesk::gui_detail;
using namespace std::chrono_literals;

int main() {
  bool ok = true;
  const auto check = [&](bool condition, const char* message) {
    if (!condition) {
      std::cerr << message << '\n';
      ok = false;
    }
  };

  NetTrafficStatsCache cache;
  MiniRtcNetTrafficStats report{};
  const auto read = [&](NetTrafficStatsCache::Clock::time_point now) {
    return SummarizeSessionNetwork(cache.Load(), cache.HasRecentReport(now), cache.SmoothedRttMs(now));
  };
  cache.Store(report);
  auto summary = read(NetTrafficStatsCache::Clock::now());
  check(!summary.has_inbound_bitrate && !summary.video_loss && !summary.rtt_ms &&
            summary.severity == NetworkSeverity::Unknown, "login report must not show healthy zeros");

  report.total_inbound_stats = {8000000, 1000, 1.2f};
  report.video_inbound_stats = {7000000, 900, 0.02f};
  report.rtt_ms = 150;
  cache.Store(report);
  const auto now = NetTrafficStatsCache::Clock::now();
  summary = read(now);
  check(summary.has_inbound_bitrate && summary.video_loss == 0.02f && summary.rtt_ms == 150 &&
            summary.severity == NetworkSeverity::Normal, "display video fraction and cached RTT");
  summary = read(now + 3s);
  check(!summary.has_inbound_bitrate && !summary.video_loss && !summary.rtt_ms &&
            summary.severity == NetworkSeverity::Unknown, "expired report must clear all network metrics");

  const auto severity = [&](std::optional<double> rtt, float loss) {
    report.video_inbound_stats.loss_rate = loss;
    return SummarizeSessionNetwork(report, true, rtt).severity;
  };
  check(severity(151, 0.0f) == NetworkSeverity::Warning, "elevated RTT");
  check(severity(0, 0.03f) == NetworkSeverity::Warning, "elevated video loss");
  check(severity(300, 0.0f) == NetworkSeverity::Poor, "critical RTT");
  check(severity(std::nullopt, 0.05f) == NetworkSeverity::Poor, "critical loss without RTT");
  check(severity(std::nullopt, 0.0f) == NetworkSeverity::Unknown, "missing RTT cannot establish normal");
  for (float loss : {-0.1f, 1.1f, std::numeric_limits<float>::quiet_NaN()}) {
    report.video_inbound_stats.loss_rate = loss;
    summary = SummarizeSessionNetwork(report, true, 0.0);
    check(!summary.video_loss && summary.rtt_ms == 0 && summary.severity == NetworkSeverity::Unknown,
          "invalid video loss stays unknown and zero RTT remains valid");
  }
  report.video_inbound_stats = {0, 900, 0};
  report.total_inbound_stats.bitrate = 0;
  summary = SummarizeSessionNetwork(report, true, 25.0);
  check(summary.has_inbound_bitrate && !summary.video_loss && summary.severity == NetworkSeverity::Unknown,
        "idle interval has measured zero bitrate but no video loss sample");
  return ok ? 0 : 1;
}
