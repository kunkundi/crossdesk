/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-14
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DISPLAY_TOPOLOGY_MAC_H_
#define _DISPLAY_TOPOLOGY_MAC_H_

#include <CoreGraphics/CoreGraphics.h>

#include <vector>

namespace crossdesk {

// An absent ID is meaningful only in a complete snapshot. Leave room to
// detect a hotplug between the count and enumeration, even at zero displays.
inline bool GetMacOnlineDisplays(std::vector<CGDirectDisplayID>& ids) {
  uint32_t count = 0;
  if (CGGetOnlineDisplayList(0, nullptr, &count) != kCGErrorSuccess) return false;
  const uint32_t capacity = count + 1;
  ids.resize(capacity);
  if (CGGetOnlineDisplayList(capacity, ids.data(), &count) != kCGErrorSuccess ||
      count >= capacity) {
    ids.clear();
    return false;
  }
  ids.resize(count);
  return true;
}

}  // namespace crossdesk

#endif
