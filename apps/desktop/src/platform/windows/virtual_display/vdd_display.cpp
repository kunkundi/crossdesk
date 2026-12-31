/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-17
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "vdd_display.h"

#include <cfgmgr32.h>
#include <initguid.h>
#include <devpkey.h>
#include <sddl.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "rd_log.h"
#include "../screen_capturer/display_presence.h"
#include "../screen_capturer/display_resolution_win.h"
#include <video_frame_rates.h>

namespace crossdesk {
namespace {

std::atomic<int> target_frame_rate{60};
constexpr wchar_t kCrossDeskKey[] = L"SOFTWARE\\CrossDesk";

std::string Narrow(const std::wstring& value) {
  if (value.empty()) return {};
  const int size = WideCharToMultiByte(CP_UTF8, 0, value.data(),
                                       static_cast<int>(value.size()), nullptr,
                                       0, nullptr, nullptr);
  std::string result(static_cast<size_t>((std::max)(size, 0)), '\0');
  if (size > 0) {
    WideCharToMultiByte(CP_UTF8, 0, value.data(),
                        static_cast<int>(value.size()), result.data(), size,
                        nullptr, nullptr);
  }
  return result;
}

void SetError(std::string* error, const std::string& message) {
  if (error != nullptr) *error = message;
}

}  // namespace

namespace {

// CM_Get_Device_Interface_PropertyW / CM_Get_DevNode_PropertyW /
// CM_Set_DevNode_PropertyW are Windows 8+ exports in cfgmgr32.dll.
// Resolve them dynamically so Windows 7 can load the binary cleanly.
template <typename Fn>
Fn ResolveCfgMgrProc(const char* name) {
  const HMODULE module = GetModuleHandleW(L"cfgmgr32.dll");
  return module ? reinterpret_cast<Fn>(GetProcAddress(module, name)) : nullptr;
}

CONFIGRET GetDeviceInterfacePropertyW(LPCWSTR iface, const DEVPROPKEY* key,
                                      DEVPROPTYPE* type, PBYTE buffer,
                                      PULONG size, ULONG flags) {
  static const auto fn = ResolveCfgMgrProc<decltype(&CM_Get_Device_Interface_PropertyW)>(
      "CM_Get_Device_Interface_PropertyW");
  return fn ? fn(iface, key, type, buffer, size, flags) : CR_CALL_NOT_IMPLEMENTED;
}

CONFIGRET GetDevNodePropertyW(DEVINST node, const DEVPROPKEY* key,
                              DEVPROPTYPE* type, PBYTE buffer,
                              PULONG size, ULONG flags) {
  static const auto fn = ResolveCfgMgrProc<decltype(&CM_Get_DevNode_PropertyW)>(
      "CM_Get_DevNode_PropertyW");
  return fn ? fn(node, key, type, buffer, size, flags) : CR_CALL_NOT_IMPLEMENTED;
}

CONFIGRET SetDevNodePropertyW(DEVINST node, const DEVPROPKEY* key,
                              DEVPROPTYPE type, PBYTE buffer,
                              ULONG size, ULONG flags) {
  static const auto fn = ResolveCfgMgrProc<decltype(&CM_Set_DevNode_PropertyW)>(
      "CM_Set_DevNode_PropertyW");
  return fn ? fn(node, key, type, buffer, size, flags) : CR_CALL_NOT_IMPLEMENTED;
}

}  // namespace

// Resolve the target adapter even in a clone group where the GDI source
// belongs to a physical GPU.
std::wstring DisplayAdapterInstanceId(const DISPLAYCONFIG_PATH_TARGET_INFO& target) {
  DISPLAYCONFIG_ADAPTER_NAME adapter{};
  adapter.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADAPTER_NAME, sizeof(adapter), target.adapterId, 0};
  if (DisplayConfigGetDeviceInfo(&adapter.header) != ERROR_SUCCESS) return {};
  wchar_t instance[MAX_DEVICE_ID_LEN]{};
  DEVPROPTYPE type;
  ULONG bytes = sizeof(instance);
  if (GetDeviceInterfacePropertyW(adapter.adapterDevicePath, &DEVPKEY_Device_InstanceId,
          &type, reinterpret_cast<BYTE*>(instance), &bytes, 0) != CR_SUCCESS ||
      type != DEVPROP_TYPE_STRING) return {};
  return instance;
}

