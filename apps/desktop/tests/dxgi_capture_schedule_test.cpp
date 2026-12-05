#include <chrono>
#include <iostream>

#include "dxgi_capture_schedule.h"

namespace {

bool Expect(bool condition, const char* message) {
  if (condition) return true;
  std::cerr << "FAIL: " << message << '\n';
  return false;
}

}  // namespace

int main() {
  using Clock = crossdesk::DxgiAcquireTimeoutInput::Clock;
  using crossdesk::ComputeDxgiAcquireTimeoutMs;
  using crossdesk::ComputeDxgiPacePlan;
  using crossdesk::DxgiAcquireOutcome;
  using crossdesk::DxgiAcquireTimeoutInput;
  using crossdesk::DxgiPaceMode;
  using crossdesk::kDxgiMaxAcquireTimeoutMs;
  using crossdesk::kDxgiPendingReadbackRetryMs;

  bool ok = true;

  // 1. Idle / initial / error states skip pre-acquire pacing for instant wake.
  for (auto outcome : {DxgiAcquireOutcome::kNone, DxgiAcquireOutcome::kTimeout,
                       DxgiAcquireOutcome::kError}) {
    const auto plan = ComputeDxgiPacePlan(outcome, 60, 60);
    ok &= Expect(plan.mode == DxgiPaceMode::kNone &&
                     plan.min_interval == std::chrono::nanoseconds::zero(),
                 "idle/initial/error outcome must not pace before acquire");
  }

  // 2. Native-refresh streaming (60Hz@60fps, 59Hz@60fps, 144Hz@144fps) uses
  //    85% min-interval guard so blocking AcquireNextFrame phase-locks to VSync.
  {
    const auto plan_60 =
        ComputeDxgiPacePlan(DxgiAcquireOutcome::kPresented, 60, 60);
    ok &= Expect(plan_60.mode == DxgiPaceMode::kMinInterval,
                 "60Hz@60fps should use min-interval VSync phase-lock");
    ok &= Expect(plan_60.min_interval >= std::chrono::milliseconds(14) &&
                     plan_60.min_interval < std::chrono::milliseconds(15),
                 "60Hz@60fps min-interval guard should be ~14.16ms (85%)");

    const auto plan_59 =
        ComputeDxgiPacePlan(DxgiAcquireOutcome::kPresented, 60, 59);
    ok &= Expect(plan_59.mode == DxgiPaceMode::kMinInterval,
                 "59Hz@60fps should use min-interval VSync phase-lock");

    const auto plan_144 =
        ComputeDxgiPacePlan(DxgiAcquireOutcome::kPresented, 144, 144);
    ok &= Expect(plan_144.mode == DxgiPaceMode::kMinInterval &&
                     plan_144.min_interval >= std::chrono::microseconds(5800) &&
                     plan_144.min_interval <= std::chrono::microseconds(6000),
                 "144Hz@144fps min-interval guard should be ~5.9ms");
  }

  // 3. High-refresh display capped to lower fps (144Hz@60fps) or unknown
  //    refresh rate (0Hz) must retain full frame pacing so DXGI coalesces
  //    intermediate updates without dropping final scroll presents.
  {
    const auto plan_144_to_60 =
        ComputeDxgiPacePlan(DxgiAcquireOutcome::kPresented, 60, 144);
    ok &= Expect(plan_144_to_60.mode == DxgiPaceMode::kFullFrame,
                 "144Hz@60fps must keep full frame pacing");

    const auto plan_60_to_30 =
        ComputeDxgiPacePlan(DxgiAcquireOutcome::kPresented, 30, 60);
    ok &= Expect(plan_60_to_30.mode == DxgiPaceMode::kFullFrame,
                 "60Hz@30fps must keep full frame pacing");

    const auto plan_unknown =
        ComputeDxgiPacePlan(DxgiAcquireOutcome::kPresented, 60, 0);
    ok &= Expect(plan_unknown.mode == DxgiPaceMode::kFullFrame,
                 "unknown refresh rate must fall back to full frame pacing");
  }

  // 4. Cursor-only updates apply a short anti-spin floor (<= 4ms).
  {
    const auto plan_cursor_60 =
        ComputeDxgiPacePlan(DxgiAcquireOutcome::kCursorOnly, 60, 60);
    ok &= Expect(plan_cursor_60.mode == DxgiPaceMode::kMinInterval &&
                     plan_cursor_60.min_interval == std::chrono::milliseconds(4),
                 "60fps cursor-only update should use 4ms anti-spin floor");

    const auto plan_cursor_240 =
        ComputeDxgiPacePlan(DxgiAcquireOutcome::kCursorOnly, 240, 240);
    ok &= Expect(plan_cursor_240.mode == DxgiPaceMode::kMinInterval &&
                     plan_cursor_240.min_interval < std::chrono::milliseconds(4),
                 "240fps cursor-only floor should not exceed half frame period");
  }

  // 5. Invalid/non-positive fps clamps safely to default 30fps without dividing by 0.
  {
    const auto plan_zero =
        ComputeDxgiPacePlan(DxgiAcquireOutcome::kPresented, 0, 60);
    ok &= Expect(plan_zero.mode == DxgiPaceMode::kFullFrame,
                 "non-positive fps should clamp safely");
  }

  // 6. Acquire timeout bounds: global 16ms cap, topology deadline, refresh
  //    deadlines, and pending readback handling.
  const auto base = Clock::time_point{std::chrono::seconds(100)};
  {
    DxgiAcquireTimeoutInput in{};
    in.last_outcome = DxgiAcquireOutcome::kTimeout;
    in.now = base;
    in.next_topology_check = base + std::chrono::milliseconds(500);
    in.cached_frame_valid = true;
    in.last_delivery = base;
    ok &= Expect(ComputeDxgiAcquireTimeoutMs(in) == kDxgiMaxAcquireTimeoutMs,
                 "idle acquire timeout should cap at 16ms");
  }
  {
    DxgiAcquireTimeoutInput in{};
    in.last_outcome = DxgiAcquireOutcome::kTimeout;
    in.now = base;
    in.next_topology_check = base + std::chrono::milliseconds(5);
    ok &= Expect(ComputeDxgiAcquireTimeoutMs(in) == 5,
                 "acquire timeout should respect sooner topology check");
  }
  {
    DxgiAcquireTimeoutInput in{};
    in.last_outcome = DxgiAcquireOutcome::kTimeout;
    in.now = base + std::chrono::milliseconds(60);
    in.next_topology_check = base + std::chrono::milliseconds(500);
    in.cached_frame_valid = true;
    in.final_refresh_pending = true;
    in.last_delivery = base;
    in.final_refresh_delay = std::chrono::milliseconds(67);
    ok &= Expect(ComputeDxgiAcquireTimeoutMs(in) == 7,
                 "acquire timeout should respect final refresh deadline");
  }
  {
    DxgiAcquireTimeoutInput in{};
    in.last_outcome = DxgiAcquireOutcome::kTimeout;
    in.now = base + std::chrono::milliseconds(1005);
    in.next_topology_check = base + std::chrono::milliseconds(1500);
    in.cached_frame_valid = true;
    in.final_refresh_pending = false;
    in.last_delivery = base;
    in.idle_refresh_interval = std::chrono::milliseconds(1000);
    ok &= Expect(ComputeDxgiAcquireTimeoutMs(in) == 1,
                 "overdue refresh deadline must stay >= 1ms to avoid spinning");
  }
  {
    DxgiAcquireTimeoutInput in{};
    in.last_outcome = DxgiAcquireOutcome::kPresented;
    in.has_pending_readback = true;
    in.now = base;
    ok &= Expect(ComputeDxgiAcquireTimeoutMs(in) == 0,
                 "pending readback after paced present should drain immediately");
  }
  {
    DxgiAcquireTimeoutInput in{};
    in.last_outcome = DxgiAcquireOutcome::kTimeout;
    in.has_pending_readback = true;
    in.now = base;
    ok &= Expect(ComputeDxgiAcquireTimeoutMs(in) == kDxgiPendingReadbackRetryMs,
                 "pending readback retry after timeout should back off briefly");
  }

  return ok ? 0 : 1;
}
