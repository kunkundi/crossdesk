/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-13
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _MAC_INJECTED_EVENT_H_
#define _MAC_INJECTED_EVENT_H_

#include <cstdint>

namespace crossdesk {
// Local mouse, text and auxiliary keyboard events.
inline constexpr int64_t kCrossDeskInjectedEvent = 0x43524f5353444553;
// Quartz uses FlagsChanged for both edges of a modifier key.
inline constexpr int64_t kCrossDeskInjectedKeyDown = 0x43524f53534b444e;
inline constexpr int64_t kCrossDeskInjectedKeyUp = 0x43524f53534b5550;

inline constexpr bool IsCrossDeskInjectedKey(int64_t marker) {
  return marker == kCrossDeskInjectedKeyDown ||
         marker == kCrossDeskInjectedKeyUp;
}
}

#endif
