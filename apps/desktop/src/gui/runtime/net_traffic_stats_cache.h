/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-26
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _NET_TRAFFIC_STATS_CACHE_H_
#define _NET_TRAFFIC_STATS_CACHE_H_

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>

#include "minirtc.h"
#include "connection_latency.h"
#include "connection_quality_advisory.h"

namespace crossdesk::gui_detail {

// Fields are independent observations and may come from different reports.
// Relaxed accesses keep scalar fields safe; route text and codec names are copied
// under one mutex, while RTT history is protected separately.
class NetTrafficStatsCache {
  static_assert(std::atomic<uint32_t>::is_always_lock_free &&
                    std::atomic<float>::is_always_lock_free &&
                    std::atomic<double>::is_always_lock_free &&
                    std::atomic<bool>::is_always_lock_free,
                "Network statistics require lock-free scalar atomics");

 public:
  using Clock = std::chrono::steady_clock;
  static constexpr size_t kRttHistorySeconds = 30;

  struct RttHistorySample {
    double rtt_ms = 0;
    bool valid = false;
  };
  using RttHistory = std::array<RttHistorySample, kRttHistorySeconds>;

  struct VideoCodecNames {
    std::string remote_encoder;
    std::string local_decoder;
    std::string hevc_timeout_stream;
    std::string encode_stream;
    int encode_fps = -1;
    int encode_queue_p95_ms = -1;
    int encode_queue_drop_percent = -1;
    int pacer_rejection_percent = -1;
    int encode_width = 0;
    int encode_height = 0;
    bool resolution_network_blocked = false;
    bool resolution_frozen = false;
  };

  void StoreRemoteVideoEncoder(
      const std::string& encoder, const std::string& hevc_timeout_stream,
      int encode_fps = -1, int encode_queue_p95_ms = -1,
      int encode_queue_drop_percent = -1, int pacer_rejection_percent = -1,
      const std::string& encode_stream = {}, int encode_width = 0,
      int encode_height = 0, bool resolution_network_blocked = false,
      bool resolution_frozen = false) {
    std::lock_guard lock(text_mutex_);
    codecs_.remote_encoder = encoder;
    codecs_.hevc_timeout_stream = hevc_timeout_stream;
    codecs_.encode_fps = encode_fps;
    codecs_.encode_queue_p95_ms = encode_queue_p95_ms;
    codecs_.encode_queue_drop_percent = encode_queue_drop_percent;
    codecs_.pacer_rejection_percent = pacer_rejection_percent;
    codecs_.encode_stream = encode_stream;
    codecs_.encode_width = encode_width;
    codecs_.encode_height = encode_height;
    codecs_.resolution_network_blocked = resolution_network_blocked;
    codecs_.resolution_frozen = resolution_frozen;
  }

  VideoCodecNames LoadVideoCodecs() const {
    std::lock_guard lock(text_mutex_);
    return codecs_;
  }

