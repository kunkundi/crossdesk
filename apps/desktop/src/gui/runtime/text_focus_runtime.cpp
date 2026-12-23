/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-23
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef __OHOS__
#include "runtime/gui_runtime.h"

#include <algorithm>
#include <shared_mutex>
#include <system_error>

#include "screen_lock.h"

namespace crossdesk {

bool GuiRuntime::CanQueryTextFocus() const {
#ifdef __linux__
  if (greeter_) return false;
#endif
  return UserSessionFeaturesAvailable() && SupportsTextFocus();
}

void GuiRuntime::QueueTextFocus(const std::string& id, const RemoteAction& action) {
  std::optional<FocusQuery> next;
  // Keep platform accessibility and screen lock checks off the input thread.
  if (action.focus_request && UserSessionFeaturesAvailable()) {
    const bool mouse = action.type == ControlType::mouse;
    const float x = mouse ? action.m.x : action.contacts.front().x;
    const float y = mouse ? action.m.y : action.contacts.front().y;
    std::shared_lock lock(connection_status_mutex_);
    const auto epoch = controller_connection_epochs_.find(id);
    const auto output = controller_displays_.find(id);
    if (epoch != controller_connection_epochs_.end() && output != controller_displays_.end() &&
        x >= 0 && x <= 1 && y >= 0 && y <= 1) {
      const int slot = output->second.main_slot;
      const int target = mouse ? action.mouse_display : action.touch_display;
      if (target == slot || (mouse && target < 0)) {
        next = FocusQuery{id, epoch->second, action.focus_request, slot, x, y,
                          std::chrono::steady_clock::now()};
      }
    }
  }
  std::lock_guard lock(focus_mutex_);
  if (focus_stopping_ || (!next && !focus_worker_.joinable())) return;
  ++focus_revision_;
  pending_focus_ = std::move(next);
  if (!focus_worker_.joinable()) {
    try {
      focus_worker_ = std::thread(&GuiRuntime::RunTextFocus, this);
    } catch (const std::system_error&) {
      pending_focus_.reset();  // The input was already applied.
      return;
    }
  }
  focus_changed_.notify_one();
}

void GuiRuntime::RunTextFocus() {
  using namespace std::chrono_literals;
  using Clock = std::chrono::steady_clock;
  std::unique_lock lock(focus_mutex_);
  while (!focus_stopping_) {
    focus_changed_.wait(lock, [&] { return focus_stopping_ || pending_focus_.has_value(); });
    if (focus_stopping_) break;
    const auto query = std::move(*pending_focus_);
    pending_focus_.reset();
    const auto revision = focus_revision_;
    const auto cancelled = [&] { return focus_stopping_ || revision != focus_revision_; };
    const auto current = [&] {
      if (!IsAuthorizedController(query.id)) return false;
      std::shared_lock status(connection_status_mutex_);
      const auto epoch = controller_connection_epochs_.find(query.id);
      const auto output = controller_displays_.find(query.id);
      return epoch != controller_connection_epochs_.end() && epoch->second == query.epoch &&
             output != controller_displays_.end() && output->second.main_slot == query.display;
    };
    const auto expires = query.started + 800ms;
    for (auto delay : {40ms, 140ms}) {
      if (focus_changed_.wait_until(lock, query.started + delay, cancelled) || Clock::now() >= expires) break;
      lock.unlock();
      auto state = TextFocusState::unknown;
      try {
        if (current() && CanQueryTextFocus() && QueryScreenLock() != ScreenLockState::locked) {
          const auto displays = devices_.host_display_list();
          if (query.display >= 0 && size_t(query.display) < displays.size()) {
            const auto& bounds = displays[query.display];
            const int width = bounds.right - bounds.left, height = bounds.bottom - bounds.top;
            if (width > 0 && height > 0)
              state = QueryTextFocus(bounds.left + std::min(width - 1, int(query.x * width)),
                                     bounds.top + std::min(height - 1, int(query.y * height)));
          }
        }
      } catch (...) { /* Unavailable accessibility services leave the keyboard alone. */ }
      lock.lock();
      if (cancelled() || Clock::now() >= expires) break;
      // Some apps focus their editor asynchronously after the click.
      if (delay == 40ms && (state == TextFocusState::not_editable || state == TextFocusState::unknown))
        continue;
      lock.unlock();
      if (current()) {
        RemoteAction reply{};
        reply.type = ControlType::text_focus;
        reply.focus_request = query.request;
        reply.focus_display = query.display;
        reply.focus_state = state;
        const auto message = reply.to_json();
        if (!message.empty())
          SendControllerData(query.id, message.data(), message.size(), control_data_label_.c_str());
      }
      lock.lock();
      break;
    }
  }
}

void GuiRuntime::StopTextFocus() {
  {
    std::lock_guard lock(focus_mutex_);
    focus_stopping_ = true;
  }
  focus_changed_.notify_one();
  if (focus_worker_.joinable()) focus_worker_.join();
}

}  // namespace crossdesk
#endif
