/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-11
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "mttvdd_virtual_display.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
// clang-format off
#include <Windows.h>
#include <initguid.h>
#include <SetupAPI.h>
#include <cfgmgr32.h>
#include <devguid.h>
#include <Newdev.h>
#include <ShlObj.h>
// clang-format on

#include "rd_log.h"
#endif

namespace crossdesk {

std::string GenerateMttVddSettingsXml(int width, int height, int refresh_rate) {
  const int safe_w = std::clamp(width, 800, 7680);
  const int safe_h = std::clamp(height, 600, 4320);
  const int safe_hz = std::clamp(refresh_rate, 24, 240);

  std::vector<int> rates = {60, 90, 120, 144, 165, 240};
  if (std::find(rates.begin(), rates.end(), safe_hz) == rates.end()) {
    rates.push_back(safe_hz);
    std::sort(rates.begin(), rates.end());
  }

  struct ResEntry {
    int w;
    int h;
    int hz;
  };
  std::vector<ResEntry> entries = {
      {1920, 1080, 60},
      {2560, 1440, 60},
      {3440, 1440, 60},
      {3840, 2160, 60},
  };
  bool found = false;
  for (const auto& entry : entries) {
    if (entry.w == safe_w && entry.h == safe_h && entry.hz == safe_hz) {
      found = true;
      break;
    }
  }
  if (!found) {
    entries.push_back({safe_w, safe_h, safe_hz});
  }

  std::ostringstream xml;
  xml << "<?xml version='1.0' encoding='utf-8'?>\n"
      << "<vdd_settings>\n"
      << "    <monitors>\n"
      << "        <count>1</count>\n"
      << "    </monitors>\n"
      << "    <gpu>\n"
      << "        <friendlyname>default</friendlyname>\n"
      << "    </gpu>\n"
      << "    <global>\n";
  for (int rate : rates) {
    xml << "        <g_refresh_rate>" << rate << "</g_refresh_rate>\n";
  }
  xml << "    </global>\n"
      << "    <resolutions>\n";
  for (const auto& entry : entries) {
    xml << "        <resolution>\n"
        << "            <width>" << entry.w << "</width>\n"
        << "            <height>" << entry.h << "</height>\n"
        << "            <refresh_rate>" << entry.hz << "</refresh_rate>\n"
        << "        </resolution>\n";
  }
  xml << "    </resolutions>\n"
      << "    <logging>\n"
      << "        <SendLogsThroughPipe>false</SendLogsThroughPipe>\n"
      << "        <logging>false</logging>\n"
      << "        <debuglogging>false</debuglogging>\n"
      << "    </logging>\n"
      << "    <colour>\n"
      << "        <SDR10bit>false</SDR10bit>\n"
      << "        <HDRPlus>false</HDRPlus>\n"
      << "        <ColourFormat>RGB</ColourFormat>\n"
      << "    </colour>\n"
      << "    <cursor>\n"
      << "        <HardwareCursor>true</HardwareCursor>\n"
      << "        <CursorMaxX>128</CursorMaxX>\n"
      << "        <CursorMaxY>128</CursorMaxY>\n"
      << "        <AlphaCursorSupport>true</AlphaCursorSupport>\n"
      << "        <XorCursorSupportLevel>2</XorCursorSupportLevel>\n"
      << "    </cursor>\n"
      << "    <edid>\n"
      << "        <CustomEdid>false</CustomEdid>\n"
      << "        <CustomDisplayId>false</CustomDisplayId>\n"
      << "        <PreventSpoof>false</PreventSpoof>\n"
      << "        <EdidCeaOverride>false</EdidCeaOverride>\n"
      << "    </edid>\n"
      << "    <iddcx>\n"
      << "        <D3D12SwapChain>true</D3D12SwapChain>\n"
      << "        <VirtualI2c>false</VirtualI2c>\n"
      << "        <StaticDesktopReencodeFrameCount>0</StaticDesktopReencodeFrameCount>\n"
      << "    </iddcx>\n"
      << "</vdd_settings>\n";
  return xml.str();
}

bool ChooseDisplayModeWithRefreshRate(
    const std::vector<VirtualDisplayModeWithHz>& modes, int req_w, int req_h,
    int req_hz, VirtualDisplayModeWithHz* chosen) {
  if (!chosen || modes.empty() || req_w <= 0 || req_h <= 0) return false;

  std::vector<VirtualDisplayMode> unique_sizes;
  unique_sizes.reserve(modes.size());
  for (const auto& mode : modes) {
    if (mode.width <= 0 || mode.height <= 0 || mode.refresh_rate <= 0) continue;
    VirtualDisplayMode sz{mode.width, mode.height};
    if (std::find(unique_sizes.begin(), unique_sizes.end(), sz) ==
        unique_sizes.end()) {
      unique_sizes.push_back(sz);
    }
  }
  VirtualDisplayMode target_size{};
  if (!ChooseVirtualDisplayMode(unique_sizes, {req_w, req_h}, &target_size)) {
    return false;
  }

  const VirtualDisplayModeWithHz* exact = nullptr;
  const VirtualDisplayModeWithHz* best_le = nullptr;
  const VirtualDisplayModeWithHz* closest = nullptr;
  for (const auto& mode : modes) {
    if (mode.width != target_size.width || mode.height != target_size.height ||
        mode.refresh_rate <= 0) {
      continue;
    }
    if (mode.refresh_rate == req_hz) {
      exact = &mode;
      break;
    }
    if (mode.refresh_rate <= req_hz &&
        (!best_le || mode.refresh_rate > best_le->refresh_rate)) {
      best_le = &mode;
    }
    if (!closest ||
        std::abs(mode.refresh_rate - req_hz) <
            std::abs(closest->refresh_rate - req_hz) ||
        (std::abs(mode.refresh_rate - req_hz) ==
             std::abs(closest->refresh_rate - req_hz) &&
         mode.refresh_rate > closest->refresh_rate)) {
      closest = &mode;
    }
  }
  const auto* picked = exact ? exact : (best_le ? best_le : closest);
  if (!picked) return false;
  *chosen = *picked;
  return true;
}

#ifdef _WIN32

namespace {

constexpr DWORD kPollIntervalMs = 200;
constexpr wchar_t kSettingsBackupSuffix[] = L".crossdesk.bak";
constexpr wchar_t kSettingsCreatedMarker[] = L".crossdesk.created";
constexpr const wchar_t* kMttVddPackageDirs[] = {
    L"mttvdd", L"drivers\\mttvdd"};

bool ReadDisplayConfigLocal(UINT32 flags,
                            std::vector<DISPLAYCONFIG_PATH_INFO>& paths,
                            std::vector<DISPLAYCONFIG_MODE_INFO>& modes) {
  for (int retry = 0; retry < 4; ++retry) {
    UINT32 p = 0, m = 0;
    if (GetDisplayConfigBufferSizes(flags, &p, &m) != ERROR_SUCCESS) {
      return false;
    }
    paths.resize((std::max)(p, 1u));
    modes.resize((std::max)(m, 1u));
    const LONG result = QueryDisplayConfig(flags, &p, paths.data(), &m,
                                           modes.data(), nullptr);
    if (result == ERROR_INSUFFICIENT_BUFFER) continue;
    if (result != ERROR_SUCCESS) return false;
    paths.resize(p);
    modes.resize(m);
    return true;
  }
  return false;
}

void SetError(std::string* error, const std::string& msg) {
  if (error) *error = msg;
}

std::filesystem::path CurrentExeDirectory() {
  wchar_t module_path[MAX_PATH] = {0};
  const DWORD len = GetModuleFileNameW(nullptr, module_path, MAX_PATH);
  if (len == 0 || len >= MAX_PATH) return {};
  return std::filesystem::path(module_path).parent_path();
}

bool DeviceHasMttVddHardwareId(HDEVINFO set, SP_DEVINFO_DATA* data) {
  DWORD required = 0;
  SetupDiGetDeviceRegistryPropertyW(set, data, SPDRP_HARDWAREID, nullptr,
                                    nullptr, 0, &required);
  if (required == 0) return false;
  std::vector<wchar_t> buffer(required / sizeof(wchar_t) + 2, L'\0');
  if (!SetupDiGetDeviceRegistryPropertyW(
          set, data, SPDRP_HARDWAREID, nullptr,
          reinterpret_cast<BYTE*>(buffer.data()),
          static_cast<DWORD>(buffer.size() * sizeof(wchar_t)), nullptr)) {
    return false;
  }
  for (const wchar_t* id = buffer.data(); *id != L'\0'; id += wcslen(id) + 1) {
    if (ContainsCaseInsensitive(id, kMttVddShortHardwareId)) return true;
  }
  return false;
}

bool FindMttVddDevNodes(std::vector<DEVINST>* devinsts) {
  devinsts->clear();
  HDEVINFO set = SetupDiGetClassDevsW(&GUID_DEVCLASS_DISPLAY, nullptr, nullptr, 0);
  if (set == INVALID_HANDLE_VALUE) return false;
  SP_DEVINFO_DATA data{sizeof(data)};
  for (DWORD idx = 0; SetupDiEnumDeviceInfo(set, idx, &data); ++idx) {
    if (DeviceHasMttVddHardwareId(set, &data)) {
      devinsts->push_back(data.DevInst);
    }
  }
  SetupDiDestroyDeviceInfoList(set);
  return !devinsts->empty();
}

bool IsDevNodeEnabled(DEVINST devinst) {
  ULONG status = 0;
  ULONG problem = 0;
  if (CM_Get_DevNode_Status(&status, &problem, devinst, 0) != CR_SUCCESS) {
    return false;
  }
  if ((status & DN_HAS_PROBLEM) && problem == CM_PROB_DISABLED) return false;
  return true;
}

void MarkMttVddInstalledByCrossDesk() {
  HKEY key = nullptr;
  if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, kMttVddInstallMarkerKey, 0, nullptr,
                      0, KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &key,
                      nullptr) == ERROR_SUCCESS) {
    const DWORD val = 1;
    RegSetValueExW(key, kMttVddInstallMarkerValue, 0, REG_DWORD,
                   reinterpret_cast<const BYTE*>(&val), sizeof(val));
    RegCloseKey(key);
  }
}

