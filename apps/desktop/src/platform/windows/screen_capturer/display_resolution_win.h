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
#include <cstdint>
#include <cwchar>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "display_info.h"
#include "display_label.h"
#include <display_resolution.h>

namespace crossdesk {

inline constexpr int32_t kWindowsDpiScaleGetType = -3;
inline constexpr int32_t kWindowsDpiScaleSetType = -4;
inline constexpr int kWindowsDpiScales[] = {
    100, 125, 150, 175, 200, 225, 250, 300, 350, 400, 450, 500};

struct WindowsDpiScaleGet {
  DISPLAYCONFIG_DEVICE_INFO_HEADER header;
  int32_t min_scale_rel;
  int32_t cur_scale_rel;
  int32_t max_scale_rel;
};

struct WindowsDpiScaleSet {
  DISPLAYCONFIG_DEVICE_INFO_HEADER header;
  int32_t scale_rel;
};

inline bool ResolveWindowsDisplayConfigSource(const wchar_t *device,
                                              LUID &adapter_id,
                                              UINT32 &source_id) {
  if (!device || !device[0])
    return false;
  std::vector<DISPLAYCONFIG_PATH_INFO> paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes;
  LONG status = ERROR_INSUFFICIENT_BUFFER;
  UINT32 path_count = 0;
  UINT32 mode_count = 0;
  for (int attempt = 0; attempt < 3 && status == ERROR_INSUFFICIENT_BUFFER;
       ++attempt) {
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count,
                                    &mode_count) != ERROR_SUCCESS)
      return false;
    paths.resize(path_count);
    modes.resize(mode_count);
    status = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(),
                                &mode_count, modes.data(), nullptr);
  }
  if (status != ERROR_SUCCESS)
    return false;
  paths.resize(path_count);
  for (const auto &path : paths) {
    DISPLAYCONFIG_SOURCE_DEVICE_NAME source_name{};
    source_name.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
    source_name.header.size = sizeof(source_name);
    source_name.header.adapterId = path.sourceInfo.adapterId;
    source_name.header.id = path.sourceInfo.id;
    if (DisplayConfigGetDeviceInfo(&source_name.header) == ERROR_SUCCESS &&
        _wcsicmp(source_name.viewGdiDeviceName, device) == 0) {
      adapter_id = path.sourceInfo.adapterId;
      source_id = path.sourceInfo.id;
      return true;
    }
  }
  return false;
}

inline bool QueryWindowsDisplayScale(const wchar_t *device,
                                     std::optional<int> &current_scale,
                                     std::vector<int> &scales) {
  current_scale.reset();
  scales.clear();
  LUID adapter_id{};
  UINT32 source_id = 0;
  if (!ResolveWindowsDisplayConfigSource(device, adapter_id, source_id))
    return false;
  WindowsDpiScaleGet dpi{};
  dpi.header.type =
      static_cast<DISPLAYCONFIG_DEVICE_INFO_TYPE>(kWindowsDpiScaleGetType);
  dpi.header.size = sizeof(dpi);
  dpi.header.adapterId = adapter_id;
  dpi.header.id = source_id;
  if (DisplayConfigGetDeviceInfo(&dpi.header) != ERROR_SUCCESS ||
      dpi.max_scale_rel < dpi.min_scale_rel)
    return false;
  const int max_count = static_cast<int>(std::size(kWindowsDpiScales));
  const int count =
      std::min(int(dpi.max_scale_rel - dpi.min_scale_rel + 1), max_count);
  if (count <= 0)
    return false;
  scales.reserve(count);
  for (int i = 0; i < count; ++i)
    scales.push_back(kWindowsDpiScales[i]);
  const int cur_index = dpi.cur_scale_rel - dpi.min_scale_rel;
  if (cur_index < 0 || cur_index >= count) {
    scales.clear();
    return false;
  }
  current_scale = kWindowsDpiScales[cur_index];
  return true;
}

