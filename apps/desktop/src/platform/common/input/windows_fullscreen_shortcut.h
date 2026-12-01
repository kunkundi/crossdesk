#ifndef CROSSDESK_WINDOWS_FULLSCREEN_SHORTCUT_H_
#define CROSSDESK_WINDOWS_FULLSCREEN_SHORTCUT_H_

#include <algorithm>
#include <vector>

#include "keyboard_state.h"

namespace crossdesk {

// Hold Ctrl/Alt until the next key or pointer action establishes whether
// their presses belong to the remote session or the local fullscreen chord.
class WindowsFullscreenShortcut {
 public:
  bool InProgress() const { return f_down_ || !modifiers_.empty(); }

  bool IsModifierHeld(int code) const {
    return std::any_of(modifiers_.begin(), modifiers_.end(),
                       [code](const auto& key) { return key.press.key_code == code; });
  }

  template <class Emit>
  void Flush(Emit emit) {
    for (auto& modifier : modifiers_) {
      if (modifier.state == State::Forwarded) continue;
      emit(modifier.press);
      modifier.state = State::Forwarded;
    }
  }

  // Return true if this edge was deferred or consumed. The caller owns
  // forwarding every other edge, including the release of a forwarded key.
  template <class Emit, class Request>
  bool Handle(KeyboardInput key, bool exact_modifiers, Emit emit, Request request) {
    if (key.key_code == 'F') {
      const bool first_press = key.is_down && !f_down_;
      f_down_ = key.is_down;
      if (f_consumed_) {
        if (!key.is_down) f_consumed_ = false;
        return true;
      }
      if (first_press && exact_modifiers && request()) {
        for (auto& modifier : modifiers_)
          if (modifier.state == State::Pending) modifier.state = State::Consumed;
        f_consumed_ = true;
        return true;
      }
    }
    const int code = key.key_code;
    // Windows VK_CONTROL / VK_MENU and their side-specific variants.
    if (code == 0x11 || code == 0x12 || (code >= 0xA2 && code <= 0xA5)) {
      auto it = std::find_if(modifiers_.begin(), modifiers_.end(),
                             [code](const auto& item) { return item.press.key_code == code; });
      if (key.is_down) {
        if (it != modifiers_.end()) return it->state != State::Forwarded;
        modifiers_.push_back({key, State::Pending});
        return true;
      }
      if (it != modifiers_.end() && it->state == State::Consumed) {
        modifiers_.erase(it);
        return true;
      }
      // A standalone modifier tap still reaches the remote with both edges.
      for (auto& modifier : modifiers_) {
        if (modifier.state == State::Pending) {
          emit(modifier.press);
          modifier.state = State::Forwarded;
        }
      }
      if (it != modifiers_.end()) modifiers_.erase(it);
      return false;
    }
    Flush(emit);
    return false;
  }

  void Reset() {
    modifiers_.clear();
    f_down_ = f_consumed_ = false;
  }

  void LeaveWindow(int code, bool down) {
    modifiers_.clear();
    // Keep swallowing repeats of a locally owned F if focus comes back
    // before its up. A release seen in the background ends that ownership.
    if (code == 'F') {
      f_down_ = down;
      if (!down) f_consumed_ = false;
    }
  }

 private:
  enum class State { Pending, Consumed, Forwarded };
  struct Modifier {
    KeyboardInput press;
    State state;
  };
  std::vector<Modifier> modifiers_;
  bool f_down_ = false;
  bool f_consumed_ = false;
};

}  // namespace crossdesk

#endif
