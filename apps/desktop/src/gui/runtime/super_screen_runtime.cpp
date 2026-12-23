/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-11
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "runtime/gui_runtime.h"

#include <SDL3/SDL_timer.h>

#include <algorithm>
#include <cstring>
#include <deque>
#include <shared_mutex>
#include <string>
#include <vector>

#include "features/settings/follow_controller_resolution.h"
#include "rd_log.h"
#include "remote_action.h"

#ifdef _WIN32
#include <Windows.h>
#endif

namespace crossdesk {

#ifdef _WIN32
namespace {

std::string WideToUtf8(const std::wstring& value) {
  if (value.empty()) return {};
  const int size = WideCharToMultiByte(
      CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0,
      nullptr, nullptr);
  std::string result(static_cast<size_t>((std::max)(size, 0)), '\0');
  if (size > 0) {
    WideCharToMultiByte(CP_UTF8, 0, value.data(),
                        static_cast<int>(value.size()), result.data(), size,
                        nullptr, nullptr);
  }
  return result;
}

std::wstring Utf8ToWide(const std::string& value) {
  if (value.empty()) return {};
  const int size = MultiByteToWideChar(
      CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0);
  std::wstring result(static_cast<size_t>((std::max)(size, 0)), L'\0');
  if (size > 0) {
    MultiByteToWideChar(CP_UTF8, 0, value.data(),
                        static_cast<int>(value.size()), result.data(), size);
  }
  return result;
}

std::string StripWinPrefixUtf8(const std::string& dev) {
  if (dev.size() >= 4 &&
      (dev.substr(0, 4) == "\\\\.\\" || dev.substr(0, 4) == "\\\\?\\")) {
    return dev.substr(4);
  }
  return dev;
}

int ResolveDisplayIndexForGdiDevice(const std::wstring& gdi_device,
                                    const std::vector<HostDisplay>& host_list,
                                    bool physical_off) {
  if (physical_off) return 0;
  if (gdi_device.empty()) return -1;
  const std::string utf8_dev = WideToUtf8(gdi_device);
  for (size_t i = 0; i < host_list.size(); ++i) {
    if (SameDisplayDeviceName(host_list[i].name, utf8_dev)) {
      return static_cast<int>(i);
    }
  }
  // Fallback: enumerate attached GDI displays in OS desktop order.
  int attached_idx = 0;
  for (DWORD idx = 0;; ++idx) {
    DISPLAY_DEVICEW dd{sizeof(dd)};
    if (!EnumDisplayDevicesW(nullptr, idx, &dd, 0)) break;
    if (!(dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)) continue;
    if (SameDisplayDeviceName(WideToUtf8(dd.DeviceName), utf8_dev)) {
      return attached_idx;
    }
    ++attached_idx;
  }
  return -1;
}

}  // namespace
#endif  // _WIN32

void GuiRuntime::QuerySuperScreenCapabilities(
    bool* supported, bool* high_refresh_supported) const {
#ifdef _WIN32
  if (!UserSessionFeaturesAvailable()) {
    if (supported) *supported = false;
    if (high_refresh_supported) *high_refresh_supported = false;
    return;
  }
  QueryWindowsSuperScreenCapabilities(supported, high_refresh_supported);
#else
  if (supported) *supported = false;
  if (high_refresh_supported) *high_refresh_supported = false;
#endif
}

SuperScreenStatus GuiRuntime::SnapshotSuperScreenStatus() const {
#ifdef _WIN32
  std::lock_guard lock(super_screen_status_mutex_);
  return super_screen_status_;
#else
  return {};
#endif
}

void GuiRuntime::QueueSuperScreenCommand(const std::string& remote_id,
                                         const SuperScreenCommand& command) {
  if (!TrustedControllerAllowed(remote_id)) return;
  {
    std::shared_lock lock(connection_status_mutex_);
    const auto found = connection_status_.find(remote_id);
    if (found == connection_status_.end() ||
        found->second != MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
      return;
    }
  }
  std::lock_guard lock(super_screen_commands_mutex_);
  if (super_screen_commands_.size() >= 32) return;
  super_screen_commands_.emplace_back(remote_id, command);
}

void GuiRuntime::StopSuperScreen() {
#ifdef _WIN32
  if (super_screen_backend_.active()) {
    LOG_INFO("SuperScreen: stopping guard");
    super_screen_backend_.Stop();
  }
  super_screen_replaced_device_.clear();
  super_screen_requested_replace_index_ = -1;
#endif
}

void GuiRuntime::HandleSuperScreen() {
#ifdef _WIN32
  std::deque<std::pair<std::string, SuperScreenCommand>> commands;
  {
    std::lock_guard lock(super_screen_commands_mutex_);
    commands.swap(super_screen_commands_);
  }

  bool supported = false;
  bool high_refresh_supported = false;
  QuerySuperScreenCapabilities(&supported, &high_refresh_supported);
  SuperScreenStatus status = SnapshotSuperScreenStatus();
  status.supported = supported;
  status.high_refresh_supported = high_refresh_supported;

  const auto commit_status = [&] {
    std::lock_guard lock(super_screen_status_mutex_);
    super_screen_status_ = status;
  };

  std::vector<std::string> controllers;
  {
    std::shared_lock lock(connection_status_mutex_);
    for (const auto& [id, state] : connection_status_) {
      if (state == MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
        controllers.push_back(id);
      }
    }
  }

  // Always restore physical monitors when no authorized controllers remain.
  if (controllers.empty()) {
    if (super_screen_backend_.active()) {
      LOG_INFO("SuperScreen: all controllers disconnected, stopping guard");
      super_screen_backend_.Stop();
    }
    super_screen_replaced_device_.clear();
    super_screen_requested_replace_index_ = -1;
    status.state =
        supported ? SuperScreenState::off : SuperScreenState::unsupported;
    status.physical_displays_off = false;
    status.display_index = -1;
    status.replaced_display_index = -1;
    status.virtual_display_name.clear();
    commit_status();
    return;
  }

  std::vector<std::string> force_reply_targets;
  bool topology_needs_announce = false;

  for (const auto& [remote_id, command] : commands) {
    if (!TrustedControllerAllowed(remote_id)) continue;
    if (command.flag == SuperScreenCommandFlag::query) {
      force_reply_targets.push_back(remote_id);
      continue;
    }
    if (!supported) {
      status.state = SuperScreenState::unsupported;
      status.error_code = "unsupported";
      status.request_id = command.request_id;
      ++status.revision;
      continue;
    }

    if (command.flag == SuperScreenCommandFlag::enable ||
        command.flag == SuperScreenCommandFlag::update) {
      if (!ValidSuperScreenResolution(command.width, command.height) ||
          !ValidSuperScreenRefreshRate(command.refresh_rate)) {
        status.state = SuperScreenState::failed;
        status.error_code = "invalid_params";
        status.request_id = command.request_id;
        ++status.revision;
        continue;
      }
      std::wstring replace_device;
      const bool wants_replace =
          !command.turn_off_physical_displays &&
          (command.replace_display_index >= 0 ||
           !command.replace_display_name.empty());
      if (wants_replace) {
        const bool updating_same_replaced =
            super_screen_backend_.active() &&
            status.replaced_display_index >= 0 &&
            !super_screen_replaced_device_.empty() &&
            ((!command.replace_display_name.empty() &&
              (SameDisplayDeviceName(command.replace_display_name,
                                     WideToUtf8(super_screen_replaced_device_)) ||
               (!status.virtual_display_name.empty() &&
                SameDisplayDeviceName(command.replace_display_name,
                                      status.virtual_display_name)))) ||
             (command.replace_display_name.empty() &&
              command.replace_display_index == status.display_index));
        if (updating_same_replaced) {
          replace_device = super_screen_replaced_device_;
        } else if (!command.replace_display_name.empty()) {
          replace_device = Utf8ToWide(command.replace_display_name);
          super_screen_replaced_device_ = replace_device;
          super_screen_requested_replace_index_ =
              command.replace_display_index >= 0
                  ? command.replace_display_index
                  : 0;
        } else {
          const auto host_list = devices_.host_display_list();
          if (command.replace_display_index < int(host_list.size()) &&
              !host_list[command.replace_display_index].name.empty()) {
            replace_device =
                Utf8ToWide(host_list[command.replace_display_index].name);
            super_screen_replaced_device_ = replace_device;
            super_screen_requested_replace_index_ =
                command.replace_display_index;
          } else {
            super_screen_replaced_device_.clear();
            super_screen_requested_replace_index_ = -1;
          }
        }
      } else {
        super_screen_replaced_device_.clear();
        super_screen_requested_replace_index_ = -1;
      }
      std::string err_code;
      const bool ok = super_screen_backend_.active()
                          ? super_screen_backend_.Update(
                                command.width, command.height,
                                command.refresh_rate,
                                command.turn_off_physical_displays, &err_code,
                                replace_device)
                          : super_screen_backend_.Start(
                                command.width, command.height,
                                command.refresh_rate,
                                command.turn_off_physical_displays, &err_code,
                                replace_device);
      status.request_id = command.request_id;
      if (ok) {
        status.state = SuperScreenState::starting;
        status.error_code.clear();
        super_screen_pending_announce_ = true;
      } else {
        status.state = SuperScreenState::failed;
        status.error_code =
            err_code.empty() ? "guard_launch_failed" : err_code;
        super_screen_replaced_device_.clear();
      }
      ++status.revision;
    } else if (command.flag == SuperScreenCommandFlag::disable) {
      LOG_INFO("SuperScreen: received disable command req={} active={}",
               command.request_id, super_screen_backend_.active());
      status.request_id = command.request_id;
      super_screen_replaced_device_.clear();
      super_screen_requested_replace_index_ = -1;
      if (super_screen_backend_.active()) {
        super_screen_backend_.Stop();
        status.state = SuperScreenState::stopping;
        status.error_code.clear();
        super_screen_pending_announce_ = true;
      } else {
        RecoverOrphanedWindowsSuperScreen();
        status.state = SuperScreenState::off;
        status.physical_displays_off = false;
        status.display_index = -1;
        status.replaced_display_index = -1;
        status.virtual_display_name.clear();
        status.error_code.clear();
        super_screen_pending_announce_ = true;
        topology_needs_announce = true;
      }
      ++status.revision;
    }
  }

  if (super_screen_backend_.active()) {
    SuperScreenBackendStatus backend_status;
    super_screen_backend_.Poll(&backend_status);
    const auto prev_state = status.state;
    const int prev_w = status.width;
    const int prev_h = status.height;
    const int prev_hz = status.refresh_rate;
    const bool prev_off = status.physical_displays_off;
    const int prev_idx = status.display_index;
    const int prev_replaced = status.replaced_display_index;
    const std::string prev_vname = status.virtual_display_name;
    const std::string prev_err = status.error_code;

    status.state = backend_status.state;
    status.width = backend_status.width;
    status.height = backend_status.height;
    status.refresh_rate = backend_status.refresh_rate;
    status.fallback_60hz = backend_status.fallback_60hz;
    status.physical_displays_off = backend_status.physical_displays_off;
    status.error_code = backend_status.error_code;

    if (backend_status.state == SuperScreenState::active) {
      devices_.SyncDisplayInfo();
      if (backend_status.physical_displays_off) {
        if (selected_display_.load() != 0) {
          devices_.ResetToInitialDisplay();
        }
        for (const auto& id : ConnectedControllers()) {
          devices_.SwitchDisplay(id, 0);
        }
      }
      const int resolved_idx = ResolveDisplayIndexForGdiDevice(
          backend_status.device_name, devices_.host_display_list(),
          backend_status.physical_displays_off);
      status.virtual_display_name =
          StripWinPrefixUtf8(WideToUtf8(backend_status.device_name));
      status.display_index = resolved_idx;
      status.replaced_display_index =
          backend_status.replaced_in_place
              ? (resolved_idx >= 0
                     ? resolved_idx
                     : (super_screen_requested_replace_index_ >= 0
                            ? super_screen_requested_replace_index_
                            : 0))
              : -1;
#ifdef _WIN32
      if (!managed_host_frontend_ &&
          !backend_status.physical_displays_off &&
          backend_status.replaced_in_place && resolved_idx >= 0 &&
          (prev_state != SuperScreenState::active ||
           prev_vname != status.virtual_display_name ||
           prev_replaced != status.replaced_display_index)) {
        for (const auto& id : ConnectedControllers()) {
          devices_.SwitchDisplay(id, resolved_idx);
        }
      }
#else
      if (!backend_status.physical_displays_off &&
          backend_status.replaced_in_place && resolved_idx >= 0 &&
          (prev_state != SuperScreenState::active ||
           prev_vname != status.virtual_display_name ||
           prev_replaced != status.replaced_display_index)) {
        for (const auto& id : ConnectedControllers()) {
          devices_.SwitchDisplay(id, resolved_idx);
        }
      }
#endif
      if (prev_state != SuperScreenState::active ||
          prev_w != status.width ||
          prev_h != status.height ||
          prev_hz != status.refresh_rate ||
          prev_off != status.physical_displays_off ||
          prev_replaced != status.replaced_display_index ||
          prev_vname != status.virtual_display_name) {
        topology_needs_announce = true;
      }
    } else if (backend_status.state == SuperScreenState::off ||
               backend_status.state == SuperScreenState::failed) {
      status.physical_displays_off = false;
      status.display_index = -1;
      status.replaced_display_index = -1;
      status.virtual_display_name.clear();
      super_screen_replaced_device_.clear();
      super_screen_requested_replace_index_ = -1;
      if (super_screen_pending_announce_ ||
          prev_state == SuperScreenState::active ||
          prev_state == SuperScreenState::stopping) {
        topology_needs_announce = true;
      }
    }

    if (prev_state != status.state ||
        prev_w != status.width ||
        prev_h != status.height ||
        prev_hz != status.refresh_rate ||
        prev_off != status.physical_displays_off ||
        prev_idx != status.display_index ||
        prev_replaced != status.replaced_display_index ||
        prev_vname != status.virtual_display_name ||
        prev_err != status.error_code) {
      ++status.revision;
    }
  } else if (status.state == SuperScreenState::stopping ||
             status.state == SuperScreenState::active) {
    status.state =
        supported ? SuperScreenState::off : SuperScreenState::unsupported;
    status.physical_displays_off = false;
    status.display_index = -1;
    status.replaced_display_index = -1;
    status.virtual_display_name.clear();
    super_screen_replaced_device_.clear();
    super_screen_requested_replace_index_ = -1;
    status.error_code.clear();
    ++status.revision;
    topology_needs_announce = true;
  } else if (status.state == SuperScreenState::unsupported && supported) {
    status.state = SuperScreenState::off;
  }

  commit_status();

  if (topology_needs_announce) {
    super_screen_pending_announce_ = false;
    next_display_resolution_poll_ = 0;
#ifdef _WIN32
    if (!managed_host_frontend_) {
      devices_.SyncDisplayInfo();
      for (const auto& id : controllers) {
        if (IsAuthorizedController(id)) {
          AnnounceHostCapabilities(id);
        }
      }
    }
#else
    devices_.SyncDisplayInfo();
    for (const auto& id : controllers) {
      if (IsAuthorizedController(id)) {
        AnnounceHostCapabilities(id);
      }
    }
#endif
  }

  const uint64_t now = SDL_GetTicks();
  const bool revision_changed =
      status.revision != last_super_screen_revision_;
  const bool heartbeat_due =
      status.state == SuperScreenState::active &&
      (last_super_screen_status_tick_ == 0 ||
       now - last_super_screen_status_tick_ >= 2000);

  if (!revision_changed && !heartbeat_due && force_reply_targets.empty()) {
    return;
  }

  RemoteAction reply{};
  reply.type = ControlType::super_screen_status;
  reply.super_screen_status = status;
  const std::string payload = reply.to_json();

  if (revision_changed || heartbeat_due) {
    bool all_sent = true;
    for (const auto& id : controllers) {
      if (!IsAuthorizedController(id)) continue;
      if (SendControllerData(id, payload.data(), payload.size(),
                             control_data_label_.c_str()) != 0) {
        all_sent = false;
      }
    }
    if (all_sent) {
      last_super_screen_revision_ = status.revision;
      last_super_screen_status_tick_ = now;
    }
  } else {
    for (const auto& id : force_reply_targets) {
      if (!IsAuthorizedController(id)) continue;
      SendControllerData(id, payload.data(), payload.size(),
                         control_data_label_.c_str());
    }
  }
#endif
}

}  // namespace crossdesk