std::wstring VddInstance(const DISPLAYCONFIG_PATH_TARGET_INFO& target) {
  auto instance = DisplayAdapterInstanceId(target);
  DEVINST node;
  if (instance.empty() ||
      CM_Locate_DevNodeW(&node, instance.data(), CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS) return {};
  wchar_t ids[MAX_DEVICE_ID_LEN * 2 + 2]{};
  ULONG bytes = sizeof(ids) - 2 * sizeof(wchar_t);
  if (CM_Get_DevNode_Registry_PropertyW(node, CM_DRP_HARDWAREID, nullptr,
          ids, &bytes, 0) != CR_SUCCESS) return {};
  for (const wchar_t* id = ids; *id; id += wcslen(id) + 1) {
    if (IsVddHardwareId(id)) return instance;
  }
  return {};
}

namespace {

bool IsVddAdapter(const DISPLAY_DEVICEW& adapter) {
  constexpr wchar_t prefix[] = L"SWD\\CrossDeskVDD\\";
  return IsVddHardwareId(adapter.DeviceID) ||
         _wcsnicmp(adapter.DeviceID, prefix, std::size(prefix) - 1) == 0 ||
         (_wcsicmp(adapter.DeviceString, L"Virtual Display Driver") == 0 &&
          _wcsnicmp(adapter.DeviceID, L"ROOT\\DISPLAY\\", 13) == 0);
}

struct VddSource {
  std::wstring instance;
  std::wstring device;
};

std::vector<VddSource> VddSources(bool managed_only) {
  std::vector<VddSource> sources;
  std::vector<DISPLAYCONFIG_PATH_INFO> paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes;
  if (ReadWindowsDisplayConfig(QDC_ONLY_ACTIVE_PATHS | QDC_VIRTUAL_MODE_AWARE, paths, modes)) {
    // Enumerating the primary output first is not a stable connector order.
    if (managed_only) std::sort(paths.begin(), paths.end(), [](const auto& a, const auto& b) {
      return a.targetInfo.id < b.targetInfo.id;
    });
    for (const auto& path : paths) {
      if (!path.targetInfo.targetAvailable) continue;
      auto instance = VddInstance(path.targetInfo);
      if (instance.empty()) continue;
      if (managed_only && !IsPrivacyVddInstance(instance.c_str()) &&
          _wcsicmp(instance.c_str(), kVddExtendedInstance) &&
          _wcsicmp(instance.c_str(), kVddHeadlessInstance)) continue;
      DISPLAYCONFIG_SOURCE_DEVICE_NAME name{};
      name.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(name),
                     path.sourceInfo.adapterId, path.sourceInfo.id};
      if (DisplayConfigGetDeviceInfo(&name.header) == ERROR_SUCCESS)
        sources.push_back({std::move(instance), name.viewGdiDeviceName});
    }
    if (!sources.empty() || managed_only) return sources;
  }
  // A secure desktop can deny CCD queries while GDI still sees the adapter.
  for (DWORD i = 0;; ++i) {
    DISPLAY_DEVICEW adapter{sizeof(adapter)};
    if (!EnumDisplayDevicesW(nullptr, i, &adapter, 0)) break;
    if ((adapter.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) && IsVddAdapter(adapter))
      sources.push_back({adapter.DeviceID, adapter.DeviceName});
  }
  return sources;
}

// Resolve all roles from one topology snapshot. During a swap, enumerating
// separately for each role could miss both the old and the new output.
std::wstring FindVddSource(std::initializer_list<const wchar_t*> preferred) {
  const auto sources = VddSources(/*managed_only=*/true);
  for (const auto* instance : preferred) {
    for (const auto& source : sources)
      if (!_wcsicmp(source.instance.c_str(), instance)) return source.device;
  }
  return {};
}

// Waits until |predicate| holds or the deadline passes.
template <typename Predicate>
bool WaitUntil(DWORD timeout_ms, Predicate predicate) {
  const ULONGLONG start = GetTickCount64();
  const ULONGLONG deadline = start + timeout_ms;
  while (true) {
    if (predicate()) return true;
    const ULONGLONG now = GetTickCount64();
    if (now >= deadline) return false;
    const ULONGLONG interval = now - start < 500 ? 25 : 150;
    Sleep(static_cast<DWORD>((std::min)(interval, deadline - now)));
  }
}

std::vector<VirtualDisplayMode> EnumerateModes(const std::wstring& device) {
  std::vector<VirtualDisplayMode> modes;
  for (DWORD index = 0;; ++index) {
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (!EnumDisplaySettingsExW(device.c_str(), index, &mode, 0)) break;
    if (mode.dmBitsPerPel != 32) continue;
    const VirtualDisplayMode candidate{static_cast<int>(mode.dmPelsWidth),
                                       static_cast<int>(mode.dmPelsHeight)};
    if (std::find(modes.begin(), modes.end(), candidate) == modes.end()) {
      modes.push_back(candidate);
    }
  }
  return modes;
}

bool ValidDisplayMode(VirtualDisplayMode mode) {
  return mode.width > 0 && mode.height > 0 && mode.width <= 16384 &&
         mode.height <= 16384;
}

// These undocumented CCD packets use steps relative to each source's
// recommended DPI. The minimum step is 100%, even if the recommendations
// differ. Ignore unsupported/custom scales rather than changing global DPI.
constexpr int kScalePercent[] = {100, 125, 150, 175, 200, 225, 250, 300, 350, 400, 450, 500};
constexpr auto kGetSourceScale = static_cast<DISPLAYCONFIG_DEVICE_INFO_TYPE>(-3);
constexpr auto kSetSourceScale = static_cast<DISPLAYCONFIG_DEVICE_INFO_TYPE>(-4);

struct SourceScale {
  DISPLAYCONFIG_DEVICE_INFO_HEADER header;
  LONG minimum, current, maximum;

  int Percent() const { return kScalePercent[current - minimum]; }
  bool Supports(int percent) const {
    return std::binary_search(kScalePercent, kScalePercent + (maximum - minimum + 1), percent);
  }
};

std::optional<SourceScale> ReadSourceScale(const DISPLAYCONFIG_PATH_SOURCE_INFO& source) {
  SourceScale scale{};
  scale.header = {kGetSourceScale, sizeof(scale), source.adapterId, source.id};
  constexpr int64_t count = std::size(kScalePercent);
  if (DisplayConfigGetDeviceInfo(&scale.header) != ERROR_SUCCESS ||
      scale.minimum > 0 || scale.maximum < 0 || scale.current < scale.minimum ||
      scale.current > scale.maximum ||
      static_cast<int64_t>(scale.maximum) - scale.minimum >= count)
    return std::nullopt;
  return scale;
}

int SetSourceScale(const SourceScale& scale, int percent) {
  const auto it = std::find(std::begin(kScalePercent), std::end(kScalePercent), percent);
  if (it == std::end(kScalePercent)) return 0;
  const LONG step = scale.minimum + static_cast<LONG>(it - kScalePercent);
  const LONG desired = (std::min)(step, scale.maximum);
  if (desired == scale.current) return 0;
  struct {
    DISPLAYCONFIG_DEVICE_INFO_HEADER header;
    LONG relative;
  } request{{kSetSourceScale, sizeof(request), scale.header.adapterId, scale.header.id}, desired};
  const LONG result = DisplayConfigSetDeviceInfo(&request.header);
  if (result != ERROR_SUCCESS) {
    LOG_WARN("Could not set display scale to {}%, error={}", percent, result);
    return 0;
  }
  const int applied = kScalePercent[desired - scale.minimum];
  LOG_INFO("Changed display scale from {}% to {}%", scale.Percent(), applied);
  return applied;
}

// One atomic registry value keeps the mode and its observation time together.
// HKCU works for a normal GUI; HKLM makes the same record available before
// login to the SYSTEM host. Pick the newest, not an arbitrarily preferred hive.
struct RememberedDisplayMode {
  VirtualDisplayMode mode;
  ULONGLONG observed_at = 0;
  int scale_percent = 0;
  DWORD reserved = 0;
};
constexpr wchar_t kRememberedModeValue[] = L"LastAttachedDisplayModeV3";
std::mutex remembered_mode_mutex;
RememberedDisplayMode last_observed_mode;

RememberedDisplayMode ReadRememberedMode(HKEY root) {
  RememberedDisplayMode saved;
  DWORD size = sizeof(saved);
  if (RegGetValueW(root, kCrossDeskKey, kRememberedModeValue,
                   RRF_RT_REG_BINARY | RRF_SUBKEY_WOW6464KEY, nullptr, &saved,
                   &size) == ERROR_SUCCESS && size == sizeof(saved) &&
      ValidDisplayMode(saved.mode)) return saved;
  // V2 ended after the timestamp. Its resolution is still useful before
  // the first physical display observation after an upgrade.
  saved = {};
  constexpr DWORD v2_size = offsetof(RememberedDisplayMode, scale_percent);
  size = v2_size;
  if (RegGetValueW(root, kCrossDeskKey, L"LastAttachedDisplayModeV2",
                   RRF_RT_REG_BINARY | RRF_SUBKEY_WOW6464KEY, nullptr, &saved,
                   &size) == ERROR_SUCCESS && size == v2_size &&
      ValidDisplayMode(saved.mode)) return saved;
  // Migrate the packed value written by earlier versions.
  DWORD packed = 0;
  size = sizeof(packed);
  if (RegGetValueW(root, kCrossDeskKey, L"LastAttachedDisplayMode",
                   RRF_RT_REG_DWORD | RRF_SUBKEY_WOW6464KEY, nullptr, &packed,
                   &size) == ERROR_SUCCESS) {
    VirtualDisplayMode mode{static_cast<int>(packed >> 16),
                            static_cast<int>(packed & 0xffff)};
    if (ValidDisplayMode(mode)) return {mode, 0};
  }
  return {};
}

void SaveRememberedMode(HKEY root, const RememberedDisplayMode& record) {
  HKEY key = nullptr;
  if (RegCreateKeyExW(root, kCrossDeskKey, 0, nullptr, 0,
                      KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &key,
                      nullptr) != ERROR_SUCCESS) return;
  RegSetValueExW(key, kRememberedModeValue, 0, REG_BINARY,
                 reinterpret_cast<const BYTE*>(&record), sizeof(record));
  RegCloseKey(key);
}

struct PhysicalDisplayTarget {
  std::wstring device;
  std::wstring monitor_path;
  DISPLAYCONFIG_PATH_TARGET_INFO target;
  DISPLAYCONFIG_PATH_SOURCE_INFO source;
  bool cloned = false;
};

bool IsClonedSource(const std::vector<DISPLAYCONFIG_PATH_INFO>& paths,
                    const DISPLAYCONFIG_PATH_SOURCE_INFO& source) {
  return std::count_if(paths.begin(), paths.end(), [&](const auto& path) {
    return (path.flags & DISPLAYCONFIG_PATH_ACTIVE) && path.sourceInfo.id == source.id &&
           path.sourceInfo.adapterId.LowPart == source.adapterId.LowPart &&
           path.sourceInfo.adapterId.HighPart == source.adapterId.HighPart;
  }) > 1;
}

std::vector<PhysicalDisplayTarget> ActivePhysicalDisplays(bool* queried) {
  *queried = false;
  for (int attempt = 0; attempt < 4; ++attempt) {
    UINT32 path_count = 0, mode_count = 0;
    constexpr UINT32 flags = QDC_ONLY_ACTIVE_PATHS | QDC_VIRTUAL_MODE_AWARE;
    if (GetDisplayConfigBufferSizes(flags, &path_count, &mode_count) != ERROR_SUCCESS) break;
    // Once CCD is accessible, a racing/failed topology query is inconclusive.
    // Do not fall back to stale EnumDisplayDevices children in that window.
    *queried = true;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths((std::max)(path_count, 1u));
    std::vector<DISPLAYCONFIG_MODE_INFO> modes((std::max)(mode_count, 1u));
    const LONG result = QueryDisplayConfig(flags, &path_count,
        paths.data(), &mode_count, modes.data(), nullptr);
    if (result == ERROR_INSUFFICIENT_BUFFER) continue;
    if (result != ERROR_SUCCESS) break;
    paths.resize(path_count);
    std::vector<PhysicalDisplayTarget> displays;
    for (const auto& path : paths) {
      if (!(path.flags & DISPLAYCONFIG_PATH_ACTIVE) ||
          !path.targetInfo.targetAvailable ||
          path.targetInfo.outputTechnology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_WIRED ||
          path.targetInfo.outputTechnology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_VIRTUAL ||
          IsVddDisplayTarget(path.targetInfo))
        continue;
      DISPLAYCONFIG_TARGET_DEVICE_NAME target{};
      target.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME, sizeof(target),
                       path.targetInfo.adapterId, path.targetInfo.id};
      if (DisplayConfigGetDeviceInfo(&target.header) != ERROR_SUCCESS ||
          !HasDisplayTargetIdentity(target)) continue;
      DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
      source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source),
                       path.sourceInfo.adapterId, path.sourceInfo.id};
      if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS) continue;
      displays.push_back({source.viewGdiDeviceName, target.monitorDevicePath,
                          path.targetInfo, path.sourceInfo, IsClonedSource(paths, path.sourceInfo)});
    }
    return displays;
  }
  return {};
}

}  // namespace

