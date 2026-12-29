/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-06
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DISPLAY_WINDOW_FRAMES_H_
#define _DISPLAY_WINDOW_FRAMES_H_

#include <array>
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>

#include "display_info.h"
#include "minirtc.h"
#include <remote_display_catalog.h>

namespace crossdesk::gui_detail {

struct DisplayWindowFrame;

class DisplayWindowFrames {
 public:
  using Clock = std::chrono::steady_clock;
  using Selection = RemoteDisplayCatalog::Selection;
  explicit DisplayWindowFrames(RemoteDisplayCatalog& displays) : displays_(displays) {}
  void SetDisplays(std::span<const DisplayInfo> previous, std::span<const DisplayInfo> current);
  uint64_t LayoutGeneration() const { return layout_generation_.load(); }
  bool Unchanged(int slot, uint64_t generation) const {
    if (slot < 0 || size_t(slot) >= changed_.size()) return false;
    const auto changed = changed_[slot].load();
    return changed && changed <= generation;
  }
  void Request(int display);
  Selection Poll(Clock::time_point now);
  std::shared_ptr<DisplayWindowFrame> Open(
      int display, std::shared_ptr<const std::function<void()>> wakeup);
  void Close(int display);
  void Unsubscribed();
  void Reset();
  bool RoutesByDisplay() const { return routing_.load(); }

  // Return the actual main-view slot, or -1 for a detached or stale frame.
  int Deliver(std::string_view stream, const MiniRtcVideoFrame& frame);

 private:
  std::atomic<bool> routing_{false};
  std::atomic<uint64_t> layout_generation_{0};
  std::array<std::atomic<uint64_t>, kMaxResolutionDisplays> changed_{};
  std::mutex mutex_;
  RemoteDisplayCatalog& displays_;
  size_t count_ = 0;
  Selection legacy_;
  Clock::time_point request_deadline_{};
  Clock::time_point follow_after_{};
  uint64_t last_received_ = 0;
  std::unordered_map<std::string, std::shared_ptr<DisplayWindowFrame>> windows_;
};

}  // namespace crossdesk::gui_detail

#endif
