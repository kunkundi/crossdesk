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
void GuiRuntime::StopMacFollow(bool shutdown, bool replacing) {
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
    if (replacing) session.windows.Pause();
    else session.windows.Restore(false);
    session.restoring = true;
    session.deadline = SDL_GetTicks() + 6000;
    session.revision = RequestMacViewportCapture(0, session.source_id);
  }
  session.cleanup_pending = !session.guard.recovered();
  const bool can_wait = !shutdown && SDL_GetTicks() < session.deadline;
  if (session.cleanup_pending && can_wait) return;
  // CoreGraphics can report the original panel as active before SCK stops
  // the retired stream. Keep the next resize queued through that 0x0 gap.
  const bool restoring_source = can_wait && session.source && !ConnectedControllers().empty() &&
                                !MacDisplayLease::PrivacyActive();
  if (restoring_source && GetMacPrivacyCaptureState().frame_revision < session.revision) return;
  if (!shutdown) devices_.CommitViewport();
  if (restoring_source) {
    const auto displays = QueryHostDisplayResolutions();
    const auto* restored = FindResolutionDisplay(displays, session.change);
    if (!restored || restored->modes.empty() || !ValidDisplayResolution(restored->current)) return;
  }
  {
    std::lock_guard lock(mac_display_mode_mutex);
    session.source.reset();
    session.source_id = 0;
  }
  session.history = {};
  session.startup_scale = 0;
  session.owner.clear();
  session.peer.reset();
  session.restoring = false;
  session.revision = 0;
  session.pending = false;
  next_display_resolution_poll_ = 0;
}

