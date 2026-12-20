/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-12
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _PREVIEW_SUBSCRIPTIONS_H_
#define _PREVIEW_SUBSCRIPTIONS_H_

#include <minirtc.h>
#include <preview_subscription.h>

#include <algorithm>
#include <chrono>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace crossdesk {
// Accessed by the network callback and screen-capture callback. Legacy
// controllers have no entry and continue receiving their normal stream.
class PreviewSubscriptions {
public:
  using Clock = std::chrono::steady_clock;
  // MiniRTC clamps this per display to the source, viewport and codec limits.
  static constexpr int kDesktopMinShortEdge = 540;

  // Interactive sessions also send subscriptions. Wall tiles can request
  // interactive FPS, but still carry a viewport or a shared bandwidth cap.
  static bool ApplyVideoMinimums(MiniRtcPeerPtr *peer, const std::string &wire_id,
                                 const std::optional<PreviewSubscription> &request) {
    const bool desktop = !request || (request->fps == 60 && !request->width &&
                                      !request->max_bitrate_bps.value_or(0));
    return MiniRtcUpdateVideoMinimums(
               peer, wire_id.data(), wire_id.size(), desktop ? kDesktopMinShortEdge : 0,
               desktop ? MiniRtcVideoQualityFloorMedium : MiniRtcVideoQualityFloorOff) == 0;
  }

  std::optional<PreviewSubscription> Get(const std::string &id) {
    std::lock_guard lock(mutex_);
    const auto found = states_.find(id);
    return found == states_.end() ? std::nullopt
                                 : std::optional(found->second.request);
  }
  bool Set(const std::string &id, const PreviewSubscription &request) {
    std::lock_guard lock(mutex_);
    const auto found = states_.find(id);
    if (found != states_.end() &&
        !request.IsNewerThan(found->second.request))
      return false;
    auto &state = states_[id];
    if (state.request.fps != request.fps) state.next.clear();
    state.request = request;
    if (request.fps > 0) frame_rates_[id] = request.frame_rate;
    return true;
  }
  void SetVideoFrameRate(const std::string& id, int fps) {
    std::lock_guard lock(mutex_);
    frame_rates_[id] = fps;
  }
  // Share the highest interactive request. Legacy controllers expect 60 FPS.
  int CaptureFrameRate(const std::vector<std::string>& connected,
                       const std::unordered_map<std::string, int>& limits = {}) {
    std::lock_guard lock(mutex_);
    int highest = 30;
    for (const auto& id : connected) {
      const auto preview = states_.find(id);
      if (preview != states_.end() && preview->second.request.fps < 60) continue;
      const auto rate = frame_rates_.find(id);
      int requested = rate == frame_rates_.end() ? 60 : rate->second;
      const auto limit = limits.find(id);
      if (limit != limits.end() && limit->second > 0)
        requested = std::min(requested, limit->second);
      highest = std::max(highest, requested);
    }
    return highest;
  }
  void SetLegacyAudio(const std::string& id, bool enabled) {
    std::lock_guard lock(mutex_);
    legacy_audio_[id] = enabled;
  }
  void RestoreLegacyAudio(const std::string& id, bool enabled) {
    std::lock_guard lock(mutex_);
    // A live command, including an explicit mute, can precede the host snapshot.
    legacy_audio_.try_emplace(id, enabled);
  }
  bool WantsAudio(const std::vector<std::string>& connected) {
    std::lock_guard lock(mutex_);
    for (const auto& id : connected) {
      const auto it = states_.find(id);
      if (it != states_.end()) {
        if (it->second.request.audio) return true;
      } else {
        const auto legacy = legacy_audio_.find(id);
        if (legacy != legacy_audio_.end() && legacy->second) return true;
      }
    }
    return false;
  }
  bool WantsVideo(const std::vector<std::string>& connected) {
    std::lock_guard lock(mutex_);
    for (const auto& id : connected) {
      const auto it = states_.find(id);
      if (it == states_.end() || it->second.request.fps > 0) return true;
    }
    return false;
  }
  bool ShouldSend(const std::string &id, Clock::time_point now = Clock::now(),
                  const std::string &stream = {}) {
    std::lock_guard lock(mutex_);
    const auto found = states_.find(id);
    if (found == states_.end())
      return true;
    auto &state = found->second;
    // MiniRTC owns pause/resume. This gate only limits preview cadence, so
    // paused input reaches its cheap send gate without dividing by zero here.
    if (!state.request.fps)
      return true;
    // Interactive streams use the encoder's own cadence. A second
    // time gate here can drop valid frames because capture timing varies.
    if (state.request.fps >= 15)
      return true;
    auto &next = state.next[stream];
    if (now < next)
      return false;
    next = now + std::chrono::milliseconds(1000 / state.request.fps);
    return true;
  }
  void Remove(const std::string &id) {
    std::lock_guard lock(mutex_);
    states_.erase(id);
    frame_rates_.erase(id);
    legacy_audio_.erase(id);
  }

private:
  struct State {
    PreviewSubscription request;
    // One display must not consume another display's preview frame budget.
    std::unordered_map<std::string, Clock::time_point> next;
  };
  std::mutex mutex_;
  std::unordered_map<std::string, bool> legacy_audio_;
  std::unordered_map<std::string, State> states_;
  std::unordered_map<std::string, int> frame_rates_;
};
} // namespace crossdesk

#endif
