/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-20
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _STREAM_LIVENESS_H_
#define _STREAM_LIVENESS_H_

#include <atomic>
#include <chrono>

#include "minirtc.h"

namespace crossdesk::gui_detail {

class StreamLiveness {
 public:
  using Clock = std::chrono::steady_clock;
  enum class State { Active, Waiting, FirstFrameOverdue, TimedOut };
  enum class Video { Inactive, Expected, Presented };

  // MiniRTC reports once per second even after a silent shutdown. Only
  // inbound bytes or a fresh RTT sample (including zero) prove a response.
  void Observe(const MiniRtcNetTrafficStats& report) {
    if (report.total_inbound_stats.bitrate ||
        (report.rtt_ms >= 0 && report.rtt_ms <= 2000))
      Received();
  }

  void Received() { received_.store(true, std::memory_order_relaxed); }

  // Only the UI thread advances the timers. Give the peer a fresh interval
  // after local sleep or a long event-loop pause.
  State Poll(bool connected, Clock::time_point now, Video video = Video::Inactive) {
    using namespace std::chrono_literals;
    const bool received = received_.exchange(false, std::memory_order_relaxed);
    const bool reset = !connected || now - last_poll_ >= 3s;
    if (reset || received) last_response_ = now;
    last_poll_ = now;
    // Audio, control packets and RTT replies can keep a Join alive indefinitely
    // without a single picture. Never time out a static desktop after startup.
    if (video == Video::Presented) presented_ = true;
    if (reset || video != Video::Expected) first_frame_deadline_ = {};
    if (connected && !presented_ && video == Video::Expected &&
        first_frame_deadline_ == Clock::time_point{})
      first_frame_deadline_ = now + 15s;
    const auto silence = now - last_response_;
    if (silence >= 15s) return State::TimedOut;
    if (first_frame_deadline_ != Clock::time_point{} && now >= first_frame_deadline_)
      return State::FirstFrameOverdue;
    if (silence >= 5s) return State::Waiting;
    return State::Active;
  }

 private:
  std::atomic<bool> received_{false};
  Clock::time_point last_response_{}, last_poll_{};
  Clock::time_point first_frame_deadline_{};
  bool presented_ = false;
};

}  // namespace crossdesk::gui_detail

#endif
