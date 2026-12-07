/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-06
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DISPLAY_WINDOW_FRAMES_H_
#define _DISPLAY_WINDOW_FRAMES_H_

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

#include "minirtc.h"

namespace crossdesk::gui_detail {

struct DisplayWindowFrame;

class DisplayWindowFrames {
 public:
  std::shared_ptr<DisplayWindowFrame> Open(
      int display, std::shared_ptr<const std::function<void()>> wakeup);
  void Close(int display);
  void Reset();
  bool RoutesByDisplay() const { return routing_.load(); }

  // Legacy sessions receive one unnamed or host-selected stream. After a
  // subscription, route by wire ID, including late packets from closed views.
  bool Deliver(std::string_view stream, int selected, const MiniRtcVideoFrame& frame);

 private:
  std::atomic<bool> routing_{false};
  std::mutex mutex_;
  std::unordered_map<std::string, std::shared_ptr<DisplayWindowFrame>> windows_;
};

}  // namespace crossdesk::gui_detail

#endif
