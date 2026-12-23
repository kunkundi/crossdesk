/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-23
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _VIRTUAL_DISPLAY_BINDING_H_
#define _VIRTUAL_DISPLAY_BINDING_H_

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "display_info.h"

namespace crossdesk {

// Preserve the registered wire slot across headless takeover and physical
// recovery. Select the replacement by identity, not the phantom's position.
inline int BindVirtualDisplayToStream(const std::vector<DisplayInfo>& current,
                                      const std::string& name, int slot,
                                      std::vector<DisplayInfo>* canonical,
                                      std::vector<int>* backend_to_canonical) {
  if (slot < 0 || slot >= static_cast<int>(canonical->size())) return -1;
  backend_to_canonical->assign(current.size(), -1);
  for (auto& display : *canonical) {
    display.handle = nullptr;
    display.left = display.top = display.right = display.bottom = 0;
    display.width = display.height = 0;
    display.is_primary = false;
  }
  for (size_t i = 0; i < current.size(); ++i) {
    if (current[i].name != name || current[i].width <= 0 ||
        current[i].height <= 0)
      continue;
    (*backend_to_canonical)[i] = slot;
    (*canonical)[slot] = current[i];
    return static_cast<int>(i);
  }
  return -1;
}

inline void RebindCanonicalSlotsPreservingTopology(
    const std::vector<DisplayInfo>& current,
    std::vector<DisplayInfo>* canonical,
    std::vector<int>* backend_to_canonical) {
  if (!canonical || !backend_to_canonical || current.empty() ||
      canonical->empty()) {
    return;
  }
  auto is_live = [](const DisplayInfo& d) {
    return d.width > 0 && d.height > 0 &&
           (d.handle != nullptr || (d.right > d.left && d.bottom > d.top));
  };
  auto similar = [](const DisplayInfo& a, const DisplayInfo& b) {
    return std::abs(a.left - b.left) <= 10 && std::abs(a.top - b.top) <= 10 &&
           std::abs(a.width - b.width) <= 20 &&
           std::abs(a.height - b.height) <= 20;
  };
  const std::vector<int> prev_map = *backend_to_canonical;
  backend_to_canonical->assign(current.size(), -1);
  std::vector<bool> used(canonical->size(), false);

  // Pass 1: Keep all still-live outputs on their existing canonical slots.
  // Dead (0x0) outputs do NOT claim slots yet so replacement outputs can take over.
  for (size_t i = 0; i < current.size(); ++i) {
    if (!is_live(current[i]) || i >= prev_map.size()) continue;
    const int c = prev_map[i];
    if (c < 0 || c >= static_cast<int>(canonical->size()) || used[c]) continue;
    used[c] = true;
    (*backend_to_canonical)[i] = c;
    (*canonical)[c] = current[i];
  }

  // Pass 2: Bind newly attached or revived live outputs into vacated canonical slots.
  for (size_t i = 0; i < current.size(); ++i) {
    if (!is_live(current[i]) || (*backend_to_canonical)[i] >= 0) continue;
    int target = -1;
    // Prefer matching primary or similar geometry among unused slots.
    for (size_t c = 0; c < canonical->size(); ++c) {
      if (!used[c] && (similar(current[i], (*canonical)[c]) ||
                       (current[i].is_primary && (*canonical)[c].is_primary))) {
        target = static_cast<int>(c);
        break;
      }
    }
    if (target < 0) {
      for (size_t c = 0; c < canonical->size(); ++c) {
        if (!used[c]) {
          target = static_cast<int>(c);
          break;
        }
      }
    }
    if (target < 0) continue;
    used[target] = true;
    (*backend_to_canonical)[i] = target;
    (*canonical)[target] = current[i];
  }

  // Pass 3: Keep genuinely dead/unplugged canonical slots marked as 0x0 if nothing replaced them.
  for (size_t i = 0; i < current.size(); ++i) {
    if (is_live(current[i]) || i >= prev_map.size()) continue;
    const int c = prev_map[i];
    if (c < 0 || c >= static_cast<int>(canonical->size()) || used[c]) continue;
    used[c] = true;
    (*backend_to_canonical)[i] = c;
    (*canonical)[c] = current[i];
  }
  for (size_t c = 0; c < canonical->size(); ++c) {
    if (!used[c]) {
      (*canonical)[c].handle = nullptr;
      (*canonical)[c].left = (*canonical)[c].top = (*canonical)[c].right =
          (*canonical)[c].bottom = 0;
      (*canonical)[c].width = (*canonical)[c].height = 0;
      (*canonical)[c].is_primary = false;
    }
  }
}

// Updates GDI display slots in-place for existing device names (marking
// vanished devices as 0x0) and appends newly returned/attached live displays
// so ScreenCapturerWin can rebind them into vacated canonical wire slots.
inline bool UpdateGdiDisplaySlots(const std::vector<DisplayInfo>& current,
                                  std::vector<DisplayInfo>* slots) {
  if (!slots) return false;
  bool changed = false;
  for (auto& slot : *slots) {
    const auto found = std::find_if(current.begin(), current.end(),
        [&](const DisplayInfo& display) { return display.name == slot.name; });
    const DisplayInfo next = found != current.end() ? *found
        : DisplayInfo(nullptr, slot.name, false, 0, 0, 0, 0);
    if (next == slot) continue;
    slot = next;
    changed = true;
  }
  for (const auto& display : current) {
    if (display.width <= 0 || display.height <= 0) continue;
    const bool exists = std::any_of(slots->begin(), slots->end(),
        [&](const DisplayInfo& slot) { return slot.name == display.name; });
    if (!exists) {
      slots->push_back(display);
      changed = true;
    }
  }
  return changed;
}

}  // namespace crossdesk

#endif