inline bool ApplyWindowsDisplayScale(const wchar_t *device,
                                     int requested_scale) {
  int requested_index = -1;
  const int max_count = static_cast<int>(std::size(kWindowsDpiScales));
  for (int i = 0; i < max_count; ++i) {
    if (kWindowsDpiScales[i] == requested_scale) {
      requested_index = i;
      break;
    }
  }
  if (requested_index < 0)
    return false;
  LUID adapter_id{};
  UINT32 source_id = 0;
  if (!ResolveWindowsDisplayConfigSource(device, adapter_id, source_id))
    return false;
  WindowsDpiScaleGet dpi{};
  dpi.header.type =
      static_cast<DISPLAYCONFIG_DEVICE_INFO_TYPE>(kWindowsDpiScaleGetType);
  dpi.header.size = sizeof(dpi);
  dpi.header.adapterId = adapter_id;
  dpi.header.id = source_id;
  if (DisplayConfigGetDeviceInfo(&dpi.header) != ERROR_SUCCESS ||
      dpi.max_scale_rel < dpi.min_scale_rel)
    return false;
  const int count =
      std::min(int(dpi.max_scale_rel - dpi.min_scale_rel + 1), max_count);
  if (requested_index >= count)
    return false;
  const int32_t target_rel = requested_index + dpi.min_scale_rel;
  if (dpi.cur_scale_rel == target_rel)
    return true;
  WindowsDpiScaleSet set_dpi{};
  set_dpi.header.type =
      static_cast<DISPLAYCONFIG_DEVICE_INFO_TYPE>(kWindowsDpiScaleSetType);
  set_dpi.header.size = sizeof(set_dpi);
  set_dpi.header.adapterId = adapter_id;
  set_dpi.header.id = source_id;
  set_dpi.scale_rel = target_rel;
  if (DisplayConfigSetDeviceInfo(&set_dpi.header) != ERROR_SUCCESS)
    return false;
  WindowsDpiScaleGet applied{};
  applied.header.type =
      static_cast<DISPLAYCONFIG_DEVICE_INFO_TYPE>(kWindowsDpiScaleGetType);
  applied.header.size = sizeof(applied);
  applied.header.adapterId = adapter_id;
  applied.header.id = source_id;
  return DisplayConfigGetDeviceInfo(&applied.header) == ERROR_SUCCESS &&
         applied.cur_scale_rel == target_rel;
}

// Injectable Win32 calls keep mode selection and failure handling testable
// without changing the developer's desktop.
struct WindowsResolutionApi {
  decltype(&EnumDisplaySettingsW) enumerate = &EnumDisplaySettingsW;
  decltype(&ChangeDisplaySettingsExW) change = &ChangeDisplaySettingsExW;
};

inline std::vector<DEVMODEW>
WindowsResolutionModes(const wchar_t *device, const DEVMODEW &current,
                       const WindowsResolutionApi &api = {}) {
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
    // Keep orientation, placement and scaling while choosing the nearest
    // supported refresh rate to the existing desktop mode.
    mode.dmPosition = current.dmPosition;
    mode.dmDisplayOrientation = current.dmDisplayOrientation;
    mode.dmDisplayFixedOutput = current.dmDisplayFixedOutput;
    mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL |
                    DM_DISPLAYFLAGS | DM_DISPLAYFREQUENCY |
                    (current.dmFields & (DM_POSITION | DM_DISPLAYORIENTATION |
                                         DM_DISPLAYFIXEDOUTPUT));
    const auto key =
        std::make_pair(int(mode.dmPelsWidth), int(mode.dmPelsHeight));
    const auto found = modes.find(key);
    if (found == modes.end() ||
        std::abs(double(mode.dmDisplayFrequency) - current.dmDisplayFrequency) <
            std::abs(double(found->second.dmDisplayFrequency) -
                     current.dmDisplayFrequency))
      modes[key] = mode;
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
                                       const WindowsResolutionApi &api = {}) {
  if (!ValidDisplayResolution(requested))
    return false;
  DEVMODEW current{};
  current.dmSize = sizeof(current);
  if (!api.enumerate(device, ENUM_CURRENT_SETTINGS, &current))
    return false;
  for (auto mode : WindowsResolutionModes(device, current, api)) {
    if (mode.dmPelsWidth != requested.width ||
        mode.dmPelsHeight != requested.height)
      continue;
    if (current.dmPelsWidth == requested.width &&
        current.dmPelsHeight == requested.height)
      return true;
    if (api.change(device, &mode, nullptr, CDS_TEST, nullptr) !=
        DISP_CHANGE_SUCCESSFUL)
      return false;
    // Dynamic change only; never persist remote choices in the user's registry.
    if (api.change(device, &mode, nullptr, 0, nullptr) !=
        DISP_CHANGE_SUCCESSFUL)
      return false;
    DEVMODEW applied{};
    applied.dmSize = sizeof(applied);
    if (api.enumerate(device, ENUM_CURRENT_SETTINGS, &applied) &&
        applied.dmPelsWidth == requested.width &&
        applied.dmPelsHeight == requested.height)
      return true;
    api.change(device, &current, nullptr, 0, nullptr);
    return false;
  }
  return false;
}

