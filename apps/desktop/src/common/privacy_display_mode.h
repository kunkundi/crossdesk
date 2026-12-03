#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <tuple>

#include <display_resolution.h>

namespace crossdesk {

inline std::optional<DisplayResolution> MatchPrivacyDisplayMode(
    const std::vector<DisplayResolution>& modes, DisplayResolution target) {
  if (!ValidDisplayResolution(target)) return {};
  std::optional<DisplayResolution> best;
  std::tuple<double, int64_t, int> best_score;
  const int64_t target_area = int64_t(target.width) * target.height;
  for (auto mode : modes) {
    if (!ValidPrivacyFitMode(mode)) continue;
    const int64_t area = int64_t(mode.width) * mode.height;
    const int64_t x = int64_t(mode.width) * target.height;
    const int64_t y = int64_t(mode.height) * target.width;
    // Fraction of the controller display occupied by an undistorted image.
    const double coverage = double((std::min)(x, y)) / (std::max)(x, y);
    const auto score = std::make_tuple(-coverage, std::abs(area - target_area), mode.width);
    if (!best || score < best_score) {
      best = mode;
      best_score = score;
    }
  }
  return best;
}

// Keep HiDPI/ultrawide displays within the capture budget, retaining aspect.
inline DisplayResolution PrivacyCreationTarget(DisplayResolution pixels) {
  if (!ValidDisplayResolution(pixels) || pixels.width < 2 || pixels.height < 2) return {};
  const double scale = (std::min)({1.0, 16384.0 / (std::max)(pixels.width, pixels.height),
      std::sqrt((3840.0 * 2160) / (double(pixels.width) * pixels.height))});
  return {int(pixels.width * scale) & ~1, int(pixels.height * scale) & ~1};
}

}  // namespace crossdesk
