/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-14
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DISPLAY_TOPOLOGY_MAC_H_
#define _DISPLAY_TOPOLOGY_MAC_H_

#include <CoreGraphics/CoreGraphics.h>

#include <algorithm>
#include <string>
#include <vector>

#include <display_info.h>
#include <display_resolution.h>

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

struct MacCaptureOutput {
  CGDirectDisplayID id = kCGNullDirectDisplay;
  std::string identity;
  DisplayInfo info;

  static void Suspend(DisplayInfo& target) {
    target.handle = nullptr;
    target.is_primary = false;
    target.left = target.top = target.right = target.bottom = target.width = target.height = 0;
  }

  void Retire() {
    // Retain the generation privately until this slot acquires a new output.
    const auto generation = info.stream.binding;
    *this = MacCaptureOutput{};
    info.stream.binding = generation;
  }
};

// Slot order is fixed until the last controller leaves. The spare used by
// the session's temporary extended desktop must never be assigned by CG.
inline int MacCaptureSlot(const std::vector<MacCaptureOutput>& slots,
                          size_t extension, CGDirectDisplayID display) {
  int vacant = -1;
  for (int slot = 0; slot < kMaxResolutionDisplays; ++slot) {
    if (size_t(slot) == extension) continue;
    const auto id = size_t(slot) < slots.size() ? slots[slot].id : kCGNullDirectDisplay;
    if (id == display) return slot;
    if (vacant < 0 && !id) vacant = slot;
  }
  return vacant;
}

inline bool SameMacOutput(const std::string& previous, const std::string& current) {
  return previous.empty() || current.empty() || previous == current;
}

}  // namespace crossdesk

#endif
