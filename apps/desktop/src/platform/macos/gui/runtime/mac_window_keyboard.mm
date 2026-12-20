#include "features/devices/session_device_manager.h"

#import <AppKit/AppKit.h>

#include <unistd.h>

#include "features/input/keyboard_controller.h"
#include "platform/macos/input/keyboard/keyboard_capturer.h"
#include "platform/macos/input/mac_injected_event.h"
#include "rd_log.h"

namespace crossdesk {

static KeyboardKey WindowTypingKey(NSEvent* event, bool send_text,
                                   std::unordered_map<uint16_t, KeyboardKey>& held) {
  // Slint reports the layout character. Looking up '?' on a US keyboard
  // would send the slash position, which produces '_' on a Portuguese Mac.
  const bool down = event.type == NSEventTypeKeyDown;
  const auto code = event.keyCode;
  if (auto it = held.find(code); it != held.end()) {
    const auto key = it->second;
    if (!down) held.erase(it);
    return key;
  }
  if (!down || send_text || event.isARepeat) return {};

  const auto cg = event.CGEvent;
  if (!cg) return {};
  // External typing tools can post arbitrary text with key code zero (A).
  // AppKit's own events can carry a composed letter after a dead key.
  if (code == kVK_ANSI_A && !(event.modifierFlags & NSEventModifierFlagOption)) {
    const auto pid = CGEventGetIntegerValueField(cg, kCGEventSourceUnixProcessID);
    if (pid && pid != getpid() &&
        ![event.characters isEqualToString:[event charactersByApplyingModifiers:event.modifierFlags]])
      return {};
  }
  const auto key = PlatformKeyboardCapturer::ResolveTypingKey(code, cg);
  if (key.key_code > 0) held.emplace(code, key);
  return key;
}

KeyboardKey KeyboardController::MacWindowTypingKey(bool down, bool send_text) {
  NSEvent* event = NSApp.currentEvent;
  if (!event || event.type != (down ? NSEventTypeKeyDown : NSEventTypeKeyUp)) return {};
  return WindowTypingKey(event, send_text, window_typing_keys_);
}

struct MacWindowKeyMonitor {
  id token = nil;
  ~MacWindowKeyMonitor() {
    if (token) [NSEvent removeMonitor:token];
  }
};

void KeyboardController::MonitorMacDeadKeys(std::function<bool(bool)> can_forward) {
  // Slint drops dead keys with empty text. Let the host compose the accent
  // with the next physical key, even when the session tap is unavailable.
  dead_key_monitor_ = std::make_shared<MacWindowKeyMonitor>();
  dead_key_monitor_->token = [NSEvent addLocalMonitorForEventsMatchingMask:
      NSEventMaskKeyDown | NSEventMaskKeyUp handler:^NSEvent*(NSEvent* event) {
        if (!event.window.isKeyWindow || event.window != NSApp.keyWindow ||
            event.characters.length) return event;
        const auto cg = event.CGEvent;
        if (!cg || CGEventGetIntegerValueField(cg, kCGEventSourceUserData) == kCrossDeskInjectedEvent ||
            !can_forward(window_typing_keys_.count(event.keyCode) != 0))
          return event;
        const auto key = WindowTypingKey(event, false, window_typing_keys_);
        if (key.key_code <= 0) return event;
        ForwardWindowKey(key.key_code, key.scan_code, event.type == NSEventTypeKeyDown,
                         event.modifierFlags & NSEventModifierFlagShift);
        return nil;
      }];
}

void SessionDeviceManager::MonitorMacWindowKeys() {
  auto* capture = dynamic_cast<PlatformKeyboardCapturer*>(keyboard_capturer_);
  if (!capture) return;

  // AppKit sees only events that made it past the session tap. Recover them
  // before menu shortcuts and Slint text conversion discard physical key data.
  window_key_monitor_ = std::make_shared<MacWindowKeyMonitor>();
  const auto started = NSProcessInfo.processInfo.systemUptime;
  __block bool reported = false;
  window_key_monitor_->token = [NSEvent addLocalMonitorForEventsMatchingMask:
      NSEventMaskKeyDown | NSEventMaskKeyUp | NSEventMaskFlagsChanged
      handler:^NSEvent*(NSEvent* event) {
        if (event.timestamp < started || !event.window.isKeyWindow ||
            event.window != NSApp.keyWindow || !capture->HandleWindowKey(event.CGEvent))
          return event;
        // Already on the UI thread. Preserve the order of any queued modifier
        // edges and deliver this press before a disabled tap is torn down.
        DrainCapturedKeyboardInput();
        if (!reported) {
          reported = true;
          LOG_INFO("Recovered keyboard input from the active macOS window");
        }
        return nil;
      }];
}

}  // namespace crossdesk
