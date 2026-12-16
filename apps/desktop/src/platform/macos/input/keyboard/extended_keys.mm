/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-16
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#import <AppKit/AppKit.h>
#include <IOKit/hidsystem/IOLLEvent.h>
#include <IOKit/hidsystem/ev_keymap.h>

#include "keyboard_capturer.h"

namespace crossdesk {

CGEventRef PlatformKeyboardCapturer::CreateExtendedKeyEvent(
    int vk, bool down, CGEventFlags modifiers) {
  @autoreleasepool {
    const auto now = NSProcessInfo.processInfo.systemUptime;
    // Quartz alone loses the function character on key-up starting at F20.
    // Only F20 has a Carbon code. Give F21-F24 and Stop distinct unused
    // codes so applications can still pair overlapping presses and releases.
    if ((vk >= 0x83 && vk <= 0x87) || vk == 0xB2) {
      // There is no NX media Stop button. Never substitute Play/Pause,
      // which could start playback when the user asked to stop it.
      UniChar character = NSStopFunctionKey;
      CGKeyCode code = 0xFF;
      if (vk != 0xB2) {
        character = NSF20FunctionKey + (vk - 0x83);
        code = vk == 0x83 ? kVK_F20 : 0xFB + (vk - 0x84);
      }
      NSString* text = [NSString stringWithCharacters:&character length:1];
      const auto flags = static_cast<NSEventModifierFlags>(modifiers | kCGEventFlagMaskSecondaryFn);
      const auto type = down ? NSEventTypeKeyDown : NSEventTypeKeyUp;
      NSEvent* event = [NSEvent keyEventWithType:type
                                       location:NSZeroPoint
                                  modifierFlags:flags
                                      timestamp:now
                                   windowNumber:0
                                        context:nil
                                     characters:text
                    charactersIgnoringModifiers:text
                                      isARepeat:NO
                                        keyCode:code];
      auto copy = event.CGEvent ? CGEventCreateCopy(event.CGEvent) : nullptr;
      if (copy) CGEventKeyboardSetUnicodeString(copy, 1, &character);
      return copy;
    }

    int button;
    switch (vk) {
      case 0xAD: button = NX_KEYTYPE_MUTE; break;
      case 0xAE: button = NX_KEYTYPE_SOUND_DOWN; break;
      case 0xAF: button = NX_KEYTYPE_SOUND_UP; break;
      case 0xB0: button = NX_KEYTYPE_NEXT; break;
      case 0xB1: button = NX_KEYTYPE_PREVIOUS; break;
      case 0xB3: button = NX_KEYTYPE_PLAY; break;
      default: return nullptr;
    }
    // NX auxiliary buttons encode the edge in the second byte of data1
    // and in the device-dependent portion of the event flags.
    const int edge = (down ? NX_KEYDOWN : NX_KEYUP) << 8;
    const auto flags = static_cast<NSEventModifierFlags>(
        (modifiers & NSEventModifierFlagDeviceIndependentFlagsMask) | edge);
    NSEvent* event = [NSEvent otherEventWithType:NSEventTypeSystemDefined
                                       location:NSZeroPoint
                                  modifierFlags:flags
                                      timestamp:now
                                   windowNumber:0
                                        context:nil
                                        subtype:NX_SUBTYPE_AUX_CONTROL_BUTTONS
                                          data1:(button << 16) | edge
                                          data2:-1];
    return event.CGEvent ? CGEventCreateCopy(event.CGEvent) : nullptr;
  }
}

}  // namespace crossdesk
