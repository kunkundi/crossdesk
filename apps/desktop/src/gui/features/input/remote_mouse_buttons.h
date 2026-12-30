/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-22
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _REMOTE_MOUSE_BUTTONS_H_
#define _REMOTE_MOUSE_BUTTONS_H_

#include <remote_action.h>

#include <algorithm>
#include <array>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <utility>

#include "input_outcome.h"

namespace crossdesk {

// One physical button cannot belong to two controllers at once. A second
// controller's down/up must not steal or release an existing drag.
class RemoteMouseButtons {
 public:
  explicit RemoteMouseButtons(std::function<bool(const std::string&)> cancel_drag = {})
      : cancel_drag_(std::move(cancel_drag)) {}

  // A display change and the controller's ordered Escape can race. Serialize
  // both with the mouse edges and cancel only the still-owned press once.
  bool CancelDrag(const std::string& id) {
    std::lock_guard lock(mutex_);
    if (id.empty() || owners_[kLeft] != id) return true;
    return CancelDragLocked();
  }

  // A revoked input session has no buttons left to release. Serialize the
  // reset with Apply so a down during reauthorization cannot claim a button.
  void SetEnabled(bool enabled) {
    std::lock_guard lock(mutex_);
    enabled_ = enabled;
    if (!enabled) owners_ = {};
  }

  template <typename Send>
  InputOutcome Apply(const std::string& id, MouseFlag flag, Send send) {
    return Apply(id, flag, std::move(send), [] { return false; });
  }

  template <typename Send, typename AlreadyReleased>
  InputOutcome Apply(const std::string& id, MouseFlag flag, Send send,
                     AlreadyReleased already_released, int display = -1,
                     const std::function<unsigned(unsigned)>& release_cancelled = {}) {
    if (id.empty()) return InputOutcome::ignored;
    std::lock_guard lock(mutex_);
    if (!enabled_) return InputOutcome::ignored;
    const int index = MouseButtonIndex(flag);
    if (index < 0) {
      // Only a left drag can leave the display that received its press.
      if (display >= 0 && flag == MouseFlag::move && owners_[kLeft] == id) {
        drag_display_ = display;
        ObserveDragTarget(display);
      }
      return send();
    }
    auto& owner = owners_[index];
    const bool down = !IsMouseButtonUp(flag);
    // A native release outside the transport also ends ownership. Reconcile
    // under the same lock as injection and disconnect cleanup.
    if (!owner.empty() && already_released()) owner.clear();
    if ((!owner.empty() && owner != id) || (!down && owner.empty()))
      return InputOutcome::ignored;
    // A service timeout may follow successful injection. Retain an attempted
    // down until an up or explicit cleanup is confirmed, including exceptions.
    if (down) {
      owner = id;
      pressed_displays_[index] = display;
      if (flag == left_down) {
        drag_display_ = display;
        drag_ = Drag::Local;
      }
    } else if (flag == left_up) {
      // A coalesced or rejected endpoint can make the up our first sight
      // of the destination. A failed up still needs cross-display cleanup.
      ObserveDragTarget(display);
      // A cancelled up must not move the cursor onto a replacement output.
      // Use the same position-free release and retry path as disconnects.
      if (release_cancelled && (drag_ == Drag::Cancelling || drag_ == Drag::Cancelled))
        return ReleaseLocked(1u << kLeft, release_cancelled) ? InputOutcome::applied
                                                            : InputOutcome::failed;
      if (drag_ == Drag::Cancelling && !CancelDragLocked()) return InputOutcome::failed;
    }
    const auto outcome = send();
    if (!down && outcome == InputOutcome::applied) owner.clear();
    return outcome;
  }

  template <typename Release>
  bool ReleaseController(const std::string& id, Release release,
                         unsigned requested_mask = kAllMouseButtons,
                         std::span<const int> retired = {}, int stale_target = -1) {
    if (id.empty()) return true;
    std::lock_guard lock(mutex_);
    unsigned mask = 0;
    const auto removed = [&](int slot) {
      return std::find(retired.begin(), retired.end(), slot) != retired.end();
    };
    for (size_t i = 0; i < owners_.size(); ++i) {
      if (owners_[i] != id || !(requested_mask & (1u << i))) continue;
      if (retired.empty() || removed(pressed_displays_[i]) ||
          (i == kLeft && removed(drag_display_)))
        mask |= 1u << i;
    }
    // The destination move may have been rejected before reaching Apply.
    if (mask & (1u << kLeft)) ObserveDragTarget(stale_target);
    return ReleaseLocked(mask, release);
  }

  template <typename Release>
  bool ReleaseAll(Release release) {
    std::lock_guard lock(mutex_);
    // Also clear any backend state retained after a desktop/route transition.
    return ReleaseLocked(kAllMouseButtons, release);
  }

 private:
  static constexpr int kLeft = MouseButtonIndex(left_down);
  enum class Drag { Local, Crossed, Cancelling, Cancelled };

  void ObserveDragTarget(int display) {
    if (drag_ == Drag::Local && display >= 0 && pressed_displays_[kLeft] >= 0 &&
        display != pressed_displays_[kLeft]) drag_ = Drag::Crossed;
  }

  bool CancelDragLocked() {
    if (!cancel_drag_ || drag_ == Drag::Cancelled || owners_[kLeft].empty()) return true;
    drag_ = Drag::Cancelling;
    if (!cancel_drag_(owners_[kLeft])) return false;
    drag_ = Drag::Cancelled;
    return true;
  }

  template <typename Release>
  bool ReleaseLocked(unsigned mask, const Release& release) {
    if (!mask) return true;
    unsigned pending = mask;
    if ((mask & (1u << kLeft)) && drag_ != Drag::Local && !CancelDragLocked())
      pending &= ~(1u << kLeft);
    if (!pending) return false;
    // The sink returns the subset confirmed released, so one failed button
    // does not retain ownership of other successfully released buttons.
    const unsigned released = release(pending) & pending;
    for (size_t i = 0; i < owners_.size(); ++i)
      if (released & (1u << i)) owners_[i].clear();
    return released == mask;
  }

  std::mutex mutex_;
  bool enabled_ = true;
  std::array<std::string, kMouseButtonCount> owners_;
  std::array<int, kMouseButtonCount> pressed_displays_{};
  int drag_display_ = -1;
  Drag drag_ = Drag::Local;
  std::function<bool(const std::string&)> cancel_drag_;
};

}  // namespace crossdesk

#endif
