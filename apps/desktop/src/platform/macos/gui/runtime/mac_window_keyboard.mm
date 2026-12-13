#include "features/devices/session_device_manager.h"

#import <AppKit/AppKit.h>

#include "platform/macos/input/keyboard/keyboard_capturer.h"
#include "rd_log.h"

namespace crossdesk {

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
