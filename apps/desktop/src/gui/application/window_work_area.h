/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-17
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _WINDOW_WORK_AREA_H_
#define _WINDOW_WORK_AREA_H_

#include <SDL3/SDL.h>
#include <slint.h>

#include <chrono>
#include <vector>

#include "application/window_geometry.h"
#include "application/window_presentation.h"
#if defined(__APPLE__)
#include "platform/window_drag.h"
#endif

namespace crossdesk::window_work_area {

using window_geometry::PhysicalPosition;
using window_geometry::PlacementRequest;
using window_geometry::Point;
using window_geometry::PreferredSizeKeeper;
using window_geometry::Size;
using window_geometry::WorkArea;

inline bool CanPosition([[maybe_unused]] const slint::Window& window) {
#if defined(__linux__) && !defined(__OHOS__)
  // The compositor owns top-level positions on Wayland.
  if (window.wayland_surface()) return false;
  const char* driver = SDL_GetCurrentVideoDriver();
  return driver && SDL_strcmp(driver, "wayland") != 0;
#else
  return true;
#endif
}

inline float DesktopScale([[maybe_unused]] SDL_DisplayID display,
                          [[maybe_unused]] float scale) {
#if defined(__APPLE__)
  return 1;  // SDL and AppKit use points, even on Retina displays.
#else
  const auto* mode = SDL_GetDesktopDisplayMode(display);
  const float density = mode && mode->pixel_density > 0 ? mode->pixel_density : 1;
  return std::max(1.0f, scale) / density;
#endif
}

inline SDL_DisplayID DisplayOf(const slint::Window& window) {
  if (!CanPosition(window)) return SDL_GetPrimaryDisplay();
  const auto position = window.position();
  const auto size = window.size();
#if defined(__APPLE__)
  const float scale = std::max(1.0f, window.scale_factor());
#else
  constexpr float scale = 1;
#endif
  const SDL_Point center{int(std::lround((position.x + size.width / 2.0f) / scale)),
                         int(std::lround((position.y + size.height / 2.0f) / scale))};
  const auto display = SDL_GetDisplayForPoint(&center);
  return display ? display : SDL_GetPrimaryDisplay();
}

inline std::optional<WorkArea> Query(SDL_DisplayID display, float scale) {
  SDL_Rect bounds{};
  if (!display || !SDL_GetDisplayUsableBounds(display, &bounds) ||
      bounds.w <= 0 || bounds.h <= 0) return std::nullopt;
  return WorkArea{{bounds.x, bounds.y, bounds.w, bounds.h},
                  DesktopScale(display, scale)};
}

inline Size NativeFrame([[maybe_unused]] const slint::Window& window,
                        [[maybe_unused]] bool custom_titlebar) {
#if defined(_WIN32)
  const auto hwnd = window.win32_hwnd();
  RECT outer{}, client{};
  if (hwnd && GetWindowRect(hwnd, &outer) && GetClientRect(hwnd, &client) &&
      client.right > 0 && client.bottom > 0) {
    const float scale = std::max(1.0f, window.scale_factor());
    return {(outer.right - outer.left - client.right) / scale,
            (outer.bottom - outer.top - client.bottom) / scale};
  }
  const auto frame = EstimateWindowsFrame(window);
  return {frame.width, frame.height};
#elif defined(__APPLE__)
  return {0, MainWindowInitialPositionYOffset()};
#else
  // Client-side titlebars and native button overlays already occupy the canvas.
  return custom_titlebar ? Size{} : Size{16, 40};
#endif
}

inline Size CurrentSize(const slint::Window& window) {
  const auto size = window.size();
  const float scale = std::max(1.0f, window.scale_factor());
  return {size.width / scale, size.height / scale};
}

inline void SetPosition(slint::Window& window, PhysicalPosition position) {
  if (!CanPosition(window)) return;
#if defined(__APPLE__)
  const float inset = window.appkit_view() ? 0 : MainWindowInitialPositionYOffset();
  const auto actual = window.position();
  const float scale = std::max(1.0f, window.scale_factor());
  if (inset || std::abs(position.x * scale - actual.x) > 1 ||
      std::abs(position.y * scale - actual.y) > 1)
    window.set_position(slint::LogicalPosition({float(position.x), position.y + inset}));
#else
  const slint::PhysicalPosition target({position.x, position.y});
  if (window.position() != target) window.set_position(target);
#endif
}

template <typename Component>
void SetLimits(const Component& component, Size available) {
  component->set_work_area_width(available.width);
  component->set_work_area_height(available.height);
}

// Resolve saved logical coordinates before the native window has a scale.
// Record the destination so later DPI updates keep the same monitor.
inline SDL_DisplayID TargetDisplay(SDL_DisplayID fallback, PlacementRequest& request) {
  if (!request.position) return fallback;
  int count = 0;
  auto* displays = SDL_GetDisplays(&count);
  std::vector<WorkArea> areas;
  for (int i = 0; displays && i < count; ++i) {
    areas.push_back(Query(displays[i], SDL_GetDisplayContentScale(displays[i]))
                        .value_or(WorkArea{}));
  }
  const auto chosen = SavedDisplay(areas, request);
  if (!chosen) request.position.reset();
  const auto display = chosen ? displays[*chosen] : fallback;
  SDL_free(displays);
  return display;
}

// Track the work area separately for each visible window. Only refit after
// a settled move to another display or a work area / DPI change, so ordinary
// user drags and resizes are left alone.
class WindowFit {
 public:
  void Remember(SDL_DisplayID display, const WorkArea& area) {
    target_display = display;
    last_area_ = area;
  }