  void Store(const MiniRtcNetTrafficStats& stats, Clock::time_point now = Clock::now()) {
    bool route_changed = false;
    {
      std::lock_guard lock(text_mutex_);
      const auto local_endpoint = std::string(
          stats.local_endpoint, strnlen(stats.local_endpoint, sizeof(stats.local_endpoint)));
      const auto remote_endpoint = std::string(
          stats.remote_endpoint, strnlen(stats.remote_endpoint, sizeof(stats.remote_endpoint)));
      const auto relay_protocol = std::string(
          stats.relay_protocol, strnlen(stats.relay_protocol, sizeof(stats.relay_protocol)));
      route_changed = route_initialized_ &&
          (local_endpoint != local_endpoint_ || remote_endpoint != remote_endpoint_ ||
           relay_protocol != relay_protocol_);
      local_endpoint_ = local_endpoint;
      remote_endpoint_ = remote_endpoint;
      relay_protocol_ = relay_protocol;
      route_initialized_ = true;
      local_encoder_.assign(
          stats.video_encoder,
          strnlen(stats.video_encoder, sizeof(stats.video_encoder)));
      codecs_.local_decoder.assign(
          stats.video_decoder,
          strnlen(stats.video_decoder, sizeof(stats.video_decoder)));
    }
    if (route_changed) {
      ResetLatency();
      connection_quality_advisory_.Reset();
    }
    video_inbound_stats_.Store(stats.video_inbound_stats);
    video_outbound_stats_.Store(stats.video_outbound_stats);
    audio_inbound_stats_.Store(stats.audio_inbound_stats);
    audio_outbound_stats_.Store(stats.audio_outbound_stats);
    data_inbound_stats_.Store(stats.data_inbound_stats);
    data_outbound_stats_.Store(stats.data_outbound_stats);
    total_inbound_stats_.Store(stats.total_inbound_stats);
    total_outbound_stats_.Store(stats.total_outbound_stats);
    srtp_active_.store(stats.srtp_active, std::memory_order_relaxed);
    rtt_ms_.store(stats.rtt_ms, std::memory_order_relaxed);
    connection_latency_.Update(stats.rtt_ms, now);
    connection_quality_advisory_.Update(stats.rtt_ms,
                                        stats.video_inbound_stats.loss_rate, now);
    const auto second = std::chrono::duration_cast<std::chrono::seconds>(
        now.time_since_epoch()).count();
    {
      std::lock_guard lock(rtt_history_mutex_);
      const auto index = static_cast<size_t>(second % kRttHistorySeconds);
      auto& sample = rtt_history_[index];
      sample.second = second;
      sample.rtt_ms = stats.rtt_ms;
      sample.valid = std::isfinite(stats.rtt_ms) && stats.rtt_ms >= 0 &&
                     stats.rtt_ms <= 2000;
    }
    last_report_ms_.store(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            now.time_since_epoch()).count(),
        std::memory_order_relaxed);
  }

  MiniRtcNetTrafficStats Load() const {
    MiniRtcNetTrafficStats stats{};
    {
      std::lock_guard lock(text_mutex_);
      local_endpoint_.copy(stats.local_endpoint, sizeof(stats.local_endpoint) - 1);
      remote_endpoint_.copy(stats.remote_endpoint, sizeof(stats.remote_endpoint) - 1);
      relay_protocol_.copy(stats.relay_protocol, sizeof(stats.relay_protocol) - 1);
      local_encoder_.copy(stats.video_encoder, sizeof(stats.video_encoder) - 1);
      codecs_.local_decoder.copy(stats.video_decoder, sizeof(stats.video_decoder) - 1);
    }
    stats.video_inbound_stats = video_inbound_stats_.Load();
    stats.video_outbound_stats = video_outbound_stats_.Load();
    stats.audio_inbound_stats = audio_inbound_stats_.Load();
    stats.audio_outbound_stats = audio_outbound_stats_.Load();
    stats.data_inbound_stats = data_inbound_stats_.Load();
    stats.data_outbound_stats = data_outbound_stats_.Load();
    stats.total_inbound_stats = total_inbound_stats_.Load();
    stats.total_outbound_stats = total_outbound_stats_.Load();
    stats.srtp_active = srtp_active_.load(std::memory_order_relaxed);
    stats.rtt_ms = rtt_ms_.load(std::memory_order_relaxed);
    return stats;
  }

  uint32_t DataOutboundBitrate() const {
    return data_outbound_stats_.bitrate.load(std::memory_order_relaxed);
  }

  std::optional<double> SmoothedRttMs(
      ConnectionLatencyStats::Clock::time_point now =
          ConnectionLatencyStats::Clock::now()) const {
    return connection_latency_.Get(now);
  }

  bool PoorConnectionAdvisory(
      ConnectionQualityAdvisory::Clock::time_point now =
          ConnectionQualityAdvisory::Clock::now()) const {
    return connection_quality_advisory_.IsPoor(now);
  }

