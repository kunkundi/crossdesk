/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-13
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _MAC_INJECTED_EVENT_H_
#define _MAC_INJECTED_EVENT_H_

#include <ApplicationServices/ApplicationServices.h>
#include <IOKit/hidsystem/IOLLEvent.h>

#include <cstdint>

#include "macos_keyboard_modifier_state.h"

namespace crossdesk {
// Shared by the keyboard/mouse injectors and the privacy input tap.
inline constexpr int64_t kCrossDeskInjectedEvent = 0x43524f5353444553;

inline CGEventFlags MacInjectedModifierFlags(uint32_t modifiers) {
  CGEventFlags flags = 0;
  if (modifiers & kMacInjectedModifierShift) flags |= kCGEventFlagMaskShift;
  if (modifiers & kMacInjectedModifierControl) flags |= kCGEventFlagMaskControl;
  if (modifiers & kMacInjectedModifierOption) flags |= kCGEventFlagMaskAlternate;
  if (modifiers & kMacInjectedModifierCommand) flags |= kCGEventFlagMaskCommand;
  return flags;
}

inline CGEventFlags MacPointerEventFlags(CGEventFlags inherited, uint32_t modifiers) {
  constexpr CGEventFlags kInheritedModifiers =
      kCGEventFlagMaskShift | kCGEventFlagMaskControl |
      kCGEventFlagMaskAlternate | kCGEventFlagMaskCommand |
      NX_DEVICELSHIFTKEYMASK | NX_DEVICERSHIFTKEYMASK |
      NX_DEVICELCTLKEYMASK | NX_DEVICERCTLKEYMASK |
      NX_DEVICELALTKEYMASK | NX_DEVICERALTKEYMASK |
      NX_DEVICELCMDKEYMASK | NX_DEVICERCMDKEYMASK;
  return (inherited & ~kInheritedModifiers) | MacInjectedModifierFlags(modifiers);
}

}  // namespace crossdesk

#endif