bool WasMttVddInstalledByCrossDesk() {
  DWORD val = 0;
  DWORD size = sizeof(val);
  return RegGetValueW(HKEY_LOCAL_MACHINE, kMttVddInstallMarkerKey,
                      kMttVddInstallMarkerValue,
                      RRF_RT_REG_DWORD | RRF_SUBKEY_WOW6464KEY, nullptr, &val,
                      &size) == ERROR_SUCCESS &&
         val == 1;
}

std::filesystem::path DefaultVddConfigDirectory() {
  wchar_t program_data[MAX_PATH] = {0};
  if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_COMMON_APPDATA, nullptr, 0,
                                 program_data))) {
    return std::filesystem::path(program_data) / L"CrossDesk" / L"mttvdd";
  }
  return CurrentExeDirectory() / L"mttvdd";
}

std::filesystem::path EnsureVddConfigDirectory(std::string* error) {
  wchar_t buffer[MAX_PATH] = {0};
  DWORD size = sizeof(buffer);
  if (RegGetValueW(HKEY_LOCAL_MACHINE, kMttVddSettingsRegKey, L"VDDPATH",
                   RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, buffer,
                   &size) == ERROR_SUCCESS &&
      buffer[0] != L'\0') {
    std::filesystem::path existing(buffer);
    std::error_code ec;
    std::filesystem::create_directories(existing, ec);
    return existing;
  }
  const std::filesystem::path dir = DefaultVddConfigDirectory();
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  if (ec) {
    SetError(error, "mttvdd_config_dir_create_failed");
    return {};
  }
  HKEY key = nullptr;
  const LONG reg = RegCreateKeyExW(
      HKEY_LOCAL_MACHINE, kMttVddSettingsRegKey, 0, nullptr, 0,
      KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &key, nullptr);
  if (reg != ERROR_SUCCESS) {
    SetError(error, "mttvdd_vddpath_reg_failed:" + std::to_string(reg));
    return {};
  }
  const std::wstring dir_str = dir.wstring();
  const LONG set_err = RegSetValueExW(
      key, L"VDDPATH", 0, REG_SZ,
      reinterpret_cast<const BYTE*>(dir_str.c_str()),
      static_cast<DWORD>((dir_str.size() + 1) * sizeof(wchar_t)));
  RegCloseKey(key);
  if (set_err != ERROR_SUCCESS) {
    SetError(error, "mttvdd_vddpath_write_failed:" + std::to_string(set_err));
    return {};
  }
  return dir;
}

