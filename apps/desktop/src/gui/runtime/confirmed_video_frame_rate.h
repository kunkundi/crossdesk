/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-01
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CONFIRMED_VIDEO_FRAME_RATE_H_
#define _CONFIRMED_VIDEO_FRAME_RATE_H_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>

#include <preview_subscription.h>

namespace crossdesk::gui_detail {

// Both settings messages use the same reliable control stream. Either can
// update the encoder target; only a preview subscription changes the send gate.
class ConfirmedVideoFrameRate {
 public:
  void SetEncoderRate(int fps) { encoder_rate_ = fps; }

  std::optional<int> Get() const {
    return preview_limit_ ? preview_limit_ : encoder_rate_;
  }

  void PreviewSent(const PreviewSubscription& request) {
    // A peer may stop replying while resolution and bandwidth requests continue.
    constexpr std::size_t kMaxPendingReplies = 64;
    if (pending_.size() == kMaxPendingReplies) pending_.pop_front();
    pending_.push_back({request.request_id, request.fps, request.frame_rate});
  }

  void PreviewReply(uint32_t id, bool accepted) {
    if (pending_.empty() || static_cast<int32_t>(id - pending_.back().id) > 0) return;
    if (last_reply_ && static_cast<int32_t>(id - last_reply_) <= 0) return;
    last_reply_ = id;
    last_accepted_ = accepted;
    while (!pending_.empty() && static_cast<int32_t>(id - pending_.front().id) > 0)
      pending_.pop_front();
    if (pending_.empty() || pending_.front().id != id) {
      // An accepted request older than the retained history has an unknown rate.
      if (accepted) {
        preview_limit_.reset();
        encoder_rate_.reset();
      }
      return;
    }
    const auto request = pending_.front();
    pending_.pop_front();
    if (accepted) {
      if (request.fps > 0) SetEncoderRate(request.encoder_rate);
      // 60 selects interactive mode, including 120/144 FPS. Zero pauses video.
      preview_limit_ = request.fps == 60 ? std::nullopt : std::optional(request.fps);
    }
  }

  bool PreviewAcknowledged(uint32_t id) const {
    return last_accepted_ && last_reply_ == id;
  }

 private:
  struct Pending {
    uint32_t id;
    int fps;
    int encoder_rate;
  };
  std::deque<Pending> pending_;
  uint32_t last_reply_ = 0;
  bool last_accepted_ = false;
  std::optional<int> encoder_rate_;
  std::optional<int> preview_limit_;
};

}  // namespace crossdesk::gui_detail

#endif
