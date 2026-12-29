/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-22
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _VIDEO_GEOMETRY_H_
#define _VIDEO_GEOMETRY_H_

#include <algorithm>
#include <cmath>
#include <optional>

namespace crossdesk {

struct VideoRenderSize {
  int width = 0;
  int height = 0;

  bool operator==(const VideoRenderSize& other) const {
    return width == other.width && height == other.height;
  }
  bool operator!=(const VideoRenderSize& other) const { return !(*this == other); }
};

// Fit the source into the physical video area, rounding only the constrained
// dimension. Both the GL viewport and software image use this pixel grid.
inline VideoRenderSize FitVideoPixels(int source_width, int source_height,
                                      int area_width, int area_height) {
  if (source_width <= 0 || source_height <= 0 || area_width <= 0 || area_height <= 0) {
    return {};
  }
  const double aspect = static_cast<double>(source_width) / source_height;
  if (aspect > static_cast<double>(area_width) / area_height) {
    return {area_width, std::max(1, static_cast<int>(area_width / aspect + 0.5))};
  }
  return {std::max(1, static_cast<int>(area_height * aspect + 0.5)), area_height};
}

struct VideoPoint {
  float x;
  float y;
};

enum class VideoEdge { Left, Top, Right, Bottom };

// Bounds and positions use logical pixels. The right and bottom edges are exclusive.
struct VideoBounds {
  float left, top, right, bottom;

  bool Contains(VideoPoint point) const {
    return point.x >= left && point.x < right && point.y >= top && point.y < bottom;
  }
  VideoPoint LastPoint() const {
    return {std::nextafter(right, left), std::nextafter(bottom, top)};
  }
  VideoPoint Clamp(VideoPoint point) const {
    const auto last = LastPoint();
    return {std::clamp(point.x, left, last.x), std::clamp(point.y, top, last.y)};
  }
  std::optional<VideoPoint> Normalize(VideoPoint point, float scale_factor = 1.f) const {
    if (!Contains(point)) return std::nullopt;
    const float pixel = 1.f / scale_factor;
    const auto axis = [pixel](float value, float first, float end) {
      // When the video is scaled down, one local pixel can cover several host
      // pixels. Let the first and last physical pixels reach the host edges.
      if (end - first >= 2 * pixel) {
        if (static_cast<double>(value) - first < pixel) return 0.f;
        // Fractional DPI can round the pointer and the frame edge independently.
        if (value >= std::nextafter(end - pixel, first)) return 1.f;
      }
      return (value - first) / (end - first);
    };
    return VideoPoint{axis(point.x, left, right), axis(point.y, top, bottom)};
  }
  VideoPoint OffsetFromEdge(VideoPoint point, VideoEdge edge, float outward_offset) const {
    switch (edge) {
      case VideoEdge::Left: point.x = left - outward_offset; break;
      case VideoEdge::Top: point.y = top - outward_offset; break;
      case VideoEdge::Right: point.x = right + outward_offset; break;
      case VideoEdge::Bottom: point.y = bottom + outward_offset; break;
    }
    return point;
  }
  bool HasReenteredFrom(VideoPoint point, VideoEdge edge, float inset) const {
    if (!Contains(point)) return false;
    switch (edge) {
      case VideoEdge::Left: return point.x >= left + inset;
      case VideoEdge::Top: return point.y >= top + inset;
      case VideoEdge::Right: return point.x <= right - inset;
      case VideoEdge::Bottom: return point.y <= bottom - inset;
    }
    return false;
  }
  bool operator==(const VideoBounds& other) const {
    return left == other.left && top == other.top && right == other.right && bottom == other.bottom;
  }
  bool operator!=(const VideoBounds& other) const { return !(*this == other); }
};

inline std::optional<VideoBounds> ContainedVideoBounds(float area_width, float area_height,
                                                       int video_width, int video_height) {
  if (!std::isfinite(area_width) || !std::isfinite(area_height) ||
      area_width <= 0 || area_height <= 0 || video_width <= 0 || video_height <= 0) {
    return std::nullopt;
  }

  const double scale =
      std::min(static_cast<double>(area_width) / video_width,
               static_cast<double>(area_height) / video_height);
  const float width = static_cast<float>(video_width * scale);
  const float height = static_cast<float>(video_height * scale);
  const float left = (area_width - width) * 0.5f;
  const float top = (area_height - height) * 0.5f;
  return VideoBounds{left, top, left + width, top + height};
}

inline std::optional<VideoPoint> MapVideoPoint(float x, float y, float area_width,
                                               float area_height, int video_width,
                                               int video_height, float scale_factor) {
  const auto bounds = ContainedVideoBounds(area_width, area_height, video_width, video_height);
  return bounds ? bounds->Normalize({x, y}, scale_factor) : std::nullopt;
}

}  // namespace crossdesk

#endif
