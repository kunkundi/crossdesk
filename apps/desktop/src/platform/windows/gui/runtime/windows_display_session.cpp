/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-26
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "runtime/gui_runtime.h"

#include <SDL3/SDL_timer.h>

#include "interactive_desktop.h"
#include "platform/windows/screen_capturer/display_resolution_win.h"
#include "rd_log.h"

namespace crossdesk {
namespace {
// Include the previous size for a fast return from fullscreen.
std::vector<DisplayResolution> ViewportModes(const DisplayResolutionChange &change,
                                             DisplayResolution previous) {
  auto modes = change.viewport_modes;
  if (ValidVirtualFollowResolution(previous) && previous != change.resolution &&
      std::find(modes.begin(), modes.end(), previous) == modes.end())
    modes.push_back(previous);
  return modes;
}
}  // namespace

bool GuiRuntime::ApplyHostDisplayScale(const DisplayResolutionChange &change) {
  const auto displays = devices_.display_info_list();
  std::lock_guard lock(windows_display_mode_mutex);
  if (!IsCurrentSessionUserDesktopActive() || change.display_id < 0 ||
      change.display_id >= int(displays.size())) return false;
  std::wstring device;
  std::string key;
  if (!ResolveWindowsResolutionDisplay(displays[change.display_id], device, key)) return false;
  const auto &source = virtual_follow_.source;
  if (change.virtual_follow) {
    if (!source || virtual_follow_.phase != VirtualFollow::Phase::live ||
        source->display_id != change.display_id || source->display_key != change.display_key ||
        !key.starts_with(kVddPrivacyKey) || !IsManagedVddKey(key)) return false;
  } else if (key != change.display_key || (source && source->display_id == change.display_id)) {
    return false;
  }
  const int current = WindowsDisplayScalePercent(device);
  const int percent = change.scale_percent;
  const auto options = WindowsDisplayScaleOptions(device, current);
  if (!std::binary_search(options.begin(), options.end(), percent)) return false;
  if (current == percent) return true;
  if (IsManagedVddKey(key)) {
    auto& scale = key.starts_with(kVddExtendedKey) ? extension_.scale : vdd_scale_override_;
    return scale.Change(device, current, percent);
  }

  // Windows persists per-monitor scaling. Journal physical outputs before
  // changing them so an interrupted session can also restore the original.
  return display_scale_restoration_.Prepare(key, {{uint64_t(current)}, {uint64_t(percent)}}) &&
         SameWindowsResolutionDevice(device, key, {}) &&
         SetWindowsDisplayScale(device, current, percent);
}

void GuiRuntime::SetVirtualFollowFailed(bool failed) {
  auto &session = virtual_follow_;
  const auto connection = failed ? session.connection : 0;
  if (session.failed_connection.exchange(connection) != connection)
    display_geometry_changed_ = true;
}

void GuiRuntime::StopVirtualFollow() {
  auto &session = virtual_follow_;
  session.following = false;
  if (session.phase != VirtualFollow::Phase::restoring) {
    std::lock_guard lock(windows_display_mode_mutex);
    vdd_scale_override_.Restore();
    LOG_INFO("Display resolution: restoring the physical desktop after virtual follow");
    session.phase = VirtualFollow::Phase::restoring;
  }
  session.guard.Stop(0);
  if (session.guard.active()) return;
  {
    std::lock_guard lock(windows_display_mode_mutex);
    session.source.reset();
  }
  session.owner.clear();
  session.deadline = SDL_GetTicks() + 3000;
  next_display_resolution_poll_ = 0;
}

void GuiRuntime::PollVirtualFollow() {
  auto &session = virtual_follow_;
  const auto phase = session.phase.load();
  if (phase == VirtualFollow::Phase::inactive) return;
  const auto now = SDL_GetTicks();
  if (phase == VirtualFollow::Phase::restoring) {
    if (session.guard.active()) StopVirtualFollow();
    if (session.guard.active()) return;
    // The capture thread may still have the IDD's handle in the old slot
    // for one topology probe after Windows has restored the physical paths.
    if (now < session.deadline && !ConnectedControllers().empty() &&
        GetWindowsPrivacyOutputState() == PrivacyOutputState::inactive) {
      const auto displays = QueryHostDisplayResolutions();
      if (std::none_of(displays.begin(), displays.end(), [](const auto &display) {
            return display.supports_virtual_follow;
          })) return;
    }
    session.phase = VirtualFollow::Phase::inactive;
    return;
  }
  const auto health = session.guard.Poll();
  // A privacy-only guard has no remaining owner after a local unlock.
  // The worker can still be acquiring the named lease on the first tick.
  const bool reserved = privacy_display_.state == WindowsPrivacyDisplay::State::shared ||
                        frontend_preparing_display_off_ || WindowsPrivacyUsesVirtualFollow();
  // While privacy shares this guard, a change of viewer must not light up
  // the physical outputs. The last disconnect still stops the owner above.
  if (!health.failure.empty() ||
      (!reserved && (!session.following || !CanFollowDisplay(session.owner, session.source->display_id, true)))) {
    LOG_INFO("Display resolution: virtual follow ended, reason={}",
             !health.failure.empty() ? health.failure : "session changed");
    if (session.following && phase == VirtualFollow::Phase::starting && !health.failure.empty())
      SetVirtualFollowFailed(true);
    StopVirtualFollow();
    return;
  }
  if (phase == VirtualFollow::Phase::live) return;
  const bool shared = phase == VirtualFollow::Phase::resizing ||
                      phase == VirtualFollow::Phase::awaiting_frame;
  const auto frame = privacy_.LocalDisplayFrame();
  // A late frame from the old output can remain the latest sample for
  // many ticks. Limit fallback mode enumeration, never the expected frame.
  const bool expected = frame.Matches(session.target);
  if (health.ready && frame.sequence != session.previous_frame &&
      (expected || (shared && now >= session.next_fallback_probe))) {
    if (!expected) session.next_fallback_probe = now + 100;
    for (const auto &display : QueryHostDisplayResolutions()) {
      if (!display.virtual_follow || display.display_id != session.source->display_id ||
          !frame.Matches(display.current)) continue;
      // A failed shared resize can leave the isolated primary at a different
      // size. Publish that actual mode and reject the original request.
      session.target = display.current;
      session.next_fallback_probe = 0;
      LOG_INFO("Display resolution: confirmed virtual desktop {}x{} on slot {}",
               display.current.width, display.current.height, display.display_id);
      session.phase = VirtualFollow::Phase::live;
      SetVirtualFollowFailed(false);
      session.guard.ConfirmFollowCapture();
      return;
    }
  }
  if (now < session.deadline) return;
  if (shared && reserved) {
    if (!health.ready || phase == VirtualFollow::Phase::awaiting_frame) return;
    LOG_WARN("Display resolution: shared resize timed out, awaiting isolated frame");
    session.phase = VirtualFollow::Phase::awaiting_frame;
    return;
  }
  LOG_INFO("Display resolution: virtual follow ended, reason=capture timed out");
  if (session.following && phase == VirtualFollow::Phase::starting) SetVirtualFollowFailed(true);
  StopVirtualFollow();
}

// Decide on the device thread, after startup preferences and before publishing
// any new geometry. The worker only acquires privacy after this handoff.
void GuiRuntime::SyncPrivacyDisplay() {
  using State = WindowsPrivacyDisplay::State;
  auto state = privacy_display_.state.load();
  auto &session = virtual_follow_;
  if (state != State::requested) privacy_output_request_ = 0;
  if (state == State::releasing) {
    if (!session.following && session.guard.active()) {
      StopVirtualFollow();
      if (session.guard.active()) return;
    }
    privacy_display_.state = State::idle;
    return;
  }
  if (state != State::requested || extension_.pending || extension_.resizing) return;
  const auto controllers = ConnectedControllers();
  if (!session.guard.active() && controllers.size() == 1 && IsAuthorizedController(controllers.front())) {
    const auto &owner = controllers.front();
    if (UsesHostMirror(owner)) {
      if (!local_display_off_pending_sent_.value_or(false) || RequestHostPrivacyDisplay(owner)) return;
      privacy_output_request_ = 0;
    } else {
      PreparePrivacyDisplay(owner);
    }
  }
  // Cancellation may have arrived during monitor enumeration or guard startup.
  const bool shared = session.guard.active();
  if (!privacy_display_.state.compare_exchange_strong(state, shared ? State::shared : State::standalone)
      && shared && !session.following)
    StopVirtualFollow();
}

bool GuiRuntime::PreparePrivacyDisplay(const std::string &owner) {
  if (virtual_follow_.guard.active()) return true;
  if (virtual_follow_.Transitioning()) return false;
  const auto displays = QueryHostDisplayResolutions();
  const auto source = std::find_if(displays.begin(), displays.end(), [](const auto &display) {
    return display.supports_virtual_follow && ValidVirtualFollowResolution(display.current);
  });
  return source != displays.end() && StartVirtualFollow(owner, *source, nullptr);
}

bool GuiRuntime::StartVirtualFollow(const std::string &owner, const DisplayResolutionInfo &source,
                                    const DisplayResolutionChange *follow) {
  auto &session = virtual_follow_;
  if (!IsCurrentSessionUserDesktopActive() || UsesHostMirror(owner) ||
      PrivacySessionPolicy::IsWebController(owner) || !CanFollowDisplay(owner, source.display_id, !follow) ||
      GetWindowsPrivacyOutputState() != PrivacyOutputState::inactive ||
      extension_.pending ||
      (follow && (privacy_.PreparingDisplayOff() || frontend_preparing_display_off_))) return false;
  std::wstring device;
  std::string key;
  if (!QueryAttachedPhysicalDisplayMode(&device).width ||
      !WindowsResolutionDeviceKey(device, key) || key != source.display_key) return false;

  {
    std::shared_lock lock(connection_status_mutex_);
    const auto connection = controller_connection_epochs_.find(owner);
    if (connection == controller_connection_epochs_.end()) return false;
    session.connection = connection->second;
  }
  const auto target = follow ? follow->resolution : source.current;
  const auto frame = privacy_.LocalDisplayFrame().sequence;
  std::string error;
  // Window matching can run on the first frame, before anyone can answer UAC.
  if (!session.guard.Start(error, target, /*allow_setup=*/!follow,
                           follow ? follow->viewport_modes : std::vector<DisplayResolution>{})) {
    LOG_WARN("Display resolution: cannot start virtual display, error={}", error);
    if (follow) SetVirtualFollowFailed(true);
    return false;
  }
  {
    std::lock_guard lock(windows_display_mode_mutex);
    session.source = source;
  }
  session.owner = owner;
  session.following = follow != nullptr;
  session.target = target;
  session.previous_frame = frame;
  session.deadline = SDL_GetTicks() + 20000;
  session.phase = VirtualFollow::Phase::starting;
  LOG_INFO("Display resolution: starting {} on slot {} at {}x{}",
           follow ? "window matching" : "privacy", source.display_id, target.width, target.height);
  return true;
}

// A live output has just two destinations: keep it for privacy/window
// matching, or return to the physical desktop for a fixed choice.
bool GuiRuntime::PrepareVirtualFollow(PendingDisplayResolution &command) {
  if (command.virtual_started || command.verify_until) return true;
  // Serialize topology mutations without dropping the requested viewport.
  if (extension_.pending || extension_.resizing) return false;
  auto &session = virtual_follow_;
  const auto &change = command.change;
  if (command.extension_started) return true;
  if (change.display_id >= 0 && change.display_id == devices_.ExtendedDisplaySlot()) {
    const auto available = QueryHostDisplayResolutions();
    const auto* info = FindResolutionDisplay(available, change);
    if (!info || !info->independent_resize || change.virtual_follow || change.viewport_scale ||
        SupportsDisplayResolution(*info, change) || !ValidVirtualFollowResolution(change.resolution) ||
        !CanFollowDisplay(command.remote_id, change.display_id) ||
        PrivacySessionPolicy::IsWebController(command.remote_id) ||
        !IsCurrentSessionUserDesktopActive()) return true;
    auto& ext = extension_;
    if (session.guard.active()) {
      if (session.phase != VirtualFollow::Phase::live || session.owner != command.remote_id ||
          GetWindowsPrivacyOutputState() != PrivacyOutputState::isolated) return true;
      ext.scale.Restore();
      ext.pending_lease = session.guard.Extend(change.resolution, &ext.handoff);
      if (!ext.pending_lease) {
        ext.handoff.reset();
        return true;
      }
    } else {
      if (GetWindowsPrivacyOutputState() != PrivacyOutputState::inactive) return true;
      ext.scale.Restore();
      if (ext.isolated_lease) {
        ext.isolated_lease.reset();
        StartExtensionWorker(change.resolution, info->current);
      } else {
        ext.ready = false;
        ext.resize = change.resolution;
        ext.resize.notify_all();
      }
    }
    ext.resizing = true;
    ext.next_probe = 0;
    ext.deadline = SDL_GetTicks() + 20000;
    command.extension_started = true;
    return false;
  }
  if (!session.guard.active()) {
    if (!change.virtual_follow || !ValidVirtualFollowResolution(change.resolution)) return true;
    const auto available = QueryHostDisplayResolutions();
    const auto *source = FindResolutionDisplay(available, change);
    if (source && source->supports_virtual_follow && !source->virtual_follow &&
        !SupportsDisplayResolution(*source, change) &&
        (!change.viewport_modes.empty() || !SameDisplayAspect(source->current, change.resolution)))
      command.virtual_started = StartVirtualFollow(command.remote_id, *source, &change);
    return !command.virtual_started;
  }

  if (session.phase != VirtualFollow::Phase::live || command.remote_id != session.owner ||
      change.display_key != session.source->display_key || change.display_id != session.source->display_id ||
      !CanFollowDisplay(command.remote_id, change.display_id) || !IsCurrentSessionUserDesktopActive() ||
      GetWindowsPrivacyOutputState() != PrivacyOutputState::isolated) return true;

  const bool shared = WindowsPrivacyUsesVirtualFollow();
  if (!change.virtual_follow) {
    if (change.viewport_scale || !SupportsDisplayResolution(*session.source, change)) return true;
    if (!shared) {
      StopVirtualFollow();
      return false;
    }
  }
  if (!ValidVirtualFollowResolution(change.resolution)) return true;
  const auto frame = privacy_.LocalDisplayFrame().sequence;
  const auto target = change.resolution;
  if (target == session.target || ResizeFollowDisplay({target.width, target.height})) {
    if (target != session.target) session.previous_frame = frame;
    session.target = target;
    command.virtual_started = true;
    command.verify_until = SDL_GetTicks() + 5000;
    return true;
  }

  // Never tear down the guard to retry a resize. The same guard keeps the
  // original topology and replaces only the secondary IDD during privacy.
  if (privacy_.PreparingDisplayOff() || frontend_preparing_display_off_) return true;
  {
    std::lock_guard lock(windows_display_mode_mutex);
    vdd_scale_override_.Restore();
  }
  if (!session.guard.Replace(target, ViewportModes(change, session.target), shared)) {
    LOG_WARN("Display resolution: cannot replace {}x{} on isolated desktop, shared={}",
             target.width, target.height, shared);
    return true;
  }
  session.previous_frame = frame;
  session.target = target;
  session.deadline = SDL_GetTicks() + 20000;
  session.phase = shared ? VirtualFollow::Phase::resizing : VirtualFollow::Phase::starting;
  command.virtual_started = true;
  return false;
}

// Only a matching native mode in the reply confirms a live change. Returning
// false keeps the same command at the front of the queue for a later tick.
bool GuiRuntime::VerifyWindowsDisplayResolution(PendingDisplayResolution &command,
                                                RemoteAction &reply) {
  constexpr uint64_t kRetryMs = 100;
  auto &change = reply.resolution_change;
  const auto &displays = reply.display_resolutions;
  const auto *actual = FindResolutionDisplay(displays, change);
  if (change.scale_percent) {
    change.accepted = actual && actual->virtual_follow == change.virtual_follow &&
                      actual->SupportsScale(change.scale_percent) &&
                      actual->ScalePercent() == change.scale_percent;
    if (change.accepted) {
      if (!change.virtual_follow) display_scale_restoration_.Commit(change.display_key);
      return true;
    }
    const auto now = SDL_GetTicks();
    if (now >= command.verify_until) return true;
    command.next_check = now + kRetryMs;
    return false;
  }
  change.accepted = actual && actual->current == change.resolution;
  const auto frame = privacy_.LocalDisplayFrame();
  const bool virtual_output = change.virtual_follow || command.virtual_started;
  const bool captured = !virtual_output ||
      (frame.sequence != virtual_follow_.previous_frame && frame.Matches(change.resolution));
  if (virtual_output)
    change.accepted = change.accepted && actual->virtual_follow && captured &&
        virtual_follow_.phase == VirtualFollow::Phase::live;
  if (change.accepted) {
    if (command.rollback) display_resolution_restoration_.Commit(change.display_key);
    return true;
  }

  const auto now = SDL_GetTicks();
  const bool expired = now >= command.verify_until;
  if (!command.next_check || expired) {
    const bool present = std::any_of(displays.begin(), displays.end(),
        [&](const auto &display) { return display.display_id == change.display_id; });
    LOG_INFO("Display resolution: request={} slot={} verification={} reason={} current={}x{}",
             change.request_id, change.display_id, expired ? "timeout" : "pending",
             !actual ? (present ? "different device" : "output unavailable") :
             actual->current != change.resolution ? "mode mismatch" :
             !captured ? "waiting for resized frame" : "virtual display not ready",
             actual ? actual->current.width : 0, actual ? actual->current.height : 0);
  }
  if (!expired) {
    command.next_check = std::min(now + kRetryMs, command.verify_until);
    return false;
  }

  if (!command.rollback) return true;
  if (!IsCurrentSessionUserDesktopActive()) {
    LOG_WARN("Display resolution: request={} skipping rollback on inactive desktop",
             change.request_id);
    return true;
  }
  // The saved callback checks the native identity again before restoring.
  {
    std::lock_guard lock(windows_display_mode_mutex);
    const bool restored = command.rollback();
    LOG_WARN("Display resolution: request={} rollback={}", change.request_id, restored);
  }
  reply.display_resolutions = QueryHostDisplayResolutions();
  return true;
}

}  // namespace crossdesk
