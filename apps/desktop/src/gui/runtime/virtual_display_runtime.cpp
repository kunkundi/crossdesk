/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-26
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "runtime/gui_runtime.h"

#include <SDL3/SDL_timer.h>
#include <algorithm>
#include <utility>

#include "rd_log.h"
#include "screen_lock.h"
#ifdef _WIN32
#include "interactive_desktop.h"
#include "platform/windows/screen_capturer/screen_capturer_gdi.h"
#include "platform/windows/screen_capturer/display_resolution_win.h"
#elif defined(__APPLE__)
#include "platform/macos/privacy/privacy_capture_state.h"
#elif defined(__linux__) && !defined(__OHOS__)
#include "platform/linux/screen_capturer/display_resolution_linux.h"
#endif

namespace crossdesk {

bool GuiRuntime::CanCreateVirtualDisplay(const std::vector<DisplayResolutionInfo>& modes) {
  const auto count = devices_.DisplayStreamCount();
  if (!count || count >= kMaxResolutionDisplays || devices_.ExtendedDisplaySlot() >= 0 ||
      !devices_.SupportsDisplayWindows())
    return false;
#ifdef __APPLE__
  return CanCreateMacVirtualDisplay();
#elif defined(_WIN32)
  const auto state = GetWindowsPrivacyOutputState();
  return HasVddPackage() && !GetSystemMetrics(SM_REMOTESESSION) &&
         (state == PrivacyOutputState::inactive ||
          (state == PrivacyOutputState::isolated && virtual_follow_.phase == VirtualFollow::Phase::live));
#elif defined(__linux__) && !defined(__OHOS__)
  return !x11_host_ && devices_.HasX11Backend() && count == 1 && modes.size() == 1 &&
         !modes.front().virtual_follow && !privacy_.Engaged() &&
         modes.front().viewport_follow == ViewportFollow::isolate_exact;
#else
  return false;
#endif
}

void GuiRuntime::SendVirtualDisplayResult(const std::string& id, uint32_t request, int slot) {
  RemoteAction reply{};
  reply.type = ControlType::virtual_display_result;
  reply.virtual_display_request = request;
  reply.virtual_display_slot = slot;
  const auto message = reply.to_json();
  SendControllerData(id, message.data(), message.size(), control_data_label_.c_str());
}

void GuiRuntime::QueueVirtualDisplay(const std::string& id, PeerEventHandler* source, uint32_t request) {
  if (ControllerEvents(id).get() != source || UsesHostMirror(id) || !IsAuthorizedController(id)) return;
  uint64_t connection;
  {
    std::shared_lock lock(connection_status_mutex_);
    const auto it = controller_connection_epochs_.find(id);
    if (it == controller_connection_epochs_.end()) return;
    connection = it->second;
  }
  {
    std::lock_guard lock(display_resolution_commands_mutex_);
    if (!queued_virtual_display_) {
      queued_virtual_display_ = {id, connection, request};
      return;
    }
  }
  SendVirtualDisplayResult(id, request, -1);
}

#ifdef _WIN32
void GuiRuntime::StartExtensionWorker(DisplayResolution target, DisplayResolution previous) {
  auto& ext = extension_;
  ext.cancelled = false;
  ext.ready = false;
  ext.resize = target;
  ext.worker = std::async(std::launch::async, [&ext, previous] {
    VddDisplay display;
    std::string error;
    auto before = VirtualDisplayMode{previous.width, previous.height};
    // A retired guard closes its original extension lease asynchronously.
    if (before.width) {
      windows_display::Layout all;
      for (int i = 0; i < 160 && !ext.cancelled; ++i) {
        if (all.Read(QDC_ALL_PATHS) && !all.VddPath(kVddExtendedInstance)) break;
        Sleep(50);
      }
    }
    while (!ext.cancelled) {
      const auto requested = ext.resize.exchange(DisplayResolution{});
      if (ext.cancelled) break;
      const auto mode = requested.width ? VirtualDisplayMode{requested.width, requested.height}
                                        : kDefaultVirtualDisplayMode;
      if (!AcquireWindowsExtendedDisplay(display, ext.cancelled, error, mode)) {
        LOG_WARN("Extended display: cannot acquire {}x{}: {}", mode.width, mode.height, error);
        if (!before.width || ext.cancelled || !display.Release(&error) ||
            !AcquireWindowsExtendedDisplay(display, ext.cancelled, error, before)) break;
      }
      ext.ready = true;
      // Wake for either a replacement table or final cancellation. Only
      // this worker owns the software device, including during rollback.
      ext.resize.wait(DisplayResolution{});
      if (ext.cancelled) break;
      ext.ready = false;
      windows_display::Layout desktop;
      if (!desktop.Read()) break;
      const auto* path = desktop.VddPath(kVddExtendedInstance);
      const auto* source = path ? desktop.SourceMode(*path) : nullptr;
      if (!source || desktop.paths.size() < 2) break;
      before = {int(source->sourceMode.width), int(source->sourceMode.height)};
      desktop.paths.erase(desktop.paths.begin() + (path - desktop.paths.data()));
      if (!desktop.Apply() || !desktop.Read() || desktop.VddPath(kVddExtendedInstance) ||
          !display.Release(&error) || !desktop.Apply()) break;
    }
    if (display.owned() && !display.Release(&error))
      LOG_WARN("Extended display: VDD release failed: {}", error);
  });
}
#endif

void GuiRuntime::ReleaseVirtualDisplay() {
  auto& ext = extension_;
  ext.pending.reset();
  if (devices_.ExtendedDisplaySlot() >= 0) devices_.SetExtendedDisplay(std::nullopt);
#ifdef __APPLE__
  ext.replacement.Release();
  ext.resize_deadline = 0;
  ext.history = {};
  ext.display.Release();
#elif defined(_WIN32)
  ext.scale.Restore();
  ext.isolated_lease.reset();
  ext.handoff.reset();
  ext.pending_lease.reset();
  ext.cancelled = true;
  ext.resize = DisplayResolution{-1, -1};
  ext.resize.notify_all();
  ext.resizing = false;
#elif defined(__linux__) && !defined(__OHOS__)
  if (ext.display.Active()) ext.display.Stop();
#endif
  ext.deadline = 0;
  next_display_resolution_poll_ = 0;
}

void GuiRuntime::PollVirtualDisplay() {
  auto& ext = extension_;
  const auto now = SDL_GetTicks();
  const auto epoch = display_resolution_epoch_.load();
  const auto current = [&](const VirtualDisplayCommand& cmd) {
    if (stopping_ || !IsAuthorizedController(cmd.id)) return false;
    std::shared_lock lock(connection_status_mutex_);
    const auto it = controller_connection_epochs_.find(cmd.id);
    return it != controller_connection_epochs_.end() && it->second == cmd.connection;
  };
#ifdef _WIN32
  // The guard first removes the old source from CCD. Only then may the
  // previous owner drop its lease. Run even while publication is paused.
  if (ext.handoff && WaitForSingleObject(ext.handoff.get(), 0) == WAIT_OBJECT_0) {
    ext.isolated_lease = std::move(ext.pending_lease);
    ext.handoff.reset();
    ext.cancelled = true;
    ext.resize = DisplayResolution{-1, -1};
    ext.resize.notify_all();
  }
#endif
  if (ext.epoch != epoch || (ext.pending && !current(*ext.pending))) {
#ifdef _WIN32
    // A live guard has this connector in its restore snapshot. Ejecting
    // it first would invalidate the snapshot and trigger Windows hotplug.
    if (devices_.ExtendedDisplaySlot() >= 0 &&
        GetWindowsPrivacyOutputState() != PrivacyOutputState::inactive) return;
#endif
    ReleaseVirtualDisplay();
    ext.epoch = epoch;
  }
  // Wait for the previous topology change to finish. Recheck the
  // connection epoch before acting on a deferred request.
  bool busy = ViewportPending();
#ifdef _WIN32
  busy = virtual_follow_.Transitioning() || frontend_preparing_display_off_ ||
         privacy_.PreparingDisplayOff();
#endif
  std::optional<VirtualDisplayCommand> command;
  if (!busy) {
    std::lock_guard lock(display_resolution_commands_mutex_);
    command = std::exchange(queued_virtual_display_, std::nullopt);
  }
  if (command && current(*command)) {
    bool started = false;
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
    if (!ext.pending && screen_capturer_is_started_ && devices_.ExtendedDisplaySlot() < 0) {
      const auto modes = QueryHostDisplayResolutions();
      if (CanCreateVirtualDisplay(modes) && QueryScreenLock() != ScreenLockState::locked) {
#ifdef __APPLE__
        started = ext.display.CreateExtension();
#elif defined(_WIN32)
        if (virtual_follow_.guard.active() && IsCurrentSessionUserDesktopActive()) {
          ext.isolated_lease = virtual_follow_.guard.Extend();
          started = bool(ext.isolated_lease);
        } else if (IsCurrentSessionUserDesktopActive() && (!ext.worker.valid() ||
            ext.worker.wait_for(std::chrono::seconds(0)) == std::future_status::ready)) {
          StartExtensionWorker();
          started = true;
        }
#elif defined(__linux__) && !defined(__OHOS__)
        const auto displays = devices_.display_info_list();
        if (displays.size() == 1 && !linux_viewport_.evdi.Active()) {
          DisplayResolutionChange change{0, modes.front().display_key, {1920, 1080}};
          change.request_id = command->request;
          started = ext.display.Request(uint32_t(reinterpret_cast<uintptr_t>(displays[0].handle)),
                                        change, /*extend=*/true);
          if (!started) ext.display.Stop();
        }
#endif
      }
    }
#endif
    if (started) {
      ext.pending = std::move(command);
      ext.next_probe = now;
#ifdef _WIN32
      ext.deadline = now + 140000;
#else
      ext.deadline = now + 12000;
#endif
    } else {
      SendVirtualDisplayResult(command->id, command->request, -1);
    }
  }

  if (!ext.deadline) return;
  bool failed = false;
  if (now < ext.next_probe) return;
  ext.next_probe = now + (ext.pending ? 100 : 1000);
#ifdef _WIN32
  if (ext.resizing) ext.next_probe = now + 100;
#endif
  std::optional<DisplayInfo> output;
#ifdef __APPLE__
  // A command can be discarded on peer loss while other viewers remain.
  if (ext.resize_deadline && now >= ext.resize_deadline) {
    ext.replacement.Release();
    ext.resize_deadline = 0;
  }
  if (const auto id = ext.display.ExtensionId()) {
    const auto bounds = CGDisplayBounds(id);
    if (!CGRectIsEmpty(bounds))
      output.emplace(reinterpret_cast<void*>(uintptr_t(id)), kCrossDeskVirtualDisplayName,
                     CGDisplayIsMain(id), int(CGRectGetMinX(bounds)), int(CGRectGetMinY(bounds)),
                     int(CGRectGetMaxX(bounds)), int(CGRectGetMaxY(bounds)));
  }
#elif defined(_WIN32)
  const auto state = GetWindowsPrivacyOutputState();
  if (virtual_follow_.Transitioning() || state == PrivacyOutputState::transitioning ||
      (!ext.pending && state == PrivacyOutputState::isolated && !IsCurrentSessionUserDesktopActive())) {
    ext.deadline = std::max(ext.deadline, now + 3000);
    return;
  }
  if (ext.resizing && !ext.isolated_lease && !ext.ready &&
      ext.worker.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
  if (ext.isolated_lease || (ext.resizing && virtual_follow_.guard.active())) {
    if ((ext.pending || ext.resizing) && virtual_follow_.guard.active()) {
      const auto health = virtual_follow_.guard.Poll();
      if (health.failure.empty() && !health.ready && now < ext.deadline) return;
      failed = !health.failure.empty() || !health.ready;
      ext.deadline = std::min(ext.deadline, now + 3000);
    }
  } else {
    failed = ext.worker.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
  }
  if (!failed && (ext.isolated_lease || ext.ready) && IsCurrentSessionUserDesktopActive()) {
    const auto device = FindExtendedVddDeviceName();
    if (!device.empty()) {
      const auto name = GetDisplayLabel(device.c_str());
      for (const auto& display : ScreenCapturerGdi::EnumerateDisplays())
        if (display.name == name) output = display;
    }
  }
#elif defined(__linux__) && !defined(__OHOS__)
  const auto state = ext.display.Poll();
  failed = privacy_.Engaged() || state == EvdiDisplay::State::failed;
  if (state == EvdiDisplay::State::ready) output = QueryEvdiExtension(ext.display.Output());
#endif
  if (output && !failed && devices_.SetExtendedDisplay(output)) {
    // Tolerate a brief modeset or a stale enumeration during a resize.
    ext.deadline = now + 3000;
#ifdef _WIN32
    ext.resizing = false;
    ext.handoff.reset();
    ext.pending_lease.reset();
#endif
    if (ext.pending) {
      auto cmd = std::move(*ext.pending);
      ext.pending.reset();
      if (!current(cmd)) {
        ReleaseVirtualDisplay();
        return;
      }
      // The normal geometry poll broadcasts the new list to every controller.
      SendVirtualDisplayResult(cmd.id, cmd.request, devices_.ExtendedDisplaySlot());
    }
    return;
  }
  if (!failed && now < ext.deadline) return;
  const auto pending = ext.pending;
  ReleaseVirtualDisplay();
  if (pending && current(*pending)) SendVirtualDisplayResult(pending->id, pending->request, -1);
}

}  // namespace crossdesk
