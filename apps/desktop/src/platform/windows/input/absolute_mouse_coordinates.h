/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-09
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _ABSOLUTE_MOUSE_COORDINATES_H_
#define _ABSOLUTE_MOUSE_COORDINATES_H_

#include <algorithm>
#include <cstdint>

namespace crossdesk {

// The wire coordinate spans the full display. Its upper endpoint still
// belongs to the last pixel of the selected monitor.
inline int MouseDisplayCoordinate(float value, int origin, int size) {
  const int offset = static_cast<int>(std::clamp(value, 0.f, 1.f) * size);
  return origin + (std::min)(offset, size - 1);
}

inline int NormalizeAbsoluteMouseCoordinate(int value, int origin, int size) {
  if (size <= 1) return 0;
  const auto pixel = std::clamp<int64_t>(static_cast<int64_t>(value) - origin, 0, size - 1);
  // SendInput maps a 16-bit coordinate to floor(coordinate * size / 65536).
  // Round up to the first coordinate that lands on this virtual-desktop pixel.
  return static_cast<int>((std::min<int64_t>)(65535, (pixel * 65536 + size - 1) / size));
}

}  // namespace crossdesk

#endif