bool WriteVddSettingsWithBackup(const std::filesystem::path& config_dir,
                                int width, int height, int refresh_rate,
                                std::string* error) {
  const std::filesystem::path settings_path = config_dir / L"vdd_settings.xml";
  const std::filesystem::path backup_path =
      config_dir / (std::wstring(L"vdd_settings.xml") + kSettingsBackupSuffix);
  const std::filesystem::path created_marker =
      config_dir / (std::wstring(L"vdd_settings.xml") + kSettingsCreatedMarker);
  std::error_code ec;
  if (!std::filesystem::exists(backup_path, ec) &&
      !std::filesystem::exists(created_marker, ec)) {
    if (std::filesystem::exists(settings_path, ec)) {
      std::filesystem::copy_file(settings_path, backup_path,
                                 std::filesystem::copy_options::overwrite_existing,
                                 ec);
    } else {
      std::ofstream marker(created_marker, std::ios::binary);
    }
  }

  const std::string xml = GenerateMttVddSettingsXml(width, height, refresh_rate);
  std::ofstream out(settings_path, std::ios::binary | std::ios::trunc);
  if (!out.is_open()) {
    SetError(error, "mttvdd_settings_write_failed");
    return false;
  }
  out.write(xml.data(), static_cast<std::streamsize>(xml.size()));
  out.flush();
  if (!out.good()) {
    SetError(error, "mttvdd_settings_flush_failed");
    return false;
  }
  return true;
}