  std::optional<WorkArea> Changed(const slint::Window& window, bool move_finished = false) {
    const auto now = std::chrono::steady_clock::now();
    if (!move_finished && now < next_check_) return std::nullopt;
    next_check_ = now + std::chrono::milliseconds(350);
    if (window.is_minimized()) return std::nullopt;
    const auto position = window.position();
    if (!last_position_ || *last_position_ != position) {
      last_position_ = position;
      if (!move_finished) return std::nullopt;
    }
    const auto display = DisplayOf(window);
    const auto area = Query(display, window.scale_factor());
    if (!area || (display == target_display && area == last_area_)) return std::nullopt;
    Remember(display, *area);
    return area;
  }

  // Center on an explicit display without anchoring to a window on another monitor.
  template <typename Component>
  bool CenterOnDisplay(const Component& component, SDL_DisplayID display, Size size) {
    if (!display || !CanPosition(component->window())) return false;
    const auto area = Query(display, SDL_GetDisplayContentScale(display));
    if (!area) return false;
    Remember(display, *area);
    Apply(component, *area, size, nullptr, false);
    return true;
  }

  // Open centered, or keep the current anchor when moving between displays.
  template <typename Component>
  void Fit(const Component& component, const WorkArea& area, Size requested,
           const slint::Window* center_on = nullptr) {
    Apply(component, area, requested, center_on, !center_on);
  }

  SDL_DisplayID target_display = 0;
  PreferredSizeKeeper preferred;

 private:
  template <typename Component>
  void Apply(const Component& component, const WorkArea& area, Size requested,
             [[maybe_unused]] const slint::Window* center_on, bool keep_position) {
    auto& window = component->window();
    PlacementRequest request;
    bool custom_titlebar = false;
    if constexpr (requires { component->get_client_titlebar_height(); })
      custom_titlebar = component->get_client_titlebar_height() > 0;
    else if constexpr (requires { component->get_custom_titlebar(); })
      custom_titlebar = component->get_custom_titlebar();
    request.frame = NativeFrame(window, custom_titlebar);
    request.client = requested;
    if (keep_position && CanPosition(window)) {
      const auto position = window.position();
      request.position = Point{position.x / area.scale, position.y / area.scale};
    }
    SetLimits(component, area.ClientLimit(request.frame));
    const auto fitted = PlaceWindow(area, request);
    const auto current = CurrentSize(window);
    const auto client = fitted.client;
    preferred.NoteFitted(fitted.clamped ? std::optional(client) : std::nullopt);
    preferred.NoteHostResize(current, client);
#if defined(_WIN32)
    // Move and size in one native operation after the HWND has its real frame.
    if (center_on && CenterWindowOnMonitor(window, *center_on, requested.width, requested.height))
      return;
#endif
    if (current.width != client.width || current.height != client.height)
      window.set_size(slint::LogicalSize({client.width, client.height}));
#if defined(__APPLE__)
    if (center_on == &window && CenterNativeWindowOnScreen(window.appkit_view())) return;
#endif
    SetPosition(window, fitted.position);
  }

  std::chrono::steady_clock::time_point next_check_{};
  std::optional<slint::PhysicalPosition> last_position_;
  std::optional<WorkArea> last_area_;
};

}  // namespace crossdesk::window_work_area

#endif
