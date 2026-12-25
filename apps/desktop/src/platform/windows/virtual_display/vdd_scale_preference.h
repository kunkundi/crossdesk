#pragma once

#include <algorithm>
#include <atomic>
#include <iterator>

namespace crossdesk {

// Windows reports positions in this table relative to its recommended scale.
// Zero keeps the existing automatic (physical display) policy.
inline constexpr int kVddScales[] = {100, 125, 150, 175, 200, 225, 250, 300, 350, 400, 450, 500};

inline bool ValidVddScale(int percent) {
  if (percent == 0) return true;
  const auto end = std::end(kVddScales);
  return std::find(std::begin(kVddScales), end, percent) != end;
}

// Capture runs off the GUI thread. The privacy guard gets its own startup snapshot.
inline std::atomic<int> vdd_scale_preference{0};

}  // namespace crossdesk