void RestoreVddSettingsBackup(const std::filesystem::path& config_dir) {
  if (config_dir.empty()) return;
  const std::filesystem::path settings_path = config_dir / L"vdd_settings.xml";
  const std::filesystem::path backup_path =
      config_dir / (std::wstring(L"vdd_settings.xml") + kSettingsBackupSuffix);
  const std::filesystem::path created_marker =
      config_dir / (std::wstring(L"vdd_settings.xml") + kSettingsCreatedMarker);
  std::error_code ec;
  if (std::filesystem::exists(backup_path, ec)) {
    std::filesystem::copy_file(backup_path, settings_path,
                               std::filesystem::copy_options::overwrite_existing,
                               ec);
    if (!ec) std::filesystem::remove(backup_path, ec);
  } else if (std::filesystem::exists(created_marker, ec)) {
    std::filesystem::remove(settings_path, ec);
    std::filesystem::remove(created_marker, ec);
  }
}

template <typename Pred>
bool WaitUntilCondition(DWORD timeout_ms, Pred pred) {
  const ULONGLONG deadline = GetTickCount64() + timeout_ms;
  while (true) {
    if (pred()) return true;
    const ULONGLONG now = GetTickCount64();
    if (now >= deadline) return false;
    Sleep(static_cast<DWORD>(
        (std::min)(static_cast<ULONGLONG>(kPollIntervalMs), deadline - now)));
  }
}

bool MttVddAlreadySupportsMode(int req_w, int req_h, int req_hz) {
  for (DWORD index = 0;; ++index) {
    DISPLAY_DEVICEW device{sizeof(device)};
    if (!EnumDisplayDevicesW(nullptr, index, &device, 0)) break;
    if (!IsMttVddAdapter(device.DeviceString, device.DeviceID)) continue;
    const auto modes = EnumerateDisplayModesWithHz(device.DeviceName);
    for (const auto& m : modes) {
      if (m.width == req_w && m.height == req_h && m.refresh_rate == req_hz) {
        return true;
      }
    }
  }
  return false;
}

}  // namespace

