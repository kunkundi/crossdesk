#include <ApplicationServices/ApplicationServices.h>
#include <Carbon/Carbon.h>

#include <initializer_list>
#include <iostream>
#include <utility>
#include <vector>

namespace {

std::vector<CGEventRef> posted_events;

void CapturePostedEvent(CGEventTapLocation, CGEventRef event) {
  CFRetain(event);
  posted_events.push_back(event);
}

}  // namespace

// Exercise injection and capture without posting events to the desktop.
#define CGEventPost CapturePostedEvent
#define _RD_LOG_H_
#define LOG_ERROR(...) ((void)0)
#include "../src/platform/macos/input/keyboard/keyboard_capturer.cpp"
#undef CGEventPost

namespace {

using KeyEvents = std::vector<std::pair<int, bool>>;

void RecordKey(int key, bool down, uint32_t, bool, void* data) {
  static_cast<KeyEvents*>(data)->emplace_back(key, down);
}

bool CheckPostedEvents(const char* name,
                       crossdesk::PlatformKeyboardCapturer& capturer,
                       KeyEvents& forwarded, const KeyEvents& expected,
                       std::initializer_list<bool> consumed) {
  forwarded.clear();
  bool ok = posted_events.size() == consumed.size();
  auto should_consume = consumed.begin();
  for (auto event : posted_events) {
    if (ok) {
      const auto result = crossdesk::eventCallback(
          nullptr, CGEventGetType(event), event, &capturer);
      ok = result == (*should_consume++ ? nullptr : event);
    }
    CFRelease(event);
  }
  posted_events.clear();
  if (ok && forwarded == expected) return true;
  std::cerr << name << ": unexpected event disposition or forwarded keys\n";
  return false;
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

  capturer.SendKeyboardCommand(0x41, true);
  capturer.SendKeyboardCommand(0x41, false);
  ok &= CheckPostedEvents("No eligible target", capturer, forwarded, {},
                          {false, false});

  capturer.SetInjectedKeyRelayPolicy([] { return true; });
  capturer.SendKeyboardCommand(0xA0, true);
  capturer.SendKeyboardCommand(0xA1, true);
  capturer.SendKeyboardCommand(0x41, true);
  capturer.SendKeyboardCommand(0x41, false);
  capturer.SendKeyboardCommand(0xA0, false);
  capturer.SendKeyboardCommand(0xA1, false);
  ok &= CheckPostedEvents("First-hop Shift+A", capturer, forwarded,
                          {{0xA0, true}, {0xA1, true}, {0x41, true},
                           {0x41, false}, {0xA0, false}, {0xA1, false}},
                          {true, true, true, true, true, true});

  capturer.SendKeyboardCommand(0x70, false);
  ok &= CheckPostedEvents("F1 up and helper Fn up", capturer, forwarded,
                          {{0x70, false}}, {true, false});

  capturer.SendTextCommand("a\t\n");
  ok &= CheckPostedEvents("Committed text stays local", capturer, forwarded, {},
                          {false, false, false, false, false, false});

  for (bool down : {true, false}) {
    auto event = CGEventCreateKeyboardEvent(nullptr, kVK_ANSI_A, down);
    posted_events.push_back(event);
  }
  ok &= CheckPostedEvents("Untagged A press and release", capturer, forwarded,
                          {{0x41, true}, {0x41, false}}, {true, true});
  if (ok) std::cout << "macOS keyboard capture: PASS\n";
  return ok ? 0 : 1;
}
