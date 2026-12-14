/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-09
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CAPTURED_KEYBOARD_QUEUE_H_
#define _CAPTURED_KEYBOARD_QUEUE_H_

#include <cstddef>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "keyboard_state.h"

namespace crossdesk {

#ifdef __APPLE__
// A local key and a relayed key can hold the same modifier. Keep the two
// sources separate even when a capture overflow discards their events.
class MacModifierHolds {
 public:
  bool Update(int code, bool down, bool relayed) {
    const unsigned source = relayed ? kRelay : kLocal;
    auto& held = sources_[code];
    const bool was_down = held != 0;
    if (down) held |= source;
    else held &= ~source;
    const bool is_down = held != 0;
    if (!is_down) sources_.erase(code);
    return was_down != is_down;
  }

  bool Local(int code) const {
    const auto it = sources_.find(code);
    return it != sources_.end() && (it->second & kLocal);
  }

 private:
  static constexpr unsigned kLocal = 1;
  static constexpr unsigned kRelay = 2;
  std::map<int, unsigned> sources_;
};
#endif

class CapturedKeyboardQueue {
 public:
  struct Event {
    KeyboardInput key;
    std::string text;
    std::string relay_target{};
#ifdef __APPLE__
    MacSystemKey system_key = MacSystemKey::None;
#endif
  };
  struct Batch {
    std::vector<Event> events;
    bool resync = false;
    PressedKeys pressed;
#ifdef __APPLE__
    MacModifierHolds modifiers;
#endif
  };

  bool Push(const KeyboardInput& input) {
    std::lock_guard lock(mutex_);
#ifdef __APPLE__
    if (IsKeyboardModifier(input.key_code) &&
        !modifiers_.Update(input.key_code, input.is_down, input.preserve_metadata))
      return Enqueue({input, {}});
#endif
    UpdatePressedKey(pressed_, {input.key_code, input.scan_code, input.extended,
                                input.preserve_metadata}, input.is_down);
    return Enqueue({input, {}});
  }

  bool PushText(std::string text, std::string relay_target = {}) {
    std::lock_guard lock(mutex_);
    return Enqueue({{}, std::move(text), std::move(relay_target)});
  }

#ifdef __APPLE__
  bool PushSystemKey(MacSystemKey key) {
    std::lock_guard lock(mutex_);
    return Enqueue({{}, {}, {}, key});
  }
#endif

  Batch Drain() {
    std::lock_guard lock(mutex_);
    Batch batch;
    batch.resync = resync_;
    if (resync_) {
      batch.pressed = pressed_;
#ifdef __APPLE__
      batch.modifiers = modifiers_;
#endif
    }
    batch.events.swap(events_);
    resync_ = false;
    return batch;
  }

  void Clear() {
    std::lock_guard lock(mutex_);
    events_.clear();
    resync_ = false;
    pressed_.clear();
#ifdef __APPLE__
    modifiers_ = {};
#endif
  }

 private:
  bool Enqueue(Event event) {
    if (resync_) return false;
    if (events_.size() == kCapacity) {
      // Recover physical holds only. Replaying uncertain text would duplicate it.
      events_.clear();
      resync_ = true;
      return false;
    }
    events_.push_back(std::move(event));
    return events_.size() == 1;
  }

  static constexpr size_t kCapacity = 512;
  std::mutex mutex_;
  std::vector<Event> events_;
  bool resync_ = false;
  PressedKeys pressed_;
#ifdef __APPLE__
  MacModifierHolds modifiers_;
#endif
};

}  // namespace crossdesk

#endif
