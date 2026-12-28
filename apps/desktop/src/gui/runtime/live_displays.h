/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-28
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _LIVE_DISPLAYS_H_
#define _LIVE_DISPLAYS_H_

#include <display_info.h>
#include <minirtc.h>
#include <remote_action.h>

#include <chrono>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace crossdesk::gui_detail {

using VideoStreams = std::set<std::string>;
using DisplayClock = std::chrono::steady_clock;

// Ready can arrive before controller admission. Only confirmed outgoing
// stream IDs can appear in a controller's view.
struct VideoNegotiationState {
  bool supported = false;
  bool pending = false;
  VideoStreams outgoing;
  VideoStreams configured;
  struct Failure {
    VideoStreams target;
    std::optional<VideoStreams> cleanup;
    DisplayClock::time_point retry_at;
  };
  std::optional<Failure> failure;

  void Observe(const MiniRtcRenegotiationEvent& event);
  DisplayClock::time_point NextUpdateAt(const VideoStreams& desired) const;
  void Failed(const VideoStreams& target);
  void Apply(MiniRtcPeerPtr* peer, const std::string& remote_id, const VideoStreams& desired);
};

struct DisplayView {
  std::vector<DisplayInfo> outputs;
  uint64_t revision = 0;
  uint64_t epoch = 0;

  bool Valid(int slot, uint64_t binding = 0) const {
    return slot >= 0 && size_t(slot) < outputs.size() && outputs[slot].stream.binding &&
           (!binding || outputs[slot].stream.binding == binding);
  }
  bool Matches(int slot, const RemoteDisplayBinding& source) const {
    return source.binding && Valid(slot, source.binding) &&
           outputs[slot].stream.stream_id == source.stream_id;
  }
};

struct DisplaySelection {
  uint64_t request = 0;
  int target = -1;
  uint64_t binding = 0;
  DisplayClock::time_point deadline{};
  bool accepted = false;
};

}  // namespace crossdesk::gui_detail

#endif
