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
  std::optional<VideoPoint> Normalize(VideoPoint point) const {
    if (!Contains(point)) return std::nullopt;
    return VideoPoint{(point.x - left) / (right - left), (point.y - top) / (bottom - top)};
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
  const double width = std::min(double{area_width}, video_width * scale);
  const double height = std::min(double{area_height}, video_height * scale);
  const double left = (area_width - width) * 0.5;
  const double top = (area_height - height) * 0.5;
  return VideoBounds{static_cast<float>(left), static_cast<float>(top),
                     static_cast<float>(left + width), static_cast<float>(top + height)};
}

inline std::optional<VideoPoint> MapVideoPoint(float x, float y, float area_width,
                                               float area_height, int video_width,
                                               int video_height) {
  const auto bounds = ContainedVideoBounds(area_width, area_height, video_width, video_height);
  return bounds ? bounds->Normalize({x, y}) : std::nullopt;
}

}  // namespace crossdesk

#endif
