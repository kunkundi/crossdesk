/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-04
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _WINDOW_GEOMETRY_H_
#define _WINDOW_GEOMETRY_H_

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <optional>
#include <span>

namespace crossdesk::window_geometry {

struct PhysicalRect {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
  bool operator==(const PhysicalRect&) const = default;
};

struct PhysicalSize {
  int width = 0;
  int height = 0;
};

struct PhysicalPosition {
  int x = 0;
  int y = 0;
};

constexpr PhysicalPosition CenteredPosition(const PhysicalRect& bounds,
                                            const PhysicalSize& size) {
  return {
      bounds.x + (bounds.width - std::min(bounds.width, size.width)) / 2,
      bounds.y + (bounds.height - std::min(bounds.height, size.height)) / 2,
  };
}

constexpr PhysicalPosition BottomRightPosition(const PhysicalRect& bounds,
                                               const PhysicalSize& size) {
  return {
      bounds.x + std::max(0, bounds.width - size.width),
      bounds.y + std::max(0, bounds.height - size.height),
  };
}

// Positions and bounds are in desktop units (points on macOS). Client and
// frame sizes are logical, independent of the native backing scale.
struct Point {
  float x, y;
};

struct Size {
  float width, height;
};

struct WorkArea {
  PhysicalRect bounds;
  float scale;

  Size ClientLimit(Size frame) const {
    return {std::max(1.0f, bounds.width / scale - frame.width),
            std::max(1.0f, bounds.height / scale - frame.height)};
  }

  bool operator==(const WorkArea&) const = default;
};

struct PlacementRequest {
  Size client{};
  Size frame{};
  std::optional<Point> position;
  // Older profiles have a logical position but no record of its scale.
  std::optional<float> position_scale;
};

struct Placement {
  PhysicalPosition position;
  Size client;
  bool clamped;
};

// Only saved windows need display selection. Live windows use their actual
// monitor, even if restoring a larger preferred size would change the winner.
inline std::optional<std::size_t> SavedDisplay(std::span<const WorkArea> areas,
                                               const PlacementRequest& request) {
  if (!request.position || !std::isfinite(request.position->x) ||
      !std::isfinite(request.position->y)) return std::nullopt;
  std::optional<std::size_t> chosen;
  bool anchored = false;
  float best = 0;
  for (std::size_t i = 0; i < areas.size(); ++i) {
    const auto& b = areas[i].bounds;
    const float scale = request.position_scale.value_or(areas[i].scale);
    const float x = request.position->x * scale - b.x;
    const float y = request.position->y * scale - b.y;
    const float right = x + (request.client.width + request.frame.width) * scale;
    const float bottom = y + (request.client.height + request.frame.height) * scale;
    const float w = std::min(right, float(b.width)) - std::max(x, 0.0f);
    const float h = std::min(bottom, float(b.height)) - std::max(y, 0.0f);
    if (w <= 0 || h <= 0) continue;
    // For ambiguous legacy positions, prefer a display containing the
    // original corner before comparing overlap across different scales.
    const bool contains = !request.position_scale && x >= 0 && y >= 0;
    if (anchored && !contains) continue;
    if (contains == anchored && w * h <= best) continue;
    chosen = i;
    anchored = contains;
    best = w * h;
  }
  return chosen;
}

inline Placement PlaceWindow(const WorkArea& area, const PlacementRequest& request) {
  const auto available = area.ClientLimit(request.frame);
  const Size client{std::min(request.client.width, available.width),
                    std::min(request.client.height, available.height)};
  const auto offset = [&](float origin, float extent, float outer, float anchor) {
    const float spare = std::max(0.0f, extent - std::ceil(outer * area.scale - 0.001f));
    const float start = request.position ? anchor * request.position_scale.value_or(area.scale)
                                         : origin + spare / 2;
    return int(std::clamp(std::round(start), origin, origin + spare));
  };
  const auto& b = area.bounds;
  const auto anchor = request.position.value_or(Point{});
  return {{offset(b.x, b.width, client.width + request.frame.width, anchor.x),
           offset(b.y, b.height, client.height + request.frame.height, anchor.y)},
          client, client.width < request.client.width || client.height < request.client.height};
}

// An asynchronous host resize may report the old size for several frames.
// Only observations outside that transition and the fitted size are user edits.
class PreferredSizeKeeper {
 public:
  static bool Same(Size a, Size b) {
    return std::abs(a.width - b.width) <= 1 && std::abs(a.height - b.height) <= 1;
  }

  void NoteFitted(std::optional<Size> fitted) { fitted_ = fitted; }

  void NoteHostResize(Size from, Size to) {
    previous_ = Same(from, to) ? std::nullopt : std::optional(from);
  }

  bool IsFitted(Size observed) const {
    return fitted_ && Same(*fitted_, observed);
  }

  bool KeepPreferred(Size observed) {
    if (previous_ && Same(*previous_, observed)) return true;
    previous_.reset();
    if (IsFitted(observed)) return true;
    fitted_.reset();
    return false;
  }

 private:
  std::optional<Size> fitted_, previous_;
};

}  // namespace crossdesk::window_geometry

#endif
