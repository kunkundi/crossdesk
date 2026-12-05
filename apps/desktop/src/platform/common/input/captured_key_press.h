/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-05
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CAPTURED_KEY_PRESS_H_
#define _CAPTURED_KEY_PRESS_H_

#include <limits>
#include <type_traits>
#include <utility>

#include "keyboard_state.h"

namespace crossdesk {

// Keep one record per native key (and per source device when available).
// Both event streams must use the same unsigned clock or dispatch sequence.
template <typename Timestamp>
struct CapturedKeyPress {
  static_assert(std::is_unsigned_v<Timestamp>);
  KeyboardKey key{};
  Timestamp last_down{};

  static bool IsLater(Timestamp observation, Timestamp previous) {
    const Timestamp elapsed = observation - previous;
    return elapsed != 0 && elapsed <= (std::numeric_limits<Timestamp>::max)() / 2;
  }

  // A delayed or same-tick release cannot disambiguate a newer hold.
  bool ConfirmsRelease(Timestamp observation) const {
    return key.key_code && IsLater(observation, last_down);
  }

  KeyboardKey TakeRelease(Timestamp observation) {
    if (!ConfirmsRelease(observation)) return {};
    return std::exchange(key, {});
  }
};

}  // namespace crossdesk

#endif
