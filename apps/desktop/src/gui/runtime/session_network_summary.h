#ifndef CROSSDESK_GUI_SESSION_NETWORK_SUMMARY_H_
#define CROSSDESK_GUI_SESSION_NETWORK_SUMMARY_H_

#include <cmath>
#include <optional>

#include "minirtc.h"

namespace crossdesk::gui_detail {

enum class NetworkSeverity { Unknown, Normal, Warning, Poor };

struct SessionNetworkSummary {
  std::optional<double> rtt_ms;
  bool has_inbound_bitrate = false;
  std::optional<float> video_loss;
  NetworkSeverity severity = NetworkSeverity::Unknown;
};

inline SessionNetworkSummary SummarizeSessionNetwork(
    const MiniRtcNetTrafficStats& stats, bool fresh, std::optional<double> smoothed_rtt_ms) {
  SessionNetworkSummary result;
  if (!fresh) return result;
  result.rtt_ms = smoothed_rtt_ms;
  const auto& total = stats.total_inbound_stats;
  // The initial login report has no traffic. A zero rate after packets have
  // been counted is a valid measurement for an idle reporting interval.
  result.has_inbound_bitrate = total.rtp_packet_count > 0 || total.bitrate > 0;
  const auto& video = stats.video_inbound_stats;
  // Total loss sums unrelated media fractions. Use the video fraction only
  // if this interval received video: packet counts alone are cumulative.
  if (video.bitrate > 0 && video.rtp_packet_count > 0 && std::isfinite(video.loss_rate) &&
      video.loss_rate >= 0 && video.loss_rate <= 1)
    result.video_loss = video.loss_rate;

  // Match MiniRTC's screen-content adaptation thresholds. An observed bad
  // metric can warn on its own; reporting normal requires both observations.
  if (result.rtt_ms >= 300 || result.video_loss >= 0.05f)
    result.severity = NetworkSeverity::Poor;
  else if (result.rtt_ms > 150 || result.video_loss > 0.02f)
    result.severity = NetworkSeverity::Warning;
  else if (result.rtt_ms && result.video_loss)
    result.severity = NetworkSeverity::Normal;
  return result;
}

}  // namespace crossdesk::gui_detail

#endif
