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
      !devices_.SupportsDisplayWindows() ||
      std::any_of(modes.begin(), modes.end(), [](const auto& mode) { return mode.virtual_follow; }))
    return false;
#ifdef __APPLE__
  return CanCreateMacVirtualDisplay() && !GetMacPrivacyCaptureState().IsolatedTarget();
#elif defined(_WIN32)
  return HasVddPackage() && !GetSystemMetrics(SM_REMOTESESSION) &&
         GetWindowsPrivacyOutputState() == PrivacyOutputState::inactive;
#elif defined(__linux__) && !defined(__OHOS__)
  return !x11_host_ && devices_.HasX11Backend() && count == 1 && modes.size() == 1 &&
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

void GuiRuntime::ReleaseVirtualDisplay() {
  auto& ext = extension_;
  ext.pending.reset();
  if (devices_.ExtendedDisplaySlot() >= 0) devices_.SetExtendedDisplay(std::nullopt);
#ifdef __APPLE__
  ext.display.Release();
#elif defined(_WIN32)
  ext.cancelled = true;
  ext.cancelled.notify_all();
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
  if (ext.epoch != epoch || (ext.pending && !current(*ext.pending))) {
    ReleaseVirtualDisplay();
    ext.epoch = epoch;
  }
  std::optional<VirtualDisplayCommand> command;
  {
    std::lock_guard lock(display_resolution_commands_mutex_);
    command = std::exchange(queued_virtual_display_, std::nullopt);
  }
  if (command && current(*command)) {
    bool started = false;
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
    if (!ext.pending && screen_capturer_is_started_ && !privacy_.Engaged() && !ViewportPending() &&
        devices_.ExtendedDisplaySlot() < 0) {
      const auto modes = QueryHostDisplayResolutions();
      if (CanCreateVirtualDisplay(modes) && QueryScreenLock() != ScreenLockState::locked) {
#ifdef __APPLE__
        started = ext.display.CreateExtension();
#elif defined(_WIN32)
        if (IsCurrentSessionUserDesktopActive() && (!ext.worker.valid() ||
            ext.worker.wait_for(std::chrono::seconds(0)) == std::future_status::ready)) {
          ext.cancelled = false;
          ext.ready = false;
          // Both installation and ejection can block. The worker owns the
          // lease and the device thread only signals cancellation.
          ext.worker = std::async(std::launch::async, [&ext, displays = devices_.display_info_list(), modes] {
            VddDisplay display;
            std::string error;
            if (AcquireWindowsExtendedDisplay(display, displays, modes, ext.cancelled, error)) {
              ext.ready = true;
              ext.cancelled.wait(false);
            } else {
              LOG_WARN("Extended display: VDD acquisition failed: {}", error);
            }
            if (display.owned() && !display.Release(&error))
              LOG_WARN("Extended display: VDD release failed: {}", error);
          });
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
  bool failed = privacy_.Engaged();
  if (!failed && now < ext.next_probe) return;
  ext.next_probe = now + (ext.pending ? 100 : 1000);
  std::optional<DisplayInfo> output;
#ifdef __APPLE__
  if (const auto id = ext.display.ExtensionId()) {
    const auto bounds = CGDisplayBounds(id);
    if (!CGRectIsEmpty(bounds))
      output.emplace(reinterpret_cast<void*>(uintptr_t(id)), kCrossDeskVirtualDisplayName,
                     CGDisplayIsMain(id), int(CGRectGetMinX(bounds)), int(CGRectGetMinY(bounds)),
                     int(CGRectGetMaxX(bounds)), int(CGRectGetMaxY(bounds)));
  }
#elif defined(_WIN32)
  failed |= GetWindowsPrivacyOutputState() != PrivacyOutputState::inactive ||
            ext.worker.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
  if (!failed && ext.ready && IsCurrentSessionUserDesktopActive()) {
    const auto device = FindExtendedVddDeviceName();
    if (!device.empty()) {
      const auto name = GetDisplayLabel(device.c_str());
      for (const auto& display : ScreenCapturerGdi::EnumerateDisplays())
        if (display.name == name) output = display;
    }
  }
#elif defined(__linux__) && !defined(__OHOS__)
  const auto state = ext.display.Poll();
  failed |= state == EvdiDisplay::State::failed;
  if (state == EvdiDisplay::State::ready) output = QueryEvdiExtension(ext.display.Output());
#endif
  if (output && !failed && devices_.SetExtendedDisplay(output)) {
    // Tolerate a brief modeset or a stale enumeration during a resize.
    ext.deadline = now + 3000;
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
