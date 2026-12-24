/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-07
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _REMOTE_CURSOR_PRESENTATION_H_
#define _REMOTE_CURSOR_PRESENTATION_H_

#include <remote_action.h>
#include <remote_cursor_bitmap.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

namespace crossdesk {

// A viewer has no local pointer to fall back to. Only draw a separate, visible
// host cursor on the display that owns its hotspot.
struct RemoteCursorPosition {
  int display_id = -1;
  float x = 0, y = 0;

  bool operator==(const RemoteCursorPosition& other) const {
    return display_id == other.display_id && x == other.x && y == other.y;
  }
};

inline RemoteCursorPosition HostCursorPositionFor(const CursorState& state, bool has_bitmap) {
  if (!state.position_valid || state.display_id < 0 || !state.visible ||
      state.shape == RemoteCursorShape::none ||
      (state.render_mode != CursorRenderMode::separate && state.render_mode != CursorRenderMode::legacy))
    return {};
  // Bitmap hotspots are already relative to the exact input position.
  return {state.display_id, state.x + (has_bitmap ? 0 : state.visual_offset_x),
          state.y + (has_bitmap ? 0 : state.visual_offset_y)};
}

struct CursorBitmapMetrics {
  float pixels_per_logical_unit;
  bool centered_hotspot;
};

// Ignore transparent padding for both the visible size and the hotspot's
// position within the artwork. Bound the whole backing image when resizing.
inline CursorBitmapMetrics MeasureCursorBitmap(const CapturedCursorImage& image, float visible_edge) {
  uint32_t left = image.width, top = image.height, right = 0, bottom = 0;
  for (uint32_t y = 0; y < image.height; ++y) {
    for (uint32_t x = 0; x < image.width; ++x) {
      if (!image.rgba[(y * image.width + x) * 4 + 3]) continue;
      left = std::min(left, x);
      top = std::min(top, y);
      right = std::max(right, x + 1);
      bottom = std::max(bottom, y + 1);
    }
  }
  const auto canvas_edge = std::max(image.width, image.height);
  const bool painted = right > left && bottom > top;
  const auto painted_edge = painted ? std::max(right - left, bottom - top) : canvas_edge;
  // A hotspot rounded to a whole host point can be off by two bitmap
  // pixels at 2x backing scale. Ignore that offset only for classification.
  const float tolerance = std::max(1.f, image.scale_factor);
  const bool centered = painted &&
      std::abs(image.hotspot_x - (left + right) * 0.5f) <= tolerance &&
      std::abs(image.hotspot_y - (top + bottom) * 0.5f) <= tolerance;
  return {std::max(painted_edge / visible_edge, canvas_edge / float(kMaxCursorImageEdge)), centered};
}

inline float CursorPixelsPerLogicalUnit(const CapturedCursorImage& image, float visible_edge) {
  return MeasureCursorBitmap(image, visible_edge).pixels_per_logical_unit;
}

// All times use one monotonic millisecond clock. The owning session's cursor
// mutex protects this policy from the transport and UI threads.
class CursorPresentation {
 public:
  static constexpr uint64_t kStateTimeoutMs = 1500;  // Three 500ms heartbeats.
  static constexpr uint64_t kInputActivityMs = 1500;

  void Observe(const CursorState& state, uint64_t now) {
    if (state.render_mode == CursorRenderMode::unknown) {
      // Repeated unavailable samples must not extend the recovery deadline.
      if (!sample_unavailable_) stale_at_ = now + kStateTimeoutMs;
      sample_unavailable_ = true;
      return;
    }
    sample_unavailable_ = false;
    stale_at_ = now + kStateTimeoutMs;
    const bool separate =
        state.render_mode == CursorRenderMode::separate ||
        (state.render_mode == CursorRenderMode::legacy && state.visible);
    hidden_reason_ = state.render_mode == CursorRenderMode::hidden
                         ? state.hidden_reason : CursorHiddenReason::unspecified;
    if (separate) {
      mac_locator_allowed_ = state.shape != RemoteCursorShape::none;
    } else if (hidden_reason_ != CursorHiddenReason::system_hidden) {
      // Embedded cursors and other hiding policies end the separate-cursor
      // history. A later system_hidden sample must not revive that overlay.
      mac_locator_allowed_ = false;
    }
    held_shape_ = separate ? state.shape : RemoteCursorShape::none;
    if (held_shape_ != RemoteCursorShape::none) {
      last_visible_shape_ = held_shape_;
    }
    if (hidden_reason_ != CursorHiddenReason::no_pointing_device)
      fallback_engaged_ = false;
  }

  static bool SuppressCursor(const CursorState& state, RemoteCursorShape resolved_shape) {
    // Resolve may supply a local locator even when the host reports hidden.
    return state.render_mode == CursorRenderMode::embedded ||
           resolved_shape == RemoteCursorShape::none;
  }

  void NoteInput(uint64_t now) { last_input_ = now; }

  RemoteCursorShape Resolve(uint64_t now, HostPlatform remote_platform) {
    if (!stale_at_) return RemoteCursorShape::default_cursor;

    // macOS can keep its system cursor hidden after typing even while remote
    // mouse events move it. Keep a previously separate desktop locator across
    // those heartbeats; the video has no pointer to fall back to. On a new
    // connection, use an arrow until the first visible shape arrives. The
    // protocol cannot distinguish typing from other system_hidden cases;
    // restrict this policy to identified Mac hosts and stop on any explicit
    // embedded cursor or other hiding policy.
    if (remote_platform == HostPlatform::MacOS &&
        hidden_reason_ == CursorHiddenReason::system_hidden &&
        mac_locator_allowed_) {
      return last_visible_shape_;
    }

    const bool recent_input =
        last_input_ && now - *last_input_ < kInputActivityMs;
    // Windows may keep the cursor suppressed after touch or pen input even
    // while a remote mouse is moving. Give that controller a local pointer.
    if (remote_platform == HostPlatform::Windows && recent_input &&
        !sample_unavailable_ && hidden_reason_ == CursorHiddenReason::system_suppressed)
      return RemoteCursorShape::default_cursor;
    const bool can_recover =
        now >= *stale_at_ || (!sample_unavailable_ &&
                              hidden_reason_ == CursorHiddenReason::no_pointing_device);
    if (can_recover && recent_input) {
      fallback_engaged_ = true;
    }
    // Once needed, retain the locator while idle until a good non-compatibility
    // sample arrives. Otherwise it would blink off whenever input pauses.
    return fallback_engaged_ ? last_visible_shape_ : held_shape_;
  }

 private:
  bool sample_unavailable_ = false;
  CursorHiddenReason hidden_reason_ = CursorHiddenReason::unspecified;
  bool mac_locator_allowed_ = true;
  bool fallback_engaged_ = false;
  std::optional<uint64_t> stale_at_;
  std::optional<uint64_t> last_input_;
  RemoteCursorShape held_shape_ = RemoteCursorShape::default_cursor;
  RemoteCursorShape last_visible_shape_ = RemoteCursorShape::default_cursor;
};

}  // namespace crossdesk

#endif