VirtualDisplayMode QueryAttachedPhysicalDisplayMode(std::wstring* device_name, int* scale_percent) {
  if (device_name) device_name->clear();
  if (scale_percent) *scale_percent = 0;
  VirtualDisplayMode attached;
  // RDP creates a display mode for that client, not the console's next boot.
  if (!GetSystemMetrics(SM_REMOTESESSION)) {
    bool queried = false;
    const auto sources = ActivePhysicalDisplays(&queried);
    for (DWORD index = 0;; ++index) {
      DISPLAY_DEVICEW adapter{sizeof(adapter)};
      if (!EnumDisplayDevicesW(nullptr, index, &adapter, 0)) break;
      if (!(adapter.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) ||
          (adapter.StateFlags & (DISPLAY_DEVICE_MIRRORING_DRIVER |
                                 DISPLAY_DEVICE_REMOTE)) ||
          IsVddAdapter(adapter)) continue;
      // A converter can retain an active EnumDisplayDevices monitor after its
      // real target disappears. Require the corresponding available CCD path
      // when CCD is accessible; an IDD path must not validate a phantom GPU.
      const auto display = std::find_if(sources.begin(), sources.end(),
          [&](const PhysicalDisplayTarget& source) {
            return _wcsicmp(source.device.c_str(), adapter.DeviceName) == 0;
          });
      if (queried && display == sources.end()) continue;
      bool present = false;
      for (DWORD child = 0; !present; ++child) {
        DISPLAY_DEVICEW monitor{sizeof(monitor)};
        if (!EnumDisplayDevicesW(adapter.DeviceName, child, &monitor, 0)) break;
        present = (monitor.StateFlags & DISPLAY_DEVICE_ACTIVE) != 0 &&
                  monitor.DeviceID[0] != L'\0' &&
                  !ContainsCaseInsensitive(monitor.DeviceID, L"Default_Monitor");
      }
      DEVMODEW mode{};
      mode.dmSize = sizeof(mode);
      if (!present || !EnumDisplaySettingsExW(adapter.DeviceName, ENUM_CURRENT_SETTINGS, &mode, 0))
        continue;
      const VirtualDisplayMode current{static_cast<int>(mode.dmPelsWidth),
                                       static_cast<int>(mode.dmPelsHeight)};
      if (!ValidDisplayMode(current)) continue;
      if (!ValidDisplayMode(attached) ||
          (adapter.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE)) {
        attached = current;
        if (device_name) *device_name = adapter.DeviceName;
        if (scale_percent && display != sources.end()) {
          const auto scale = ReadSourceScale(display->source);
          *scale_percent = scale ? scale->Percent() : 0;
        }
      }
      if (adapter.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) break;
    }
  }
  return attached;
}

bool RestoreAttachedPhysicalDisplayModes(std::string* error) {
  if (GetSystemMetrics(SM_REMOTESESSION) || !FindVddDisplayDeviceName(true).empty()) {
    SetError(error, "physical_display_topology_not_ready");
    return false;
  }
  bool queried = false;
  const auto displays = ActivePhysicalDisplays(&queried);
  if (displays.empty()) {
    SetError(error, "physical_display_not_ready");
    return false;
  }
  bool restored = true;
  for (const auto& display : displays) {
    // One source mode affects every cloned target. Do not force a native 4K
    // mode onto another real/third-party screen sharing a 1080p clone source.
    if (display.cloned) {
      LOG_INFO("Physical display '{}': keeping the shared clone mode", Narrow(display.device));
      continue;
    }
    DISPLAYCONFIG_TARGET_PREFERRED_MODE preferred{};
    preferred.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_PREFERRED_MODE,
        sizeof(preferred), display.target.adapterId, display.target.id};
    const LONG preferred_error = DisplayConfigGetDeviceInfo(&preferred.header);
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (preferred_error != ERROR_SUCCESS ||
        !ValidDisplayMode({static_cast<int>(preferred.width), static_cast<int>(preferred.height)}) ||
        !EnumDisplaySettingsExW(display.device.c_str(), ENUM_CURRENT_SETTINGS, &mode, 0)) {
      SetError(error, "physical_display_preferred_mode_unavailable:" + std::to_string(preferred_error));
      restored = false;
      continue;
    }
    DWORD width = preferred.width, height = preferred.height;
    if (mode.dmDisplayOrientation == DMDO_90 || mode.dmDisplayOrientation == DMDO_270)
      std::swap(width, height);
    if (mode.dmPelsWidth == width && mode.dmPelsHeight == height) continue;
    const DWORD old_width = mode.dmPelsWidth, old_height = mode.dmPelsHeight;
    mode.dmPelsWidth = width;
    mode.dmPelsHeight = height;
    // Do not reuse the phantom's timing, change the primary screen/position,
    // or write this temporary recovery into the user's persistent settings.
    mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL | DM_DISPLAYORIENTATION;
    LONG result = ChangeDisplaySettingsExW(display.device.c_str(), &mode, nullptr, CDS_TEST, nullptr);
    if (result == DISP_CHANGE_SUCCESSFUL) {
      // Display numbers may be recycled during hotplug. Validate the target
      // identity again after CDS_TEST before changing this source's mode.
      const auto current = ActivePhysicalDisplays(&queried);
      const bool same_target = std::any_of(current.begin(), current.end(),
          [&](const PhysicalDisplayTarget& target) {
            return !target.cloned && target.device == display.device &&
                target.monitor_path == display.monitor_path &&
                target.target.id == display.target.id &&
                target.target.adapterId.LowPart == display.target.adapterId.LowPart &&
                target.target.adapterId.HighPart == display.target.adapterId.HighPart;
          });
      if (!same_target || !FindVddDisplayDeviceName(true).empty()) {
        SetError(error, "physical_display_changed_during_restore");
        restored = false;
        continue;
      }
      result = ChangeDisplaySettingsExW(display.device.c_str(), &mode, nullptr, 0, nullptr);
    }
    if (result != DISP_CHANGE_SUCCESSFUL) {
      SetError(error, "physical_display_mode_change_failed:" + std::to_string(result));
      restored = false;
      continue;
    }
    DEVMODEW applied{};
    applied.dmSize = sizeof(applied);
    if (!EnumDisplaySettingsExW(display.device.c_str(), ENUM_CURRENT_SETTINGS, &applied, 0) ||
        applied.dmPelsWidth != width || applied.dmPelsHeight != height) {
      SetError(error, "physical_display_mode_not_applied");
      restored = false;
      continue;
    }
    LOG_INFO("Physical display '{}' restored from {}x{} to preferred {}x{}",
             Narrow(display.device), old_width, old_height, width, height);
  }
  return restored;
}

