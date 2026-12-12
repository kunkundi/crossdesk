/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-11
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef CROSSDESK_MTTVDD_VIRTUAL_DISPLAY_H_
#define CROSSDESK_MTTVDD_VIRTUAL_DISPLAY_H_

#ifdef _WIN32
#include <Windows.h>
#endif

#include <filesystem>
#include <string>
#include <vector>

#include "usbmmidd_policy.h"

namespace crossdesk {

struct VirtualDisplayModeWithHz {
  int width = 0;
  int height = 0;
  int refresh_rate = 60;

  bool operator==(const VirtualDisplayModeWithHz& other) const {
    return width == other.width && height == other.height &&
           refresh_rate == other.refresh_rate;
  }
};

// Generates a minimal vdd_settings.xml containing standard presets plus the
// requested custom resolution and refresh rate (24..240 Hz).
std::string GenerateMttVddSettingsXml(int width, int height, int refresh_rate);

// Chooses the closest mode matching requested resolution and refresh rate.
// Prefers exact resolution + exact Hz, then exact resolution + highest Hz <=
// req_hz, then closest Hz, and finally falls back to ChooseVirtualDisplayMode.
bool ChooseDisplayModeWithRefreshRate(
    const std::vector<VirtualDisplayModeWithHz>& modes, int req_w, int req_h,
    int req_hz, VirtualDisplayModeWithHz* chosen);

#ifdef _WIN32

inline constexpr wchar_t kMttVddHardwareId[] = L"Root\\MttVDD";
inline constexpr wchar_t kMttVddShortHardwareId[] = L"MttVDD";
inline constexpr wchar_t kMttVddInstallMarkerKey[] = L"SOFTWARE\\CrossDesk";
inline constexpr wchar_t kMttVddInstallMarkerValue[] =
    L"SuperScreenDriverInstalled";
inline constexpr wchar_t kMttVddSettingsRegKey[] =
    L"SOFTWARE\\MikeTheTech\\VirtualDisplayDriver";

struct MttVddPackage {
  std::filesystem::path directory;
  std::filesystem::path inf_path;
  std::filesystem::path cat_path;
  std::filesystem::path dll_path;

  bool Available() const {
    return !inf_path.empty() && !cat_path.empty() && !dll_path.empty();
  }
};

struct MttVddStatus {
  bool package_available = false;
  bool driver_installed = false;
  int connected_targets = 0;
  std::string package_directory;
};

MttVddPackage LocateMttVddPackage();
MttVddStatus QueryMttVddStatus();

bool IsMttVddAdapter(const std::wstring& device_string,
                     const std::wstring& device_id);
bool IsMttVddDisplayTarget(const DISPLAYCONFIG_PATH_TARGET_INFO& target);
bool IsMttVddDisplayDevice(const std::wstring& device_name);
bool IsMttVddDriverInstalled();
int CountConnectedMttVddTargets();
std::vector<VirtualDisplayModeWithHz> EnumerateDisplayModesWithHz(
    const std::wstring& device);

// Installs the signed MttVDD driver package if not already registered.
// When |keep_disabled| is true, newly created devices start disabled until
// Super Screen is activated so no spare virtual display lingers on desktop.
DWORD InstallMttVddDriver(const MttVddPackage& package, std::string* error,
                          bool keep_disabled = true);

// Unregisters the MttVDD device node only when CrossDesk installed it.
bool UninstallMttVddDriverIfOwned(std::string* error);

// Ensures MttVDD is configured with the requested WxH@Hz and enabled, waiting
// up to 10s for its connected CCD display target to appear.
bool ProvisionMttVddDisplay(int width, int height, int refresh_rate,
                            bool* enabled_by_us, std::string* error);

// Restores any backed-up user vdd_settings.xml and disables the MttVDD device
// if |disable_device| is true.
bool ReleaseMttVddDisplay(bool disable_device, std::string* error);

#endif  // _WIN32

}  // namespace crossdesk

#endif  // CROSSDESK_MTTVDD_VIRTUAL_DISPLAY_H_