MttVddPackage LocateMttVddPackage() {
  MttVddPackage package;
  const std::filesystem::path base = CurrentExeDirectory();
  if (base.empty()) return package;
  std::error_code ec;
  for (const wchar_t* rel : kMttVddPackageDirs) {
    const std::filesystem::path dir = base / rel;
    const std::filesystem::path inf = dir / L"MttVDD.inf";
    const std::filesystem::path cat = dir / L"MttVDD.cat";
    const std::filesystem::path dll = dir / L"MttVDD.dll";
    if (std::filesystem::is_regular_file(inf, ec) &&
        std::filesystem::is_regular_file(cat, ec) &&
        std::filesystem::is_regular_file(dll, ec)) {
      package.directory = dir;
      package.inf_path = inf;
      package.cat_path = cat;
      package.dll_path = dll;
      break;
    }
  }
  return package;
}

bool IsMttVddAdapter(const std::wstring& device_string,
                     const std::wstring& device_id) {
  return ContainsCaseInsensitive(device_id, kMttVddShortHardwareId) ||
         ContainsCaseInsensitive(device_string, L"Virtual Display Driver");
}

bool IsMttVddDisplayTarget(const DISPLAYCONFIG_PATH_TARGET_INFO& target) {
  DISPLAYCONFIG_ADAPTER_NAME adapter{};
  adapter.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADAPTER_NAME, sizeof(adapter),
                    target.adapterId, 0};
  if (DisplayConfigGetDeviceInfo(&adapter.header) != ERROR_SUCCESS) return false;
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
      auto* detail =
          reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buffer.data());
      detail->cbSize = sizeof(*detail);
      found = SetupDiGetDeviceInterfaceDetailW(set, &iface, detail, needed,
                                               nullptr, &device) &&
              DeviceHasMttVddHardwareId(set, &device);
    }
  }
  SetupDiDestroyDeviceInfoList(set);
  return found;
}

bool IsMttVddDisplayDevice(const std::wstring& device_name) {
  for (DWORD index = 0;; ++index) {
    DISPLAY_DEVICEW device{sizeof(device)};
    if (!EnumDisplayDevicesW(nullptr, index, &device, 0)) break;
    if ((device.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) &&
        _wcsicmp(device.DeviceName, device_name.c_str()) == 0 &&
        IsMttVddAdapter(device.DeviceString, device.DeviceID)) {
      return true;
    }
  }
  return false;
}

bool IsMttVddDriverInstalled() {
  std::vector<DEVINST> nodes;
  return FindMttVddDevNodes(&nodes);
}

int CountConnectedMttVddTargets() {
  std::vector<DISPLAYCONFIG_PATH_INFO> paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes;
  if (!ReadDisplayConfigLocal(QDC_ALL_PATHS, paths, modes)) return -1;
  int count = 0;
  for (const auto& path : paths) {
    if (path.targetInfo.targetAvailable &&
        IsMttVddDisplayTarget(path.targetInfo)) {
      ++count;
    }
  }
  return count;
}

MttVddStatus QueryMttVddStatus() {
  MttVddStatus status;
  const MttVddPackage package = LocateMttVddPackage();
  status.package_available = package.Available();
  if (!package.directory.empty()) {
    status.package_directory = package.directory.string();
  }
  status.driver_installed = IsMttVddDriverInstalled();
  const int targets = CountConnectedMttVddTargets();
  status.connected_targets = targets < 0 ? 0 : targets;
  return status;
}

std::vector<VirtualDisplayModeWithHz> EnumerateDisplayModesWithHz(
    const std::wstring& device) {
  std::vector<VirtualDisplayModeWithHz> modes;
  for (DWORD idx = 0;; ++idx) {
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (!EnumDisplaySettingsExW(device.c_str(), idx, &dm, 0)) break;
    if (dm.dmBitsPerPel != 32 || dm.dmDisplayFrequency <= 1) continue;
    VirtualDisplayModeWithHz item{static_cast<int>(dm.dmPelsWidth),
                                  static_cast<int>(dm.dmPelsHeight),
                                  static_cast<int>(dm.dmDisplayFrequency)};
    if (std::find(modes.begin(), modes.end(), item) == modes.end()) {
      modes.push_back(item);
    }
  }
  return modes;
}

