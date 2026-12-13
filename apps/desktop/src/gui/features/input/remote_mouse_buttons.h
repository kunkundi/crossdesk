/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-22
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _REMOTE_MOUSE_BUTTONS_H_
#define _REMOTE_MOUSE_BUTTONS_H_

#include <remote_action.h>

#include <array>
#include <mutex>
#include <string>
#include <utility>

#include "input_outcome.h"

namespace crossdesk {

// One physical button cannot belong to two controllers at once. A second
// controller's down/up must not steal or release an existing drag.
class RemoteMouseButtons {
 public:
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
                     AlreadyReleased already_released) {
    if (id.empty()) return InputOutcome::ignored;
    std::lock_guard lock(mutex_);
    if (!enabled_) return InputOutcome::ignored;
    const int index = MouseButtonIndex(flag);
    if (index < 0) return send();
    auto& owner = owners_[index];
    const bool down = !IsMouseButtonUp(flag);
    // A native release outside the transport also ends ownership. Reconcile
    // under the same lock as injection and disconnect cleanup.
    if (!owner.empty() && already_released()) owner.clear();
    if ((!owner.empty() && owner != id) || (!down && owner.empty()))
      return InputOutcome::ignored;
    // A service timeout may follow successful injection. Retain an attempted
    // down until an up or explicit cleanup is confirmed, including exceptions.
    if (down) owner = id;
    const auto outcome = send();
    if (!down && outcome == InputOutcome::applied) owner.clear();
    return outcome;
  }

  template <typename Release>
  bool ReleaseController(const std::string& id, Release release,
                         unsigned requested_mask = kAllMouseButtons) {
    if (id.empty()) return true;
    std::lock_guard lock(mutex_);
    unsigned mask = 0;
    for (size_t i = 0; i < owners_.size(); ++i)
      if (owners_[i] == id && (requested_mask & (1u << i))) mask |= 1u << i;
    return ReleaseLocked(mask, release);
  }

  template <typename Release>
  bool ReleaseAll(Release release) {
    std::lock_guard lock(mutex_);
    // Also clear any backend state retained after a desktop/route transition.
    return ReleaseLocked(kAllMouseButtons, release);
  }

 private:
  template <typename Release>
  bool ReleaseLocked(unsigned mask, Release release) {
    if (!mask) return true;
    // The sink returns the subset confirmed released, so one failed button
    // does not retain ownership of other successfully released buttons.
    const unsigned released = release(mask) & mask;
    for (size_t i = 0; i < owners_.size(); ++i)
      if (released & (1u << i)) owners_[i].clear();
    return released == mask;
  }

  std::mutex mutex_;
  bool enabled_ = true;
  std::array<std::string, kMouseButtonCount> owners_;
};

}  // namespace crossdesk

#endif
