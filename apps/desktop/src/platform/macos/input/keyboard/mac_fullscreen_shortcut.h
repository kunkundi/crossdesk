#pragma once

#include <Carbon/Carbon.h>

namespace crossdesk {

class MacFullscreenShortcut {
 public:
  bool InProgress() const { return consumed_; }

  template <typename Request>
  bool Handle(CGKeyCode key, CGEventRef event, bool down, const Request& request) {
    if (key != kVK_ANSI_F || !event) return false;
    const bool repeat =
        CGEventGetIntegerValueField(event, kCGKeyboardEventAutorepeat);
    if (consumed_ && (!down || repeat)) {
      if (!down) consumed_ = false;
      return true;
    }
    // A fresh key-down also clears a release lost when the window lost focus.
    constexpr CGEventFlags modifiers =
        kCGEventFlagMaskSecondaryFn | kCGEventFlagMaskShift |
        kCGEventFlagMaskControl | kCGEventFlagMaskAlternate | kCGEventFlagMaskCommand;
    const bool globe_only =
        (CGEventGetFlags(event) & modifiers) == kCGEventFlagMaskSecondaryFn;
    consumed_ = down && !repeat && globe_only && request();
    return consumed_;
  }

 private:
  bool consumed_ = false;
};

}  // namespace crossdesk
