#include "runtime/gui_runtime.h"

#include <SDL3/SDL_timer.h>

#include <string_view>

#include "filesystem_utf8.h"
#include "rd_log.h"

#ifdef _WIN32
#include "interactive_desktop.h"
#include "platform/windows/privacy/privacy_display_off.h"
#include "platform/windows/screen_capturer/display_resolution_win.h"
#elif defined(__APPLE__)
#include "platform/macos/screen_capturer/display_resolution_mac.h"
#include "platform/macos/privacy/privacy_capture_state.h"
#elif defined(__linux__) && !defined(__OHOS__)
#include "platform/linux/screen_capturer/display_resolution_linux.h"
#include "platform/linux/virtual_display/evdi_mode.h"
#include "platform/linux/screen_capturer/screen_capturer_x11.h"
#endif

namespace crossdesk {
namespace {
// Serialize native queries on transport threads with mode changes on the
// application thread (EnumDisplaySettings also caches its enumeration).
#ifdef _WIN32
auto& native_display_resolution_mutex = windows_display_mode_mutex;
#elif defined(__APPLE__)
auto& native_display_resolution_mutex = mac_display_mode_mutex;
#else
std::mutex native_display_resolution_mutex;
#endif
} // namespace

std::vector<DisplayResolutionInfo> GuiRuntime::QueryHostDisplayResolutions() {
#ifdef _WIN32
  std::lock_guard lock(native_display_resolution_mutex);
  auto displays = QueryWindowsDisplayResolutions(devices_.display_info_list());
  const auto &source = virtual_follow_.source;
  if (source) {
    for (auto &display : displays) {
      if (display.display_id != source->display_id || !IsManagedVddKey(display.display_key) ||
          !display.display_key.starts_with(kVddPrivacyKey)) continue;
      // Retain the physical menu and preference identity, but report the
      // temporary output's actual size and available DPI steps.
      display.display_key = source->display_key;
      display.modes = source->modes;
      display.supports_virtual_follow = source->supports_virtual_follow;
      display.virtual_follow = true;
    }
  }
  return displays;
#elif defined(__APPLE__)
  const bool privacy = privacy_.Engaged();
  std::lock_guard lock(native_display_resolution_mutex);
  const auto native = devices_.display_info_list();
  auto displays = QueryMacDisplayResolutions(native);
  const auto& source = mac_follow_.source;
  const auto capture = GetMacPrivacyCaptureState();
  const auto target = capture.follow_target;
  for (auto& display : displays) {
    const auto id = static_cast<CGDirectDisplayID>(
        reinterpret_cast<uintptr_t>(native[display.display_id].handle));
    if (source && display.display_id == source->display_id && target && id == target) {
      // Retain the physical menu and preference key while reporting the
      // temporary output's real point size and Retina backing dimensions.
      display.display_key = source->display_key;
      display.preference_key = source->preference_key;
      display.modes = source->modes;
      display.viewport_follow = source->viewport_follow;
      display.virtual_follow = true;
    } else if (MacHeadlessDisplay::IsExtension(id)) {
      display.viewport_follow = ViewportFollow::modes;
      display.independent_resize = true;
    } else if (capture.display_off_target == id && MacHeadlessDisplay::IsPrivacyDisplay(id)) {
      // Privacy can already own the guard when matching is first enabled.
      display.viewport_follow = ViewportFollow::isolate;
      display.virtual_follow = true;
    } else if (CGDisplayIsMain(id) == 1 && CGDisplayIsInMirrorSet(id) == 0) {
      display.viewport_follow = ViewportFollow::modes;
      // Keep covers in place during a resize. A new isolation guard
      // cannot replace a desktop already protected by privacy.
      if (!privacy && MacDisplayLease::Supported() && !MacHeadlessDisplay::IsPrivacyDisplay(id)) {
        display.viewport_follow = MacHeadlessDisplay::NameFor(id)
            ? ViewportFollow::headless : ViewportFollow::isolate;
      }
    }
  }
  return displays;
#elif defined(__linux__) && !defined(__OHOS__)
  std::lock_guard lock(native_display_resolution_mutex);
  return QueryLinuxDisplays();
#else
  return {};
#endif
}

void GuiRuntime::QueueDisplayResolutionChange(
    const std::string &id, PeerEventHandler *source,
    const DisplayResolutionChange &change) {
  const auto epoch = display_resolution_epoch_.load();
  const auto events = ControllerEvents(id);
  if (events.get() != source || !IsAuthorizedController(id))
    return;
  std::lock_guard lock(display_resolution_commands_mutex_);
  if (display_resolution_commands_.size() >= kMaxDisplayResolutionCommands) {
    LOG_WARN("Display resolution: request={} slot={} queue full", change.request_id, change.display_id);
    return;
  }
  display_resolution_commands_.push_back({id, events, change, epoch});
}

void GuiRuntime::BeginDisplayResolutionStartup(const std::string &id,
                                               PeerEventHandler *source) {
#if defined(__linux__) && !defined(__OHOS__)
  if (greeter_) return;
#endif
  const auto events = ControllerEvents(id);
  if (events.get() != source) return;
  std::lock_guard lock(display_resolution_commands_mutex_);
  auto &initial = initial_display_resolutions_[id];
  if (initial.source.lock() != events) initial = {};
  initial.source = events;
  if (!initial.state.connected)
    initial.generation = ++next_display_resolution_startup_;
  initial.state.Begin(SDL_GetTicks());
}

void GuiRuntime::ReceiveDisplayResolutionStartup(
    const std::string &id, PeerEventHandler *source,
    std::vector<DisplayResolutionPreference> preferences) {
#if defined(__linux__) && !defined(__OHOS__)
  if (greeter_) return;
#endif
  const auto events = ControllerEvents(id);
  if (events.get() != source) return;
  // The Windows host service owns display modes for its mirrored sessions.
  if (UsesHostMirror(id)) preferences.clear();
  std::lock_guard lock(display_resolution_commands_mutex_);
  auto &initial = initial_display_resolutions_[id];
  if (initial.source.lock() != events) initial = {};
  initial.source = events;
  initial.state.Receive(std::move(preferences));
}

bool GuiRuntime::DisplayResolutionsReadyForCapture(const std::string &id) {
  std::lock_guard lock(display_resolution_commands_mutex_);
  const auto now = SDL_GetTicks();
  if (!id.empty()) {
    const auto found = initial_display_resolutions_.find(id);
    return found == initial_display_resolutions_.end() || found->second.state.Ready(now);
  }
  return std::all_of(initial_display_resolutions_.begin(),
      initial_display_resolutions_.end(), [&](const auto &entry) {
        return entry.second.state.Ready(now);
      });
}

bool GuiRuntime::ApplyHostDisplayResolution(const DisplayResolutionChange &change,
    std::optional<DisplayResolution> pixel_size, DisplayResolutionRestoration::Restore *rollback) {
  const auto available = QueryHostDisplayResolutions();
  const auto *selected = FindResolutionDisplay(available, change);
  bool supported = selected && !change.virtual_follow && SupportsDisplayResolution(*selected, change);
#if defined(__linux__) && !defined(__OHOS__)
  if (linux_viewport_.evdi.Active() || extension_.display.Active()) return false;
  if (change.virtual_follow)
    supported = selected && change.viewport_scale && selected->viewport_limit &&
                FitsVirtualFramebuffer(change.resolution, *selected->viewport_limit);
#else
  if (selected && selected->virtual_follow) return false;
#endif
  // Unsupported or stale requests must never create a restoration record.
  if (!supported) {
    if (change.request_id)
      LOG_WARN("Display resolution: request={} slot={} {}", change.request_id, change.display_id,
               selected ? "unsupported mode" : "target unavailable or replaced");
    return false;
  }
  if (pixel_size && !selected->pixel_size) return false;
  if (selected->current == change.resolution && selected->virtual_follow == change.virtual_follow &&
      (!pixel_size || selected->pixel_size == pixel_size)) return true;
  const auto displays = devices_.display_info_list();
  std::lock_guard lock(native_display_resolution_mutex);
#if defined(_WIN32) || (defined(__linux__) && !defined(__OHOS__))
  const auto prepare = [&](const DisplayModeRecord& record) {
#ifdef _WIN32
    // A persistent journal must not restore a transient device's mode to a
    // future incarnation. The in-session rollback still checks its LUID.
    if (IsManagedVddKey(change.display_key)) return true;
#endif
    return display_resolution_restoration_.Prepare(change.display_key, record);
  };
#endif
#ifdef _WIN32
  if (!IsCurrentSessionUserDesktopActive()) {
    LOG_WARN("Display resolution: request={} user desktop inactive", change.request_id);
    return false;
  }
  if (pending_window_recovery_.erase(change.display_key))
    LOG_INFO("Window recovery: superseded by a new resolution request");
  const auto capture = [&]() -> DisplayResolutionRestoration::Restore {
    auto restore = CaptureWindowsDisplayResolution(displays, change);
    if (!restore || IsManagedVddKey(change.display_key)) return restore;
    // Matching the controller may resize the physical desktop before privacy
    // starts. Its last mode change can happen after the guard has exited.
    MaximizedWindowRecovery windows(displays[change.display_id].name);
    if (!windows.size()) return restore;
    return [this, key = change.display_key, restore = std::move(restore),
            windows = std::move(windows)] {
      if (!resolution_used_privacy_display_) return restore();
      auto pending = windows;
      pending.BeforeRestore(/*leaving_virtual_display=*/false);
      if (!restore()) {
        LOG_INFO("Window recovery: keeping original snapshot until physical mode is restored");
        return false;
      }
      LOG_INFO("Window recovery: physical mode restored, candidates={} retained={}",
               windows.size(), pending.size());
      if (pending.size()) pending_window_recovery_.insert_or_assign(key, std::move(pending));
      return true;
    };
  };
  bool attempted = false;
  const bool applied = display_resolution_restoration_.Apply(change.display_key, capture,
      [&] {
        attempted = true;
        return ApplyWindowsDisplayResolution(displays, change, prepare, rollback != nullptr);
      },
      rollback);
  if (!attempted)
    LOG_WARN("Display resolution: request={} cannot preserve original mode for restoration",
             change.request_id);
  return applied;
#elif defined(__APPLE__)
  return display_resolution_restoration_.Apply(change.display_key,
      [&] { return CaptureMacDisplayResolution(displays, change); },
      [&] { return ApplyMacDisplayResolution(displays, change, pixel_size); }, rollback);
#elif defined(__linux__) && !defined(__OHOS__)
  // A private Xvfb dies with this process. Its server-local IDs must not
  // be recovered on a future desktop that reuses the display number.
  BeforeDisplayModeChange journal;
  if (!selected->viewport_limit) journal = prepare;
  return display_resolution_restoration_.Apply(change.display_key,
      [&] { return CaptureLinuxDisplayResolution(displays, change); },
      [&] { return ApplyLinuxDisplayResolution(displays, change, journal); }, rollback);
#else
  return false;
#endif
}

void GuiRuntime::RestoreHostDisplayResolutions(bool force) {
  const auto epoch = display_resolution_epoch_.load();
  const bool disconnected = epoch != handled_display_resolution_epoch_;
#if defined(__linux__) && !defined(__OHOS__)
  if (disconnected || force) {
    if (linux_viewport_.evdi.Active()) StopEvdi();
    std::lock_guard lock(native_display_resolution_mutex);
    linux_viewport_.evdi_disabled = false;
  }
  if ((disconnected || force) && linux_viewport_.command) {
    linux_viewport_.command.reset();
    linux_viewport_.rollback = {};
    linux_viewport_.pending = false;
  }
#endif
#ifdef __APPLE__
  if ((disconnected || force) && (!mac_follow_.owner.empty() || mac_follow_.restoring)) {
    StopMacFollow(force);
    if (mac_follow_.pending) return;
  }
#endif
#ifdef _WIN32
  if (disconnected || force) {
    if (virtual_follow_.guard.active()) {
      StopVirtualFollow();
      // Restore any preceding physical mode only after its monitor is back.
      if (virtual_follow_.guard.active()) return;
    } else {
      std::lock_guard lock(native_display_resolution_mutex);
      vdd_scale_override_.Restore();
    }
  }
#endif
  bool empty = display_resolution_restoration_.Empty();
#ifdef _WIN32
  empty = empty && display_scale_restoration_.Empty();
#elif defined(__linux__) && !defined(__OHOS__)
  empty = empty && linux_scale_.Empty();
#endif
  if (empty) {
#ifdef __APPLE__
    if (disconnected || force) mac_follow_.windows.Restore(force);
#elif defined(_WIN32)
    resolution_used_privacy_display_ = false;
#endif
    handled_display_resolution_epoch_ = epoch;
    return;
  }
  const auto now = SDL_GetTicks();
  // A disconnect boundary must survive a rapid reconnect. Otherwise retry
  // failed restoration only while idle, without disrupting an active session.
  if (!disconnected && !force &&
      (now < next_display_resolution_restore_ ||
       !ConnectedControllers().empty()))
    return;
  next_display_resolution_restore_ = now + 2000;
  std::lock_guard lock(native_display_resolution_mutex);
#ifdef _WIN32
  if (!IsCurrentSessionUserDesktopActive())
    return;
#endif
  handled_display_resolution_epoch_ = epoch;
  if (display_resolution_restoration_.RestoreAll()) {
#ifdef _WIN32
    resolution_used_privacy_display_ = false;
#endif
    LOG_INFO("Restored original display modes after remote control");
  } else if (disconnected || force)
    LOG_WARN("Could not restore every display mode; will retry while idle");
#ifdef _WIN32
  if (!display_scale_restoration_.RestoreAll() && (disconnected || force))
    LOG_WARN("Could not restore every display scale; will retry while idle");
#elif defined(__APPLE__)
  if (disconnected || force) mac_follow_.windows.Restore(force);
#elif defined(__linux__) && !defined(__OHOS__)
  if (!linux_scale_.Restore() && (disconnected || force))
    LOG_WARN("Could not restore the Linux display scale; will retry while idle");
#endif
  next_display_resolution_poll_ = 0;
}

#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
bool GuiRuntime::CanFollowDisplay(const std::string &owner, int slot, bool allow_extension_view) {
  const int extension = devices_.ExtendedDisplaySlot();
  if (slot < 0 || (selected_display_.load() != slot && slot != extension)) return false;
#if defined(__linux__) && !defined(__OHOS__)
  // The two EVDI layouts share a single output and X11 framebuffer.
  if (extension_.pending || extension >= 0) return false;
#endif
  std::shared_lock lock(connection_status_mutex_);
  const auto viewer = controller_displays_.find(owner);
  if (HasOtherLockControllers() || !disconnect_lock_.IsOnlyController(owner) ||
      viewer == controller_displays_.end()) return false;
  const auto& sub = viewer->second;
  // Each output accepts new sizes only from a viewer subscribed to it.
  // A hidden primary may keep its lease while the extension tab is active.
  if (slot == extension) return sub.Wants(slot);
  const bool viewing_extension = extension >= 0 && sub.main_slot == extension;
  if (sub.main_slot != slot && !(viewing_extension && (allow_extension_view || sub.Wants(slot))))
    return false;
  // A controller with detached windows also pins its visible main slot
  // in the subscription. This duplicate is not another physical screen.
  return std::all_of(sub.windows.begin(), sub.windows.end(), [&](int window) {
    return window == slot || (extension >= 0 && window == extension);
  });
}
#endif

#if defined(__linux__) && !defined(__OHOS__)
// Call with native_display_resolution_mutex held. Re-enumerate the target
// and its supported steps together immediately before applying a request.
std::vector<DisplayResolutionInfo> GuiRuntime::QueryLinuxDisplays(LinuxScaleControl* control) {
  // The extension guard owns both the framebuffer size and the panel mode.
  if (greeter_ || devices_.ExtendedDisplaySlot() >= 0) return {};
  const auto displays = devices_.display_info_list();
  std::vector<DisplayResolutionInfo> modes;
  uint32_t output = 0;
  if (linux_viewport_.source) {
    auto& info = modes.emplace_back(*linux_viewport_.source);
    info.scale_percentages.clear();
    info.scale_percent = 0;
    output = ScreenCapturerX11::FollowOutput();
    if (!output) return modes;
    const auto current = QueryEvdiResolution(output);
    if (!current) return {};
    info.current = *current;
    info.virtual_follow = true;
  } else {
    modes = QueryLinuxDisplayResolutions(displays,
        !linux_viewport_.evdi_disabled && devices_.HasX11Backend());
  }
  auto scale = QueryLinuxDisplayScale(displays, modes, output);
  if (control) *control = std::move(scale);
  return modes;
}

bool GuiRuntime::ApplyHostDisplayScale(const DisplayResolutionChange& change) {
  std::lock_guard lock(native_display_resolution_mutex);
  if (linux_viewport_.pending) return false;
  LinuxScaleControl control;
  const auto displays = QueryLinuxDisplays(&control);
  const auto* current = FindResolutionDisplay(displays, change);
  if (!current || current->virtual_follow != change.virtual_follow ||
      !current->SupportsScale(change.scale_percent)) return false;
  return current->ScalePercent() == change.scale_percent ||
         linux_scale_.Apply(std::move(control), current->ScalePercent(), change.scale_percent);
}

bool GuiRuntime::StartEvdi(const DisplayResolutionInfo& target, PendingDisplayResolution& command) {
  auto& viewport = linux_viewport_;
  const auto& change = command.change;
  const auto displays = devices_.display_info_list();
  if (displays.size() != 1 || change.display_id != 0 ||
      target.viewport_follow != ViewportFollow::isolate_exact ||
      !evdi::Timing{change.resolution}.Valid() ||
      (!command.privacy && !viewport.owner.empty() && viewport.owner != command.remote_id))
    return false;

  if (!viewport.evdi.Active()) {
    std::lock_guard lock(native_display_resolution_mutex);
    if (!linux_scale_.Restore()) return false;
  }
  viewport.pending = true;
  // Reuse a settled follow output without another modeset. Still require
  // a new frame and recheck its size and identity for this activation.
  if (!(command.privacy && viewport.evdi.Active()) &&
      !viewport.evdi.Request(uint32_t(reinterpret_cast<uintptr_t>(displays[0].handle)), change)) {
    if (viewport.evdi.Active()) StopEvdi(true);
    viewport.pending = false;
    return false;
  }
  if (!viewport.source) {
    viewport.local_unlock_revision = privacy_.Snapshot().local_unlock_revision;
    std::lock_guard lock(native_display_resolution_mutex);
    viewport.source = target;
  }
  viewport.waiting_for_evdi = true;
  viewport.deadline = SDL_GetTicks() + 12000;
  viewport.command = std::move(command);
  return true;
}

void GuiRuntime::StopEvdi(bool disable) {
  auto& viewport = linux_viewport_;
  viewport.pending = true;
  {
    std::lock_guard lock(native_display_resolution_mutex);
    if (!linux_scale_.Restore()) LOG_WARN("Could not restore scale before releasing EVDI");
    ScreenCapturerX11::FollowOutput(0);
  }
  auto& privacy = privacy_.LinuxDisplay();
  if (privacy.state == LinuxPrivacyDisplay::State::requested)
    privacy_.Fail("The isolated EVDI display is no longer available");
  privacy.captured_output = 0;
  const bool restored = viewport.evdi.Stop();
  if (!restored && privacy.state == LinuxPrivacyDisplay::State::releasing)
    privacy_.RejectCommand("Could not confirm restoration of the physical display");
  {
    std::lock_guard lock(native_display_resolution_mutex);
    viewport.source.reset();
    viewport.evdi_disabled = disable || !restored;
  }
  viewport.owner.clear();
  viewport.waiting_for_evdi = false;
  devices_.CommitViewport();
  viewport.pending = false;
  display_geometry_changed_ = true;
  LOG_INFO("EVDI: released virtual output, restored={}", restored);
}

bool GuiRuntime::PollLinuxViewport() {
  auto& viewport = linux_viewport_;
  using State = LinuxPrivacyDisplay::State;
  auto& privacy = privacy_.LinuxDisplay();
  const auto privacy_state = privacy.state.load();
  const bool evdi = viewport.evdi.Active();
  const auto state = evdi ? viewport.evdi.Poll() : EvdiDisplay::State::ready;
  const bool lost = evdi && (state == EvdiDisplay::State::failed ||
      privacy_.Snapshot().local_unlock_revision != viewport.local_unlock_revision);
  const bool x11 = !greeter_ && !stopping_ && std::string_view(devices_.CaptureMethod()) == "X11";
  if (privacy_state == State::releasing && (!viewport.command || viewport.command->privacy)) {
    // Finish restoring a privacy-only output before acknowledging recovery.
    // A local emergency unlock also ends window matching.
    if (evdi && (lost || !x11 || viewport.owner.empty() ||
                 !IsAuthorizedController(viewport.owner) || !CanFollowDisplay(viewport.owner, 0)))
      StopEvdi(lost);
    viewport.command.reset();
    viewport.waiting_for_evdi = false;
    viewport.pending = false;
    privacy.captured_output = 0;
    privacy.state = State::idle;
    return true;
  }
  const bool requested = privacy_state == State::requested;
  if (!viewport.command) {
    const bool follow_ended = evdi && !requested &&
        (!IsAuthorizedController(viewport.owner) ||
         (!privacy_.Engaged() && !CanFollowDisplay(viewport.owner, 0)));
    if (evdi && (lost || !x11 || follow_ended)) {
      StopEvdi(lost);
      return true;
    }
    if (requested && !privacy.captured_output && privacy_.PreparingDisplayOff()) {
      // A local unlock suppresses automatic window matching. An explicit
      // relock may acquire a new output after a fresh capability check.
      if (!evdi) {
        std::lock_guard lock(native_display_resolution_mutex);
        viewport.evdi_disabled = false;
      }
      const auto displays = QueryHostDisplayResolutions();
      if (x11 && displays.size() == 1) {
        const auto& target = displays.front();
        PendingDisplayResolution activation{};
        activation.epoch = display_resolution_epoch_.load();
        activation.privacy = true;
        activation.change = {target.display_id, target.display_key, target.current};
        activation.change.virtual_follow = true;
        activation.change.request_id = 1;  // First request on a new guard socket.
        devices_.ReleaseRemoteMouseButtons();
        if (StartEvdi(target, activation)) return false;
      }
      privacy_.Fail("Cannot start an EVDI privacy display for the current X11 desktop");
    }
    return true;
  }
  auto& command = *viewport.command;
  auto& change = command.change;
  const auto peer = command.source.lock();
  const bool follow = !command.privacy && peer && peer->IsActive() &&
      peer == ControllerEvents(command.remote_id) && IsAuthorizedController(command.remote_id) &&
      CanFollowDisplay(command.remote_id, change.display_id);
  // A change of viewers can end window matching during a resize. Finish
  // verifying the output for privacy before deciding whether to release it.
  const bool active = x11 && !lost && command.epoch == display_resolution_epoch_.load() &&
      ((requested && evdi) || (follow && (evdi || !privacy_.Engaged())));
  const auto now = SDL_GetTicks();
  // X11 capture aligns NV12 frames to even dimensions. RandR can also
  // advertise odd-sized native modes, so verify the unrounded desktop too.
  const DisplayResolution aligned{change.resolution.width & ~1, change.resolution.height & ~1};
  if (active && viewport.waiting_for_evdi && state == EvdiDisplay::State::ready) {
    ScreenCapturerX11::FollowOutput(viewport.evdi.Output());
    viewport.frame = DisplayResolution{};
    viewport.waiting_for_evdi = false;
    viewport.deadline = now + 3000;
    LOG_INFO("EVDI: output={} waiting for a {}x{} frame", viewport.evdi.Output(),
             aligned.width, aligned.height);
  }
  const bool unchanged = evdi && state == EvdiDisplay::State::unchanged;
  if (unchanged) viewport.waiting_for_evdi = false;
  const bool captured = !unchanged && !viewport.waiting_for_evdi && viewport.frame.load() == aligned;
  if (active && !unchanged && !captured && now < viewport.deadline) return false;
  const auto displays = QueryHostDisplayResolutions();
  const auto* actual = FindResolutionDisplay(displays, change);
  change.accepted = active && captured && actual && actual->current == change.resolution &&
                    actual->virtual_follow == change.virtual_follow;
  if (evdi) {
    if (active && !unchanged && !change.accepted && now < viewport.deadline) {
      // A target-sized frame can predate a compositor override. Allow the
      // guard to settle the layout again, then require a fresh X11 frame.
      viewport.frame = DisplayResolution{};
      return false;
    }
    if (change.accepted) {
      if (command.privacy) {
        privacy.captured_output = viewport.evdi.Output();
        LOG_INFO("EVDI: confirmed privacy capture on output={}", viewport.evdi.Output());
      } else if (follow) {
        viewport.owner = command.remote_id;
      } else {
        change.accepted = false;
      }
    } else if (!(active && unchanged)) {
      LOG_WARN("EVDI: request={} active={} captured={} actual={}x{}, restoring panel",
               change.request_id, active, captured, actual ? actual->current.width : 0,
               actual ? actual->current.height : 0);
      StopEvdi(true);
    }
  } else if (change.accepted) {
    display_resolution_restoration_.Commit(change.display_key);
  } else {
    std::lock_guard lock(native_display_resolution_mutex);
    const bool restored = viewport.rollback();
    LOG_WARN("X11 viewport request={} active={} captured={} rollback={}",
             change.request_id, active, captured, restored);
  }
  devices_.CommitViewport();
  viewport.rollback = {};
  viewport.pending = false;
  // A controller joining during the switch missed the normal announcement,
  // even if rollback restored the last published geometry.
  display_geometry_changed_ = true;
  if (command.privacy) {
    viewport.command.reset();
    return true;
  }
  // Resume at the common reply path without applying the same change twice.
  command.next_check = now;
  {
    std::lock_guard lock(display_resolution_commands_mutex_);
    display_resolution_commands_.push_front(std::move(command));
  }
  viewport.command.reset();
  return true;
}
#endif

void GuiRuntime::HandleDisplayResolutionChanges() {
  // Recover before a fast reconnect can establish a new baseline. The
  // unattended host uses its own cache and may start on the lock screen.
  bool startup_recovery = false;
#if defined(_WIN32) || (defined(__linux__) && !defined(__OHOS__))
  if (!display_resolution_restoration_.Initialized() && !cache_path_.empty()) {
    const auto path = PathFromUtf8(cache_path_) / "display_mode_recovery.json";
#ifdef _WIN32
    display_resolution_restoration_.Load(path, RecoverWindowsDisplayResolution);
    display_scale_restoration_.Load(path.parent_path() / "display_scale_recovery.json",
                                    RecoverWindowsDisplayScale);
#else
    display_resolution_restoration_.Load(path, RecoverLinuxDisplayResolution);
#endif
    startup_recovery = true;
  }
#endif
#ifdef _WIN32
  if (!display_resolution_restoration_.Empty() && !resolution_used_privacy_display_ &&
      GetWindowsPrivacyOutputState() == PrivacyOutputState::isolated) {
    resolution_used_privacy_display_ = true;
    LOG_INFO("Window recovery: privacy active during temporary display mode");
  }
#endif
  PollVirtualDisplay();
  RestoreHostDisplayResolutions(startup_recovery);
#if defined(__linux__) && !defined(__OHOS__)
  if (!PollLinuxViewport()) return;
#endif
#ifdef __APPLE__
  if (!PollMacFollow()) return;
#endif
#ifdef _WIN32
  PollVirtualFollow();
  if (virtual_follow_.Transitioning()) return;
  if (!pending_window_recovery_.empty()) {
    const auto privacy = GetWindowsPrivacyOutputState();
    if (privacy == PrivacyOutputState::isolated || !IsCurrentSessionUserDesktopActive()) {
      LOG_INFO("Window recovery: skipping pending checks, reason={}",
               privacy == PrivacyOutputState::isolated ? "privacy-restarted" : "desktop-inactive");
      pending_window_recovery_.clear();
    } else {
      std::erase_if(pending_window_recovery_, [privacy](auto& entry) {
        return !entry.second.Poll(privacy == PrivacyOutputState::inactive);
      });
    }
  }
#endif
  std::vector<std::pair<std::string, InitialDisplayResolutions>> initial;
  const auto startup_tick = SDL_GetTicks();
  {
    std::lock_guard lock(display_resolution_commands_mutex_);
    for (const auto &[id, startup] : initial_display_resolutions_) {
      if (!startup.state.NeedsApply(startup_tick)) continue;
      initial.emplace_back(id, startup);
    }
  }
#ifdef _WIN32
  // Keep the startup preferences for the next unlocked desktop. Capture can
  // start at its own deadline so the controller can interact with the lock screen.
  if (!initial.empty() && !IsCurrentSessionUserDesktopActive()) initial.clear();
#endif
  for (const auto &entry : initial) {
    const auto &id = entry.first;
    const auto &startup = entry.second;
    const auto source = startup.source.lock();
    const auto active = [&] {
      if (stopping_ || !source || !source->IsActive() ||
          source != ControllerEvents(id) || !IsAuthorizedController(id))
        return false;
      std::lock_guard lock(display_resolution_commands_mutex_);
      const auto found = initial_display_resolutions_.find(id);
      return found != initial_display_resolutions_.end() &&
             found->second.generation == startup.generation &&
             found->second.source.lock() == source;
    };
    // Connected and metadata callbacks can interleave with this tick. Keep
    // early preferences pending until admission has actually been committed.
    if (!active()) continue;
    std::vector<DisplayResolutionPreference> remaining;
#ifdef _WIN32
    std::vector<DisplayResolutionPreference> deferred_vdd;
#endif
    bool applied = false;
    const auto &preferences = startup.state.preferences;
    for (auto it = preferences.begin(); it != preferences.end(); ++it) {
      const auto &preference = *it;
      RestoreHostDisplayResolutions();
      if (!active()) break;
      const auto available = QueryHostDisplayResolutions();
      const auto display = std::find_if(available.begin(), available.end(),
          [&](const auto &info) { return MatchesDisplayPreference(preference.display_key, info.PreferenceKey()); });
      // A controller may have saved several old IDs for this UUID. Apply
      // only the last selection, as stores append each new manual choice.
      if (display != available.end() && !display->preference_key.empty() &&
          std::any_of(it + 1, preferences.end(), [&](const auto &later) {
            return MatchesDisplayPreference(later.display_key, display->PreferenceKey());
          })) continue;
#ifdef _WIN32
      if (display == available.end() && IsManagedVddKey(preference.display_key)) {
        deferred_vdd.push_back(preference);
        continue;
      }
#endif
      // Resolve a fresh slot from the native identity: hotplug can reorder the
      // list, and another display must never inherit the remembered mode.
      if (display != available.end() &&
          ApplyHostDisplayResolution({display->display_id, display->display_key,
                                      preference.resolution}, preference.pixel_size)) {
        applied = true;
      } else {
        remaining.push_back(preference);
      }
    }
    RestoreHostDisplayResolutions();
    {
      std::lock_guard lock(display_resolution_commands_mutex_);
      const auto found = initial_display_resolutions_.find(id);
      if (found != initial_display_resolutions_.end() &&
          found->second.source.lock() == source &&
          found->second.generation == startup.generation) {
        if (!remaining.empty() && startup.state.retry_deadline != 0 &&
            startup_tick >= startup.state.retry_deadline)
          LOG_INFO("Remembered display resolution is unavailable; keeping current mode");
        found->second.state.RetryPending(std::move(remaining), startup_tick);
#ifdef _WIN32
        auto &pending = found->second.deferred_vdd;
        pending.insert(pending.end(), deferred_vdd.begin(), deferred_vdd.end());
#endif
      }
    }
    if (applied && active())
      AnnounceHostCapabilities(id);
  }
#ifdef _WIN32
  SyncPrivacyDisplay();
  // Startup preferences must finish so capture can start. Queue live mode
  // changes and withhold geometry polls until the isolated frame is confirmed.
  if (DeferDisplayPublication()) return;
#endif
  // Keep requests ordered while the Windows driver settles. Never sleep on
  // the application thread or repeat a successful ChangeDisplaySettingsExW.
  std::optional<std::vector<DisplayResolutionInfo>> latest;
  const auto poll_epoch = display_resolution_epoch_.load();
  for (size_t budget = kMaxDisplayResolutionCommands; budget > 0; --budget) {
    PendingDisplayResolution command;
    {
      std::lock_guard lock(display_resolution_commands_mutex_);
      if (display_resolution_commands_.empty()) break;
      if (SDL_GetTicks() < display_resolution_commands_.front().next_check) return;
      command = std::move(display_resolution_commands_.front());
      display_resolution_commands_.pop_front();
    }
    RestoreHostDisplayResolutions();
    const auto source = command.source.lock();
    const auto active = [&] {
      return !stopping_ && command.epoch == display_resolution_epoch_.load() &&
             source && source->IsActive() && source == ControllerEvents(command.remote_id) &&
             IsAuthorizedController(command.remote_id);
    };
    if (!active()) continue;
    RemoteAction reply;
    reply.type = ControlType::display_resolution_status;
    auto &change = reply.resolution_change;
    change = command.change;
#if defined(_WIN32) || defined(__APPLE__)
#ifdef _WIN32
    const bool ready = change.scale_percent || PrepareVirtualFollow(command);
#else
    const bool ready = change.scale_percent || PrepareMacFollow(command, change.accepted);
#endif
    if (!ready) {
      std::lock_guard lock(display_resolution_commands_mutex_);
      display_resolution_commands_.push_front(std::move(command));
      return;
    }
#endif
#ifdef _WIN32
    constexpr uint64_t kVerificationTimeoutMs = 1500;
#endif
    if (!command.next_check && change.scale_percent) {
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
      change.accepted = ApplyHostDisplayScale(change);
#ifdef _WIN32
      if (change.accepted) command.verify_until = SDL_GetTicks() + kVerificationTimeoutMs;
#endif
#else
      change.accepted = false;
#endif
    } else if (!command.next_check) {
      LOG_INFO("Display resolution: request={} slot={} requested={}x{} virtual={} viewport_scale={}",
               change.request_id, change.display_id, change.resolution.width,
               change.resolution.height, change.virtual_follow, change.viewport_scale);
#ifdef _WIN32
      if (command.extension_started) {
        // Verify the extension's native mode, independently of primary capture.
        command.verify_until = SDL_GetTicks() + kVerificationTimeoutMs;
      } else if (change.virtual_follow || command.virtual_started) {
        const auto &session = virtual_follow_;
        change.accepted = command.virtual_started && session.phase == VirtualFollow::Phase::live &&
            session.owner == command.remote_id && session.target == change.resolution &&
            session.source->display_id == change.display_id &&
            session.source->display_key == change.display_key;
      } else {
        change.accepted = ApplyHostDisplayResolution(change, std::nullopt, &command.rollback);
        if (change.accepted) command.verify_until = SDL_GetTicks() + kVerificationTimeoutMs;
      }
#elif defined(__linux__) && !defined(__OHOS__)
      auto& viewport = linux_viewport_;
      const bool can_follow = !greeter_ && !PrivacySessionPolicy::IsWebController(command.remote_id) &&
          CanFollowDisplay(command.remote_id, change.display_id) &&
          std::string_view(devices_.CaptureMethod()) == "X11";
      if (viewport.evdi.Active() && !change.virtual_follow) {
        // Never light the panel to satisfy a stale or unrelated fixed-mode request.
        if (can_follow && viewport.owner == command.remote_id && !privacy_.Engaged() &&
            viewport.source && SupportsDisplayResolution(*viewport.source, change))
          StopEvdi();
      }
      const auto available = QueryHostDisplayResolutions();
      const auto* target = FindResolutionDisplay(available, change);
      const bool use_evdi = change.virtual_follow && target &&
          target->viewport_follow == ViewportFollow::isolate_exact;
      if (viewport.evdi.Active() && !use_evdi) {
        change.accepted = false;
      } else if (!change.viewport_scale && !change.virtual_follow) {
        change.accepted = ApplyHostDisplayResolution(change);
      } else if (change.viewport_scale && can_follow && (use_evdi || !privacy_.Engaged())) {
        viewport.pending = true;
        devices_.ReleaseRemoteMouseButtons();
        devices_.ReleaseTouch(command.remote_id);
        if (use_evdi) {
          if (StartEvdi(*target, command)) return;
          LOG_WARN("EVDI: unable to request {}x{}", change.resolution.width, change.resolution.height);
        } else {
          change.accepted = ApplyHostDisplayResolution(change, std::nullopt, &viewport.rollback);
        }
        if (change.accepted && viewport.rollback) {
          viewport.frame = DisplayResolution{};
          viewport.deadline = SDL_GetTicks() + 3000;
          viewport.command = std::move(command);
          return;
        }
        viewport.rollback = {};
        viewport.pending = false;
      } else {
        LOG_WARN("X11 viewport declined: request={} can_follow={} evdi={} privacy={}",
                 change.request_id, can_follow, use_evdi, privacy_.Engaged());
        change.accepted = false;
      }
#elif !defined(__APPLE__)
      change.accepted = ApplyHostDisplayResolution(change);
#endif
    }
    reply.display_resolutions = QueryHostDisplayResolutions();
    if (!active()) continue;
#ifndef _WIN32
    if (change.scale_percent && change.accepted) {
      const auto* actual = FindResolutionDisplay(reply.display_resolutions, change);
      change.accepted = actual && actual->virtual_follow == change.virtual_follow &&
                        actual->SupportsScale(change.scale_percent) &&
                        actual->ScalePercent() == change.scale_percent;
    }
#endif
#ifdef _WIN32
    if (command.verify_until && !VerifyWindowsDisplayResolution(command, reply)) {
      std::lock_guard lock(display_resolution_commands_mutex_);
      display_resolution_commands_.push_front(std::move(command));
      return;
    }
#endif
    const auto *actual = FindResolutionDisplay(reply.display_resolutions, change);
    if (change.accepted && !change.scale_percent) {
#ifdef _WIN32
      if (command.virtual_started) virtual_follow_.following = change.virtual_follow;
#endif
      // Only a confirmed change supersedes a pending remembered mode.
      std::lock_guard lock(display_resolution_commands_mutex_);
      for (auto &[_, startup] : initial_display_resolutions_) {
        const auto matches = [&](const auto &preference) {
          return preference.display_key == change.display_key ||
                 (actual && MatchesDisplayPreference(preference.display_key, actual->PreferenceKey()));
        };
        std::erase_if(startup.state.preferences, matches);
#ifdef _WIN32
        std::erase_if(startup.deferred_vdd, matches);
#endif
      }
    }
    const auto message = reply.to_json();
    const int result = SendControllerData(command.remote_id, message.data(), message.size(),
                                          control_data_label_.c_str());
    LOG_INFO("Display resolution: request={} slot={} accepted={} present={} current={}x{} "
             "requested_scale={} current_scale={} send={}",
             change.request_id, change.display_id, change.accepted, actual != nullptr,
             actual ? actual->current.width : 0, actual ? actual->current.height : 0,
             change.scale_percent, actual ? actual->ScalePercent() : 0, result);
    if (result != 0)
      LOG_WARN("Display resolution: request={} status send failed, ret={}", change.request_id, result);
    latest = std::move(reply.display_resolutions);
    next_display_resolution_poll_ = 0;
  }
  // The transport can disconnect while a synchronous native mode switch is
  // in progress. Restore that change on this tick as well.
  RestoreHostDisplayResolutions();
  const auto now = SDL_GetTicks();
  const bool geometry_changed = display_geometry_changed_.exchange(false);
#if defined(__linux__) && !defined(__OHOS__)
  const auto generation = ScreenCapturerX11::DisplayGeneration();
  if (!geometry_changed && now < next_display_resolution_poll_ && generation == last_randr_generation_)
    return;
  last_randr_generation_ = generation;
  next_display_resolution_poll_ = now + (devices_.HasX11Backend() ? 30000 : 2000);
#else
  if (!geometry_changed && now < next_display_resolution_poll_)
    return;
  next_display_resolution_poll_ = now + 2000;
#endif
  const auto controllers = ConnectedControllers();
  if (controllers.empty())
    return;
#ifdef _WIN32
  if (DeferDisplayPublication()) return;
#endif
  // Polling and host information must not sample different modes during a
  // topology transition. Reuse the verified reply when one was just sent.
  auto current = latest && poll_epoch == display_resolution_epoch_.load()
      ? std::move(*latest) : QueryHostDisplayResolutions();
#ifdef _WIN32
  // Use the settled topology poll to resume only the preferences whose
  // virtual outputs have appeared. Missing VDDs must never hold up capture.
  {
    std::lock_guard lock(display_resolution_commands_mutex_);
    for (auto &[_, startup] : initial_display_resolutions_) {
      std::erase_if(startup.deferred_vdd, [&](const auto &preference) {
        if (std::none_of(current.begin(), current.end(), [&](const auto &display) {
              return display.display_key == preference.display_key;
            })) return false;
        auto &state = startup.state;
        if (state.preferences.empty()) state.retry_deadline = 0;
        state.next_attempt = 0;
        state.preferences.push_back(preference);
        return true;
      });
    }
  }
#endif
  if (!geometry_changed && current == last_display_resolutions_) return;
  last_display_resolutions_ = std::move(current);
  // Re-advertise after local changes/hotplug as well as remote requests. The
  // optional host-info extension is harmless to pre-feature controllers.
  const auto message = BuildHostInformation(false, {}, &last_display_resolutions_);
  for (const auto &id : controllers) {
    if (IsAuthorizedController(id))
      SendHostInformation(id, message);
  }
}

} // namespace crossdesk