VirtualDisplaySettings ResolveVirtualDisplaySettings(bool remember_attached) {
  std::lock_guard lock(remembered_mode_mutex);
  RememberedDisplayMode saved = last_observed_mode;
  for (HKEY root : {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER}) {
    const auto record = ReadRememberedMode(root);
    if (ValidDisplayMode(record.mode) &&
        (!ValidDisplayMode(saved.mode) || record.observed_at > saved.observed_at))
      saved = record;
  }
  // A reattached physical screen may temporarily clone the fallback monitor.
  // Do not let that temporary desktop mode replace the original observation.
  int scale_percent = 0;
  const auto attached = remember_attached && FindVddDisplayDeviceName(true).empty()
                            ? QueryAttachedPhysicalDisplayMode(nullptr, &scale_percent)
                            : VirtualDisplayMode{};
  if (ValidDisplayMode(attached)) {
    if (attached != saved.mode || (scale_percent && scale_percent != saved.scale_percent)) {
      FILETIME now{};
      GetSystemTimeAsFileTime(&now);
      saved = {attached, (static_cast<ULONGLONG>(now.dwHighDateTime) << 32) |
                             now.dwLowDateTime, scale_percent};
      LOG_INFO("Remembered attached display mode: {}x{}, scale={}%", attached.width,
               attached.height, scale_percent);
    }
    // Also propagate a record first observed by another process/hive. Avoid
    // repeated writes on the display probe's steady-state path.
    for (HKEY root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
      const auto record = ReadRememberedMode(root);
      if (record.mode != saved.mode || record.observed_at != saved.observed_at ||
          record.scale_percent != saved.scale_percent)
        SaveRememberedMode(root, saved);
    }
  }
  last_observed_mode = saved;  // Still usable when neither hive is writable.
  return ValidDisplayMode(saved.mode) ? VirtualDisplaySettings{saved.mode, saved.scale_percent}
                                      : VirtualDisplaySettings{kDefaultVirtualDisplayMode};
}

bool ReadWindowsDisplayConfig(UINT32 flags, std::vector<DISPLAYCONFIG_PATH_INFO>& paths,
                              std::vector<DISPLAYCONFIG_MODE_INFO>& modes) {
  // Windows requires this output only for database queries, including
  // those combined with QDC_VIRTUAL_MODE_AWARE by the privacy guard.
  DISPLAYCONFIG_TOPOLOGY_ID topology{};
  auto* topology_id = (flags & QDC_DATABASE_CURRENT) ? &topology : nullptr;
  LONG result = ERROR_SUCCESS;
  for (int retry = 0; retry < 4; ++retry) {
    UINT32 p = 0, m = 0;
    result = GetDisplayConfigBufferSizes(flags, &p, &m);
    if (result != ERROR_SUCCESS) break;
    paths.resize((std::max)(p, 1u));
    modes.resize((std::max)(m, 1u));
    result = QueryDisplayConfig(flags, &p, paths.data(), &m, modes.data(), topology_id);
    if (result == ERROR_INSUFFICIENT_BUFFER) continue;
    if (result != ERROR_SUCCESS) break;
    paths.resize(p);
    modes.resize(m);
    return true;
  }
  // Do not expose a partially populated or previous topology to diagnostics.
  paths.clear();
  modes.clear();
  if (topology_id)
    LOG_WARN("Privacy display: cannot read saved display layout, Windows error={}", result);
  return false;
}

namespace {
bool SameScaleTarget(const DISPLAYCONFIG_PATH_TARGET_INFO& a, const DISPLAYCONFIG_PATH_TARGET_INFO& b) {
  return a.adapterId.HighPart == b.adapterId.HighPart && a.adapterId.LowPart == b.adapterId.LowPart &&
         a.id == b.id;
}

std::optional<SourceScale> DeviceScale(const std::wstring& device, int current,
                                       DISPLAYCONFIG_PATH_TARGET_INFO* target = nullptr) {
  std::vector<DISPLAYCONFIG_PATH_INFO> paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes;
  if (GetSystemMetrics(SM_REMOTESESSION) ||
      !ReadWindowsDisplayConfig(QDC_ONLY_ACTIVE_PATHS | QDC_VIRTUAL_MODE_AWARE, paths, modes))
    return std::nullopt;
  for (const auto& path : paths) {
    if (!path.targetInfo.targetAvailable || IsClonedSource(paths, path.sourceInfo)) continue;
    DISPLAYCONFIG_SOURCE_DEVICE_NAME name{};
    name.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(name),
                   path.sourceInfo.adapterId, path.sourceInfo.id};
    if (DisplayConfigGetDeviceInfo(&name.header) != ERROR_SUCCESS ||
        _wcsicmp(device.c_str(), name.viewGdiDeviceName)) continue;
    const auto scale = ReadSourceScale(path.sourceInfo);
    if (!scale || scale->Percent() != current) return std::nullopt;
    if (target) *target = path.targetInfo;
    return scale;
  }
  return std::nullopt;
}

// A cloned source can also drive a physical monitor. Resolve the source
// again on restore, as Windows may have assigned another one after hotplug.
std::optional<DISPLAYCONFIG_PATH_INFO> ScalePath(const DISPLAYCONFIG_PATH_TARGET_INFO* restoring = nullptr) {
  std::vector<DISPLAYCONFIG_PATH_INFO> paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes;
  if (!ReadWindowsDisplayConfig(QDC_ONLY_ACTIVE_PATHS | QDC_VIRTUAL_MODE_AWARE, paths, modes) ||
      (!restoring && paths.size() != 1)) return std::nullopt;
  for (const auto& path : paths) {
    if (!path.targetInfo.targetAvailable ||
        (restoring && !SameScaleTarget(path.targetInfo, *restoring))) continue;
    const auto instance = VddInstance(path.targetInfo);
    if (_wcsicmp(instance.c_str(), kVddHeadlessInstance) &&
        !IsPrivacyVddInstance(instance.c_str()) &&
        !(restoring && !_wcsicmp(instance.c_str(), kVddExtendedInstance))) continue;
    if (IsClonedSource(paths, path.sourceInfo)) return std::nullopt;
    return path;
  }
  return std::nullopt;
}
}  // namespace

std::vector<int> WindowsDisplayScaleOptions(const std::wstring& device, int current) {
  const auto scale = DeviceScale(device, current);
  if (!scale || scale->maximum == scale->minimum) return {};
  return {kScalePercent, kScalePercent + (scale->maximum - scale->minimum + 1)};
}

bool SetWindowsDisplayScale(const std::wstring& device, int current, int percent) {
  const auto scale = DeviceScale(device, current);
  return scale && scale->Supports(percent) &&
         (percent == current || SetSourceScale(*scale, percent) == percent);
}

