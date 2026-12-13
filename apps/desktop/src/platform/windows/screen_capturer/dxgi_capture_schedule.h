/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-05
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DXGI_CAPTURE_SCHEDULE_H_
#define _DXGI_CAPTURE_SCHEDULE_H_

#include <algorithm>
#include <chrono>
#include <cstdint>

namespace crossdesk {

enum class DxgiAcquireOutcome {
  kNone,         // Initial iteration, after pause, or after duplication rebuild.
  kPresented,    // Desktop present acquired.
  kTimeout,      // DXGI_ERROR_WAIT_TIMEOUT (desktop unchanged).
  kCursorFrame,  // Cached pixels published for a cursor change.
  kCursorOnly,   // Pointer-only update that did not publish a new frame.
  kError,        // Acquire failure or backend recovery.
};

enum class DxgiPaceMode {
  kNone,         // Enter AcquireNextFrame immediately (event-driven wake).
  kMinInterval,  // Wait until last_sample + min_interval, then block in acquire.
  kFullFrame,    // Rate-limit via full CaptureFramePacer::Wait(last_sample, fps).
};

struct DxgiPacePlan {
  DxgiPaceMode mode = DxgiPaceMode::kNone;
  std::chrono::nanoseconds min_interval{0};
};

struct DxgiAcquireTimeoutInput {
  using Clock = std::chrono::steady_clock;

  DxgiAcquireOutcome last_outcome = DxgiAcquireOutcome::kNone;
  bool has_pending_readback = false;
  bool cached_frame_valid = false;
  bool final_refresh_pending = false;

  Clock::time_point now{};
  Clock::time_point next_topology_check{};
  Clock::time_point last_delivery{};
  std::chrono::milliseconds final_refresh_delay{67};
  std::chrono::milliseconds idle_refresh_interval{1000};
};

namespace detail {

inline uint32_t CeilDurationToMs(std::chrono::nanoseconds remaining) {
  if (remaining <= std::chrono::nanoseconds::zero()) return 0;
  const int64_t ms = (remaining.count() + 999999LL) / 1000000LL;
  return static_cast<uint32_t>((std::min)(ms, int64_t{UINT32_MAX}));
}

}  // namespace detail

// Check control requests, software cursor changes and demand between waits.
inline constexpr uint32_t kDxgiMaxAcquireTimeoutMs = 16;
inline constexpr uint32_t kDxgiPendingReadbackRetryMs = 2;

inline DxgiPacePlan ComputeDxgiPacePlan(DxgiAcquireOutcome last_outcome,
                                        int target_fps,
                                        int display_refresh_hz) {
  const int clamped_fps = (std::clamp)(target_fps > 0 ? target_fps : 30, 1, 1000);
  const auto frame_interval =
      std::chrono::nanoseconds(1000000000LL / clamped_fps);

  switch (last_outcome) {
    case DxgiAcquireOutcome::kNone:
    case DxgiAcquireOutcome::kTimeout:
    case DxgiAcquireOutcome::kError:
      return {DxgiPaceMode::kNone, std::chrono::nanoseconds::zero()};

    case DxgiAcquireOutcome::kCursorFrame:
      // Pointer updates can arrive more frequently than display presents.
      return {DxgiPaceMode::kFullFrame, frame_interval};

    case DxgiAcquireOutcome::kCursorOnly: {
      // Avoid spinning on high-polling-rate mice while keeping subsequent
      // desktop-change wakeups low-latency.
      const auto cursor_floor = (std::min)(
          frame_interval / 2,
          std::chrono::duration_cast<std::chrono::nanoseconds>(
              std::chrono::milliseconds(4)));
      return {DxgiPaceMode::kMinInterval, cursor_floor};
    }

    case DxgiAcquireOutcome::kPresented:
      // When streaming at or above the output's native refresh rate (e.g.
      // 60 Hz @ 60 fps or 144 Hz @ 144 fps), let DWM VSync pace frames via
      // blocking AcquireNextFrame while keeping an 85% min-interval guard
      // against misbehaving virtual display drivers.
      if (display_refresh_hz > 0 && clamped_fps >= display_refresh_hz) {
        return {DxgiPaceMode::kMinInterval, frame_interval * 85 / 100};
      }
      // On higher-refresh displays capped to a lower stream fps (e.g.
      // 144 Hz @ 60 fps) or unknown refresh rates, wait a full frame interval
      // so DXGI coalesces intermediate updates and never drops a final scroll
      // present.
      return {DxgiPaceMode::kFullFrame, frame_interval};
  }
  return {DxgiPaceMode::kNone, std::chrono::nanoseconds::zero()};
}

inline uint32_t ComputeDxgiAcquireTimeoutMs(const DxgiAcquireTimeoutInput& in) {
  // A cursor redraw has already waited a full period. Poll its current state
  // now, then resume blocking if neither the desktop nor the cursor changed.
  if (in.last_outcome == DxgiAcquireOutcome::kCursorFrame) return 0;

  if (in.has_pending_readback) {
    if (in.last_outcome == DxgiAcquireOutcome::kPresented) {
      // Pacing already ran before this acquire; drain the queued readback now.
      return 0;
    }
    // Previous drain hit DXGI_ERROR_WAS_STILL_DRAWING; retry briefly without
    // spinning the capture thread.
    return kDxgiPendingReadbackRetryMs;
  }

  uint32_t timeout_ms = kDxgiMaxAcquireTimeoutMs;

  if (in.next_topology_check != DxgiAcquireTimeoutInput::Clock::time_point{}) {
    if (in.next_topology_check <= in.now) {
      timeout_ms = (std::min)(timeout_ms, uint32_t{1});
    } else {
      timeout_ms = (std::min)(
          timeout_ms,
          detail::CeilDurationToMs(in.next_topology_check - in.now));
    }
  }

  if (in.cached_frame_valid &&
      in.last_delivery != DxgiAcquireTimeoutInput::Clock::time_point{}) {
    const auto refresh_interval =
        in.final_refresh_pending ? in.final_refresh_delay
                                 : in.idle_refresh_interval;
    const auto next_refresh = in.last_delivery + refresh_interval;
    if (next_refresh <= in.now) {
      // Bound to at least 1 ms so a transient ConvertFrame failure cannot spin.
      timeout_ms = (std::min)(timeout_ms, uint32_t{1});
    } else {
      timeout_ms =
          (std::min)(timeout_ms, detail::CeilDurationToMs(next_refresh - in.now));
    }
  }

  return (std::max)(timeout_ms, uint32_t{1});
}

}  // namespace crossdesk

#endif
