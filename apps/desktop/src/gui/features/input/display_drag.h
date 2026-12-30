/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-29
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DISPLAY_DRAG_H_
#define _DISPLAY_DRAG_H_

#include <cstdint>
#include <optional>

#include "rendering/video_geometry.h"

namespace crossdesk {

// The native grab stays with the window that received the down. Only absolute
// pointer events can change displays, and only within that window's session.
struct DisplayDrag {
  struct Hit {
    int display = -1;
    std::optional<VideoPoint> point;  // Normalized in the target video, excluding letterboxes.

    static Hit FromClient(int slot, VideoPoint local, float video_top,
                          const std::optional<VideoBounds>& bounds, float scale) {
      local.y -= video_top;
      return {slot, bounds ? bounds->Normalize(local, scale) : std::nullopt};
    }
  };
  enum class Route { Source, Hold, Target, LastPoint, Cancel, LocalDrop };

  int source;
  uint64_t revision;
  uint64_t layout_generation;
  bool crossed = false;

  bool Current(int owner, uint64_t current_revision) const {
    return owner == source && revision == current_revision;
  }

  Route Resolve(const Hit& hit, bool release, bool external) {
    if (hit.display >= 0 && hit.point) {
      if (hit.display == source && !crossed) return Route::Source;
      crossed = true;
      return Route::Target;
    }
    // Traversing a gap is not a drop. After visiting another remote screen
    // the gesture belongs to the host even if it subsequently leaves the app.
    if (!release) return Route::Hold;
    // A quick release can be the first event over the destination. A black
    // bar, toolbar or unavailable window is never a drop on the source.
    if (crossed || (!external && hit.display != source)) return Route::Cancel;
    return external ? Route::LocalDrop : Route::LastPoint;
  }
};

}  // namespace crossdesk

#endif