bool VddScaleOverride::Change(const std::wstring& device, int current, int percent) {
  DISPLAYCONFIG_PATH_TARGET_INFO target{};
  const auto scale = DeviceScale(device, current, &target);
  if (!scale || !scale->Supports(percent) || !IsVddDisplayTarget(target)) return false;
  if (percent == current) return true;
  if (SetSourceScale(*scale, percent) != percent) return false;
  if (!applied_ || !SameScaleTarget(target_, target) || current != applied_) previous_ = current;
  target_ = target;
  applied_ = percent;
  return true;
}

void VddScaleOverride::Apply(int percent, const DISPLAYCONFIG_PATH_TARGET_INFO* expected) {
  if (!percent || applied_) return;
  const auto path = ScalePath(expected);
  if (!path || (expected && !SameScaleTarget(path->targetInfo, *expected))) return;
  const auto scale = ReadSourceScale(path->sourceInfo);
  if (!scale) {
    LOG_WARN("VDD: per-monitor scale unavailable, keeping current scale");
    return;
  }
  target_ = path->targetInfo;
  previous_ = scale->Percent();
  applied_ = SetSourceScale(*scale, percent);
}

void VddScaleOverride::Restore() {
  if (!applied_) return;
  const auto path = ScalePath(&target_);
  if (path) {
    const auto scale = ReadSourceScale(path->sourceInfo);
    // Leave a manual adjustment made during the session alone.
    if (scale && scale->Percent() == applied_) SetSourceScale(*scale, previous_);
  }
  applied_ = 0;
}

std::wstring FindVddDisplayDeviceName(bool for_privacy) {
  // The guard may reuse our existing headless output.
  if (for_privacy)
    return FindVddSource({kVddPrivacyInstance, kVddViewportInstance, kVddHeadlessInstance});
  return FindVddSource({kVddHeadlessInstance});
}

bool IsVddDisplayDevice(const std::wstring& device_name) {
  for (const auto& source : VddSources(/*managed_only=*/false)) {
    if (_wcsicmp(device_name.c_str(), source.device.c_str()) == 0) return true;
  }
  return false;
}

bool IsVddDisplayTarget(const DISPLAYCONFIG_PATH_TARGET_INFO& target) {
  return !VddInstance(target).empty();
}

bool ChooseVddDisplayMode(const std::wstring& device, VirtualDisplayMode requested,
                          VirtualDisplayMode* chosen) {
  return ChooseVirtualDisplayMode(EnumerateModes(device), requested, chosen);
}

void SetVddTargetFrameRate(int fps) {
  if (target_frame_rate.load(std::memory_order_relaxed) != fps && IsVideoFrameRate(fps))
    target_frame_rate.store(fps, std::memory_order_relaxed);
}

int VddTargetFrameRate() {
  return target_frame_rate.load(std::memory_order_relaxed);
}

namespace {
// Resolve the PnP instance again before committing a change. Display numbers
// can be reused during hotplug, and clones share the physical output's mode.
std::wstring IndependentVddInstance(const std::wstring& device,
                                    DISPLAYCONFIG_PATH_TARGET_INFO* target = nullptr) {
  if (device.empty()) return {};
  std::vector<DISPLAYCONFIG_PATH_INFO> paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes;
  if (!ReadWindowsDisplayConfig(QDC_ONLY_ACTIVE_PATHS | QDC_VIRTUAL_MODE_AWARE, paths, modes))
    return {};
  std::wstring instance;
  for (const auto& path : paths) {
    DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
    source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source),
                     path.sourceInfo.adapterId, path.sourceInfo.id};
    if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS) return {};
    if (_wcsicmp(device.c_str(), source.viewGdiDeviceName)) continue;
    if (!instance.empty() || !path.targetInfo.targetAvailable) return {};
    instance = VddInstance(path.targetInfo);
    if (instance.empty()) return {};
    if (target) *target = path.targetInfo;
  }
  return instance;
}

bool ApplyVddMode(const std::wstring& device, VirtualDisplayMode size, int fps,
                  bool for_privacy, std::string* error) {
  DISPLAYCONFIG_PATH_TARGET_INFO target{};
  const auto instance = IndependentVddInstance(device, &target);
  if (_wcsicmp(instance.c_str(), kVddHeadlessInstance) != 0 &&
      (!for_privacy || !IsPrivacyVddInstance(instance.c_str()))) {
    SetError(error, "vdd_source_unavailable_or_shared");
    return false;
  }
  bool changing = false;
  const bool applied = ApplyWindowsResolutionMode(device.c_str(), {size.width, size.height},
      {}, {}, /*defer_verification=*/false, fps, [&] {
        changing = true;
        DISPLAYCONFIG_PATH_TARGET_INFO now{};
        return IndependentVddInstance(device, &now) == instance && target.id == now.id &&
               target.adapterId.LowPart == now.adapterId.LowPart &&
               target.adapterId.HighPart == now.adapterId.HighPart;
      });
  if (!applied) {
    SetError(error, "vdd_mode_change_failed");
    return false;
  }
  DEVMODEW actual{};
  actual.dmSize = sizeof(actual);
  if (changing && EnumDisplaySettingsW(device.c_str(), ENUM_CURRENT_SETTINGS, &actual))
    LOG_INFO("VDD: '{}' set to {}x{} at {} Hz for {} fps", Narrow(device),
             size.width, size.height, actual.dmDisplayFrequency, fps);
  return true;
}
}  // namespace

std::string ManagedVddKey(const std::wstring& device, LUID* adapter) {
  DISPLAYCONFIG_PATH_TARGET_INFO target{};
  const auto instance = IndependentVddInstance(device, &target);
  const char* role = nullptr;
  if (!_wcsicmp(instance.c_str(), kVddHeadlessInstance)) role = kVddHeadlessKey;
  if (IsPrivacyVddInstance(instance.c_str())) role = kVddPrivacyKey;
  if (!_wcsicmp(instance.c_str(), kVddExtendedInstance)) role = kVddExtendedKey;
  if (!role) return {};
  if (adapter) *adapter = target.adapterId;
  return std::string(role) + "/" + std::to_string(target.id);
}

std::wstring FindExtendedVddDeviceName() {
  auto device = FindVddSource({kVddExtendedInstance});
  if (_wcsicmp(IndependentVddInstance(device).c_str(), kVddExtendedInstance)) return {};
  return device;
}

bool SyncVddRefreshRate(bool for_privacy, std::string* error) {
  std::lock_guard lock(windows_display_mode_mutex);
  const auto device = FindVddDisplayDeviceName(for_privacy);
  DEVMODEW current{};
  current.dmSize = sizeof(current);
  if (device.empty() || !EnumDisplaySettingsW(device.c_str(), ENUM_CURRENT_SETTINGS, &current)) {
    SetError(error, "vdd_monitor_not_attached");
    return false;
  }
  const int fps = VddTargetFrameRate();
  if (static_cast<int>(current.dmDisplayFrequency) == fps) return true;
  return ApplyVddMode(device, {static_cast<int>(current.dmPelsWidth),
                              static_cast<int>(current.dmPelsHeight)}, fps, for_privacy, error);
}

bool ResizeFollowDisplay(VirtualDisplayMode requested) {
  std::lock_guard lock(windows_display_mode_mutex);
  const auto device = FindVddDisplayDeviceName(true);
  if (!IsPrivacyVddInstance(IndependentVddInstance(device).c_str())) return false;
  VirtualDisplayMode chosen;
  if (!ChooseVddDisplayMode(device, requested, &chosen) || !(chosen == requested)) return false;
  std::string error;
  return ApplyVddMode(device, requested, VddTargetFrameRate(), true, &error);
}