  RttHistory RttHistoryAt(Clock::time_point now = Clock::now()) const {
    RttHistory result{};
    const auto current_second = std::chrono::duration_cast<std::chrono::seconds>(
        now.time_since_epoch()).count();
    std::lock_guard lock(rtt_history_mutex_);
    for (size_t i = 0; i < result.size(); ++i) {
      const auto second = current_second -
          static_cast<int64_t>(result.size() - 1 - i);
      const auto& sample = rtt_history_[static_cast<size_t>(second % result.size())];
      if (sample.second == second && sample.valid) {
        result[i] = {sample.rtt_ms, true};
      }
    }
    return result;
  }

  void ResetLatency() {
    connection_latency_.Reset();
    std::lock_guard lock(rtt_history_mutex_);
    rtt_history_ = {};
  }

  bool HasRecentReport(Clock::time_point now = Clock::now()) const {
    const auto last_report = last_report_ms_.load(std::memory_order_relaxed);
    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            now.time_since_epoch()).count();
    return last_report > 0 && now_ms - last_report < 3000;
  }

  void Reset() {
    Store(MiniRtcNetTrafficStats{});
    {
      std::lock_guard lock(text_mutex_);
      codecs_ = {};
      route_initialized_ = false;
    }
    ResetLatency();
    connection_quality_advisory_.Reset();
    last_report_ms_.store(0, std::memory_order_relaxed);
  }

 private:
  struct StoredRttSample {
    int64_t second = -1;
    double rtt_ms = 0;
    bool valid = false;
  };

  struct InboundStats {
    void Store(const MiniRtcInboundStats& stats) {
      bitrate.store(stats.bitrate, std::memory_order_relaxed);
      rtp_packet_count.store(stats.rtp_packet_count, std::memory_order_relaxed);
      loss_rate.store(stats.loss_rate, std::memory_order_relaxed);
    }

    MiniRtcInboundStats Load() const {
      return {bitrate.load(std::memory_order_relaxed),
              rtp_packet_count.load(std::memory_order_relaxed),
              loss_rate.load(std::memory_order_relaxed)};
    }

    std::atomic<uint32_t> bitrate{0};
    std::atomic<uint32_t> rtp_packet_count{0};
    std::atomic<float> loss_rate{0};
  };

  struct OutboundStats {
    void Store(const MiniRtcOutboundStats& stats) {
      bitrate.store(stats.bitrate, std::memory_order_relaxed);
      rtp_packet_count.store(stats.rtp_packet_count, std::memory_order_relaxed);
    }

    MiniRtcOutboundStats Load() const {
      return {bitrate.load(std::memory_order_relaxed),
              rtp_packet_count.load(std::memory_order_relaxed)};
    }

    std::atomic<uint32_t> bitrate{0};
    std::atomic<uint32_t> rtp_packet_count{0};
  };

  InboundStats video_inbound_stats_;
  OutboundStats video_outbound_stats_;
  InboundStats audio_inbound_stats_;
  OutboundStats audio_outbound_stats_;
  InboundStats data_inbound_stats_;
  OutboundStats data_outbound_stats_;
  InboundStats total_inbound_stats_;
  OutboundStats total_outbound_stats_;
  std::atomic<bool> srtp_active_{false};
  std::atomic<double> rtt_ms_{-1};
  std::atomic<int64_t> last_report_ms_{0};
  ConnectionLatencyStats connection_latency_;
  ConnectionQualityAdvisory connection_quality_advisory_;
  mutable std::mutex rtt_history_mutex_;
  std::array<StoredRttSample, kRttHistorySeconds> rtt_history_{};
  mutable std::mutex text_mutex_;
  std::string local_encoder_;
  std::string local_endpoint_;
  std::string remote_endpoint_;
  std::string relay_protocol_;
  bool route_initialized_ = false;
  VideoCodecNames codecs_;
};

}  // namespace crossdesk::gui_detail

#endif