DWORD InstallMttVddDriver(const MttVddPackage& package, std::string* error,
                          bool keep_disabled) {
  if (!package.Available()) {
    SetError(error, "mttvdd_package_missing");
    return ERROR_FILE_NOT_FOUND;
  }
  // Prepare default config dir before driver activation so MttVDD finds XML on boot.
  std::string cfg_error;
  const auto cfg_dir = EnsureVddConfigDirectory(&cfg_error);
  if (!cfg_dir.empty()) {
    const auto settings = cfg_dir / L"vdd_settings.xml";
    std::error_code ec;
    if (!std::filesystem::exists(settings, ec)) {
      std::string write_err;
      WriteVddSettingsWithBackup(cfg_dir, 2560, 1440, 144, &write_err);
    }
  }

  std::vector<DEVINST> existing;
  const bool had_device = FindMttVddDevNodes(&existing);
  bool created_by_us = false;
  HDEVINFO device_info = INVALID_HANDLE_VALUE;
  SP_DEVINFO_DATA dev_data{sizeof(dev_data)};

  if (!had_device) {
    device_info = SetupDiCreateDeviceInfoList(&GUID_DEVCLASS_DISPLAY, nullptr);
    if (device_info == INVALID_HANDLE_VALUE) {
      const DWORD err = GetLastError();
      SetError(error, "mttvdd_create_devinfo_list_failed:" + std::to_string(err));
      return err;
    }
    if (!SetupDiCreateDeviceInfoW(device_info, L"MttVDD",
                                  &GUID_DEVCLASS_DISPLAY,
                                  L"Virtual Display Driver", nullptr,
                                  DICD_GENERATE_ID, &dev_data)) {
      const DWORD err = GetLastError();
      SetupDiDestroyDeviceInfoList(device_info);
      SetError(error, "mttvdd_create_devinfo_failed:" + std::to_string(err));
      return err;
    }
    constexpr wchar_t kHwIds[] = L"Root\\MttVDD\0MttVDD\0";
    if (!SetupDiSetDeviceRegistryPropertyW(
            device_info, &dev_data, SPDRP_HARDWAREID,
            reinterpret_cast<const BYTE*>(kHwIds), sizeof(kHwIds)) ||
        !SetupDiCallClassInstaller(DIF_REGISTERDEVICE, device_info,
                                    &dev_data)) {
      const DWORD err = GetLastError();
      SetupDiDestroyDeviceInfoList(device_info);
      SetError(error, "mttvdd_register_device_failed:" + std::to_string(err));
      return err;
    }
    created_by_us = true;
    MarkMttVddInstalledByCrossDesk();
  }

  BOOL reboot_required = FALSE;
  if (!UpdateDriverForPlugAndPlayDevicesW(
          nullptr, kMttVddHardwareId, package.inf_path.c_str(),
          INSTALLFLAG_FORCE, &reboot_required)) {
    const DWORD err = GetLastError();
    if (created_by_us && device_info != INVALID_HANDLE_VALUE) {
      SetupDiCallClassInstaller(DIF_REMOVE, device_info, &dev_data);
    }
    if (device_info != INVALID_HANDLE_VALUE) {
      SetupDiDestroyDeviceInfoList(device_info);
    }
    SetError(error, "mttvdd_update_driver_failed:" + std::to_string(err));
    return err;
  }

  if (device_info != INVALID_HANDLE_VALUE) {
    SetupDiDestroyDeviceInfoList(device_info);
  }

  if (keep_disabled) {
    std::vector<DEVINST> nodes;
    if (FindMttVddDevNodes(&nodes)) {
      for (DEVINST inst : nodes) {
        if (!had_device || created_by_us) {
          CM_Disable_DevNode(inst, 0);
        }
      }
    }
  }
  LOG_INFO("mttvdd: driver ready (reboot_required={})",
           reboot_required != FALSE);
  return reboot_required ? ERROR_SUCCESS_REBOOT_REQUIRED : ERROR_SUCCESS;
}

