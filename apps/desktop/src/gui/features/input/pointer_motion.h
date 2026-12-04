/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-21
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _POINTER_MOTION_H_
#define _POINTER_MOTION_H_

#include <algorithm>

#include "rendering/video_geometry.h"

namespace crossdesk {

class PointerMotion {
 public:
  void Start(VideoPoint local, const VideoBounds& bounds) {
    const auto point = bounds.Clamp(local);
    x_ = point.x;
    y_ = point.y;
    overrun_x_ = overrun_y_ = 0;
    bounds_ = bounds;
    previous_ = local;
  }

  VideoPoint Update(VideoPoint local, const VideoBounds& bounds, int percent) {
    if (!previous_ || bounds != bounds_) {
      Start(local, bounds);
      return Position();
    }
    const auto previous = *previous_;
    previous_ = local;
    return Move(local.x - previous.x, local.y - previous.y, bounds, percent);
  }

  VideoPoint Move(double dx, double dy, const VideoBounds& bounds, int percent) {
    if (bounds != bounds_) Start(Position(), bounds);
    const auto last = bounds.LastPoint();
    const double gain = percent / 100.0;
    MoveAxis(dx * gain, bounds.left, last.x, x_, overrun_x_);
    MoveAxis(dy * gain, bounds.top, last.y, y_, overrun_y_);
    return Position();
  }

  VideoPoint Position() const {
    return {static_cast<float>(x_), static_cast<float>(y_)};
  }

  VideoPoint ProjectedPosition() const {
    return {static_cast<float>(x_ + overrun_x_), static_cast<float>(y_ + overrun_y_)};
  }

  std::optional<VideoEdge> ExitEdge() const {
    constexpr double kReleaseDistance = 8;
    const auto x = std::abs(overrun_x_);
    const auto y = std::abs(overrun_y_);
    if (std::max(x, y) < kReleaseDistance) return std::nullopt;
    if (x >= y) return overrun_x_ < 0 ? VideoEdge::Left : VideoEdge::Right;
    return overrun_y_ < 0 ? VideoEdge::Top : VideoEdge::Bottom;
  }

 private:
  static void MoveAxis(double delta, double first, double last, double& position, double& overrun) {
    if (delta == 0) return;
    const double target = position + delta;
    position = std::clamp(target, first, last);
    const double residual = target - position;
    overrun = residual * overrun > 0 ? overrun + residual : residual;
  }

  std::optional<VideoPoint> previous_;
  VideoBounds bounds_{};
  double x_ = 0, y_ = 0;
  double overrun_x_ = 0, overrun_y_ = 0;
};

}  // namespace crossdesk

#endif