bool ApplyVddDisplayMode(VirtualDisplayMode requested, std::string* error) {
  std::lock_guard lock(windows_display_mode_mutex);
  const auto device = FindVddDisplayDeviceName();
  if (device.empty()) {
    SetError(error, "vdd_monitor_not_attached");
    return false;
  }
  VirtualDisplayMode chosen;
  if (!ChooseVddDisplayMode(device, requested, &chosen)) {
    SetError(error, "vdd_no_display_modes");
    return false;
  }
  return ApplyVddMode(device, chosen, VddTargetFrameRate(), false, error);
}

namespace {

// The privacy guard can borrow a headless output. Both need the same modes
// at device arrival, before the controller can match its desktop or change FPS.
std::string BuildVddModeTable(VirtualDisplayMode requested,
                              const VddViewportModes& viewports = {},
                              const VddViewportModes& recent = {}) {
  // The 26.12.3 driver failed to attach with 105 timings. Stay within
  // the size of its built-in table, including a custom desktop size.
  constexpr size_t max_timings = 36;
  constexpr VirtualDisplayMode presets[] = {
      {1280, 720},  {1920, 1080}, {2560, 1440}, {3840, 2160}, {1920, 1200},
      {2560, 1600}, {3440, 1440}, {1366, 768},  {800, 600},   {2560, 1080},
      {3840, 1600}, {5120, 1440}};
  std::string table = "1\n";
  const auto add = [&](VirtualDisplayMode mode, int hz) {
    table += std::to_string(mode.width) + "," + std::to_string(mode.height) + "," +
             std::to_string(hz) + "\n";
  };
  // VDD prefers the first entry. A broker starts at 60 Hz until the
  // interactive desktop applies its own target rate.
  const int preferred = VddTargetFrameRate();
  std::vector<VirtualDisplayMode> sizes{requested};
  const auto include = [&](VirtualDisplayMode mode) {
    if (sizes.size() < max_timings && ValidDisplayMode(mode) &&
        std::find(sizes.begin(), sizes.end(), mode) == sizes.end())
      sizes.push_back(mode);
  };
  for (auto mode : viewports) include(mode);
  for (auto mode : recent) include(mode);
  for (auto mode : presets) include(mode);
  // Reserve one timing per size. Spend the remaining entries on the
  // requested and anticipated viewports before less common presets.
  size_t available = max_timings - sizes.size();
  for (auto mode : sizes) {
    add(mode, preferred);
    for (int fps : kVideoFrameRates) {
      if (!available || fps == preferred) continue;
      add(mode, fps);
      --available;
    }
  }
  return table;
}

// UMDF reads one machine-wide directory during device arrival, with XML
// taking precedence over option.txt. Serialize all roles (including separate
// brokers) until the client has confirmed that its target is available.
class ScopedVddMode {
 public:
  explicit ScopedVddMode(const VirtualDisplaySettings& settings) {
    if (!mutex_) return;
    const DWORD wait = WaitForSingleObject(mutex_, 10000);
    locked_ = wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED;
    if (!locked_ || !ValidDisplayMode(settings.mode)) return;

    DWORD size = 0;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, kDriverKey, L"VDDPATH",
                     RRF_RT_ANY | RRF_SUBKEY_WOW6464KEY, nullptr, nullptr,
                     &size) != ERROR_FILE_NOT_FOUND) return;

    // Never open a user file for writing, even when it contains no modes.
    // A pre-existing directory can contain settings for another VDD client.
    if (CreateDirectoryW(kDefaultDirectory, nullptr)) {
      directory_ = kDefaultDirectory;
    } else if (GetLastError() != ERROR_ALREADY_EXISTS || !CreatePrivateDirectory()) {
      return;
    }

    const auto path = directory_ + L"\\option.txt";
    file_ = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE,
                        nullptr, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY, nullptr);
    if (file_ == INVALID_HANDLE_VALUE) return;
    const auto table = BuildVddModeTable(settings.mode, settings.viewport_modes, settings.recent_modes);
    const DWORD bytes = static_cast<DWORD>(table.size());
    DWORD written = 0;
    if (!WriteFile(file_, table.data(), bytes, &written, nullptr) ||
        written != bytes || !FlushFileBuffers(file_)) {
      RemoveTable();
      return;
    }
    if (directory_ != kDefaultDirectory && !PublishDirectory())
      LOG_WARN("VDD: using existing mode settings, temporary path unavailable");
  }

  ScopedVddMode(const ScopedVddMode&) = delete;
  ScopedVddMode& operator=(const ScopedVddMode&) = delete;

  ~ScopedVddMode() {
    RestoreDirectory();
    RemoveTable();
    if (locked_) ReleaseMutex(mutex_);
    if (mutex_) CloseHandle(mutex_);
  }

  bool locked() const { return locked_; }

 private:
  bool CreatePrivateDirectory() {
    // The driver runs outside the user's session. Only administrators and
    // SYSTEM may write the table. Its contents are display timings only.
    wchar_t windows[MAX_PATH]{};
    const UINT length = GetSystemWindowsDirectoryW(windows, MAX_PATH);
    if (!length || length >= MAX_PATH) return false;
    // DriverEntry caches VDDPATH across adapters. Each arrival must see
    // the same name even when a different broker creates the next adapter.
    // Never reuse an existing directory or follow a pre-existing junction.
    const auto path = std::wstring(windows) + L"\\Temp\\CrossDeskVDD";
    if (path.size() + std::size(L"\\option.txt") > MAX_PATH) return false;
    PSECURITY_DESCRIPTOR acl = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FRFX;;;WD)",
            SDDL_REVISION_1, &acl, nullptr)) return false;
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), acl, FALSE};
    const BOOL created = CreateDirectoryW(path.c_str(), &attributes);
    LocalFree(acl);
    if (created) directory_ = path;
    return created != FALSE;
  }

  bool PublishDirectory() {
    // Track both keys: a driver-only installation may have neither. Do not
    // leave an empty vendor key behind or remove one owned by the installer.
    DWORD disposition = 0;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, kVendorKey, 0, nullptr, REG_OPTION_VOLATILE,
                        KEY_QUERY_VALUE | KEY_CREATE_SUB_KEY | KEY_WOW64_64KEY, nullptr,
                        &vendor_, &disposition) != ERROR_SUCCESS) return false;
    created_vendor_ = disposition == REG_CREATED_NEW_KEY;
    if (RegCreateKeyExW(vendor_, L"VirtualDisplayDriver", 0, nullptr, REG_OPTION_VOLATILE,
                        KEY_QUERY_VALUE | KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr,
                        &key_, &disposition) != ERROR_SUCCESS) return false;
    created_key_ = disposition == REG_CREATED_NEW_KEY;
    // Check again after preparing the file. An explicit setting always wins.
    DWORD size = 0;
    if (RegQueryValueExW(key_, L"VDDPATH", nullptr, nullptr, nullptr, &size) != ERROR_FILE_NOT_FOUND)
      return false;
    const auto bytes = static_cast<DWORD>((directory_.size() + 1) * sizeof(wchar_t));
    published_ = RegSetValueExW(key_, L"VDDPATH", 0, REG_SZ,
        reinterpret_cast<const BYTE*>(directory_.c_str()), bytes) == ERROR_SUCCESS;
    return published_;
  }

  static void CloseKey(HKEY key, const wchar_t* path, bool created) {
    if (!key) return;
    DWORD values = 0, children = 0;
    if (created &&
        RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, &children, nullptr, nullptr,
                         &values, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS &&
        !values && !children)
      RegDeleteKeyExW(HKEY_LOCAL_MACHINE, path, KEY_WOW64_64KEY, 0);
    RegCloseKey(key);
  }

  void RestoreDirectory() {
    // Another application can change its setting during monitor arrival.
    // Only retract the exact value we published.
    wchar_t path[MAX_PATH]{};
    DWORD bytes = sizeof(path);
    if (published_ && RegGetValueW(key_, nullptr, L"VDDPATH", RRF_RT_REG_SZ, nullptr, path,
                                   &bytes) == ERROR_SUCCESS &&
        bytes == (directory_.size() + 1) * sizeof(wchar_t) && directory_ == path &&
        RegDeleteValueW(key_, L"VDDPATH") != ERROR_SUCCESS)
      LOG_WARN("VDD: cannot clear temporary mode path");
    CloseKey(key_, kDriverKey, created_key_);
    CloseKey(vendor_, kVendorKey, created_vendor_);
  }

  void RemoveTable() {
    if (file_ != INVALID_HANDLE_VALUE) {
      // Request deletion by handle after the driver has finished reading.
      // DELETE access during arrival would prevent its ifstream from opening.
      HANDLE remove = ReOpenFile(file_, DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE |
                                 FILE_SHARE_DELETE, FILE_FLAG_DELETE_ON_CLOSE);
      if (remove != INVALID_HANDLE_VALUE) CloseHandle(remove);
      else LOG_WARN("VDD: cannot remove temporary mode table, error={}", GetLastError());
      CloseHandle(file_);
      file_ = INVALID_HANDLE_VALUE;
    }
    if (!directory_.empty()) RemoveDirectoryW(directory_.c_str());
    directory_.clear();
  }

  static constexpr wchar_t kDefaultDirectory[] = L"C:\\VirtualDisplayDriver";
  static constexpr wchar_t kVendorKey[] = L"SOFTWARE\\MikeTheTech";
  static constexpr wchar_t kDriverKey[] = L"SOFTWARE\\MikeTheTech\\VirtualDisplayDriver";
  HANDLE mutex_ = CreateMutexW(nullptr, FALSE, kVddModeMutex);
  bool locked_ = false;
  HANDLE file_ = INVALID_HANDLE_VALUE;
  std::wstring directory_;
  HKEY vendor_ = nullptr;
  bool created_vendor_ = false;
  HKEY key_ = nullptr;
  bool created_key_ = false;
  bool published_ = false;
};