bool GuiRuntime::PollMacFollow() {
  auto& session = mac_follow_;
  if (session.restoring) {
    StopMacFollow();
    return !session.pending;
  }
  session.windows.Poll();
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
       !CanFollowDisplay(session.owner, change.display_id, true)) && !shared) {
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
  // A stream may restart again between the frame callback and this poll.
  // The existing capture deadline also bounds the wait for its mode list.
  if (!found) return false;
  // A late layout change can reset the mode even after the guard checked
  // it. Repair only a new, still-isolated output, once, within the original
  // capture deadline. Never acknowledge a frame from before the repair.
  const int startup_scale = session.startup_scale;
  session.startup_scale = 0;
  if (startup_scale && found->virtual_follow && change.virtual_follow &&
      found->current != change.resolution && !shared && session.guard.Healthy()) {
    const auto target = session.guard.target();
    std::lock_guard lock(mac_display_mode_mutex);
    if (target == capture.follow_target && CGDisplayIsMain(target) == 1 &&
        SetMacViewportMode(target, change.resolution, startup_scale)) {
      LOG_INFO("macOS viewport request={} restored display={} from {}x{} to {}x{} after promotion",
               change.request_id, target, found->current.width, found->current.height,
               change.resolution.width, change.resolution.height);
      session.revision = RequestMacViewportCapture(target, target);
      return false;
    }
  }
  if (found->current != change.resolution || found->virtual_follow != change.virtual_follow) {
    StopMacFollow();
    return !session.pending;
  }
  LOG_INFO("Confirmed macOS viewport request={} slot={} desktop={}x{} pixels={}x{} virtual={}",
           change.request_id, change.display_id, found->current.width, found->current.height,
           found->pixel_size ? found->pixel_size->width : 0,
           found->pixel_size ? found->pixel_size->height : 0, found->virtual_follow);
  if (found->virtual_follow) session.history.Remember(found->current);
  session.windows.Follow(found->virtual_follow ? session.guard.target() : CGMainDisplayID(),
                         found->current.width, found->current.height);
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
  if (change.display_id >= 0 && change.display_id == devices_.ExtendedDisplaySlot()) {
    if (change.virtual_follow) return true;
    if (!change.viewport_scale) {
      accepted = ApplyHostDisplayResolution(change);
      return true;
    }
    auto& ext = extension_;
    const auto now = SDL_GetTicks();
    const auto available = QueryHostDisplayResolutions();
    const auto* info = FindResolutionDisplay(available, change);
    const auto id = ext.display.ExtensionId();
    if (!id || !info || !info->independent_resize || !ValidMacViewport(change.resolution, 1) ||
        !CanFollowDisplay(command.remote_id, change.display_id) ||
        PrivacySessionPolicy::IsWebController(command.remote_id)) {
      ext.replacement.Release();
      return true;
    }
    const int scale = ValidMacViewport(change.resolution, change.viewport_scale)
                          ? change.viewport_scale : 1;
    const auto select = [&](CGDirectDisplayID output, bool allow_fallback = false) {
      std::lock_guard lock(mac_display_mode_mutex);
      return SetMacViewportMode(output, change.resolution, scale) ||
             (allow_fallback && scale == 2 && SetMacViewportMode(output, change.resolution, 1));
    };
    if (!command.mac_replaced) {
      ext.replacement.Release();
      if (select(id)) {
        accepted = true;
        ext.next_probe = 0;
        return true;
      }
      ext.resize_deadline = now + 6000;
      command.mac_replaced = true;
    }
    if (now >= ext.resize_deadline) {
      ext.replacement.Release();
      return true;
    }
    if (const auto output = ext.replacement.ExtensionId()) {
      if (CGDisplayIsMain(output) || !select(output, true)) return false;
      const auto bounds = CGDisplayBounds(output);
      if (CGRectGetWidth(bounds) != change.resolution.width ||
          CGRectGetHeight(bounds) != change.resolution.height) return false;
      // Keep the slot and its subscribers through the change of native ID.
      DisplayInfo next{reinterpret_cast<void*>(uintptr_t(output)), kCrossDeskVirtualDisplayName,
                       false, int(CGRectGetMinX(bounds)), int(CGRectGetMinY(bounds)),
                       int(CGRectGetMaxX(bounds)), int(CGRectGetMaxY(bounds))};
      if (!devices_.SetExtendedDisplay(next)) return false;
      ext.history.Remember(info->current);
      ext.display.Swap(ext.replacement);
      ext.resize_deadline = 0;
      ext.replacement.Release();
      ext.next_probe = 0;
      accepted = true;
      return true;
    }
    // A recently retired serial may still be registered with WindowServer.
    MacViewportConfig config;
    config.requested = change.resolution;
    config.scale = scale;
    config.history = ext.history;
    config.history.Remember(info->current);
    config.hints = {DisplayResolution{1920, 1080}, DisplayResolution{1280, 720}};
    ext.replacement.CreateReplacement(id, config);
    command.next_check = now + 100;
    return false;
  }
  if (session.source && (session.owner != command.remote_id ||
      session.source->display_key != change.display_key ||
      session.source->display_id != change.display_id)) return true;
  if (!change.virtual_follow && session.source) {
    if (!SupportsDisplayResolution(*session.source, change) ||
        MacDisplayLease::PrivacyActive() || privacy_.Engaged()) return true;
    StopMacFollow(false, change.viewport_scale != 0);
    return false;
  }
  if (!change.viewport_scale) {
    accepted = ApplyHostDisplayResolution(change);
    if (accepted) {
      const auto displays = devices_.display_info_list();
      if (change.display_id >= 0 && size_t(change.display_id) < displays.size() &&
          reinterpret_cast<uintptr_t>(displays[change.display_id].handle) == CGMainDisplayID())
        session.windows.Restore(false);
    }
    return true;
  }
  if (PrivacySessionPolicy::IsWebController(command.remote_id) ||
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
    session.windows.Pause();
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
      // Returning from a virtual display can already have restored this mode.
      session.windows.Follow(id, info->current.width, info->current.height);
      accepted = true;
      return true;
    }
    if (!session.windows.Capture(id)) return false;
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
      if (!session.windows.Capture(id)) return false;
      begin();
      {
        std::lock_guard lock(mac_display_mode_mutex);
        if (SetMacViewportMode(id, change.resolution, scale)) {
          session.revision = RequestMacViewportCapture(id, id);
        }
      }
      if (session.revision) {
        LOG_INFO("macOS viewport request={} reused display={} desktop={}x{} scale={}",
                 change.request_id, id, change.resolution.width, change.resolution.height, scale);
      } else {
        // A shared guard retains the physical snapshot and replaces just
        // its virtual output. Wait for its new ID before requesting a frame.
        if (MacDisplayLease::PrivacyActive()) {
          MacViewportConfig config;
          config.source = id;
          config.scale = scale;
          config.refresh = preview_subscriptions_.CaptureFrameRate(ConnectedControllers());
          config.requested = change.resolution;
          config.history = session.history;
          config.history.Remember(info->current);
          if (session.guard.Resize(config)) {
            session.deadline = SDL_GetTicks() + 11000;
            command.mac_started = true;
            return false;
          }
          session.pending = false;
          return true;
        }
        if (privacy_.Engaged() || command.mac_replaced) {
          session.pending = false;
          return true;
        }
        LOG_INFO("macOS viewport request={} rebuilding display={} for {}x{} scale={}",
                 change.request_id, id, change.resolution.width, change.resolution.height, scale);
        command.mac_replaced = true;
        // Transfer history with this command only. A disconnect or a stale
        // request discards it, even while the old guard is still retiring.
        command.mac_history = session.history;
        command.mac_history.Remember(info->current);
        StopMacFollow(false, true);
        return false;
      }
    } else {
      const bool shared = info->virtual_follow && MacDisplayLease::PrivacyActive() &&
                          GetMacPrivacyCaptureState().display_off_target == id;
      if (CGDisplayIsMain(id) != 1 || CGDisplayIsInMirrorSet(id) != 0 ||
          (!shared && (privacy_.Engaged() || MacDisplayLease::PrivacyActive())) ||
          (!shared && !headless && !command.mac_replaced &&
           (SameDisplayAspect(info->current, change.resolution) ||
            SupportsDisplayResolution(*info, change)))) return true;
      if (!session.windows.Capture(id)) return false;
      MacViewportConfig config;
      config.source = id;
      config.headless = headless;
      config.scale = scale;
      config.refresh = preview_subscriptions_.CaptureFrameRate(ConnectedControllers());
      config.requested = change.resolution;
      std::copy_n(change.viewport_modes.begin(),
                  std::min(config.hints.size(), change.viewport_modes.size()), config.hints.begin());
      config.history = command.mac_history;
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
        session.source_id = id;
      }
      session.history = command.mac_history;
      session.startup_scale = scale;
      session.deadline = SDL_GetTicks() + 11000;
    }
  }
  command.mac_started = true;
  return false;
}

}  // namespace crossdesk
