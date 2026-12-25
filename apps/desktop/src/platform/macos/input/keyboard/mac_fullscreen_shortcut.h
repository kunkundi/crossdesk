/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-02
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _MAC_FULLSCREEN_SHORTCUT_H_
#define _MAC_FULLSCREEN_SHORTCUT_H_

#include <Carbon/Carbon.h>
#include <optional>

#include "local_shortcuts.h"

namespace crossdesk {

class MacFullscreenShortcut {
 public:
  bool InProgress() const { return owned_key_.has_value(); }

  static int Chord(int vk, CGEventRef event) {
    const auto flags = CGEventGetFlags(event);
    int mods = shortcuts::Modifiers(flags & kCGEventFlagMaskControl, flags & kCGEventFlagMaskAlternate,
                                    flags & kCGEventFlagMaskShift, flags & kCGEventFlagMaskCommand);
    // AppKit also marks standard F1–F12 events as function-key events.
    if ((flags & kCGEventFlagMaskSecondaryFn) && !shortcuts::FunctionKey(vk)) mods |= shortcuts::kGlobe;
    return mods | vk;
  }

  template <typename Request>
  bool Handle(CGKeyCode key, CGEventRef event, bool down, const Request& request) {
    if (!event) return false;
    const bool repeat = CGEventGetIntegerValueField(event, kCGKeyboardEventAutorepeat);
    if (owned_key_ == key) {
      if (down && repeat) return true;
      owned_key_.reset();
      if (!down) return true;
    }
    if (!down || repeat || owned_key_) return false;
    const int binding = shortcuts::native_fullscreen.load();
    if (!binding) return false;
    const int vk = binding & shortcuts::kKeyMask;
    if (Chord(vk, event) != binding || !MatchesKey(key, event, vk) || !request()) return false;
    owned_key_ = key;
    return true;
  }

 private:
  // Resolve the letter once, before an IME or Globe shortcut transforms it.
  // The physical key continues to own its repeat/up if the layout changes.
  static bool MatchesKey(CGKeyCode key, CGEventRef event, int vk) {
    static constexpr CGKeyCode function_keys[]{kVK_F1, kVK_F2, kVK_F3, kVK_F4, kVK_F5, kVK_F6,
                                               kVK_F7, kVK_F8, kVK_F9, kVK_F10, kVK_F11, kVK_F12};
    if (shortcuts::FunctionKey(vk)) return key == function_keys[vk - 0x70];
    if (vk == 0x09) return key == kVK_Tab;
    if (vk == 0x0D) return key == kVK_Return || key == kVK_ANSI_KeypadEnter;
    if (vk == 0x1B) return key == kVK_Escape;
    if (vk == 0x20) return key == kVK_Space;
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
    if (count != 1) return false;
    const auto ch = chars[0];
    return (ch >= 'a' && ch <= 'z' ? ch - 'a' + 'A' : ch) == vk;
  }

  std::optional<CGKeyCode> owned_key_;
};

}  // namespace crossdesk

#endif