// The monitor has its own PnP sounds, independent of the software adapter.
// Include disconnected monitors so the setting is in place before replug.
void SuppressVddMonitorSounds(const wchar_t* adapter) {
  constexpr ULONG flags = CM_GETIDLIST_FILTER_ENUMERATOR;
  ULONG count = 0;
  if (CM_Get_Device_ID_List_SizeW(&count, L"DISPLAY", flags) != CR_SUCCESS || count <= 1) return;
  std::vector<wchar_t> ids(count);
  if (CM_Get_Device_ID_ListW(L"DISPLAY", ids.data(), count, flags) != CR_SUCCESS) return;
  for (auto id = ids.data(); *id; id += wcslen(id) + 1) {
    DEVINST monitor;
    if (CM_Locate_DevNodeW(&monitor, id, CM_LOCATE_DEVNODE_PHANTOM) != CR_SUCCESS) continue;
    // Other applications can use the same VDD driver and monitor hardware ID.
    wchar_t parent[MAX_DEVICE_ID_LEN]{};
    DEVPROPTYPE type;
    ULONG bytes = sizeof(parent);
    if (GetDevNodePropertyW(monitor, &DEVPKEY_Device_Parent, &type,
            reinterpret_cast<BYTE*>(parent), &bytes, 0) != CR_SUCCESS ||
        type != DEVPROP_TYPE_STRING || _wcsicmp(parent, adapter)) continue;

    DEVPROP_BOOLEAN quiet = DEVPROP_FALSE;
    bytes = sizeof(quiet);
    if (GetDevNodePropertyW(monitor, &DEVPKEY_Device_NoConnectSound, &type,
            reinterpret_cast<BYTE*>(&quiet), &bytes, 0) == CR_SUCCESS &&
        type == DEVPROP_TYPE_BOOLEAN && quiet == DEVPROP_TRUE) continue;
    quiet = DEVPROP_TRUE;
    const auto result = SetDevNodePropertyW(monitor, &DEVPKEY_Device_NoConnectSound,
        DEVPROP_TYPE_BOOLEAN, reinterpret_cast<BYTE*>(&quiet), sizeof(quiet), 0);
    if (result != CR_SUCCESS) LOG_DEBUG("VDD: cannot suppress monitor sounds, result={}", result);
  }
}

struct DeviceCreation {
  HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  HRESULT result = E_PENDING;
  std::wstring instance;

  ~DeviceCreation() { if (ready) CloseHandle(ready); }

  static void WINAPI Complete(HSWDEVICE, HRESULT hr, void* context, PCWSTR id) {
    auto& creation = *static_cast<DeviceCreation*>(context);
    creation.result = hr;
    if (id) creation.instance = id;
    SetEvent(creation.ready);
  }
};

bool Connected(const std::wstring& instance) {
  std::vector<DISPLAYCONFIG_PATH_INFO> paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes;
  if (!ReadWindowsDisplayConfig(QDC_ALL_PATHS | QDC_VIRTUAL_MODE_AWARE, paths, modes)) return false;
  for (const auto& path : paths) {
    if (path.targetInfo.targetAvailable &&
        _wcsicmp(VddInstance(path.targetInfo).c_str(), instance.c_str()) == 0) return true;
  }
  return false;
}

// SwDeviceCreate/SwDeviceClose are Windows 8+ exports in cfgmgr32.dll.
// Resolve them dynamically so Windows 7 can load the binary cleanly.
using SwDeviceCreateFn = decltype(&SwDeviceCreate);
using SwDeviceCloseFn = decltype(&SwDeviceClose);

SwDeviceCreateFn ResolveSwDeviceCreate() {
  static const auto fn = []() -> SwDeviceCreateFn {
    const HMODULE module = GetModuleHandleW(L"cfgmgr32.dll");
    return module ? reinterpret_cast<SwDeviceCreateFn>(
                        GetProcAddress(module, "SwDeviceCreate"))
                  : nullptr;
  }();
  return fn;
}

SwDeviceCloseFn ResolveSwDeviceClose() {
  static const auto fn = []() -> SwDeviceCloseFn {
    const HMODULE module = GetModuleHandleW(L"cfgmgr32.dll");
    return module ? reinterpret_cast<SwDeviceCloseFn>(
                        GetProcAddress(module, "SwDeviceClose"))
                  : nullptr;
  }();
  return fn;
}

void CloseSwDevice(HSWDEVICE device) {
  if (!device) return;
  if (const auto close = ResolveSwDeviceClose()) close(device);
}

// SwDeviceCreate reports enumeration before Windows calls the function
// driver's AddDevice. Read the problem on our own node before releasing it.
bool DeviceAddFailed(std::wstring& instance) {
  DEVINST node;
  ULONG flags = 0, problem = 0;
  if (CM_Locate_DevNodeW(&node, instance.data(), CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS ||
      CM_Get_DevNode_Status(&flags, &problem, node, 0) != CR_SUCCESS ||
      !(flags & DN_HAS_PROBLEM) || problem != CM_PROB_FAILED_ADD) return false;

  DEVPROPTYPE type;
  ULONG status = 0, bytes = sizeof(status);
  if (GetDevNodePropertyW(node, &DEVPKEY_Device_ProblemStatus, &type,
          reinterpret_cast<BYTE*>(&status), &bytes, 0) == CR_SUCCESS &&
      type == DEVPROP_TYPE_NTSTATUS && bytes == sizeof(status)) {
    LOG_WARN("VDD: {} failed to load, problem={}, status=0x{:08X}",
             Narrow(instance), problem, status);
  } else {
    LOG_WARN("VDD: {} failed to load, problem={}, status unavailable", Narrow(instance), problem);
  }
  return true;
}

}  // namespace

VddDisplay::~VddDisplay() {
  if (lease_ != INVALID_HANDLE_VALUE) CloseHandle(lease_);
  if (device_) CloseSwDevice(device_);
}

