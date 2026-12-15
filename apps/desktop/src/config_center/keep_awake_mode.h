/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-14
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _KEEP_AWAKE_MODE_H_
#define _KEEP_AWAKE_MODE_H_

#include <array>
#include <optional>
#include <string_view>

namespace crossdesk {

// The desktop selector uses this order. Config files and the console use names.
enum class KeepAwakeMode { off, ac, always };

inline constexpr std::array<const char*, 3> kKeepAwakeNames{"off", "ac", "always"};

constexpr const char* KeepAwakeName(KeepAwakeMode mode) {
  return kKeepAwakeNames[static_cast<unsigned>(mode)];
}

constexpr std::optional<KeepAwakeMode> ParseKeepAwakeMode(std::string_view value) {
  for (unsigned i = 0; i < kKeepAwakeNames.size(); ++i)
    if (value == kKeepAwakeNames[i]) return static_cast<KeepAwakeMode>(i);
  return std::nullopt;
}

}  // namespace crossdesk

#endif