bool UninstallMttVddDriverIfOwned(std::string* error) {
  if (!WasMttVddInstalledByCrossDesk()) return true;
  HDEVINFO set = SetupDiGetClassDevsW(&GUID_DEVCLASS_DISPLAY, nullptr, nullptr, 0);
  if (set == INVALID_HANDLE_VALUE) {
    SetError(error, "mttvdd_enum_failed");
    return false;
  }
  SP_DEVINFO_DATA data{sizeof(data)};
  bool ok = true;
  for (DWORD idx = 0; SetupDiEnumDeviceInfo(set, idx, &data); ++idx) {
    if (!DeviceHasMttVddHardwareId(set, &data)) continue;
    CM_Disable_DevNode(data.DevInst, 0);
    if (!SetupDiCallClassInstaller(DIF_REMOVE, set, &data)) {
      const DWORD err = GetLastError();
      SetError(error, "mttvdd_remove_failed:" + std::to_string(err));
      ok = false;
    }
  }
  SetupDiDestroyDeviceInfoList(set);
  if (ok) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kMttVddInstallMarkerKey, 0,
                      KEY_SET_VALUE | KEY_WOW64_64KEY, &key) == ERROR_SUCCESS) {
      RegDeleteValueW(key, kMttVddInstallMarkerValue);
      RegCloseKey(key);
    }
  }
  return ok;
}

bool ProvisionMttVddDisplay(int width, int height, int refresh_rate,
                            bool* enabled_by_us, std::string* error) {
  if (enabled_by_us) *enabled_by_us = false;
  const MttVddPackage package = LocateMttVddPackage();
  if (!package.Available()) {
    SetError(error, "mttvdd_package_missing");
    return false;
  }
  const DWORD install_res =
      InstallMttVddDriver(package, error, /*keep_disabled=*/true);
  if (install_res != ERROR_SUCCESS &&
      install_res != ERROR_SUCCESS_REBOOT_REQUIRED) {
    return false;
  }

  const std::filesystem::path cfg_dir = EnsureVddConfigDirectory(error);
  if (cfg_dir.empty()) return false;
  if (!WriteVddSettingsWithBackup(cfg_dir, width, height, refresh_rate, error)) {
    return false;
  }

  std::vector<DEVINST> nodes;
  if (!FindMttVddDevNodes(&nodes)) {
    SetError(error, "mttvdd_devnode_missing");
    return false;
  }

  const bool already_has_mode =
      MttVddAlreadySupportsMode(width, height, refresh_rate);
  for (DEVINST inst : nodes) {
    if (!IsDevNodeEnabled(inst)) {
      const CONFIGRET cr = CM_Enable_DevNode(inst, 0);
      if (cr != CR_SUCCESS) {
        SetError(error, "mttvdd_enable_failed:" + std::to_string(cr));
        return false;
      }
      if (enabled_by_us) *enabled_by_us = true;
    } else if (!already_has_mode) {
      // MttVDD reads vdd_settings.xml during device startup. Cycle the device node
      // cleanly so custom resolutions or refresh rates take effect immediately.
      CM_Disable_DevNode(inst, 0);
      Sleep(350);
      const CONFIGRET cr = CM_Enable_DevNode(inst, 0);
      if (cr != CR_SUCCESS) {
        SetError(error, "mttvdd_reenable_failed:" + std::to_string(cr));
        return false;
      }
    }
  }

  if (!WaitUntilCondition(10000, [] { return CountConnectedMttVddTargets() > 0; })) {
    SetError(error, "mttvdd_monitor_not_attached");
    return false;
  }
  return true;
}

bool ReleaseMttVddDisplay(bool disable_device, std::string* error) {
  std::string ignored_err;
  wchar_t buffer[MAX_PATH] = {0};
  DWORD size = sizeof(buffer);
  if (RegGetValueW(HKEY_LOCAL_MACHINE, kMttVddSettingsRegKey, L"VDDPATH",
                   RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, buffer,
                   &size) == ERROR_SUCCESS &&
      buffer[0] != L'\0') {
    RestoreVddSettingsBackup(std::filesystem::path(buffer));
  }
  if (!disable_device) return true;

  std::vector<DEVINST> nodes;
  if (!FindMttVddDevNodes(&nodes)) return true;
  for (DEVINST inst : nodes) {
    const CONFIGRET cr = CM_Disable_DevNode(inst, 0);
    if (cr != CR_SUCCESS) {
      SetError(error, "mttvdd_disable_failed:" + std::to_string(cr));
      return false;
    }
  }
  WaitUntilCondition(5000, [] { return CountConnectedMttVddTargets() == 0; });
  return true;
}

#endif  // _WIN32

}  // namespace crossdesk
