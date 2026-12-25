/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-24
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "runtime/gui_runtime.h"

#include <SDL3/SDL_timer.h>

#include "platform/macos/privacy/privacy_capture_state.h"
#include "platform/macos/screen_capturer/display_resolution_mac.h"
#include "rd_log.h"

namespace crossdesk {

bool GuiRuntime::ApplyHostDisplayScale(const DisplayResolutionChange& change) {
  std::lock_guard lock(mac_display_mode_mutex);
  const auto displays = devices_.display_info_list();
  if (change.display_id < 0 || size_t(change.display_id) >= displays.size()) return false;
  const auto& source = mac_follow_.source;
  if (change.virtual_follow) {
    // The temporary output borrows the physical slot, but must only change
    // its own modes. The guard retires it when window matching ends.
    if (!source || source->display_id != change.display_id || source->display_key != change.display_key ||
        mac_follow_.pending || !mac_follow_.guard.Healthy()) return false;
    CGDirectDisplayID id = 0;
    auto native = change;
    if (!ResolveMacResolutionDisplay(displays[change.display_id], id, native.display_key) ||
        id != mac_follow_.guard.target()) return false;
    return ApplyMacDisplayResolution(displays, native);
  }
  if (source && source->display_id == change.display_id) return false;
  // Resolution and scaling are two views of the same CoreGraphics mode.
  // Share its exact pre-session snapshot regardless of which changed first.
  return display_resolution_restoration_.Apply(change.display_key,
      [&] { return CaptureMacDisplayResolution(displays, change); },
      [&] { return ApplyMacDisplayResolution(displays, change); });
}

// The UI thread owns the guard and advances one transaction at a time.
// Transport callbacks only need the public slot snapshot and pending bit.
void GuiRuntime::StopMacFollow(bool shutdown) {
  auto& session = mac_follow_;
  session.pending = true;
  session.confirmed = false;
  if (session.rollback) {
    std::lock_guard lock(mac_display_mode_mutex);
    if (!session.rollback()) LOG_WARN("Could not roll back macOS viewport");
    session.rollback = {};
  }
  session.guard.Stop(shutdown);
  if (!session.restoring) {
    session.restoring = true;
    session.deadline = SDL_GetTicks() + 6000;
    RequestMacViewportCapture(0, 0);
  }
  session.cleanup_pending = !session.guard.recovered();
  if (session.cleanup_pending && !shutdown && SDL_GetTicks() < session.deadline) return;
  // The display list may still refer to the retired temporary output.
  if (!shutdown && session.source && !ConnectedControllers().empty() &&
      !MacDisplayLease::PrivacyActive() && SDL_GetTicks() < session.deadline) {
    std::lock_guard lock(mac_display_mode_mutex);
    const auto displays = devices_.display_info_list();
    const int slot = session.source->display_id;
    CGDirectDisplayID id = 0;
    std::string key;
    if (slot < 0 || size_t(slot) >= displays.size() ||
        !ResolveMacResolutionDisplay(displays[slot], id, key) || key != session.source->display_key)
      return;
  }
  {
    std::lock_guard lock(mac_display_mode_mutex);
    session.source.reset();
  }
  session.owner.clear();
  session.peer.reset();
  session.restoring = false;
  session.revision = 0;
  if (!shutdown) devices_.CommitViewport();
  session.pending = false;
  next_display_resolution_poll_ = 0;
}

bool GuiRuntime::PollMacFollow() {
  auto& session = mac_follow_;
  if (session.restoring) {
    StopMacFollow();
    return !session.pending;
  }
  if (session.owner.empty()) {
    // A sleeping panel can take longer to return than the capture deadline.
    // Continue recovery without keeping input or publication paused.
    if (session.cleanup_pending) {
      session.guard.Stop(false);
      session.cleanup_pending = !session.guard.recovered();
    }
    return true;
  }
  const auto now = SDL_GetTicks();
  const auto& change = session.change;
  const bool shared = session.guard.running() && MacDisplayLease::PrivacyActive();
  const auto peer = session.peer.lock();
  if ((!peer || !peer->IsActive() || ControllerEvents(session.owner) != peer ||
       !IsAuthorizedController(session.owner) ||
       !CanFollowDisplay(session.owner, change.display_id)) && !shared) {
    StopMacFollow();
    return !session.pending;
  }
  if (session.guard.running() && session.guard.target() && now >= session.next_health) {
    session.next_health = now + 150;
    if (!session.guard.Healthy()) {
      StopMacFollow();
      return !session.pending;
    }
  }
  if (!session.pending) return true;
  if (now >= session.deadline) {
    LOG_WARN("macOS viewport request {} timed out", change.request_id);
    StopMacFollow();
    return !session.pending;
  }
  if (!session.revision) {
    if (!session.guard.PollStart()) {
      StopMacFollow();
      return !session.pending;
    }
    const auto target = session.guard.target();
    if (!target) return false;
    session.revision = RequestMacViewportCapture(target, target);
    session.deadline = now + 6000;
    return false;
  }
  const auto capture = GetMacPrivacyCaptureState();
  if (capture.frame_revision < session.revision) return false;
  devices_.CommitViewport();
  const auto actual = QueryHostDisplayResolutions();
  const auto* found = FindResolutionDisplay(actual, change);
  if (!found || found->current != change.resolution ||
      found->virtual_follow != change.virtual_follow) {
    StopMacFollow();
    return !session.pending;
  }
  LOG_INFO("Confirmed macOS viewport request={} slot={} desktop={}x{} pixels={}x{} virtual={}",
           change.request_id, change.display_id, found->current.width, found->current.height,
           found->pixel_size ? found->pixel_size->width : 0,
           found->pixel_size ? found->pixel_size->height : 0, found->virtual_follow);
  session.confirmed = true;
  session.rollback = {};
  session.pending = false;
  next_display_resolution_poll_ = 0;
  return true;
}

// A false result leaves this command at the front of the queue. PollMacFollow
// first verifies the new capture, even if the command's owner disconnects.
bool GuiRuntime::PrepareMacFollow(PendingDisplayResolution& command, bool& accepted) {
  auto& session = mac_follow_;
  const auto& change = command.change;
  accepted = false;
  if (command.mac_started) {
    accepted = session.confirmed && session.owner == command.remote_id &&
               session.change.request_id == change.request_id &&
               session.peer.lock() == command.source.lock();
    if (!session.guard.running()) {
      session.owner.clear();
      session.peer.reset();
    }
    return true;
  }
  if (session.source && (session.owner != command.remote_id ||
      session.source->display_key != change.display_key ||
      session.source->display_id != change.display_id)) return true;
  if (!change.virtual_follow && session.source) {
    if (!SupportsDisplayResolution(*session.source, change) ||
        MacDisplayLease::PrivacyActive() || privacy_.Engaged()) return true;
    StopMacFollow();
    return false;
  }
  if (!change.viewport_scale) {
    accepted = ApplyHostDisplayResolution(change);
    return true;
  }
  if ((privacy_.Engaged() && !MacDisplayLease::PrivacyActive()) ||
      PrivacySessionPolicy::IsWebController(command.remote_id) ||
      !CanFollowDisplay(command.remote_id, change.display_id)) return true;
  const auto displays = devices_.display_info_list();
  if (change.display_id < 0 || size_t(change.display_id) >= displays.size()) return true;
  const auto available = QueryHostDisplayResolutions();
  const auto* info = FindResolutionDisplay(available, change);
  if (!info || info->viewport_follow == ViewportFollow::none) return true;
  CGDirectDisplayID id = 0;
  std::string key;
  if (!ResolveMacResolutionDisplay(displays[change.display_id], id, key) ||
      (!session.source && key != change.display_key)) return true;

  const auto begin = [&] {
    session.owner = command.remote_id;
    session.peer = command.source;
    session.change = change;
    session.confirmed = false;
    session.revision = 0;
    session.pending = true;
    session.deadline = SDL_GetTicks() + 6000;
    devices_.ReleaseRemoteMouseButtons();
    devices_.ReleaseTouch(command.remote_id);
    keyboard_.ReleaseRemotePressedKeys(command.remote_id, "viewport_change");
  };
  if (!change.virtual_follow) {
    if (!SupportsDisplayResolution(*info, change)) return true;
    if (info->current == change.resolution) {
      accepted = true;
      return true;
    }
    begin();
    if (!ApplyHostDisplayResolution(change, std::nullopt, &session.rollback)) {
      StopMacFollow();
      return true;
    }
    session.revision = RequestMacViewportCapture(0, id);
  } else {
    const bool headless = info->viewport_follow == ViewportFollow::headless;
    if ((!headless && info->viewport_follow != ViewportFollow::isolate) ||
        !ValidMacViewport(change.resolution, 1)) return true;
    const int scale = ValidMacViewport(change.resolution, change.viewport_scale)
                          ? change.viewport_scale : 1;
    if (session.source) {
      if (session.guard.target() != id || !session.guard.Healthy()) return true;
      begin();
      {
        std::lock_guard lock(mac_display_mode_mutex);
        if (SetMacViewportMode(id, change.resolution, scale)) {
          session.revision = RequestMacViewportCapture(id, id);
        }
      }
      if (!session.revision) {
        // Never detach an output held by privacy, even for a fixed choice.
        if (MacDisplayLease::PrivacyActive() || privacy_.Engaged() || command.mac_replaced) {
          session.pending = false;
          return true;
        }
        command.mac_replaced = true;
        command.previous_mode = info->current;
        StopMacFollow();
        return false;
      }
    } else {
      if (id != CGMainDisplayID() || CGDisplayIsInMirrorSet(id) != 0 ||
          privacy_.Engaged() || MacDisplayLease::PrivacyActive() ||
          (!headless && !command.mac_replaced &&
           (SameDisplayAspect(info->current, change.resolution) ||
            SupportsDisplayResolution(*info, change)))) return true;
      MacViewportConfig config;
      config.source = id;
      config.headless = headless;
      config.scale = scale;
      config.refresh = preview_subscriptions_.CaptureFrameRate(ConnectedControllers());
      config.modes.front() = change.resolution;
      size_t pos = 1;
      for (auto hint : change.viewport_modes)
        if (pos < config.modes.size() - 1) config.modes[pos++] = hint;
      config.modes.back() = command.previous_mode;
      begin();
      std::string error;
      if (!session.guard.Start(error, &config)) {
        LOG_WARN("macOS viewport: cannot isolate output: {}", error);
        StopMacFollow();
        return true;
      }
      {
        std::lock_guard lock(mac_display_mode_mutex);
        session.source = *info;
      }
      session.deadline = SDL_GetTicks() + 11000;
    }
  }
  command.mac_started = true;
  return false;
}

}  // namespace crossdesk
