/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-09
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CAPTURED_KEYBOARD_QUEUE_H_
#define _CAPTURED_KEYBOARD_QUEUE_H_

#include <cstddef>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "display_cycle_shortcut.h"
#include "keyboard_state.h"

namespace crossdesk {

class CapturedKeyboardQueue {
 public:
  struct Event {
    KeyboardInput key;
    std::string text;
    bool display_cycle_chord = false;
  };
  struct Batch {
    std::vector<Event> events;
    bool resync = false;
    PressedKeys pressed;
  };

  void Push(const KeyboardInput& input) {
    std::lock_guard lock(mutex_);
    const bool display_cycle_chord = input.key_code == DisplayCycleShortcut::kKey &&
        input.is_down && !pressed_.count({input.key_code, false}) &&
        DisplayCycleShortcut::MatchesModifiers(pressed_);
    UpdatePressedKey(pressed_, {input.key_code, input.scan_code, input.extended},
                     input.is_down);
    Enqueue({input, {}, display_cycle_chord});
  }

  void PushText(std::string text) {
    std::lock_guard lock(mutex_);
    Enqueue({{}, std::move(text)});
  }

  Batch Drain() {
    std::lock_guard lock(mutex_);
    Batch batch;
    batch.resync = resync_;
    if (resync_) batch.pressed = pressed_;
    batch.events.swap(events_);
    resync_ = false;
    return batch;
  }

  void Clear() {
    std::lock_guard lock(mutex_);
    events_.clear();
    resync_ = false;
    pressed_.clear();
  }

 private:
  void Enqueue(Event event) {
    if (resync_) return;
    if (events_.size() == kCapacity) {
      // Recover physical holds only. Replaying uncertain text would duplicate it.
      events_.clear();
      resync_ = true;
      return;
    }
    events_.push_back(std::move(event));
  }

  static constexpr size_t kCapacity = 512;
  std::mutex mutex_;
  std::vector<Event> events_;
  bool resync_ = false;
  PressedKeys pressed_;
};

}  // namespace crossdesk

#endif
