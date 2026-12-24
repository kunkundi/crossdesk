/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-24
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _FULLSCREEN_VIDEO_LAYOUT_H_
#define _FULLSCREEN_VIDEO_LAYOUT_H_

#include <algorithm>
#include <cmath>

namespace crossdesk {

struct MacVideoLayout {
  int width = 0;
  int height = 0;
  int inset_x = 0;
  int inset_y = 0;

  bool HasBars() const { return inset_x > 0 || inset_y > 0; }
};

// Keep the source-sized raster when Core Animation enlarges the video. Round
// each margin separately so the foreground stays aligned to whole texels.
inline MacVideoLayout MacVideoRaster(int width, int height, double area_width,
                                     double area_height, bool fullscreen) {
  if (width <= 0 || height <= 0 || area_width <= 0 || area_height <= 0) return {};
  const double fit = std::min(area_width / width, area_height / height);
  const double scale = std::min(1.0, fit);
  MacVideoLayout layout{std::max(1, int(std::round(width * scale))),
                        std::max(1, int(std::round(height * scale)))};
  if (fullscreen) {
    const double enlargement = std::max(1.0, fit);
    layout.inset_x = int(std::round((area_width / enlargement - layout.width) / 2));
    layout.inset_y = int(std::round((area_height / enlargement - layout.height) / 2));
  }
  return layout;
}

// Both renderers interpolate the blurred colors along each opposing edge.
inline constexpr int kBackdropSegments = 64;

}  // namespace crossdesk

#endif
