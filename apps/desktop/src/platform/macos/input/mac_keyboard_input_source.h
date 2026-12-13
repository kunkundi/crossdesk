/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-08
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _MAC_KEYBOARD_INPUT_SOURCE_H_
#define _MAC_KEYBOARD_INPUT_SOURCE_H_

#include <Carbon/Carbon.h>

#include <atomic>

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
  void Refresh() {
    if (!observing_) {
      CFNotificationCenterAddObserver(CFNotificationCenterGetDistributedCenter(),
          this, OnChange, kTISNotifySelectedKeyboardInputSourceChanged, nullptr,
          CFNotificationSuspensionBehaviorDeliverImmediately);
      observing_ = true;
    }
    if (!dirty_.exchange(false)) return;
    auto source = TISCopyCurrentKeyboardInputSource();
    if (!source) return;
    auto type = TISGetInputSourceProperty(source, kTISPropertyInputSourceType);
    const bool ime = type && (CFEqual(type, kTISTypeKeyboardInputMode) ||
        CFEqual(type, kTISTypeKeyboardInputMethodWithoutModes) ||
        CFEqual(type, kTISTypeKeyboardInputMethodModeEnabled));
    CFRelease(source);
    uses_input_method_ = ime;
  }

 private:
  static void OnChange(CFNotificationCenterRef, void* observer, CFStringRef,
                       const void*, CFDictionaryRef) {
    static_cast<MacKeyboardInputSource*>(observer)->dirty_ = true;
  }

  bool observing_ = false;
  std::atomic<bool> dirty_{true};
  std::atomic<bool> uses_input_method_{false};
};

}  // namespace crossdesk

#endif
