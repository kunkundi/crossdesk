/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-23
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _MOBILE_FOCUS_TAP_H_
#define _MOBILE_FOCUS_TAP_H_

#include <remote_action.h>

#include <chrono>
#include <cmath>

namespace crossdesk::mobile_controller {

// The UI supplies a request ID only for releases it is willing to handle.
// Mouse, virtual buttons and native single-contact taps use the same filter.
class MobileFocusTap {
 public:
  void Observe(RemoteAction& action, uint32_t request) {
    if (action.type == ControlType::mouse) {
      const auto& m = action.m;
      if (m.relative || m.flag > MouseFlag::left_up) { Reset(); return; }
      Update(action, -1, m.x, m.y, m.flag == MouseFlag::left_down,
             m.flag == MouseFlag::left_up, request);
      return;
    }
    if (action.type != ControlType::touch_frame || action.contacts.empty()) { Reset(); return; }
    for (const auto& p : action.contacts) {
      if (p.phase == TouchPhase::cancel || p.id < 0 || p.id > 31) { Reset(); return; }
      const uint32_t bit = 1u << p.id;
      if (p.phase == TouchPhase::down) contacts_ |= bit;
      if (action.contacts.size() != 1 || contacts_ != bit || (p.pen && p.pen->flags))
        tracking_ = false;
      else
        Update(action, p.id, p.x, p.y, p.phase == TouchPhase::down,
               p.phase == TouchPhase::up, request);
      if (p.phase == TouchPhase::up) contacts_ &= ~bit;
    }
  }

  void Reset() { tracking_ = false; contacts_ = 0; }

 private:
  using Clock = std::chrono::steady_clock;
  void Update(RemoteAction& action, int id, float x, float y, bool down, bool up, uint32_t request) {
    if (down) {
      tracking_ = true;
      id_ = id;
      x_ = x;
      y_ = y;
      start_ = Clock::now();
    } else if (tracking_) {
      if (id != id_ || std::abs(x - x_) > .012f || std::abs(y - y_) > .012f)
        tracking_ = false;
      if (up) {
        if (tracking_ && Clock::now() - start_ < std::chrono::milliseconds(500))
          action.focus_request = request;
        tracking_ = false;
      }
    }
  }

  Clock::time_point start_{};
  bool tracking_ = false;
  uint32_t contacts_ = 0;
  int id_ = 0;
  float x_ = 0, y_ = 0;
};

}  // namespace crossdesk::mobile_controller

#endif
