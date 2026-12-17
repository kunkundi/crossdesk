/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-30
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _VIDEO_FRAME_RATES_H_
#define _VIDEO_FRAME_RATES_H_

#include <algorithm>
#include <array>
#include <cstdint>

namespace crossdesk {

// Older peers require a preference on both live settings and preview requests.
// 2 selects Balanced, the automatic policy used for all new streams.
inline constexpr int kAutomaticVideoPreference = 2;
inline constexpr std::array<int, 4> kVideoFrameRates{30, 60, 120, 144};

inline bool IsVideoFrameRate(int64_t fps) {
  return std::find(kVideoFrameRates.begin(), kVideoFrameRates.end(), fps) !=
         kVideoFrameRates.end();
}

}  // namespace crossdesk

#endif
