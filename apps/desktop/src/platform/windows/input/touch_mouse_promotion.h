/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-15
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _TOUCH_MOUSE_PROMOTION_H_
#define _TOUCH_MOUSE_PROMOTION_H_

#include <Windows.h>

#include <mutex>
#include <optional>
#include <utility>

namespace crossdesk {

// Windows can promote a primary touch or pen to mouse input after the target
// processes WM_POINTER. The system supplies its own dwExtraInfo in that case.
// A primary finger can promote to a left click or a press-and-hold right click.
// Never hold this lock across injection, hook chaining or other Windows calls.
class TouchMousePromotion {
 public:
  void SetEnabled(bool enabled) {
    std::lock_guard lock(mutex_);
    enabled_ = enabled;
    Reset();
  }

  void Record(const POINTER_INFO& info, POINT origin, ULONGLONG now) {
    const POINT point{origin.x + info.ptPixelLocation.x,
                      origin.y + info.ptPixelLocation.y};
    std::lock_guard lock(mutex_);
    if (!enabled_) return;
    if (info.pointerFlags & POINTER_FLAG_DOWN) {
      // A double tap can queue both contacts before the hook sees the
      // first click. Keep the preceding lift until its mouse messages arrive.
      Retire(previous_);
      if (stroke_ && stroke_->lifted)
        previous_ = stroke_;
      else
        Retire(stroke_);
      stroke_ = Stroke{info.pointerType, point, point, point,
                       static_cast<DWORD>(now), now};
    } else if (stroke_ && !stroke_->lifted && stroke_->type == info.pointerType) {
      stroke_->previous = stroke_->last;
      stroke_->last = point;
      stroke_->time = now;
      stroke_->lifted = (info.pointerFlags & POINTER_FLAG_UP) != 0;
    }
  }

  void Cancel() {
    std::lock_guard lock(mutex_);
    Reset();
  }

  // The hook thread reconciles a cancelled press or a missing promoted up
  // outside the callback. Pointer-aware targets never need a mouse release.
  DWORD TakePendingReleaseFlags(ULONGLONG now) {
    std::lock_guard lock(mutex_);
    Expire(previous_, now);
    Expire(stroke_, now);
    return std::exchange(pending_release_flags_, 0);
  }

  bool Accept(WPARAM message, const MSLLHOOKSTRUCT& mouse, ULONGLONG now) {
    // MI_WP_SIGNATURE is shared by touch and pen. Bit 7 distinguishes
    // the device, and the low seven bits identify the cursor.
    const bool right = message == WM_RBUTTONDOWN || message == WM_RBUTTONUP;
    if (!(mouse.flags & LLMHF_INJECTED) ||
        (mouse.dwExtraInfo & 0xffffff00u) != 0xff515700u ||
        (!right && message != WM_MOUSEMOVE && message != WM_LBUTTONDOWN &&
         message != WM_LBUTTONUP))
      return false;

    const POINTER_INPUT_TYPE type = (mouse.dwExtraInfo & 0x80u) ? PT_TOUCH : PT_PEN;
    if (right && type != PT_TOUCH) return false;
    std::lock_guard lock(mutex_);
    if (!stroke_ || pending_release_flags_) return false;
    // MSLLHOOKSTRUCT timestamps use the low 32 bits of system uptime.
    // Keep the owner of a down. Use the device type to break timestamp ties
    // when a finger and a pen tap in the same tick.
    const bool prior = previous_ &&
        (previous_->press || static_cast<LONG>(mouse.time - stroke_->start) < 0 ||
         (mouse.time == stroke_->start && type != stroke_->type));
    auto& slot = prior ? previous_ : stroke_;
    auto& stroke = *slot;
    if (stroke.type != type) return false;
    const auto cursor = mouse.dwExtraInfo & 0x7fu;
    if (stroke.press && stroke.press->cursor != cursor) return false;
    // Allow delayed promotion at lift and one frame of motion still in flight.
    if (now - stroke.time > kPromotionDelayMs ||
        static_cast<LONG>(mouse.time - stroke.start) < 0 ||
        (!Near(mouse.pt, stroke.last) && !Near(mouse.pt, stroke.previous) &&
         (stroke.press || !Near(mouse.pt, stroke.down))))
      return false;
    if (message == WM_MOUSEMOVE) return true;
    const DWORD release_flag = right ? MOUSEEVENTF_RIGHTUP : MOUSEEVENTF_LEFTUP;
    if (message == WM_LBUTTONDOWN || message == WM_RBUTTONDOWN) {
      if (stroke.press) return false;
      if (!prior) previous_.reset();
      stroke.press = Press{cursor, release_flag};
    } else {
      if (!stroke.press || stroke.press->release_flag != release_flag || !stroke.lifted)
        return false;
      slot.reset();
    }
    return true;
  }

 private:
  static constexpr ULONGLONG kPromotionDelayMs = 150;

  static bool Near(POINT a, POINT b) {
    // Allow one physical pixel of rounding on a scaled display.
    const auto dx = static_cast<LONGLONG>(a.x) - b.x;
    const auto dy = static_cast<LONGLONG>(a.y) - b.y;
    return dx >= -1 && dx <= 1 && dy >= -1 && dy <= 1;
  }

  struct Press {
    ULONG_PTR cursor;
    DWORD release_flag;
  };

  struct Stroke {
    POINTER_INPUT_TYPE type;
    POINT down;
    POINT previous;
    POINT last;
    DWORD start;
    ULONGLONG time;
    bool lifted = false;
    std::optional<Press> press{};
  };

  void Retire(std::optional<Stroke>& stroke) {
    if (stroke && stroke->press) pending_release_flags_ |= stroke->press->release_flag;
    stroke.reset();
  }

  void Expire(std::optional<Stroke>& stroke, ULONGLONG now) {
    if (stroke && stroke->lifted && now >= stroke->time &&
        now - stroke->time > kPromotionDelayMs)
      Retire(stroke);
  }

  void Reset() {
    Retire(previous_);
    Retire(stroke_);
  }

  std::mutex mutex_;
  bool enabled_ = false;
  DWORD pending_release_flags_ = 0;
  std::optional<Stroke> previous_;
  std::optional<Stroke> stroke_;
};

inline TouchMousePromotion touch_mouse_promotion;

}  // namespace crossdesk

#endif
