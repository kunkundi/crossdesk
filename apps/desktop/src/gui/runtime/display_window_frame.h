#ifndef CROSSDESK_DISPLAY_WINDOW_FRAME_H_
#define CROSSDESK_DISPLAY_WINDOW_FRAME_H_

#include <slint.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <optional>

#include "minirtc.h"

namespace crossdesk::gui_detail {

// The decoder publishes the latest complete buffer for the UI thread to take.
struct DisplayWindowFrame {
  void Update(const MiniRtcVideoFrame& frame);
  std::atomic<bool> visible{true};
  std::mutex mutex;
  std::optional<slint::SharedPixelBuffer<slint::Rgba8Pixel>> pixels;
  std::chrono::steady_clock::time_point updated{};
};

}  // namespace crossdesk::gui_detail

#endif
