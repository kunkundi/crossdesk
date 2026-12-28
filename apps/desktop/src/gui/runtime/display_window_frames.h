/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-06
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DISPLAY_WINDOW_FRAMES_H_
#define _DISPLAY_WINDOW_FRAMES_H_

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

#include "minirtc.h"
#include <remote_display_catalog.h>

namespace crossdesk::gui_detail {

struct DisplayWindowFrame;

class DisplayWindowFrames {
 public:
  using Clock = std::chrono::steady_clock;
  using Selection = RemoteDisplayCatalog::Selection;
  explicit DisplayWindowFrames(RemoteDisplayCatalog& displays) : displays_(displays) {}
  void SetDisplayCount(size_t count);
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