inline bool WindowsResolutionDeviceKey(const std::wstring &device,
                                       std::string &key) {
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
      GetMonitorInfoW(static_cast<HMONITOR>(display.handle), &monitor)) {
    if (GetDisplayLabel(monitor.szDevice) != display.name)
      return false;
    device = monitor.szDevice;
  } else {
    // A mode change can invalidate HMONITOR before capture publishes its new
    // geometry. Resolve the same native output; the interface key below still
    // protects change requests against a different monitor occupying the slot.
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
                                      const DEVMODEW &original) {
  return mode.dmPelsWidth == original.dmPelsWidth &&
         mode.dmPelsHeight == original.dmPelsHeight &&
         mode.dmBitsPerPel == original.dmBitsPerPel &&
         mode.dmDisplayFrequency == original.dmDisplayFrequency &&
         mode.dmDisplayFlags == original.dmDisplayFlags &&
         (!(original.dmFields & DM_DISPLAYORIENTATION) ||
          mode.dmDisplayOrientation == original.dmDisplayOrientation) &&
         (!(original.dmFields & DM_DISPLAYFIXEDOUTPUT) ||
          mode.dmDisplayFixedOutput == original.dmDisplayFixedOutput);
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
  std::optional<int> original_scale;
  std::vector<int> unused_scales;
  QueryWindowsDisplayScale(device.c_str(), original_scale, unused_scales);
  return [device, key, original, original_scale, api] {
    std::string current_key;
    // Resolve the native output, not a capture slot or stale HMONITOR. Never
    // apply a saved mode to a different monitor plugged into the same output.
    if (!WindowsResolutionDeviceKey(device, current_key) || current_key != key)
      return false;
    DEVMODEW current{};
    current.dmSize = sizeof(current);
    if (!api.enumerate(device.c_str(), ENUM_CURRENT_SETTINGS, &current)) return false;
    if (!SameWindowsResolutionMode(current, original)) {
      auto mode = original;
      if (api.change(device.c_str(), &mode, nullptr, CDS_TEST, nullptr) !=
              DISP_CHANGE_SUCCESSFUL ||
          api.change(device.c_str(), &mode, nullptr, 0, nullptr) !=
              DISP_CHANGE_SUCCESSFUL)
        return false;
      if (!api.enumerate(device.c_str(), ENUM_CURRENT_SETTINGS, &current) ||
          !SameWindowsResolutionMode(current, original))
        return false;
    }
    if (original_scale &&
        !ApplyWindowsDisplayScale(device.c_str(), *original_scale))
      return false;
    return true;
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
    for (const auto &mode : WindowsResolutionModes(device.c_str(), current))
      info.modes.push_back({int(mode.dmPelsWidth), int(mode.dmPelsHeight)});
    QueryWindowsDisplayScale(device.c_str(), info.current_scale, info.scales);
    result.push_back(std::move(info));
  }
  return result;
}

inline bool
ApplyWindowsDisplayResolution(const std::vector<DisplayInfo> &displays,
                              const DisplayResolutionChange &change) {
  if (change.display_id < 0 || change.display_id >= int(displays.size()))
    return false;
  std::wstring device;
  std::string key;
  if (!ResolveWindowsResolutionDisplay(displays[change.display_id], device,
                                       key) ||
      key != change.display_key)
    return false;
  if (!ApplyWindowsResolutionMode(device.c_str(), change.resolution))
    return false;
  if (change.scale && !ApplyWindowsDisplayScale(device.c_str(), *change.scale))
    return false;
  return true;
}

} // namespace crossdesk

#endif
