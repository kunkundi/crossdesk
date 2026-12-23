/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-23
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CARET_BLINK_DETECTOR_H_
#define _CARET_BLINK_DETECTOR_H_

#include <chrono>
#include <cstdint>
#include <memory>
#include <new>

#include "platform/common/gui/native_video_frame_ref.h"

namespace crossdesk {

// One short observation at a single normalized tap position. Only luminance
// near the tap is compared. Nothing from the frame is sent in the reply.
class CaretBlinkDetector {
 public:
  using Clock = std::chrono::steady_clock;
  // The reference dimensions and caret tolerances are in logical pixels.
  static constexpr int kWidth = 128, kHeight = 96, kMaxScale = 4;
  static constexpr int kCapacity = kWidth * kHeight * kMaxScale * kMaxScale;

  struct Display {
    int width = 0, height = 0;  // Input coordinate space of the tapped display.
    float scale = 1;            // Input units per logical pixel.
    bool operator==(const Display&) const = default;
  };

  struct Region {
    int frame_width = 0, frame_height = 0;
    int left = 0, top = 0, width = 0, height = 0;
    int x = 0, y = 0;  // Tap within the crop, including near a display edge.
    float scale_x = 1, scale_y = 1;
    bool operator==(const Region&) const = default;
  };

  struct Sample {
    Clock::time_point time{};
    Region region;
    // Allocate on the worker and exchange buffers with the capture thread.
    std::unique_ptr<uint8_t[]> pixels{new (std::nothrow) uint8_t[kCapacity]};
    NativeVideoFrameRef native;

    // The capture callback may only copy a small crop or retain a descriptor.
    bool Capture(const MiniRtcVideoFrame& frame, Display display, float tap_x, float tap_y,
                 Clock::time_point now);
    bool Copy(const uint8_t* luma, size_t stride);
    bool ReadNative();
  };

  // Run on the focus worker, including all GPU mapping and pixel comparisons.
  bool Observe(Sample& sample);

 private:
  std::unique_ptr<uint8_t[]> baseline_{new (std::nothrow) uint8_t[kCapacity]};
  Region region_;
  Clock::time_point initial_{}, changed_{};
  int left_ = 0, top_ = 0, right_ = 0, bottom_ = 0;
  bool lighter_ = false;
};

}  // namespace crossdesk

#endif
