/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-02
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _MAC_FULLSCREEN_SHORTCUT_H_
#define _MAC_FULLSCREEN_SHORTCUT_H_

#include <Carbon/Carbon.h>
#include <optional>

namespace crossdesk {

class MacFullscreenShortcut {
 public:
  bool InProgress() const { return owned_key_.has_value(); }

  template <typename Request>
  bool Handle(CGKeyCode key, CGEventRef event, bool down, const Request& request) {
    if (!event) return false;
    const bool repeat = CGEventGetIntegerValueField(event, kCGKeyboardEventAutorepeat);
    if (owned_key_ == key) {
      if (down && repeat) return true;
      owned_key_.reset();
      if (!down) return true;
    }
    constexpr CGEventFlags modifiers = kCGEventFlagMaskSecondaryFn | kCGEventFlagMaskShift |
        kCGEventFlagMaskControl | kCGEventFlagMaskAlternate | kCGEventFlagMaskCommand;
    if (!down || repeat || (CGEventGetFlags(event) & modifiers) != kCGEventFlagMaskSecondaryFn ||
        !IsLayoutF(key, event) || !request()) return false;
    owned_key_ = key;
    return true;
  }

 private:
  // Resolve the letter once, before an IME or Globe shortcut transforms it.
  // The physical key continues to own its repeat/up if the layout changes.
  static bool IsLayoutF(CGKeyCode key, CGEventRef event) {
    auto source = TISCopyCurrentKeyboardLayoutInputSource();
    if (!source) return false;
    auto data = static_cast<CFDataRef>(
        TISGetInputSourceProperty(source, kTISPropertyUnicodeKeyLayoutData));
    UniChar chars[4]{};
    UniCharCount count = 0;
    UInt32 dead = 0;
    if (data) {
      const auto* layout = reinterpret_cast<const UCKeyboardLayout*>(CFDataGetBytePtr(data));
      const auto type = CGEventGetIntegerValueField(event, kCGKeyboardEventKeyboardType);
      UCKeyTranslate(layout, key, kUCKeyActionDown, 0, static_cast<UInt32>(type),
                     kUCKeyTranslateNoDeadKeysMask, &dead, 4, &count, chars);
    }
    CFRelease(source);
    return count == 1 && (chars[0] == 'f' || chars[0] == 'F');
  }

  std::optional<CGKeyCode> owned_key_;
};

}  // namespace crossdesk

#endif
