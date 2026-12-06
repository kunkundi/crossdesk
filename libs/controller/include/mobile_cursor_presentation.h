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

  // Wire pixels per logical unit. Bound the on-screen allocation even if a
  // peer supplies a tiny positive DPI scale.
  static float DisplayScale(const CapturedCursorImage& image) {
    return std::max(image.scale_factor, float(std::max(image.width, image.height)) /
                                        float(kMaxCursorImageEdge));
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
