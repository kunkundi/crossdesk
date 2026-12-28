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

bool TestPostedText(crossdesk::PlatformKeyboardCapturer& capturer, KeyEvents& keys) {
  using crossdesk::KeyboardLayoutMode;
  capturer.SetLayoutMode(KeyboardLayoutMode::PhysicalWithText);
  keys.clear();
  std::string text;
  capturer.SetTextCallback([&](std::string s) { text += s; });
  auto send = [&](bool down, UniChar ch = 0, CGEventFlags flags = 0,
                  bool repeat = false, int64_t source = 42) {
    auto event = CGEventCreateKeyboardEvent(nullptr, kVK_ANSI_A, down);
    if (!event) return false;
    CGEventSetFlags(event, flags);
    if (ch) CGEventKeyboardSetUnicodeString(event, 1, &ch);
    CGEventSetIntegerValueField(event, kCGEventSourceUnixProcessID, source);
    CGEventSetIntegerValueField(event, kCGKeyboardEventAutorepeat, repeat);
    const auto result = crossdesk::eventCallback(nullptr, CGEventGetType(event), event, &capturer);
    CFRelease(event);
    return result == nullptr;
  };

  // Some typing tools send each character on key code zero without intervening ups.
  bool ok = true;
  ok &= send(true, 0x4e2d);  // Start with an unambiguous commit on any Latin layout.
  for (char ch : std::string("banana")) ok &= send(true, ch);
  if (text != "中banana" || !keys.empty()) {
    std::cerr << "Consecutive Unicode commits lost text or produced physical keys\n";
    ok = false;
  }
  ok &= send(false);
  ok &= !capturer.HasCapturedKey(kVK_ANSI_A);

  // Use the active layout's own character to exercise the ambiguous first press.
  text.clear();
  keys.clear();
  ok &= send(true);
  ok &= send(true, 'x', 0, true);
  ok &= send(true, 0x4e2d);
  ok &= send(false);
  if (keys != KeyEvents{{0x41, true}, {0x41, true}, {0x41, false}} || text != "中") {
    std::cerr << "A held key swallowed the next commit or lost its release\n";
    ok = false;
  }

  keys.clear();
  text.clear();
  ok &= send(true, 0x4e2d);
  ok &= send(true, 0, kCGEventFlagMaskCommand);
  ok &= send(false);
  if (keys != KeyEvents{{0x5B, true}, {0x41, true}, {0x41, false}, {0x5B, false}} ||
      text != "中") {
    std::cerr << "A previous Unicode commit swallowed Command+A\n";
    ok = false;
  }
  // A physical A after a posted string must still generate both key edges.
  keys.clear();
  text.clear();
  ok &= send(true, 0x4e2d);
  ok &= send(true, 0, 0, false, 0);
  ok &= send(false, 0, 0, false, 0);
  if (keys != KeyEvents{{0x41, true}, {0x41, false}} || text != "中") {
    std::cerr << "Physical A inherited a typing tool's text state\n";
    ok = false;
  }
  capturer.SetTextCallback({});
  return ok;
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
  ok &= TestPostedText(capturer, forwarded);
  if (ok) std::cout << "macOS keyboard capture: PASS\n";
  return ok ? 0 : 1;
}
