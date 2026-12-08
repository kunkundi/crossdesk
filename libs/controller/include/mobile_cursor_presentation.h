/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-07
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _MOBILE_CURSOR_PRESENTATION_H_
#define _MOBILE_CURSOR_PRESENTATION_H_

#include <remote_cursor_presentation.h>
#include <remote_cursor_bitmap.h>

#include <algorithm>
#include <chrono>
#include <optional>

namespace crossdesk::mobile_controller {

// Owned by one controller session. Callers serialize observations and input.
struct MobileCursorPresentation {
  HostPlatform platform = HostPlatform::Unknown;

  bool Observe(const CursorState& state) {
    // Legacy senders may leave the sequence at zero for the entire session.
    const bool unsequenced = state.render_mode == CursorRenderMode::legacy &&
                             state.seq == 0 && sequence.value_or(0) == 0;
    if (!unsequenced && sequence && static_cast<int32_t>(state.seq - *sequence) <= 0)
      return false;
    sequence = state.seq;
    last_state = state;
    embedded = state.render_mode == CursorRenderMode::embedded;
    policy.Observe(state, Now());
    return true;
  }
  const CursorState& State() const { return last_state; }

  void Store(const CursorImage& image) {
    if (!images.Find(image.image_id))
      images.Insert(image.image_id, DecodeCursorImage(image));
  }

  std::shared_ptr<const CapturedCursorImage> Bitmap(RemoteCursorShape resolved) const {
    if (resolved == RemoteCursorShape::none || !last_state.visible || !last_state.image_id ||
        (last_state.render_mode != CursorRenderMode::separate &&
         last_state.render_mode != CursorRenderMode::legacy)) return {};
    const auto* found = images.Find(last_state.image_id);
    return found ? *found : nullptr;
  }

  // Source pixels per mobile logical unit. Measure the painted pixels so a
  // padded cursor and a tightly packed one have the same visible size.
  static float DisplayScale(const CapturedCursorImage& image) {
    constexpr float visible_edge = 15.f;
    uint32_t left = image.width, top = image.height, right = 0, bottom = 0;
    for (uint32_t y = 0; y < image.height; ++y) {
      for (uint32_t x = 0; x < image.width; ++x) {
        if (!image.rgba[(y * image.width + x) * 4 + 3]) continue;
        left = std::min(left, x);
        top = std::min(top, y);
        right = std::max(right, x + 1);
        bottom = std::max(bottom, y + 1);
      }
    }
    const auto canvas_edge = std::max(image.width, image.height);
    const auto painted_edge = right > left ? std::max(right - left, bottom - top) : canvas_edge;
    // Bound the backing image even for a single painted pixel on a large canvas.
    return std::max(painted_edge / visible_edge, canvas_edge / float(kMaxCursorImageEdge));
  }

  void NoteInput() { policy.NoteInput(Now()); }
  RemoteCursorShape Shape() {
    return embedded ? RemoteCursorShape::none : policy.Resolve(Now(), platform);
  }

 private:
  static uint64_t Now() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
  }
  CursorPresentation policy;
  CursorState last_state{};
  CursorImageCache<std::shared_ptr<const CapturedCursorImage>> images;
  std::optional<uint32_t> sequence;
  bool embedded = false;
};

}  // namespace crossdesk::mobile_controller

#endif
