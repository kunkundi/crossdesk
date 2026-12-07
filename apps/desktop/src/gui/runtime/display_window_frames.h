/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-06
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DISPLAY_WINDOW_FRAMES_H_
#define _DISPLAY_WINDOW_FRAMES_H_

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "minirtc.h"

namespace crossdesk::gui_detail {

// One latest decoded image per open display window. The decoder writes it and
// the UI consumes it on its regular tick, independently of the control window.
struct DisplayWindowFrame {
  void Update(const MiniRtcVideoFrame& frame);
  std::atomic<bool> visible{true};
  std::mutex mutex;
  std::vector<uint8_t> nv12, rgba;
  int width = 0, height = 0;
  bool dirty = false;
  std::chrono::steady_clock::time_point updated{};
};

class DisplayWindowFrames {
 public:
  std::shared_ptr<DisplayWindowFrame> Open(int display);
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
