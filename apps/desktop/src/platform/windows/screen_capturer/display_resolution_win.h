/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-11
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DISPLAY_RESOLUTION_WIN_H_
#define _DISPLAY_RESOLUTION_WIN_H_

#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "../virtual_display/windows_display_layout.h"
#include "../windows_thread_dpi.h"
#include "display_info.h"
#include "display_label.h"
#include "display_mode_record.h"
#include "rd_log.h"
#include <display_resolution.h>

namespace crossdesk {

// Injectable Win32 calls keep mode selection and failure handling testable
// without changing the developer's desktop.
struct WindowsResolutionApi {
  decltype(&EnumDisplaySettingsW) enumerate = &EnumDisplaySettingsW;
  decltype(&ChangeDisplaySettingsExW) change = &ChangeDisplaySettingsExW;
};

inline DisplayModeRecord::Mode WindowsModeSignature(const DEVMODEW &mode) {
  return {mode.dmPelsWidth, mode.dmPelsHeight, mode.dmBitsPerPel,
          mode.dmDisplayFrequency, mode.dmDisplayFlags,
          mode.dmDisplayOrientation, mode.dmDisplayFixedOutput};
}

inline void KeepWindowsDisplayLayout(DEVMODEW &mode, const DEVMODEW &current) {
  mode.dmPosition = current.dmPosition;
  mode.dmDisplayOrientation = current.dmDisplayOrientation;
  mode.dmDisplayFixedOutput = current.dmDisplayFixedOutput;
  mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL |
                  DM_DISPLAYFLAGS | DM_DISPLAYFREQUENCY |
                  (current.dmFields & (DM_POSITION | DM_DISPLAYORIENTATION |
                                       DM_DISPLAYFIXEDOUTPUT));
}

inline std::vector<DEVMODEW>
WindowsResolutionModes(const wchar_t *device, const DEVMODEW &current,
                       const WindowsResolutionApi &api = {}, int vdd_fps = 0,
                       DisplayResolution requested = {}) {
  std::vector<DEVMODEW> timings;
  std::map<std::pair<int, int>, DEVMODEW> modes;
  for (DWORD index = 0; index < 16384; ++index) {
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (!api.enumerate(device, index, &mode))
      break;
    if (mode.dmBitsPerPel != current.dmBitsPerPel ||
        (mode.dmDisplayFlags & DM_INTERLACED) || mode.dmPelsWidth > 32768 ||
        mode.dmPelsHeight > 32768 ||
        !ValidDisplayResolution(
            {int(mode.dmPelsWidth), int(mode.dmPelsHeight)}))
      continue;
    KeepWindowsDisplayLayout(mode, current);
    // Retain alternate timings only when actually changing a VDD mode.
    // The menu still advertises each resolution exactly once.
    if (vdd_fps > 0 && ValidDisplayResolution(requested)) {
      if (mode.dmPelsWidth == requested.width && mode.dmPelsHeight == requested.height &&
          mode.dmDisplayFrequency > 1) timings.push_back(mode);
      continue;
    }
    const auto key =
        std::make_pair(int(mode.dmPelsWidth), int(mode.dmPelsHeight));
    const auto found = modes.find(key);
    if (found == modes.end()) {
      modes.emplace(key, mode);
      continue;
    }
    if (std::abs(double(mode.dmDisplayFrequency) - current.dmDisplayFrequency) <
        std::abs(double(found->second.dmDisplayFrequency) - current.dmDisplayFrequency))
      found->second = mode;
  }
  if (!timings.empty()) {
    std::stable_sort(timings.begin(), timings.end(), [=](const auto& a, const auto& b) {
      return PreferVddRefreshRate(a.dmDisplayFrequency, b.dmDisplayFrequency, vdd_fps);
    });
    timings.erase(std::unique(timings.begin(), timings.end(), [](const auto& a, const auto& b) {
      return a.dmDisplayFrequency == b.dmDisplayFrequency;
    }), timings.end());
    return timings;
  }
  std::vector<DEVMODEW> result;
  for (auto it = modes.rbegin(); it != modes.rend(); ++it) {
    result.push_back(it->second);
    if (result.size() == kMaxDisplayResolutionModes)
      break;
  }
  return result;
}

inline bool ApplyWindowsResolutionMode(const wchar_t *device,
                                       DisplayResolution requested,
                                       const WindowsResolutionApi &api = {},
                                       const BeforeDisplayModeChange &before = {},
                                       bool defer_verification = false,
                                       int vdd_fps = 0,
                                       const std::function<bool()> &same_target = {}) {
  const auto label = GetDisplayLabel(device);
  if (!ValidDisplayResolution(requested))
    return false;
  DEVMODEW current{};
  current.dmSize = sizeof(current);
  if (!api.enumerate(device, ENUM_CURRENT_SETTINGS, &current)) {
    LOG_WARN("Display resolution: {} cannot read current mode", label);
    return false;
  }
  for (auto mode : WindowsResolutionModes(device, current, api, vdd_fps, requested)) {
    if (mode.dmPelsWidth != requested.width ||
        mode.dmPelsHeight != requested.height)
      continue;
    if (current.dmPelsWidth == requested.width &&
        current.dmPelsHeight == requested.height &&
        (!vdd_fps || current.dmDisplayFrequency == mode.dmDisplayFrequency))
      return true;
    const LONG test = api.change(device, &mode, nullptr, CDS_TEST, nullptr);
    LOG_INFO("Display resolution: {} {}x{}@{} -> {}x{}@{}, CDS_TEST={}", label,
             current.dmPelsWidth, current.dmPelsHeight, current.dmDisplayFrequency,
             mode.dmPelsWidth, mode.dmPelsHeight, mode.dmDisplayFrequency, test);
    if (test != DISP_CHANGE_SUCCESSFUL) {
      if (vdd_fps) continue;
      return false;
    }
    if (before || same_target) {
      if ((before && !before({WindowsModeSignature(current), WindowsModeSignature(mode)})) ||
          (same_target && !same_target())) {
        LOG_WARN("Display resolution: {} recovery preparation or identity check failed", label);
        return false;
      }
      DEVMODEW latest{};
      latest.dmSize = sizeof(latest);
      if (!api.enumerate(device, ENUM_CURRENT_SETTINGS, &latest) ||
          WindowsModeSignature(latest) != WindowsModeSignature(current)) {
        LOG_WARN("Display resolution: {} mode unavailable or changed before apply", label);
        return false;
      }
      KeepWindowsDisplayLayout(mode, latest);
    }
    // Dynamic change only; never persist remote choices in the user's registry.
    const LONG result = api.change(device, &mode, nullptr, 0, nullptr);
    LOG_INFO("Display resolution: {} ChangeDisplaySettingsExW result={}", label, result);
    if (result != DISP_CHANGE_SUCCESSFUL) {
      DEVMODEW latest{};
      latest.dmSize = sizeof(latest);
      if (vdd_fps && api.enumerate(device, ENUM_CURRENT_SETTINGS, &latest) &&
          WindowsModeSignature(latest) == WindowsModeSignature(current)) continue;
      return false;
    }
    // Live requests verify against the actual snapshot used for the reply.
    // Startup preferences still use the synchronous path and its own retry loop.
    if (defer_verification) return true;
    DEVMODEW applied{};
    applied.dmSize = sizeof(applied);
    if (api.enumerate(device, ENUM_CURRENT_SETTINGS, &applied) &&
        applied.dmPelsWidth == requested.width &&
        applied.dmPelsHeight == requested.height &&
        (!vdd_fps || applied.dmDisplayFrequency == mode.dmDisplayFrequency))
      return true;
    // A hotplug can recycle DISPLAYn while Windows applies the mode. Never
    // roll back another output or try alternate timings on its behalf.
    if (same_target && !same_target()) {
      LOG_WARN("Display resolution: {} target changed before rollback", label);
      return false;
    }
    const LONG rollback = api.change(device, &current, nullptr, 0, nullptr);
    LOG_WARN("Display resolution: {} verification failed, read {}x{}@{}, rollback={}",
             label, applied.dmPelsWidth, applied.dmPelsHeight, applied.dmDisplayFrequency, rollback);
    if (!vdd_fps || rollback != DISP_CHANGE_SUCCESSFUL ||
        !api.enumerate(device, ENUM_CURRENT_SETTINGS, &applied) ||
        WindowsModeSignature(applied) != WindowsModeSignature(current)) return false;
  }
  LOG_WARN("Display resolution: {} mode {}x{} no longer available", label,
           requested.width, requested.height);
  return false;
}

inline bool WindowsResolutionDeviceKey(const std::wstring &device,
                                       std::string &key) {
  key = ManagedVddKey(device);
  if (!key.empty()) return true;
  DISPLAY_DEVICEW target{};
  target.cb = sizeof(target);
  if (!EnumDisplayDevicesW(device.c_str(), 0, &target,
                           EDD_GET_DEVICE_INTERFACE_NAME) ||
      !target.DeviceID[0])
    return false;
  key = WideToUtf8(device) + "|" + WideToUtf8(target.DeviceID);
  return true;
}

inline bool ResolveWindowsResolutionDisplay(const DisplayInfo &display,
                                            std::wstring &device,
                                            std::string &key) {
  if (display.width <= 0 || display.height <= 0)
    return false;
  MONITORINFOEXW monitor{};
  monitor.cbSize = sizeof(monitor);
  if (display.handle &&
      GetMonitorInfoW(static_cast<HMONITOR>(display.handle), &monitor) &&
      GetDisplayLabel(monitor.szDevice) == display.name) {
    device = monitor.szDevice;
  } else {
    // Windows can invalidate or recycle HMONITOR before capture updates.
    // Resolve by name and still check the interface key before any change.
    for (DWORD index = 0; index < 256; ++index) {
      DISPLAY_DEVICEW adapter{};
      adapter.cb = sizeof(adapter);
      if (!EnumDisplayDevicesW(nullptr, index, &adapter, 0))
        break;
      if ((adapter.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) &&
          GetDisplayLabel(adapter.DeviceName) == display.name) {
        device = adapter.DeviceName;
        break;
      }
    }
    if (device.empty())
      return false;
  }
  return WindowsResolutionDeviceKey(device, key);
}

inline bool SameWindowsResolutionMode(const DEVMODEW &mode,
                                      const DEVMODEW &original,
                                      bool after_restore = false) {
  // Some drivers report the same 59.94 Hz timing as 59 or 60. Always request
  // the original timing first. Only tolerate this alias after a successful set.
  const bool rounded = after_restore &&
      ((mode.dmDisplayFrequency == 59 && original.dmDisplayFrequency == 60) ||
       (mode.dmDisplayFrequency == 60 && original.dmDisplayFrequency == 59));
  return mode.dmPelsWidth == original.dmPelsWidth &&
         mode.dmPelsHeight == original.dmPelsHeight &&
         mode.dmBitsPerPel == original.dmBitsPerPel &&
         (mode.dmDisplayFrequency == original.dmDisplayFrequency || rounded) &&
         mode.dmDisplayFlags == original.dmDisplayFlags &&
         (!(original.dmFields & DM_DISPLAYORIENTATION) ||
          mode.dmDisplayOrientation == original.dmDisplayOrientation) &&
         (!(original.dmFields & DM_DISPLAYFIXEDOUTPUT) ||
          mode.dmDisplayFixedOutput == original.dmDisplayFixedOutput);
}

inline bool RestoreWindowsResolutionMode(const wchar_t *device, DEVMODEW mode,
                                         const WindowsResolutionApi &api) {
  const LONG test = api.change(device, &mode, nullptr, CDS_TEST, nullptr);
  if (test != DISP_CHANGE_SUCCESSFUL) {
    LOG_WARN("Display resolution: {} restore {}x{}@{} CDS_TEST={}", GetDisplayLabel(device),
             mode.dmPelsWidth, mode.dmPelsHeight, mode.dmDisplayFrequency, test);
    return false;
  }
  const LONG result = api.change(device, &mode, nullptr, 0, nullptr);
  LOG_INFO("Display resolution: {} restore {}x{}@{} result={}", GetDisplayLabel(device),
           mode.dmPelsWidth, mode.dmPelsHeight, mode.dmDisplayFrequency, result);
  if (result != DISP_CHANGE_SUCCESSFUL) return false;
  DEVMODEW current{};
  current.dmSize = sizeof(current);
  if (api.enumerate(device, ENUM_CURRENT_SETTINGS, &current) &&
      SameWindowsResolutionMode(current, mode, /*after_restore=*/true)) return true;
  LOG_WARN("Display resolution: {} restore verification failed, read {}x{}@{}",
           GetDisplayLabel(device), current.dmPelsWidth, current.dmPelsHeight,
           current.dmDisplayFrequency);
  return false;
}

inline bool RecoverWindowsResolutionMode(const wchar_t *device, const std::string &key,
                                         const DisplayModeRecord &record,
                                         const WindowsResolutionApi &api = {}) {
  DEVMODEW current{};
  current.dmSize = sizeof(current);
  if (!api.enumerate(device, ENUM_CURRENT_SETTINGS, &current)) return false;
  if (!record.Matches(WindowsModeSignature(current))) return true;
  if (WindowsModeSignature(current) == record.original) return true;
  // Enumerate all timings, including the original refresh rate, rather than
  // using the menu's one choice per resolution. Keep the user's placement.
  for (DWORD index = 0; index < 16384; ++index) {
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (!api.enumerate(device, index, &mode)) break;
    KeepWindowsDisplayLayout(mode, current);
    if (WindowsModeSignature(mode) != record.original) continue;
    // A driver enumeration may take long enough for a local settings change.
    std::string current_key;
    if (!WindowsResolutionDeviceKey(device, current_key) || current_key != key) return false;
    if (!api.enumerate(device, ENUM_CURRENT_SETTINGS, &current)) return false;
    if (!record.Matches(WindowsModeSignature(current))) return true;
    KeepWindowsDisplayLayout(mode, current);
    return RestoreWindowsResolutionMode(device, mode, api);
  }
  return false;
}

inline bool RecoverWindowsDisplayResolution(const std::string &key, const DisplayModeRecord &record) {
  for (DWORD index = 0; index < 256; ++index) {
    DISPLAY_DEVICEW adapter{};
    adapter.cb = sizeof(adapter);
    if (!EnumDisplayDevicesW(nullptr, index, &adapter, 0)) break;
    std::string current_key;
    if ((adapter.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) &&
        WindowsResolutionDeviceKey(adapter.DeviceName, current_key) && current_key == key)
      return RecoverWindowsResolutionMode(adapter.DeviceName, key, record);
  }
  return false;
}

inline int WindowsDisplayScalePercent(const std::wstring &device) {
  DEVMODEW mode{};
  mode.dmSize = sizeof(mode);
  if (!EnumDisplaySettingsW(device.c_str(), ENUM_CURRENT_SETTINGS, &mode)) return 0;
  const auto scale = WindowsDisplayScaleAt({mode.dmPosition.x, mode.dmPosition.y}, device.c_str(), 0);
  return int(std::lround(scale * 100));
}

inline bool RecoverWindowsDisplayScale(const std::string &key, const DisplayModeRecord &record) {
  if (record.original.size() != 1 || record.original.front() < 100 || record.original.front() > 500 ||
      IsManagedVddKey(key)) return false;
  for (DWORD index = 0; index < 256; ++index) {
    DISPLAY_DEVICEW adapter{sizeof(adapter)};
    if (!EnumDisplayDevicesW(nullptr, index, &adapter, 0)) break;
    std::string current_key;
    if (!(adapter.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) ||
        !WindowsResolutionDeviceKey(adapter.DeviceName, current_key) || current_key != key) continue;
    const int current = WindowsDisplayScalePercent(adapter.DeviceName);
    if (!current) return false;
    // Respect a local adjustment made since the last remote change.
    if (!record.Matches({uint64_t(current)})) return true;
    return SetWindowsDisplayScale(adapter.DeviceName, current, int(record.original.front()));
  }
  return false;
}

inline bool SameWindowsResolutionDevice(const std::wstring &device, const std::string &key,
                                        const LUID &adapter) {
  if (IsManagedVddKey(key)) {
    LUID live{};
    return ManagedVddKey(device, &live) == key && live.LowPart == adapter.LowPart &&
           live.HighPart == adapter.HighPart;
  }
  std::string current_key;
  return WindowsResolutionDeviceKey(device, current_key) && current_key == key;
}

inline std::function<bool()> CaptureWindowsDisplayResolution(
    const std::vector<DisplayInfo> &displays,
    const DisplayResolutionChange &change,
    const WindowsResolutionApi &api = {}) {
  if (change.display_id < 0 || change.display_id >= int(displays.size()))
    return {};
  std::wstring device;
  std::string key;
  if (!ResolveWindowsResolutionDisplay(displays[change.display_id], device, key) ||
      key != change.display_key)
    return {};
  DEVMODEW original{};
  original.dmSize = sizeof(original);
  if (!api.enumerate(device.c_str(), ENUM_CURRENT_SETTINGS, &original)) return {};
  LUID adapter{};
  if (IsManagedVddKey(key) && ManagedVddKey(device, &adapter) != key) return {};
  return [device, key, original, api, adapter] {
    // A removed software device has no mode left to restore. Keep a missing
    // physical display pending in case it is reattached.
    if (!SameWindowsResolutionDevice(device, key, adapter)) return IsManagedVddKey(key);
    DEVMODEW current{};
    current.dmSize = sizeof(current);
    if (!api.enumerate(device.c_str(), ENUM_CURRENT_SETTINGS, &current)) return false;
    if (SameWindowsResolutionMode(current, original)) return true;
    return RestoreWindowsResolutionMode(device.c_str(), original, api);
  };
}

inline std::vector<DisplayResolutionInfo>
QueryWindowsDisplayResolutions(const std::vector<DisplayInfo> &displays) {
  std::vector<DisplayResolutionInfo> result;
  for (int index = 0;
       index < int(displays.size()) && index < kMaxResolutionDisplays;
       ++index) {
    DisplayResolutionInfo info;
    info.display_id = index;
    std::wstring device;
    if (!ResolveWindowsResolutionDisplay(displays[index], device,
                                         info.display_key))
      continue;
    DEVMODEW current{};
    current.dmSize = sizeof(current);
    if (!EnumDisplaySettingsW(device.c_str(), ENUM_CURRENT_SETTINGS, &current))
      continue;
    info.current = {int(current.dmPelsWidth), int(current.dmPelsHeight)};
    if (!ValidDisplayResolution(info.current))
      continue;
    // CrossDesk's unattended headless VDD is an independent output. It can
    // change its own mode without touching a physical monitor, so it should
    // participate in the same controller-window matching path as the
    // temporary extended output. Privacy VDDs remain under the isolated
    // display guard and are handled by the virtual-follow path below.
    info.independent_resize = IsIndependentVddKey(info.display_key);
    info.supports_virtual_follow = current.dmPosition.x == 0 && current.dmPosition.y == 0 &&
        !GetSystemMetrics(SM_REMOTESESSION) && !IsManagedVddKey(info.display_key) &&
        !IsVddDisplayDevice(device);
    // A mode switch can invalidate the capture handle. Use the current
    // desktop position and verify the output before taking its DPI.
    const float scale = WindowsDisplayScaleAt(
        {current.dmPosition.x, current.dmPosition.y}, device.c_str(), 0);
    if (ValidDesktopScale(scale)) {
      info.desktop_scale = scale;
      info.scale_percentages = WindowsDisplayScaleOptions(device, info.ScalePercent());
    }
    for (const auto &mode : WindowsResolutionModes(device.c_str(), current))
      info.modes.push_back({int(mode.dmPelsWidth), int(mode.dmPelsHeight)});
    result.push_back(std::move(info));
  }
  return result;
}

inline bool
ApplyWindowsDisplayResolution(const std::vector<DisplayInfo> &displays,
                              const DisplayResolutionChange &change,
                              const BeforeDisplayModeChange &before = {},
                              bool defer_verification = false) {
  if (change.display_id < 0 || change.display_id >= int(displays.size()))
    return false;
  std::wstring device;
  std::string key;
  if (!ResolveWindowsResolutionDisplay(displays[change.display_id], device,
                                       key) ||
      key != change.display_key) {
    LOG_WARN("Display resolution: request={} slot={} target unavailable or replaced",
             change.request_id, change.display_id);
    return false;
  }
  const int fps = IsManagedVddKey(key) ? VddTargetFrameRate() : 0;
  LUID adapter{};
  if (fps && ManagedVddKey(device, &adapter) != key) return false;
  return ApplyWindowsResolutionMode(device.c_str(), change.resolution, {}, before,
      defer_verification, fps, [&] { return SameWindowsResolutionDevice(device, key, adapter); });
}

inline bool AcquireWindowsExtendedDisplay(VddDisplay& lease, const std::atomic<bool>& cancelled,
                                          std::string& error,
                                          VirtualDisplayMode size = kDefaultVirtualDisplayMode) {
  windows_display::Layout desktop;
  if (!desktop.Read() || desktop.VddPath(kVddExtendedInstance)) {
    error = "vdd_original_desktop_unavailable";
    return false;
  }
  VirtualDisplaySettings settings{size};
  settings.extended_output = true;
  if (!lease.Acquire(settings, false, &error, cancelled) || cancelled.load()) return false;

  std::lock_guard lock(windows_display_mode_mutex);
  windows_display::Layout applied;
  if (!desktop.Extend(applied, [&] { return cancelled.load(); }, size)) {
    error = "vdd_extend_desktop_failed";
    return false;
  }
  const auto device = FindExtendedVddDeviceName();
  LUID adapter{};
  const auto key = ManagedVddKey(device, &adapter);
  if (device.empty() || key.find(kVddExtendedKey) != 0) {
    error = "vdd_extension_not_independent";
    return false;
  }
  // The original desktop was verified by connector, including its timings.
  // Some drivers initially attach at 800x600 regardless of EDID preference.
  const auto current = [&] {
    return !cancelled.load() && SameWindowsResolutionDevice(device, key, adapter);
  };
  if (current() && ApplyWindowsResolutionMode(device.c_str(),
      {settings.mode.width, settings.mode.height}, {}, {}, false, VddTargetFrameRate(), current))
    return true;
  error = "vdd_extension_mode_failed";
  return false;
}

} // namespace crossdesk

#endif
