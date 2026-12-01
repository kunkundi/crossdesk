#include <Carbon/Carbon.h>

#include <iostream>
#include <utility>
#include <vector>

// Exercise the system event callback directly with unposted CoreGraphics events.
#define _RD_LOG_H_
#define LOG_ERROR(...) ((void)0)
#include "../src/platform/macos/input/keyboard/keyboard_capturer.cpp"

namespace {

using KeyEvents = std::vector<std::pair<int, bool>>;

bool TestLocalFullscreenShortcut() {
  struct Result {
    KeyEvents forwarded;
    int toggles = 0;
  } result;
  crossdesk::PlatformKeyboardCapturer capturer;
  const auto record = [](int key, bool down, uint32_t, bool, void* data) {
    static_cast<Result*>(data)->forwarded.emplace_back(key, down);
  };
  crossdesk::g_on_key_action = record;
  crossdesk::g_user_ptr = &result;

  const auto send = [&](CGKeyCode key, bool down, CGEventFlags flags,
                        bool repeat = false) {
    CGEventRef event = CGEventCreateKeyboardEvent(nullptr, key, down);
    if (!event) return false;
    CGEventSetFlags(event, flags);
    CGEventSetIntegerValueField(event, kCGKeyboardEventAutorepeat, repeat);
    const bool consumed = !crossdesk::eventCallback(
        nullptr, CGEventGetType(event), event, &capturer);
    CFRelease(event);
    return consumed;
  };
  const auto expect = [&](const char* name, int toggles, KeyEvents events) {
    bool ok = result.toggles == toggles && result.forwarded == events;
    if (!ok) std::cerr << name << " failed\n";
    result.forwarded.clear();
    return ok;
  };
  const CGEventFlags fn = kCGEventFlagMaskSecondaryFn;
  const KeyEvents f{{0x46, true}, {0x46, false}};
  bool ok = send(kVK_ANSI_F, true, fn) && send(kVK_ANSI_F, false, fn);
  ok &= expect("Unconfigured Globe+F forwards normally", 0, f);

  capturer.SetLocalFullscreenCallback(
      [](void* data) { ++static_cast<Result*>(data)->toggles; });
  ok &= send(kVK_ANSI_F, true, fn | kCGEventFlagMaskAlphaShift);
  ok &= send(kVK_ANSI_F, true, fn, true);
  ok &= send(kVK_ANSI_X, true, fn);
  ok &= send(kVK_ANSI_X, false, fn);
  ok &= send(kVK_ANSI_F, true, 0, true);
  ok &= send(kVK_ANSI_F, false, 0);
  ok &= expect("Globe+F consumes F through release and toggles once", 1,
               {{0x58, true}, {0x58, false}});
  ok &= send(kVK_ANSI_F, true, fn);
  ok &= send(kVK_ANSI_F, false, fn);
  ok &= expect("Second Globe+F press", 2, {});

  for (CGEventFlags modifier : {kCGEventFlagMaskShift, kCGEventFlagMaskControl,
                                kCGEventFlagMaskAlternate, kCGEventFlagMaskCommand}) {
    ok &= send(kVK_ANSI_F, true, fn | modifier);
    ok &= send(kVK_ANSI_F, false, fn);
    ok &= expect("Globe+F with another modifier forwards normally", 2, f);
  }
  ok &= send(kVK_ANSI_F, true, 0);
  ok &= send(kVK_ANSI_F, true, fn, true);
  ok &= send(kVK_ANSI_F, false, fn);
  ok &= expect("Pressing Globe after F keeps F remote", 2,
               {{0x46, true}, {0x46, true}, {0x46, false}});

  ok &= send(kVK_ANSI_F, true, fn);
  capturer.Unhook();
  crossdesk::g_on_key_action = record;
  crossdesk::g_user_ptr = &result;
  ok &= send(kVK_ANSI_F, true, 0);
  ok &= send(kVK_ANSI_F, false, 0);
  ok &= expect("Unhook clears a held shortcut", 3, f);
  return ok;
}

void RecordKey(int key, bool down, uint32_t, bool, void* data) {
  static_cast<KeyEvents*>(data)->emplace_back(key, down);
}

bool ExpectFlagsChanged(const char* name,
                        crossdesk::PlatformKeyboardCapturer& capturer,
                        KeyEvents& forwarded, CGKeyCode key, CGEventFlags flags,
                        const KeyEvents& expected,
                        bool expect_local = false) {
  forwarded.clear();
  CGEventRef event = CGEventCreateKeyboardEvent(nullptr, key, true);
  if (!event) {
    std::cerr << name << ": failed to create keyboard event\n";
    return false;
  }
  CGEventSetType(event, kCGEventFlagsChanged);
  CGEventSetFlags(event, flags);
  const auto result =
      crossdesk::eventCallback(nullptr, CGEventGetType(event), event, &capturer);
  const bool disposition_matches = result == (expect_local ? event : nullptr);
  CFRelease(event);

  if (!disposition_matches) {
    std::cerr << name << ": expected event to be "
              << (expect_local ? "passed through locally" : "consumed") << '\n';
    return false;
  }
  if (forwarded == expected) return true;

  std::cerr << name << ": expected " << expected.size() << " key events, got";
  for (const auto& [code, down] : forwarded) {
    std::cerr << " 0x" << std::hex << code << (down ? " down" : " up");
  }
  std::cerr << '\n';
  return false;
}

}  // namespace

int main() {
  KeyEvents forwarded;
  crossdesk::PlatformKeyboardCapturer capturer;
  crossdesk::g_on_key_action = RecordKey;
  crossdesk::g_user_ptr = &forwarded;

  const KeyEvents caps_lock_press{{0x14, true}, {0x14, false}};
  bool ok = true;
  ok &= ExpectFlagsChanged("Fn down", capturer, forwarded, kVK_Function,
                           kCGEventFlagMaskSecondaryFn, {}, true);
  ok &= ExpectFlagsChanged("Fn up", capturer, forwarded, kVK_Function, 0, {},
                           true);
  ok &= ExpectFlagsChanged("Caps Lock on", capturer, forwarded, kVK_CapsLock,
                           kCGEventFlagMaskAlphaShift, caps_lock_press);
  ok &= ExpectFlagsChanged("Repeated Caps Lock state", capturer, forwarded,
                           kVK_CapsLock, kCGEventFlagMaskAlphaShift, {});
  ok &= ExpectFlagsChanged("Shift down", capturer, forwarded, kVK_Shift,
                           kCGEventFlagMaskAlphaShift | kCGEventFlagMaskShift,
                           {{0xA0, true}});
  ok &= ExpectFlagsChanged("Caps Lock off with Shift held", capturer, forwarded,
                           kVK_CapsLock, kCGEventFlagMaskShift, caps_lock_press);
  ok &= ExpectFlagsChanged("Shift up", capturer, forwarded, kVK_Shift, 0,
                           {{0xA0, false}});
  ok &= TestLocalFullscreenShortcut();
  if (ok) std::cout << "macOS keyboard capture: PASS\n";
  return ok ? 0 : 1;
}
