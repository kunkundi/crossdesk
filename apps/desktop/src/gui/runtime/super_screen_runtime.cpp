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

int ResolveDisplayIndexForGdiDevice(const std::wstring& gdi_device,
                                    const std::vector<HostDisplay>& host_list,
                                    bool physical_off) {
  if (physical_off) return 0;
  if (gdi_device.empty()) return -1;
  const std::string utf8_dev = WideToUtf8(gdi_device);
  for (size_t i = 0; i < host_list.size(); ++i) {
    if (_stricmp(host_list[i].name.c_str(), utf8_dev.c_str()) == 0) {
      return static_cast<int>(i);
    }
  }
  // Fallback: enumerate attached GDI displays in OS desktop order.
  int attached_idx = 0;
  for (DWORD idx = 0;; ++idx) {
    DISPLAY_DEVICEW dd{sizeof(dd)};
    if (!EnumDisplayDevicesW(nullptr, idx, &dd, 0)) break;
    if (!(dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)) continue;
    if (_wcsicmp(dd.DeviceName, gdi_device.c_str()) == 0) {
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
  super_screen_backend_.Stop();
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
  super_screen_status_.supported = supported;
  super_screen_status_.high_refresh_supported = high_refresh_supported;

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
    super_screen_status_.state =
        supported ? SuperScreenState::off : SuperScreenState::unsupported;
    super_screen_status_.physical_displays_off = false;
    super_screen_status_.display_index = -1;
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
      super_screen_status_.state = SuperScreenState::unsupported;
      super_screen_status_.error_code = "unsupported";
      super_screen_status_.request_id = command.request_id;
      ++super_screen_status_.revision;
      continue;
    }

    if (command.flag == SuperScreenCommandFlag::enable ||
        command.flag == SuperScreenCommandFlag::update) {
      if (!ValidSuperScreenResolution(command.width, command.height) ||
          !ValidSuperScreenRefreshRate(command.refresh_rate)) {
        super_screen_status_.state = SuperScreenState::failed;
        super_screen_status_.error_code = "invalid_params";
        super_screen_status_.request_id = command.request_id;
        ++super_screen_status_.revision;
        continue;
      }
      std::string err_code;
      const bool ok = super_screen_backend_.active()
                          ? super_screen_backend_.Update(
                                command.width, command.height,
                                command.refresh_rate,
                                command.turn_off_physical_displays, &err_code)
                          : super_screen_backend_.Start(
                                command.width, command.height,
                                command.refresh_rate,
                                command.turn_off_physical_displays, &err_code);
      super_screen_status_.request_id = command.request_id;
      if (ok) {
        super_screen_status_.state = SuperScreenState::starting;
        super_screen_status_.error_code.clear();
        super_screen_pending_announce_ = true;
      } else {
        super_screen_status_.state = SuperScreenState::failed;
        super_screen_status_.error_code =
            err_code.empty() ? "guard_launch_failed" : err_code;
      }
      ++super_screen_status_.revision;
    } else if (command.flag == SuperScreenCommandFlag::disable) {
      super_screen_status_.request_id = command.request_id;
      if (super_screen_backend_.active()) {
        super_screen_backend_.Stop();
        super_screen_status_.state = SuperScreenState::stopping;
        super_screen_status_.error_code.clear();
        super_screen_pending_announce_ = true;
      } else {
        super_screen_status_.state = SuperScreenState::off;
        super_screen_status_.physical_displays_off = false;
        super_screen_status_.display_index = -1;
        super_screen_status_.error_code.clear();
      }
      ++super_screen_status_.revision;
    }
  }

  if (super_screen_backend_.active()) {
    SuperScreenBackendStatus backend_status;
    super_screen_backend_.Poll(&backend_status);
    const auto prev_state = super_screen_status_.state;
    const int prev_w = super_screen_status_.width;
    const int prev_h = super_screen_status_.height;
    const int prev_hz = super_screen_status_.refresh_rate;
    const bool prev_off = super_screen_status_.physical_displays_off;
    const int prev_idx = super_screen_status_.display_index;
    const std::string prev_err = super_screen_status_.error_code;

    super_screen_status_.state = backend_status.state;
    super_screen_status_.width = backend_status.width;
    super_screen_status_.height = backend_status.height;
    super_screen_status_.refresh_rate = backend_status.refresh_rate;
    super_screen_status_.fallback_60hz = backend_status.fallback_60hz;
    super_screen_status_.physical_displays_off =
        backend_status.physical_displays_off;
    super_screen_status_.error_code = backend_status.error_code;

    if (backend_status.state == SuperScreenState::active) {
      devices_.SyncDisplayInfo();
      const int resolved_idx = ResolveDisplayIndexForGdiDevice(
          backend_status.device_name, devices_.host_display_list(),
          backend_status.physical_displays_off);
      super_screen_status_.display_index = resolved_idx;
      if (prev_state != SuperScreenState::active ||
          prev_w != super_screen_status_.width ||
          prev_h != super_screen_status_.height ||
          prev_hz != super_screen_status_.refresh_rate ||
          prev_off != super_screen_status_.physical_displays_off) {
        topology_needs_announce = true;
      }
    } else if (backend_status.state == SuperScreenState::off ||
               backend_status.state == SuperScreenState::failed) {
      super_screen_status_.physical_displays_off = false;
      super_screen_status_.display_index = -1;
      if (super_screen_pending_announce_ ||
          prev_state == SuperScreenState::active ||
          prev_state == SuperScreenState::stopping) {
        topology_needs_announce = true;
      }
    }

    if (prev_state != super_screen_status_.state ||
        prev_w != super_screen_status_.width ||
        prev_h != super_screen_status_.height ||
        prev_hz != super_screen_status_.refresh_rate ||
        prev_off != super_screen_status_.physical_displays_off ||
        prev_idx != super_screen_status_.display_index ||
        prev_err != super_screen_status_.error_code) {
      ++super_screen_status_.revision;
    }
  } else if (super_screen_status_.state == SuperScreenState::stopping ||
             super_screen_status_.state == SuperScreenState::active) {
    super_screen_status_.state =
        supported ? SuperScreenState::off : SuperScreenState::unsupported;
    super_screen_status_.physical_displays_off = false;
    super_screen_status_.display_index = -1;
    super_screen_status_.error_code.clear();
    ++super_screen_status_.revision;
    topology_needs_announce = true;
  } else if (super_screen_status_.state == SuperScreenState::unsupported &&
             supported) {
    super_screen_status_.state = SuperScreenState::off;
  }

  if (topology_needs_announce) {
    super_screen_pending_announce_ = false;
    next_display_resolution_poll_ = 0;
    devices_.SyncDisplayInfo();
    for (const auto& id : controllers) {
      if (IsAuthorizedController(id)) {
        AnnounceHostCapabilities(id);
      }
    }
  }

  const uint64_t now = SDL_GetTicks();
  const bool revision_changed =
      super_screen_status_.revision != last_super_screen_revision_;
  const bool heartbeat_due =
      super_screen_status_.state == SuperScreenState::active &&
      (last_super_screen_status_tick_ == 0 ||
       now - last_super_screen_status_tick_ >= 2000);

  if (!revision_changed && !heartbeat_due && force_reply_targets.empty()) {
    return;
  }

  RemoteAction reply{};
  reply.type = ControlType::super_screen_status;
  reply.super_screen_status = super_screen_status_;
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
      last_super_screen_revision_ = super_screen_status_.revision;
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
