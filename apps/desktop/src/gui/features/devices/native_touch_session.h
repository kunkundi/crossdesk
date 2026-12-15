/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-30
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _NATIVE_TOUCH_SESSION_H_
#define _NATIVE_TOUCH_SESSION_H_

#include <algorithm>
#include <chrono>
#include <optional>
#include <utility>
#ifdef _WIN32
#include <condition_variable>
#include <mutex>
#include <thread>
#endif

#include "device_controller.h"
#include "features/input/input_outcome.h"

namespace crossdesk {

// The platform has one virtual touchscreen. A gesture belongs to the controller
// that started it and keeps the same physical display until all fingers lift.
class NativeTouchSession {
  using Clock = std::chrono::steady_clock;

 public:
  // The last controller keeps its tap history between strokes. Only active
  // contacts (display_ set) exclude another controller from starting a stroke.
  bool OwnedBy(const std::string& id) const { return !owner_.empty() && owner_ == id; }

  bool Cancel(MouseController* controller) {
    refresh_after_.reset();
    if (display_) {
      for (auto& point : contacts_) point.phase = TouchPhase::cancel;
      if (!controller || !controller->InjectTouch(contacts_, *display_)) return false;
      contacts_.clear();
      display_.reset();
    }
    if (controller) controller->ClearTouchTapHistory();
    owner_.clear();
    return true;
  }

  InputOutcome Apply(MouseController& controller, const std::string& id,
                     const DisplayInfo& display, const std::vector<TouchContact>& changes) {
    if (display_ && owner_ != id) return InputOutcome::ignored;
    if (display_ && !(*display_ == display) && !Cancel(&controller)) return InputOutcome::failed;
    auto frame = contacts_;
    bool changed = false;
    for (const auto& point : changes) {
      // A synthetic pen has one tip and cannot share a frame with fingers.
      if (!frame.empty() && (frame.front().pen.has_value() != point.pen.has_value() ||
                            (point.pen && frame.front().id != point.id))) return InputOutcome::ignored;
      auto found = std::find_if(frame.begin(), frame.end(),
          [&](const TouchContact& p) { return p.id == point.id; });
      if (point.phase == TouchPhase::down) {
        if (found != frame.end() || frame.size() >= kMaxTouchContacts) return InputOutcome::failed;
        frame.push_back(point);
      } else {
        if (found == frame.end()) continue;  // Late movement after a reset.
        *found = point;
      }
      changed = true;
    }
    if (!changed) return InputOutcome::ignored;
    if (owner_ != id) controller.ClearTouchTapHistory();
    owner_ = id;
    display_ = display;
    // Retain all attempted contacts until the backend confirms the frame.
    // Some platforms issue one native call per changed finger.
    contacts_ = std::move(frame);
    refresh_after_.reset();
    if (!controller.InjectTouch(contacts_, display)) return InputOutcome::failed;
    contacts_.erase(std::remove_if(contacts_.begin(), contacts_.end(), [](const auto& p) {
      return p.phase == TouchPhase::up || p.phase == TouchPhase::cancel;
    }), contacts_.end());
    for (auto& p : contacts_) p.phase = TouchPhase::stationary;
    if (contacts_.empty()) {
      display_.reset();
    } else if (!contacts_.front().pen) {
      refresh_after_ = Clock::now() + kTouchRefreshInterval;
    }
    return InputOutcome::applied;
  }

  // Windows can cancel a stationary synthetic contact when the phone stops
  // reporting moves. Only repeat frames that were successfully injected.
  std::optional<Clock::time_point> NextRefresh() const { return refresh_after_; }

  void RefreshStationaryContacts(MouseController& controller, Clock::time_point now) {
    if (!refresh_after_ || now < *refresh_after_) return;
    if (controller.InjectTouch(contacts_, *display_)) {
      refresh_after_ = now + kTouchRefreshInterval;
    } else {
      Cancel(&controller);
    }
  }

 private:
  static constexpr auto kTouchRefreshInterval = std::chrono::milliseconds(50);
  std::optional<Clock::time_point> refresh_after_;
  std::string owner_;
  std::optional<DisplayInfo> display_;
  std::vector<TouchContact> contacts_;
};

#ifdef _WIN32
// The UI can sleep or block for longer than the synthetic contact timeout.
// Serialize refreshes with real input, cancellation and controller replacement.
class WindowsTouchRefresh {
 public:
  WindowsTouchRefresh(std::mutex& mutex, NativeTouchSession& session, MouseController*& controller)
      : mutex_(mutex), session_(session), controller_(controller) {}

  // Called under mutex_ when a new finger gesture needs its first refresh.
  void Arm() {
    if (worker_.joinable()) {
      ready_.notify_one();
      return;
    }
    worker_ = std::jthread([this](std::stop_token stop) {
      std::unique_lock lock(mutex_);
      while (ready_.wait(lock, stop, [this] { return controller_ && session_.NextRefresh(); })) {
        const auto due = *session_.NextRefresh();
        ready_.wait_until(lock, stop, due, [] { return false; });
        if (stop.stop_requested()) break;
        // A move, lift or reset during the wait may have changed the deadline.
        if (controller_)
          session_.RefreshStationaryContacts(*controller_, std::chrono::steady_clock::now());
      }
    });
  }

 private:
  std::mutex& mutex_;
  NativeTouchSession& session_;
  MouseController*& controller_;
  std::condition_variable_any ready_;
  std::jthread worker_;  // Stop and join before destroying the condition variable.
};
#endif

}  // namespace crossdesk

#endif
