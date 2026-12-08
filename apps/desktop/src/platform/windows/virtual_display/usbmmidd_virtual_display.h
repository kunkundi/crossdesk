/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-20
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef CROSSDESK_USBMMIDD_VIRTUAL_DISPLAY_H_
#define CROSSDESK_USBMMIDD_VIRTUAL_DISPLAY_H_

#include <Windows.h>

#include <filesystem>
#include <string>
#include <vector>

#include "usbmmidd_policy.h"

namespace crossdesk {

// Plug/unplug talks to the driver through Amyuni's installer and needs
// administrator rights inside the interactive session. An elevated GUI or
// SYSTEM host provisions locally with its own token.

struct UsbmmiddPackage {
  std::filesystem::path directory;
  std::filesystem::path installer;
  std::filesystem::path inf;  // empty when only the installer is present
  bool Available() const { return !installer.empty(); }
};

// Looks next to the running executable (usbmmidd_v2\, usbmmidd\,
// drivers\usbmmidd_v2\). Both the GUI and the helper live in the same folder.
UsbmmiddPackage LocateUsbmmiddPackage();

struct UsbmmiddStatus {
  bool package_available = false;
  bool driver_installed = false;
  int plugged_monitors = 0;
  std::string package_directory;
};
UsbmmiddStatus QueryUsbmmiddStatus();

// Remember an attached display's current pixel mode for GUI/SYSTEM startup.
// Phantom targets and our own fallback monitor must not overwrite that mode.
VirtualDisplayMode ResolveVirtualDisplayMode(bool remember_attached = true);
// A real active monitor's current mode, or {0, 0} for headless/RDP desktops.
// This probe does not update the remembered mode or change display settings.
VirtualDisplayMode QueryAttachedPhysicalDisplayMode(
    std::wstring* device_name = nullptr);
// After a headless/virtual-display handoff, recover each real screen's native
// preferred pixel mode. Keep rotation and layout; never persist fallback modes.
// Returns false while topology/EDID is settling, so the owner can retry.
bool RestoreAttachedPhysicalDisplayModes(std::string* error = nullptr);

// CCD can enumerate connected targets that Windows has left off the desktop.
bool ReadWindowsDisplayConfig(UINT32 flags, std::vector<DISPLAYCONFIG_PATH_INFO>& paths,
                              std::vector<DISPLAYCONFIG_MODE_INFO>& modes);

// GDI adapters attached to the desktop.
int CountUsbmmiddMonitors();
// GDI device name of an attached usbmmidd output, or empty while settling.
std::wstring FindUsbmmiddDisplayDeviceName();
bool IsUsbmmiddDisplayDevice(const std::wstring& device_name);
bool IsUsbmmiddDisplayTarget(const DISPLAYCONFIG_PATH_TARGET_INFO& target);
// Root-enumerated device node present, plugged or not.
bool IsUsbmmiddDriverInstalled();

// Each step is idempotent so a retry after a partial failure converges.
DWORD InstallUsbmmiddDriver(const UsbmmiddPackage& package, std::string* error);
bool PlugUsbmmiddMonitor(const UsbmmiddPackage& package, DWORD timeout_ms,
                         std::string* error);
bool UnplugUsbmmiddMonitor(const UsbmmiddPackage& package, DWORD timeout_ms,
                           std::string* error);
bool ChooseUsbmmiddDisplayMode(const std::wstring& device,
                              VirtualDisplayMode requested, VirtualDisplayMode* chosen);
// Applies a temporary mode to usbmmidd only while no physical screen is active.
// Never persists the virtual resolution in Windows display configuration.
bool ApplyUsbmmiddDisplayMode(VirtualDisplayMode requested, std::string* error);

// Capture waits for a desktop source and applies |mode|. Privacy only needs
// a connected target; the guard activates it and applies the mode itself.
// |plugged| receives how many monitors this call plugged (0 when an existing
// usbmmidd monitor was reused) so the caller can release exactly those.
bool ProvisionUsbmmiddDisplay(VirtualDisplayMode mode, int* plugged,
                              std::string* error, bool for_privacy = false);
// Unplugs up to |count| usbmmidd monitors, including connected inactive ones. A
// monitor plugged by the user or another program is left alone.
bool ReleaseUsbmmiddDisplays(int count, std::string* error);

}  // namespace crossdesk

#endif  // CROSSDESK_USBMMIDD_VIRTUAL_DISPLAY_H_
