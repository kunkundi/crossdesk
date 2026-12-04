#include <ApplicationServices/ApplicationServices.h>

#include <iostream>

namespace {

bool tap_enabled = false;

CFMachPortRef CreateTestTap(CGEventTapLocation, CGEventTapPlacement,
                           CGEventTapOptions, CGEventMask, CGEventTapCallBack,
                           void*) {
  // Use a Mach port and run-loop source without installing a keyboard tap.
  return CFMachPortCreate(nullptr, [](CFMachPortRef, void*, CFIndex, void*) {},
                          nullptr, nullptr);
}

void EnableTestTap(CFMachPortRef, bool enabled) { tap_enabled = enabled; }
bool TestTapIsEnabled(CFMachPortRef tap) { return tap && tap_enabled; }

bool Expect(bool condition, const char* message) {
  if (!condition) std::cerr << message << '\n';
  return condition;
}

}  // namespace

#define CGEventTapCreate CreateTestTap
#define CGEventTapEnable EnableTestTap
#define CGEventTapIsEnabled TestTapIsEnabled
#define _RD_LOG_H_
#define LOG_ERROR(...) ((void)0)
#define LOG_WARN(...) ((void)0)
#include "../src/platform/macos/input/keyboard/keyboard_capturer.cpp"

int main() {
  crossdesk::PlatformKeyboardCapturer capturer;
  crossdesk::KeyboardCapturer& capture = capturer;
  bool ok = Expect(!capture.IsHookActive(), "An uninstalled tap is inactive");
  if (!Expect(capture.Hook(nullptr, nullptr) == 0, "Failed to install test tap"))
    return 1;
  ok &= Expect(capture.IsHookActive(), "An enabled tap is active");

  tap_enabled = false;
  ok &= Expect(!capture.IsHookActive(),
               "A tap disabled by the operating system is inactive");

  // The system reports a disabled tap through a callback without a keyboard
  // event payload; re-arming must not depend on reading that payload.
  if (!Expect(crossdesk::eventCallback(nullptr, kCGEventTapDisabledByTimeout,
                                       nullptr, &capturer) == nullptr,
              "A timeout notification carries no event"))
    return 1;
  ok &= Expect(tap_enabled, "A tap disabled by timeout is re-armed");

  tap_enabled = false;
  crossdesk::eventCallback(nullptr, kCGEventTapDisabledByUserInput, nullptr,
                           &capturer);
  ok &= Expect(tap_enabled, "A tap disabled by user input is re-armed");

  ok &= Expect(crossdesk::eventCallback(nullptr, kCGEventKeyDown, nullptr,
                                        &capturer) == nullptr,
               "A keyboard event without payload is ignored");

  capture.Unhook();
  ok &= Expect(!capture.IsHookActive(), "A removed tap is inactive");
  if (ok) std::cout << "macOS keyboard tap state: PASS\n";
  return ok ? 0 : 1;
}
