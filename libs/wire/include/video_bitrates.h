/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-06
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _VIDEO_BITRATES_H_
#define _VIDEO_BITRATES_H_

#include <algorithm>
#include <array>
#include <cstdint>

namespace crossdesk {

inline constexpr int kMinVideoTargetBitrateBps = 300'000;
inline constexpr int kMaxVideoTargetBitrateBps = 100'000'000;

// 0 means Auto (default BWE ceiling).
inline constexpr std::array<int, 7> kVideoTargetBitratePresets{
    0, 10'000'000, 20'000'000, 40'000'000, 60'000'000, 80'000'000, 100'000'000};

inline bool IsValidVideoTargetBitrateBps(int64_t bps) {
  return bps == 0 ||
         (bps >= kMinVideoTargetBitrateBps && bps <= kMaxVideoTargetBitrateBps);
}

inline int VideoTargetBitratePresetIndex(int bps) {
  const auto it = std::find(kVideoTargetBitratePresets.begin(),
                            kVideoTargetBitratePresets.end(), bps);
  return it == kVideoTargetBitratePresets.end()
             ? 0
             : int(it - kVideoTargetBitratePresets.begin());
}

}  // namespace crossdesk

#endif
