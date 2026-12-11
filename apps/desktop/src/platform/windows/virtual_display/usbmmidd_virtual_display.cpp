/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-20
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "usbmmidd_virtual_display.h"

// clang-format off
#include <Windows.h>
#include <initguid.h>  // defines GUID_DEVCLASS_DISPLAY in this unit
#include <SetupAPI.h>
#include <devguid.h>
// clang-format on

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <mutex>
#include <set>
#include <tuple>
#include <string>
#include <vector>

#include "rd_log.h"
#include "../screen_capturer/display_presence.h"
#include "mttvdd_virtual_display.h"

namespace crossdesk {

namespace {

constexpr DWORD kInstallerPollIntervalMs = 250;
constexpr DWORD kDriverInstallTimeoutMs = 90 * 1000;
constexpr DWORD kInstallerCommandTimeoutMs = 20 * 1000;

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

std::filesystem::path CurrentExecutableDirectory() {
  wchar_t module_path[MAX_PATH] = {0};
  const DWORD length = GetModuleFileNameW(nullptr, module_path, MAX_PATH);
  if (length == 0 || length >= MAX_PATH) return {};
  return std::filesystem::path(module_path).parent_path();
}

struct UsbmmiddAdapter {
  std::wstring device_name;  // \\.\DISPLAYn
  bool attached_to_desktop = false;
};

std::vector<UsbmmiddAdapter> EnumerateUsbmmiddAdapters() {
  std::vector<UsbmmiddAdapter> adapters;
  for (DWORD index = 0;; ++index) {
    DISPLAY_DEVICEW device{sizeof(device)};
    if (!EnumDisplayDevicesW(nullptr, index, &device, 0)) break;
    if (!IsUsbmmiddAdapter(device.DeviceString, device.DeviceID)) continue;
    UsbmmiddAdapter adapter;
    adapter.device_name = device.DeviceName;
    adapter.attached_to_desktop =
        (device.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) != 0;
    adapters.push_back(std::move(adapter));
  }
  return adapters;
}

// Runs "<installer> <arguments>" hidden with the package folder as the
// working directory (the installer resolves usbmmIdd.dll relative to it).
bool RunUsbmmiddInstaller(const UsbmmiddPackage& package,
                          const std::wstring& arguments, DWORD timeout_ms,
                          std::string* error, bool* restart_required = nullptr) {
  if (!package.Available()) {
    SetError(error, "usbmmidd_package_missing");
    return false;
  }
  std::wstring command_line =
      L"\"" + package.installer.wstring() + L"\" " + arguments;
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  const std::wstring working_directory = package.directory.wstring();
  if (!CreateProcessW(package.installer.c_str(), command_line.data(), nullptr,
                      nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                      working_directory.c_str(), &startup, &process)) {
    const DWORD code = GetLastError();
    // 740 (ERROR_ELEVATION_REQUIRED) is the non-elevated GUI fallback path.
    SetError(error, "usbmmidd_installer_launch_failed:" + std::to_string(code));
    return false;
  }
  CloseHandle(process.hThread);
  const DWORD wait = WaitForSingleObject(process.hProcess, timeout_ms);
  DWORD exit_code = 0;
  if (wait != WAIT_OBJECT_0) {
    TerminateProcess(process.hProcess, 1);
    CloseHandle(process.hProcess);
    SetError(error, wait == WAIT_TIMEOUT ? "usbmmidd_installer_timeout"
                                         : "usbmmidd_installer_wait_failed");
    return false;
  }
  GetExitCodeProcess(process.hProcess, &exit_code);
  CloseHandle(process.hProcess);
  if (restart_required && exit_code == 1) {
    *restart_required = true;  // DevCon installed the driver and needs a reboot.
    return true;
  }
  if (exit_code != 0) {
    SetError(error, "usbmmidd_installer_exit:" + std::to_string(exit_code));
    return false;
  }
  return true;
}

// Waits until |predicate| holds or the deadline passes.
template <typename Predicate>
bool WaitUntil(DWORD timeout_ms, Predicate predicate) {
  const ULONGLONG deadline = GetTickCount64() + timeout_ms;
  while (true) {
    if (predicate()) return true;
    const ULONGLONG now = GetTickCount64();
    if (now >= deadline) return false;
    Sleep(static_cast<DWORD>(
        (std::min)(static_cast<ULONGLONG>(kInstallerPollIntervalMs),
                   deadline - now)));
  }
}

// The uninstaller removes the driver only when CrossDesk installed it, so a
// driver the user set up for other software is left alone. The helper runs as
// SYSTEM and the in-process path is elevated, so HKLM is writable here; a
// failure only costs a stale device node after uninstall.
void MarkUsbmmiddDriverInstalledByCrossDesk() {
  HKEY key = nullptr;
  const LONG open = RegCreateKeyExW(
      HKEY_LOCAL_MACHINE, kUsbmmiddInstallMarkerKey, 0, nullptr, 0,
      KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &key, nullptr);
  if (open != ERROR_SUCCESS) {
    LOG_WARN("usbmmidd: failed to record the driver install marker, error={}",
             open);
    return;
  }
  // A fresh install can replace a pending removal (2) in the uninstaller's view.
  const DWORD value = 1;
  const LONG set = RegSetValueExW(key, kUsbmmiddInstallMarkerValue, 0, REG_DWORD,
                                  reinterpret_cast<const BYTE*>(&value),
                                  sizeof(value));
  RegCloseKey(key);
  if (set != ERROR_SUCCESS) {
    LOG_WARN("usbmmidd: failed to record the driver install marker, error={}",
             set);
  }
}

bool DeviceHasUsbmmiddHardwareId(HDEVINFO device_info,
                                 SP_DEVINFO_DATA* device_data, bool exact = false) {
  DWORD required = 0;
  SetupDiGetDeviceRegistryPropertyW(device_info, device_data, SPDRP_HARDWAREID,
                                    nullptr, nullptr, 0, &required);
  if (required == 0) return false;
  std::vector<wchar_t> buffer(required / sizeof(wchar_t) + 2, L'\0');
  if (!SetupDiGetDeviceRegistryPropertyW(
          device_info, device_data, SPDRP_HARDWAREID, nullptr,
          reinterpret_cast<BYTE*>(buffer.data()),
          static_cast<DWORD>(buffer.size() * sizeof(wchar_t)), nullptr)) {
    return false;
  }
  // REG_MULTI_SZ: hardware ids separated by NUL, terminated by a double NUL.
  for (const wchar_t* id = buffer.data(); *id != L'\0'; id += wcslen(id) + 1) {
    if (exact ? _wcsicmp(id, kUsbmmiddHardwareId) == 0
              : ContainsCaseInsensitive(id, kUsbmmiddHardwareId)) return true;
  }
  return false;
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
    LOG_WARN("usbmmidd: could not set display scale to {}%, error={}", percent, result);
    return 0;
  }
  const int applied = kScalePercent[desired - scale.minimum];
  LOG_INFO("usbmmidd: changed display scale from {}% to {}%", scale.Percent(), applied);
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
  if (RegGetValueW(root, kUsbmmiddInstallMarkerKey, kRememberedModeValue,
                   RRF_RT_REG_BINARY | RRF_SUBKEY_WOW6464KEY, nullptr, &saved,
                   &size) == ERROR_SUCCESS && size == sizeof(saved) &&
      ValidDisplayMode(saved.mode)) return saved;
  // V2 ended after the timestamp. Its resolution is still useful before
  // the first physical display observation after an upgrade.
  saved = {};
  constexpr DWORD v2_size = offsetof(RememberedDisplayMode, scale_percent);
  size = v2_size;
  if (RegGetValueW(root, kUsbmmiddInstallMarkerKey, L"LastAttachedDisplayModeV2",
                   RRF_RT_REG_BINARY | RRF_SUBKEY_WOW6464KEY, nullptr, &saved,
                   &size) == ERROR_SUCCESS && size == v2_size &&
      ValidDisplayMode(saved.mode)) return saved;
  // Migrate the packed value written by earlier versions.
  DWORD packed = 0;
  size = sizeof(packed);
  if (RegGetValueW(root, kUsbmmiddInstallMarkerKey, L"LastAttachedDisplayMode",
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
  if (RegCreateKeyExW(root, kUsbmmiddInstallMarkerKey, 0, nullptr, 0,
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
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count,
                                    &mode_count) != ERROR_SUCCESS) break;
    // Once CCD is accessible, a racing/failed topology query is inconclusive.
    // Do not fall back to stale EnumDisplayDevices children in that window.
    *queried = true;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths((std::max)(path_count, 1u));
    std::vector<DISPLAYCONFIG_MODE_INFO> modes((std::max)(mode_count, 1u));
    const LONG result = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count,
        paths.data(), &mode_count, modes.data(), nullptr);
    if (result == ERROR_INSUFFICIENT_BUFFER) continue;
    if (result != ERROR_SUCCESS) break;
    paths.resize(path_count);
    std::vector<PhysicalDisplayTarget> displays;
    for (const auto& path : paths) {
      if (!(path.flags & DISPLAYCONFIG_PATH_ACTIVE) ||
          !path.targetInfo.targetAvailable ||
          path.targetInfo.outputTechnology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_WIRED ||
          path.targetInfo.outputTechnology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_VIRTUAL)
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
          IsUsbmmiddAdapter(adapter.DeviceString, adapter.DeviceID) ||
          IsMttVddAdapter(adapter.DeviceString, adapter.DeviceID)) continue;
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
  if (GetSystemMetrics(SM_REMOTESESSION) || CountUsbmmiddMonitors() != 0) {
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
      if (!same_target || CountUsbmmiddMonitors() != 0) {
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
  const auto attached = remember_attached && CountUsbmmiddMonitors() == 0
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

UsbmmiddPackage LocateUsbmmiddPackage() {
  UsbmmiddPackage package;
  const std::filesystem::path base = CurrentExecutableDirectory();
  if (base.empty()) return package;
  // A 32-bit CrossDesk process can run on a 64-bit Windows installation.
  SYSTEM_INFO system{};
  GetNativeSystemInfo(&system);
  const auto installer_name = system.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_INTEL
                                  ? L"deviceinstaller.exe" : L"deviceinstaller64.exe";
  std::error_code ignored;
  for (const wchar_t* relative : kUsbmmiddPackageDirectories) {
    const std::filesystem::path directory = base / relative;
    const std::filesystem::path installer = directory / installer_name;
    if (!std::filesystem::is_regular_file(installer, ignored)) continue;
    package.directory = directory;
    package.installer = installer;
    const std::filesystem::path inf = directory / kUsbmmiddInfName;
    if (std::filesystem::is_regular_file(inf, ignored)) package.inf = inf;
    break;
  }
  return package;
}

bool ReadWindowsDisplayConfig(UINT32 flags, std::vector<DISPLAYCONFIG_PATH_INFO>& paths,
                              std::vector<DISPLAYCONFIG_MODE_INFO>& modes) {
  for (int retry = 0; retry < 4; ++retry) {
    UINT32 p = 0, m = 0;
    if (GetDisplayConfigBufferSizes(flags, &p, &m) != ERROR_SUCCESS) return false;
    paths.resize((std::max)(p, 1u));
    modes.resize((std::max)(m, 1u));
    DISPLAYCONFIG_TOPOLOGY_ID topology{};
    const LONG result = QueryDisplayConfig(flags, &p, paths.data(), &m, modes.data(),
                                            flags & QDC_DATABASE_CURRENT ? &topology : nullptr);
    if (result == ERROR_INSUFFICIENT_BUFFER) continue;
    if (result != ERROR_SUCCESS) return false;
    paths.resize(p);
    modes.resize(m);
    return true;
  }
  return false;
}

int CountUsbmmiddMonitors() {
  int count = 0;
  for (const auto& adapter : EnumerateUsbmmiddAdapters()) {
    if (adapter.attached_to_desktop) ++count;
  }
  return count;
}

std::wstring FindUsbmmiddDisplayDeviceName() {
  for (const auto& adapter : EnumerateUsbmmiddAdapters()) {
    if (adapter.attached_to_desktop) return adapter.device_name;
  }
  return {};
}

bool IsUsbmmiddDisplayDevice(const std::wstring& device_name) {
  for (const auto& adapter : EnumerateUsbmmiddAdapters()) {
    if (adapter.attached_to_desktop &&
        _wcsicmp(adapter.device_name.c_str(), device_name.c_str()) == 0)
      return true;
  }
  return false;
}

// Identify the TARGET adapter. A mirrored physical target can share a GDI
// source with the virtual monitor; a source name alone cannot isolate it.
bool IsUsbmmiddDisplayTarget(const DISPLAYCONFIG_PATH_TARGET_INFO& target) {
  DISPLAYCONFIG_ADAPTER_NAME adapter{};
  adapter.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADAPTER_NAME, sizeof(adapter), target.adapterId, 0};
  if (DisplayConfigGetDeviceInfo(&adapter.header)) return false;
  HDEVINFO set = SetupDiCreateDeviceInfoList(nullptr, nullptr);
  if (set == INVALID_HANDLE_VALUE) return false;
  SP_DEVICE_INTERFACE_DATA iface{sizeof(iface)};
  SP_DEVINFO_DATA device{sizeof(device)};
  bool found = false;
  if (SetupDiOpenDeviceInterfaceW(set, adapter.adapterDevicePath, 0, &iface)) {
    DWORD needed = 0;
    SetupDiGetDeviceInterfaceDetailW(set, &iface, nullptr, 0, &needed, nullptr);
    std::vector<BYTE> buffer(needed);
    if (needed >= sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) {
      auto detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buffer.data());
      detail->cbSize = sizeof(*detail);
      found = SetupDiGetDeviceInterfaceDetailW(set, &iface, detail, needed, nullptr, &device) &&
              DeviceHasUsbmmiddHardwareId(set, &device, true);
    }
  }
  SetupDiDestroyDeviceInfoList(set);
  return found;
}

bool IsUsbmmiddDriverInstalled() {
  const HDEVINFO device_info = SetupDiGetClassDevsW(
      &GUID_DEVCLASS_DISPLAY, nullptr, nullptr, DIGCF_PRESENT);
  if (device_info == INVALID_HANDLE_VALUE) {
    // Fall back to the adapter list; it misses an installed-but-idle driver.
    return !EnumerateUsbmmiddAdapters().empty();
  }
  bool installed = false;
  SP_DEVINFO_DATA device_data{};
  device_data.cbSize = sizeof(device_data);
  for (DWORD index = 0;
       !installed && SetupDiEnumDeviceInfo(device_info, index, &device_data);
       ++index) {
    installed = DeviceHasUsbmmiddHardwareId(device_info, &device_data);
  }
  SetupDiDestroyDeviceInfoList(device_info);
  return installed || !EnumerateUsbmmiddAdapters().empty();
}

UsbmmiddStatus QueryUsbmmiddStatus() {
  UsbmmiddStatus status;
  const UsbmmiddPackage package = LocateUsbmmiddPackage();
  status.package_available = package.Available();
  status.package_directory = Narrow(package.directory.wstring());
  status.driver_installed = IsUsbmmiddDriverInstalled();
  status.plugged_monitors = CountUsbmmiddMonitors();
  return status;
}

DWORD InstallUsbmmiddDriver(const UsbmmiddPackage& package, std::string* error) {
  if (IsUsbmmiddDriverInstalled()) return ERROR_SUCCESS;
  if (package.inf.empty()) {
    SetError(error, "usbmmidd_inf_missing");
    return ERROR_FILE_NOT_FOUND;
  }
  LOG_INFO("usbmmidd: installing driver from '{}'",
           Narrow(package.directory.wstring()));
  const std::wstring arguments = L"install \"" + package.inf.wstring() +
                                 L"\" " + kUsbmmiddHardwareId;
  bool restart_required = false;
  if (!RunUsbmmiddInstaller(package, arguments, kDriverInstallTimeoutMs,
                            error, &restart_required)) {
    return ERROR_INSTALL_FAILURE;
  }
  if (restart_required) {
    MarkUsbmmiddDriverInstalledByCrossDesk();
    SetError(error, "usbmmidd_driver_restart_required");
    return ERROR_SUCCESS_REBOOT_REQUIRED;
  }
  if (!WaitUntil(5000, IsUsbmmiddDriverInstalled)) {
    SetError(error, "usbmmidd_driver_not_present_after_install");
    return ERROR_INSTALL_FAILURE;
  }
  MarkUsbmmiddDriverInstalledByCrossDesk();
  return ERROR_SUCCESS;
}

namespace {
UsbmmiddPlug::Target TargetId(const DISPLAYCONFIG_PATH_TARGET_INFO& target) {
  return {target.adapterId.HighPart, target.adapterId.LowPart, target.id};
}

// A cloned source can also drive a physical monitor. Resolve the source
// again on restore, as Windows may have assigned another one after hotplug.
std::optional<DISPLAYCONFIG_PATH_INFO> ScalePath(const UsbmmiddPlug::Target* restoring = nullptr) {
  std::vector<DISPLAYCONFIG_PATH_INFO> paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes;
  if (!ReadWindowsDisplayConfig(QDC_ONLY_ACTIVE_PATHS | QDC_VIRTUAL_MODE_AWARE, paths, modes) ||
      (!restoring && paths.size() != 1)) return std::nullopt;
  for (const auto& path : paths) {
    if (!path.targetInfo.targetAvailable || (restoring && TargetId(path.targetInfo) != *restoring) ||
        !IsUsbmmiddDisplayTarget(path.targetInfo)) continue;
    if (IsClonedSource(paths, path.sourceInfo)) return std::nullopt;
    return path;
  }
  return std::nullopt;
}
}  // namespace

void UsbmmiddScaleOverride::Apply(int percent, const DISPLAYCONFIG_PATH_TARGET_INFO* expected) {
  if (!percent || applied_) return;
  const auto path = ScalePath();
  if (!path || (expected && TargetId(path->targetInfo) != TargetId(*expected))) return;
  const auto scale = ReadSourceScale(path->sourceInfo);
  if (!scale) {
    LOG_WARN("usbmmidd: per-monitor scale unavailable, keeping current scale");
    return;
  }
  target_ = TargetId(path->targetInfo);
  previous_ = scale->Percent();
  applied_ = SetSourceScale(*scale, percent);
}

void UsbmmiddScaleOverride::Restore() {
  if (!applied_) return;
  const auto path = ScalePath(&target_);
  if (path) {
    const auto scale = ReadSourceScale(path->sourceInfo);
    // Leave a manual adjustment made during the session alone.
    if (scale && scale->Percent() == applied_) SetSourceScale(*scale, previous_);
  }
  applied_ = 0;
}

namespace {
using TargetSet = std::set<UsbmmiddPlug::Target>;

// One connected target can have several possible source paths. An inactive
// target still occupies a connector in the driver until it is unplugged.
std::optional<TargetSet> ConnectedUsbmmiddTargets() {
  std::vector<DISPLAYCONFIG_PATH_INFO> paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes;
  // Track the same target adapter as the privacy guard, including in clone mode.
  if (!ReadWindowsDisplayConfig(QDC_ALL_PATHS | QDC_VIRTUAL_MODE_AWARE, paths, modes))
    return std::nullopt;
  TargetSet targets;
  for (const auto& path : paths) {
    const auto& target = path.targetInfo;
    if (target.targetAvailable && IsUsbmmiddDisplayTarget(target))
      targets.insert(TargetId(target));
  }
  return targets;
}

// usbmmidd reads numbered REG_SZ values when enableidd plugs a connector.
// Keep a free slot just for that operation, including the wait for arrival.
struct PrivacyMonitorMode {
  HANDLE mutex = nullptr;
  bool locked = false;
  HKEY key = nullptr;
  std::wstring slot, value;

  LONG Read(const wchar_t* name, wchar_t (&buffer)[32]) const {
    DWORD size = sizeof(buffer);
    return RegGetValueW(key, nullptr, name, RRF_RT_REG_SZ, nullptr, buffer, &size);
  }

  LONG Prepare(VirtualDisplayMode mode) {
    if (!ValidDisplayMode(mode)) return ERROR_INVALID_PARAMETER;
    mutex = CreateMutexW(nullptr, FALSE, L"Global\\CrossDesk.UsbmmiddModeTable");
    if (!mutex) return GetLastError();
    const DWORD wait = WaitForSingleObject(mutex, 2000);
    locked = wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED;
    if (!locked) return wait == WAIT_FAILED ? GetLastError() : ERROR_BUSY;
    constexpr wchar_t modes_key[] =
        L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\WUDF\\Services\\usbmmIdd\\Parameters\\Monitors";
    LONG result = RegOpenKeyExW(HKEY_LOCAL_MACHINE, modes_key, 0,
                                KEY_QUERY_VALUE | KEY_SET_VALUE | KEY_WOW64_64KEY, &key);
    if (result != ERROR_SUCCESS) return result;
    value = std::to_wstring(mode.width) + L"," + std::to_wstring(mode.height);
    std::wstring free_slot;
    for (int i = 0; i < 10; ++i) {
      const auto name = std::to_wstring(i);
      wchar_t current[32]{};
      result = Read(name.c_str(), current);
      if (result == ERROR_SUCCESS && value == current) return ERROR_SUCCESS;
      if (result == ERROR_FILE_NOT_FOUND && free_slot.empty()) free_slot = name;
    }
    if (free_slot.empty()) return ERROR_NO_MORE_ITEMS;
    result = RegSetValueExW(key, free_slot.c_str(), 0, REG_SZ,
                            reinterpret_cast<const BYTE*>(value.c_str()),
                            static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    if (result == ERROR_SUCCESS) slot = free_slot;
    return result;
  }

  ~PrivacyMonitorMode() {
    wchar_t current[32]{};
    if (!slot.empty() && Read(slot.c_str(), current) == ERROR_SUCCESS && value == current) {
      const LONG result = RegDeleteValueW(key, slot.c_str());
      if (result != ERROR_SUCCESS) LOG_WARN("usbmmidd: cannot clear temporary mode, error={}", result);
    }
    if (key) RegCloseKey(key);
    if (locked) ReleaseMutex(mutex);
    if (mutex) CloseHandle(mutex);
  }
};

template <typename Arrived>
bool PlugAndWait(const UsbmmiddPackage& package, DWORD timeout_ms, int before,
                 Arrived arrived, std::string* error, int* plugged = nullptr) {
  if (before >= kUsbmmiddMaxMonitors) {
    SetError(error, "usbmmidd_monitor_limit");
    return false;
  }
  if (!RunUsbmmiddInstaller(package, L"enableidd 1",
                            kInstallerCommandTimeoutMs, error)) {
    return false;
  }
  if (plugged) *plugged = 1;  // Even if the subsequent display query times out.
  if (!WaitUntil(timeout_ms, arrived)) {
    SetError(error, "usbmmidd_monitor_not_attached");
    return false;
  }
  return true;
}

}  // namespace

int CountConnectedUsbmmiddTargets() {
  const auto targets = ConnectedUsbmmiddTargets();
  return targets ? static_cast<int>(targets->size()) : -1;
}

bool PlugUsbmmiddMonitor(const UsbmmiddPackage& package, DWORD timeout_ms,
                         std::string* error) {
  const int before = CountUsbmmiddMonitors();
  return PlugAndWait(package, timeout_ms, before,
                     [before] { return CountUsbmmiddMonitors() > before; }, error);
}

bool UnplugUsbmmiddMonitor(const UsbmmiddPackage& package, DWORD timeout_ms,
                           std::string* error) {
  auto count_monitors = CountConnectedUsbmmiddTargets;
  int before = count_monitors();
  if (before <= 0) {  // Keep the GDI fallback for headless and legacy drivers.
    count_monitors = CountUsbmmiddMonitors;
    before = count_monitors();
  }
  if (before == 0) return true;
  if (!RunUsbmmiddInstaller(package, L"enableidd 0", kInstallerCommandTimeoutMs, error))
    return false;
  if (!WaitUntil(timeout_ms, [=] {
        const int remaining = count_monitors();
        return remaining >= 0 && remaining < before;
      })) {
    SetError(error, "usbmmidd_monitor_still_attached");
    return false;
  }
  return true;
}

bool ChooseUsbmmiddDisplayMode(const std::wstring& device,
                              VirtualDisplayMode requested, VirtualDisplayMode* chosen) {
  return ChooseVirtualDisplayMode(EnumerateModes(device), requested, chosen);
}

bool ApplyUsbmmiddDisplayMode(VirtualDisplayMode requested,
                              std::string* error) {
  std::wstring device;
  for (const auto& adapter : EnumerateUsbmmiddAdapters()) {
    if (adapter.attached_to_desktop) {
      device = adapter.device_name;
      break;
    }
  }
  if (device.empty()) {
    SetError(error, "usbmmidd_monitor_not_attached");
    return false;
  }
  // Recheck immediately before changing a mode: a physical monitor can return
  // while the driver is being installed/plugged. A cloned topology could resize
  // that monitor too; the capture owner will retire its fallback instead.
  if (ValidDisplayMode(QueryAttachedPhysicalDisplayMode())) {
    SetError(error, "physical_display_present");
    return false;
  }
  VirtualDisplayMode chosen;
  if (!ChooseUsbmmiddDisplayMode(device, requested, &chosen)) {
    SetError(error, "usbmmidd_no_display_modes");
    return false;
  }
  DEVMODEW current{};
  current.dmSize = sizeof(current);
  if (EnumDisplaySettingsExW(device.c_str(), ENUM_CURRENT_SETTINGS, &current,
                             0) &&
      static_cast<int>(current.dmPelsWidth) == chosen.width &&
      static_cast<int>(current.dmPelsHeight) == chosen.height) {
    return true;
  }
  DEVMODEW mode{};
  mode.dmSize = sizeof(mode);
  mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL;
  mode.dmPelsWidth = static_cast<DWORD>(chosen.width);
  mode.dmPelsHeight = static_cast<DWORD>(chosen.height);
  mode.dmBitsPerPel = 32;
  const LONG result = ChangeDisplaySettingsExW(device.c_str(), &mode, nullptr,
                                               0, nullptr);
  if (result != DISP_CHANGE_SUCCESSFUL) {
    SetError(error, "usbmmidd_mode_change_failed:" + std::to_string(result));
    return false;
  }
  LOG_INFO("usbmmidd: display '{}' set to {}x{} (requested {}x{})",
           Narrow(device), chosen.width, chosen.height, requested.width,
           requested.height);
  return true;
}

bool ProvisionUsbmmiddDisplay(VirtualDisplayMode mode, int* plugged,
                              std::string* error, UsbmmiddPlug* owner, bool for_privacy) {
  if (plugged != nullptr) *plugged = 0;
  const UsbmmiddPackage package = LocateUsbmmiddPackage();
  if (!package.Available()) {
    SetError(error, "usbmmidd_package_missing");
    return false;
  }
  if (InstallUsbmmiddDriver(package, error) != ERROR_SUCCESS) return false;
  if ((for_privacy && !owner) || (owner && owner->previous)) {
    SetError(error, "usbmmidd_release_pending");
    return false;
  }
  // A sized privacy request means the guard already tried any existing
  // target at this size. The next connector reads the mode table at arrival.
  PrivacyMonitorMode custom_mode;
  bool mode_available = false;
  if (for_privacy && ValidDisplayMode(mode)) {
    const LONG result = custom_mode.Prepare(mode);
    mode_available = result == ERROR_SUCCESS;
    if (!mode_available)
      LOG_WARN("usbmmidd: cannot register privacy mode {}x{}, Windows error={}",
               mode.width, mode.height, result);
  }
  const auto previous = owner ? ConnectedUsbmmiddTargets() : std::nullopt;
  if (for_privacy && !previous) {
    SetError(error, "usbmmidd_display_query_failed");
    return false;
  }
  const int before = for_privacy ? static_cast<int>(previous->size()) : CountUsbmmiddMonitors();
  if (before == 0 || (mode_available && before < kUsbmmiddMaxMonitors)) {
    const auto arrived = [&] {
      if (previous && !owner->added) {
        const auto connected = ConnectedUsbmmiddTargets();
        if (connected && connected->size() == previous->size() + 1 &&
            std::includes(connected->begin(), connected->end(), previous->begin(), previous->end())) {
          owner->previous = *previous;
          owner->added = *std::find_if(connected->begin(), connected->end(),
              [&](const auto& target) { return previous->count(target) == 0; });
        } else if (for_privacy) {
          owner->previous = *previous;
          return false;
        }
      }
      // Legacy headless desktops can expose a GDI output before CCD can
      // identify the connector. Keep that capture path usable.
      return for_privacy || CountUsbmmiddMonitors() > before;
    };
    if (!PlugAndWait(package, 10000, before, arrived, error, plugged)) return false;
  }
  // The privacy guard selects the resolution when it isolates the target.
  if (for_privacy) return true;
  std::string mode_error;
  if (!ApplyUsbmmiddDisplayMode(mode, &mode_error)) {
    LOG_WARN("usbmmidd: keeping the driver default mode, error={}", mode_error);
  }
  return true;
}

bool ReleaseUsbmmiddDisplays(int count, std::string* error, UsbmmiddPlug* owner) {
  if (count <= 0) return true;
  const UsbmmiddPackage package = LocateUsbmmiddPackage();
  if (owner && owner->previous) {
    // enableidd 0 removes the most recently plugged connector. An unrelated
    // arrival must not be popped to reach ours, nor may we pop a borrowed IDD.
    auto connected = ConnectedUsbmmiddTargets();
    if (!connected) { SetError(error, "usbmmidd_display_query_failed"); return false; }
    if ((owner->added && !connected->count(*owner->added)) || *connected == *owner->previous) {
      *owner = {};
      return true;
    }
    if (count != 1 || !owner->added || !connected->erase(*owner->added) ||
        *connected != *owner->previous) {
      SetError(error, "usbmmidd_target_order_changed");
      return false;
    }
  } else if (owner && (CountConnectedUsbmmiddTargets() > count || CountUsbmmiddMonitors() > count)) {
    // A legacy driver may not expose CCD identities when the monitor is
    // plugged. Only release by count while the driver stack is unambiguous.
    SetError(error, "usbmmidd_target_order_unknown");
    return false;
  }
  for (int index = 0; index < count; ++index) {
    if (!UnplugUsbmmiddMonitor(package, 10000, error)) return false;
  }
  if (owner) *owner = {};
  return true;
}

}  // namespace crossdesk
