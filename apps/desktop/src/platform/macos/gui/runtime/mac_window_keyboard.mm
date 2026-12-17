#include "features/devices/session_device_manager.h"

#import <AppKit/AppKit.h>

#include "features/input/keyboard_controller.h"
#include "platform/macos/input/keyboard/keyboard_capturer.h"
#include "rd_log.h"

namespace crossdesk {

KeyboardKey KeyboardController::MacWindowOptionKey(bool down, bool send_text) {
  NSEvent* event = NSApp.currentEvent;
  if (!event || event.type != (down ? NSEventTypeKeyDown : NSEventTypeKeyUp)) return {};

  // Slint reports the character produced by Option (e.g. å for Option+A).
  // Keep the original key for repeats and key-up even if Option is released first.
  const auto code = event.keyCode;
  if (auto it = window_option_keys_.find(code); it != window_option_keys_.end()) {
    const auto key = it->second;
    if (!down) window_option_keys_.erase(it);
    return key;
  }
  if (!down || send_text || event.isARepeat ||
      !(event.modifierFlags & NSEventModifierFlagOption)) return {};

  const auto key = PlatformKeyboardCapturer::ResolveTypingKey(code, event.CGEvent);
  if (key.key_code > 0) window_option_keys_.emplace(code, key);
  return key;
}

struct SessionDeviceManager::MacWindowKeyMonitor {
  id token = nil;
  ~MacWindowKeyMonitor() {
    if (token) [NSEvent removeMonitor:token];
  }
};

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
