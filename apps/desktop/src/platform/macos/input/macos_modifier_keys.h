/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-06
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _MACOS_MODIFIER_KEYS_H_
#define _MACOS_MODIFIER_KEYS_H_

#include <Carbon/Carbon.h>
#include <IOKit/hidsystem/IOLLEvent.h>

namespace crossdesk {

struct MacModifierSide {
  CGKeyCode key;
  CGEventFlags mask;
  int vk;
};

struct MacModifierPair {
  CGEventFlags aggregate;
  int generic_vk;
  MacModifierSide sides[2];
};

inline constexpr MacModifierPair kMacModifierPairs[] = {
    {kCGEventFlagMaskShift, 0x10, {{kVK_Shift, NX_DEVICELSHIFTKEYMASK, 0xA0},
                                   {kVK_RightShift, NX_DEVICERSHIFTKEYMASK, 0xA1}}},
    {kCGEventFlagMaskControl, 0x11, {{kVK_Control, NX_DEVICELCTLKEYMASK, 0xA2},
                                     {kVK_RightControl, NX_DEVICERCTLKEYMASK, 0xA3}}},
    {kCGEventFlagMaskAlternate, 0x12, {{kVK_Option, NX_DEVICELALTKEYMASK, 0xA4},
                                       {kVK_RightOption, NX_DEVICERALTKEYMASK, 0xA5}}},
    {kCGEventFlagMaskCommand, 0, {{kVK_Command, NX_DEVICELCMDKEYMASK, 0x5B},
                                  {kVK_RightCommand, NX_DEVICERCMDKEYMASK, 0x5C}}},
};

}  // namespace crossdesk

#endif
