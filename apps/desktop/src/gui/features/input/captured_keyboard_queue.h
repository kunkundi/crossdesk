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

#include "keyboard_state.h"

namespace crossdesk {

class CapturedKeyboardQueue {
 public:
  struct Event {
    KeyboardInput key;
    std::string text;
  };
  struct Batch {
    std::vector<Event> events;
    bool resync = false;
    PressedKeys pressed;
  };

  bool Push(const KeyboardInput& input) {
    std::lock_guard lock(mutex_);
    UpdatePressedKey(pressed_, {input.key_code, input.scan_code, input.extended,
                                input.preserve_metadata},
                     input.is_down);
    return Enqueue({input, {}});
  }

  bool PushText(std::string text) {
    std::lock_guard lock(mutex_);
    return Enqueue({{}, std::move(text)});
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
};

}  // namespace crossdesk

#endif
