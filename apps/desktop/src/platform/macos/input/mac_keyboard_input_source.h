/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-08
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _MAC_KEYBOARD_INPUT_SOURCE_H_
#define _MAC_KEYBOARD_INPUT_SOURCE_H_

#include <Carbon/Carbon.h>

#include <atomic>
#include <chrono>

namespace crossdesk {

class MacKeyboardInputSource {
 public:
  ~MacKeyboardInputSource() {
    if (observing_)
      CFNotificationCenterRemoveObserver(CFNotificationCenterGetDistributedCenter(),
          this, kTISNotifySelectedKeyboardInputSourceChanged, nullptr);
  }

  bool UsesInputMethod() const { return uses_input_method_; }

  // TIS must be queried on the UI thread. Peer callbacks read the snapshot.
  void Refresh(bool connected) {
    if (!observing_) {
      CFNotificationCenterAddObserver(CFNotificationCenterGetDistributedCenter(),
          this, OnChange, kTISNotifySelectedKeyboardInputSourceChanged, nullptr,
          CFNotificationSuspensionBehaviorDeliverImmediately);
      observing_ = true;
    }
    // A source switch can race a notification or happen while the app is
    // suspended. Recheck on connection and periodically while controlled.
    const bool just_connected = connected && !connected_;
    connected_ = connected;
    const auto now = std::chrono::steady_clock::now();
    if (!dirty_.exchange(false) && !just_connected && (!connected || now < refresh_at_))
      return;
    // Keep the last good snapshot if TIS is temporarily unavailable.
    refresh_at_ = now + std::chrono::milliseconds(100);
    auto source = TISCopyCurrentKeyboardInputSource();
    if (!source) return;
    auto type = TISGetInputSourceProperty(source, kTISPropertyInputSourceType);
    if (type) {
      uses_input_method_ = !CFEqual(type, kTISTypeKeyboardLayout);
      refresh_at_ = now + std::chrono::seconds(1);
    }
    CFRelease(source);
  }

 private:
  static void OnChange(CFNotificationCenterRef, void* observer, CFStringRef,
                       const void*, CFDictionaryRef) {
    static_cast<MacKeyboardInputSource*>(observer)->dirty_ = true;
  }

  bool observing_ = false;
  bool connected_ = false;
  std::chrono::steady_clock::time_point refresh_at_{};
  std::atomic<bool> dirty_{true};
  // Until the first successful query, let the host handle composition.
  std::atomic<bool> uses_input_method_{true};
};

}  // namespace crossdesk

#endif