bool VddDisplay::WaitForTarget(bool for_privacy, const std::atomic<bool>& cancelled,
                               std::string* error) {
  const bool activate_explicitly = for_privacy || !_wcsicmp(instance_.c_str(), kVddExtendedInstance);
  const auto started = GetTickCount64();
  bool failed_add = false;
  const bool arrived = WaitUntil(10000, [&] {
    if (cancelled.load()) return true;
    if (activate_explicitly) return Connected(instance_);
    if (!FindVddSource({instance_.c_str()}).empty()) return true;
    // Allow PnP to clear any previous state on a re-enumerated node.
    failed_add = GetTickCount64() - started >= 1000 && DeviceAddFailed(instance_);
    return failed_add;
  });
  if (cancelled.load()) SetError(error, "cancelled");
  else if (failed_add) SetError(error, "vdd_device_add_failed:" + std::to_string(CM_PROB_FAILED_ADD));
  else if (!VddBindingMatches(instance_)) SetError(error, "vdd_driver_conflict");
  else if (!arrived) SetError(error, "vdd_monitor_not_attached");
  else return true;
  return false;
}

bool VddDisplay::Acquire(const VirtualDisplaySettings& settings, bool for_privacy, std::string* error,
                         const std::atomic<bool>& cancelled) {
  if (owned() && !Release(error)) return false;
  if (cancelled.load()) {
    SetError(error, "cancelled");
    return false;
  }
  BYTE sid[SECURITY_MAX_SID_SIZE];
  DWORD size = sizeof(sid);
  BOOL admin = FALSE;
  if (!CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, sid, &size) ||
      !CheckTokenMembership(nullptr, sid, &admin) || !admin)
    return AcquireRemote(settings, for_privacy, error, cancelled);
  if (settings.viewport_output || !settings.allow_setup) {
    // Never stage or migrate a driver while replacing a privacy viewport.
    if (!IsVddDriverStaged()) {
      SetError(error, "vdd_not_staged");
      return false;
    }
  } else if ((!settings.extended_output || !IsVddDriverStaged()) &&
             InstallVddDriver(error) != ERROR_SUCCESS) return false;
  if (cancelled.load()) {
    SetError(error, "cancelled");
    return false;
  }
  if (!Create(settings, for_privacy, error, [&](const std::wstring&) {
        return WaitForTarget(for_privacy, cancelled, error);
      })) return false;
  if (!for_privacy && !settings.extended_output && !cancelled.load())
    RetireLegacyDisplayAfterVddAttach();
  return true;
}

bool VddDisplay::Create(const VirtualDisplaySettings& settings, bool for_privacy, std::string* error,
                        const std::function<bool(const std::wstring&)>& arrived) {
  // The INF supports both Root\MttVDD and MttVDD. Use the software device
  // match so setup never leaves a root-enumerated monitor on the desktop.
  ScopedVddMode table(settings);
  if (!table.locked()) {
    SetError(error, "vdd_mode_table_busy");
    return false;
  }
  DeviceCreation creation;
  if (!creation.ready) {
    SetError(error, "vdd_event_failed:" + std::to_string(GetLastError()));
    return false;
  }
  SW_DEVICE_CREATE_INFO info{};
  info.cbSize = sizeof(info);
  const auto* adapter = settings.extended_output ? kVddExtendedInstance :
      !for_privacy ? kVddHeadlessInstance :
      settings.viewport_output ? kVddViewportInstance : kVddPrivacyInstance;
  info.pszInstanceId = wcsrchr(adapter, L'\\') + 1;
  info.pszzHardwareIds = L"MttVDD\0";
  info.pszDeviceDescription = L"CrossDesk Virtual Display";
  info.CapabilityFlags = SWDeviceCapabilitiesRemovable | SWDeviceCapabilitiesSilentInstall |
                         SWDeviceCapabilitiesDriverRequired;
  // Headless retries also reconnect the adapter and its child monitor.
  SuppressVddMonitorSounds(adapter);
  DEVPROP_BOOLEAN no_connect_sound = DEVPROP_TRUE;
  const DEVPROPERTY sound{{DEVPKEY_Device_NoConnectSound, DEVPROP_STORE_SYSTEM, nullptr},
                          DEVPROP_TYPE_BOOLEAN, sizeof(no_connect_sound), &no_connect_sound};
  const auto create_sw_device = ResolveSwDeviceCreate();
  if (!create_sw_device || !ResolveSwDeviceClose()) {
    SetError(error, "vdd_unsupported_os");
    return false;
  }
  const HRESULT hr = create_sw_device(L"CrossDeskVDD", L"HTREE\\ROOT\\0", &info,
                                      1, &sound,
                                      DeviceCreation::Complete, &creation, &device_);
  if (FAILED(hr)) {
    SetError(error, "vdd_create_failed:" + std::to_string(hr));
    return false;
  }
  const DWORD wait = WaitForSingleObject(creation.ready, 8000);
  if (wait != WAIT_OBJECT_0 || FAILED(creation.result) || creation.instance.empty()) {
    // Closing drains the callback before its stack context goes out of scope.
    CloseSwDevice(device_);
    device_ = nullptr;
    SetError(error, wait == WAIT_OBJECT_0 ? "vdd_enumeration_failed:" + std::to_string(creation.result)
                                         : "vdd_enumeration_timeout");
    return false;
  }
  instance_ = std::move(creation.instance);
  // The privacy guard can activate an inactive target itself. A headless
  // capturer needs a source on the desktop before it can start duplication.
  if (error) error->clear();
  const bool attached = arrived(instance_);
  // A newly enumerated monitor did not exist before SwDeviceCreate. Cover
  // its removal and subsequent arrivals once the driver exposes the target.
  SuppressVddMonitorSounds(instance_.c_str());
  if (!attached) {
    if (error && error->empty()) *error = "vdd_monitor_not_attached";
    Release(nullptr);
    return false;
  }
  return true;
}

bool VddDisplay::Release(std::string* error) {
  if (lease_ != INVALID_HANDLE_VALUE) {
    CloseHandle(lease_);
    lease_ = INVALID_HANDLE_VALUE;
  }
  if (device_) {
    // Let UMDF drain any active swap chain before the handle disconnects.
    // Only the process with the creating handle may request ejection.
    DEVINST node;
    if (!instance_.empty() &&
        CM_Locate_DevNodeW(&node, instance_.data(), CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS) {
      wchar_t veto_name[MAX_PATH]{};
      PNP_VETO_TYPE veto{};
      auto result = CM_Request_Device_EjectW(node, &veto, veto_name, MAX_PATH, 0);
      // A fast replacement deactivates the IDD first. If DWM still has
      // the output open, give it the normal drain interval and try once
      // more, without imposing that delay on an already idle output.
      if (result == CR_REMOVE_VETOED &&
          (IsPrivacyVddInstance(instance_.c_str()) || !_wcsicmp(instance_.c_str(), kVddExtendedInstance))) {
        Sleep(500);
        result = CM_Request_Device_EjectW(node, &veto, veto_name, MAX_PATH, 0);
      }
      if (result != CR_SUCCESS)
        LOG_DEBUG("VDD: device eject declined (result={}, veto={}), closing handle",
                  result, static_cast<int>(veto));
    }
    CloseSwDevice(device_);
    device_ = nullptr;
  }
  // PnP removal is asynchronous. Do not race the guard's topology restore,
  // or wait for another application's VDD monitor to disappear.
  if (!instance_.empty() && !WaitUntil(8000, [&] {
        DEVINST node;
        return CM_Locate_DevNodeW(&node, instance_.data(), CM_LOCATE_DEVNODE_NORMAL) ==
               CR_NO_SUCH_DEVNODE;
      })) {
    SetError(error, "vdd_removal_timeout");
    return false;
  }
  instance_.clear();
  return true;
}

}  // namespace crossdesk
