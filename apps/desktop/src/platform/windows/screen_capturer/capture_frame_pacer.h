/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-28
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CAPTURE_FRAME_PACER_H_
#define _CAPTURE_FRAME_PACER_H_

#include <Windows.h>

#include <algorithm>
#include <chrono>
#include <thread>

namespace crossdesk {

// Sleep's system-tick rounding can turn a 33ms frame into a 47ms frame.
// Request precise waits only on this capture thread, without changing the
// machine's timer resolution. Older Windows versions use a regular timer.
class CaptureFramePacer {
 public:
  using Clock = std::chrono::steady_clock;
  CaptureFramePacer() {
    constexpr DWORD kHighResolution = 0x00000002;
    timer_ = CreateWaitableTimerExW(nullptr, nullptr, kHighResolution,
                                   TIMER_MODIFY_STATE | SYNCHRONIZE);
    if (!timer_) timer_ = CreateWaitableTimerW(nullptr, FALSE, nullptr);
  }
  ~CaptureFramePacer() {
    if (timer_) CloseHandle(timer_);
  }
  CaptureFramePacer(const CaptureFramePacer&) = delete;
  CaptureFramePacer& operator=(const CaptureFramePacer&) = delete;

  void Reset() { deadline_ = Clock::time_point{}; }

  void WaitUntil(Clock::time_point target) {
    deadline_ = Clock::time_point{};
    SleepUntil(target);
  }

  void Wait(Clock::time_point frame_started, int fps) {
    const auto now = Clock::now();
    // Keep fractional frame periods and compensate for small scheduler delays.
    // After a slow frame, resume now instead of issuing a burst of old frames.
    const auto interval = std::chrono::nanoseconds(
        1000000000LL / (std::clamp)(fps > 0 ? fps : 30, 1, 1000));
    if (deadline_ == Clock::time_point{} || frame_started >= deadline_ + interval)
      deadline_ = frame_started;
    deadline_ += interval;
    if (deadline_ <= now) {
      deadline_ = now;
      return;
    }
    SleepUntil(deadline_);
  }

 private:
  void SleepUntil(Clock::time_point target) {
    const auto now = Clock::now();
    if (target <= now) return;
    LARGE_INTEGER due{};
    const auto ticks = std::chrono::duration_cast<std::chrono::nanoseconds>(
                           target - now).count() / 100;
    due.QuadPart = -(ticks > 0 ? ticks : 1);
    if (timer_ && SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE) &&
        WaitForSingleObject(timer_, INFINITE) == WAIT_OBJECT_0) return;
    std::this_thread::sleep_until(target);
  }
  HANDLE timer_ = nullptr;
  Clock::time_point deadline_{};
};

}  // namespace crossdesk

#endif
