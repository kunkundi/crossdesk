/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-30
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _NATIVE_TOUCH_SESSION_H_
#define _NATIVE_TOUCH_SESSION_H_

#include <algorithm>
#include <optional>
#include <utility>

#include "device_controller.h"
#include "features/input/input_outcome.h"

namespace crossdesk {

// The platform has one virtual touchscreen. A gesture belongs to the controller
// that started it and keeps the same physical display until all fingers lift.
class NativeTouchSession {
 public:
  bool OwnedBy(const std::string& id) const { return display_ && owner_ == id; }

  bool Cancel(MouseController* controller) {
    if (!display_) return true;
    for (auto& point : contacts_) point.phase = TouchPhase::cancel;
    if (!controller || !controller->InjectTouch(contacts_, *display_)) return false;
    contacts_.clear();
    display_.reset();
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
    owner_ = id;
    display_ = display;
    // Retain all attempted contacts until the backend confirms the frame.
    // Some platforms issue one native call per changed finger.
    contacts_ = std::move(frame);
    if (!controller.InjectTouch(contacts_, display)) return InputOutcome::failed;
    contacts_.erase(std::remove_if(contacts_.begin(), contacts_.end(), [](const auto& p) {
      return p.phase == TouchPhase::up || p.phase == TouchPhase::cancel;
    }), contacts_.end());
    for (auto& p : contacts_) p.phase = TouchPhase::stationary;
    if (contacts_.empty()) { owner_.clear(); display_.reset(); }
    return InputOutcome::applied;
  }

 private:
  std::string owner_;
  std::optional<DisplayInfo> display_;
  std::vector<TouchContact> contacts_;
};

}  // namespace crossdesk

#endif
