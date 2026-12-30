/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-24
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _VDD_DISPLAY_H_
#define _VDD_DISPLAY_H_

#include <Windows.h>

#include <swdevice.h>

#include <array>
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "virtual_display_policy.h"

namespace crossdesk {

inline constexpr wchar_t kVddModeMutex[] = L"Global\\CrossDesk.VddMode";

DWORD InstallVddDriver(std::string* error, bool silent = false);
DWORD UninstallVddDriver(std::string* error);
void RetireLegacyDisplayAfterVddAttach();

bool HasVddPackage();
bool IsVddDriverStaged();
// The Windows 10 workaround requires both the selected INF and the shared UMDF image.
bool VddBindingMatches(std::wstring instance);

// Two controller hints plus the size used before a local replacement.
using VddViewportModes = std::array<VirtualDisplayMode, 3>;

struct VirtualDisplaySettings {
  VirtualDisplayMode mode;
  int scale_percent = 0;  // Unknown on older records or unsupported desktops.
  VddViewportModes viewport_modes{};
  VddViewportModes recent_modes{};  // Session-local, never persisted.
  // A separate, replaceable IDD while Privacy retains the isolated desktop.
  bool viewport_output = false;
  bool extended_output = false;
  // Automatic matching may use an existing driver and broker, but must
  // never wait for interactive driver installation or elevation.
  bool allow_setup = true;
};

// Remember the physical display's pixel mode and scale for GUI/SYSTEM startup.
// Phantom targets and our own fallback monitor must not overwrite that mode.
VirtualDisplaySettings ResolveVirtualDisplaySettings(bool remember_attached = true);
// A real active monitor's current mode, or {0, 0} for headless/RDP desktops.
// This probe does not update the remembered mode or change display settings.
VirtualDisplayMode QueryAttachedPhysicalDisplayMode(
    std::wstring* device_name = nullptr, int* scale_percent = nullptr);
// After a headless/virtual-display handoff, recover each real screen's native
// preferred pixel mode. Keep rotation and layout; never persist fallback modes.
// Returns false while topology/EDID is settling, so the owner can retry.
bool RestoreAttachedPhysicalDisplayModes(std::string* error = nullptr);

// CCD can enumerate connected targets that Windows has left off the desktop.
bool ReadWindowsDisplayConfig(UINT32 flags, std::vector<DISPLAYCONFIG_PATH_INFO>& paths,
                              std::vector<DISPLAYCONFIG_MODE_INFO>& modes);
std::wstring DisplayAdapterInstanceId(const DISPLAYCONFIG_PATH_TARGET_INFO& target);

// GDI device name of an attached VDD output, or empty while settling.
std::wstring FindVddDisplayDeviceName(bool for_privacy = false);
std::wstring FindExtendedVddDeviceName();
std::wstring VddInstance(const DISPLAYCONFIG_PATH_TARGET_INFO& target);
// A logical key survives DISPLAYn churn. Adapter LUID identifies one lifetime.
std::string ManagedVddKey(const std::wstring& device, LUID* adapter = nullptr);
bool IsVddDisplayDevice(const std::wstring& device_name);
bool IsVddDisplayTarget(const DISPLAYCONFIG_PATH_TARGET_INFO& target);
bool ChooseVddDisplayMode(const std::wstring& device, VirtualDisplayMode requested,
                          VirtualDisplayMode* chosen);
// The capture manager publishes the highest active controller demand.
// The privacy guard receives the initial rate when its process starts.
void SetVddTargetFrameRate(int fps);
int VddTargetFrameRate();
// Serialize automatic refresh changes with remote resolution changes.
inline std::mutex windows_display_mode_mutex;
bool SyncVddRefreshRate(bool for_privacy, std::string* error);

// Only resize an independent CrossDesk VDD source, never a shared clone.
// Never persists the virtual resolution in Windows display configuration.
bool ApplyVddDisplayMode(VirtualDisplayMode requested, std::string* error);
bool ResizeFollowDisplay(VirtualDisplayMode requested);

// Only offer independent outputs whose per-source steps agree with the
// effective DPI. A custom desktop-wide setting cannot be changed this way.
std::vector<int> WindowsDisplayScaleOptions(const std::wstring& device, int current);
bool SetWindowsDisplayScale(const std::wstring& device, int current, int percent);

// Windows remembers scaling per output. Only override a single managed
// target and restore its scale before releasing the device.
class VddScaleOverride {
 public:
  void Apply(int percent, const DISPLAYCONFIG_PATH_TARGET_INFO* expected = nullptr);
  bool Change(const std::wstring& device, int current, int percent);
  void Restore();

 private:
  DISPLAYCONFIG_PATH_TARGET_INFO target_{};
  int previous_ = 0;
  int applied_ = 0;
};

// A software device lives as long as its creator's handle. Borrowed
// displays never have a handle here, even with the same hardware ID.
class VddDisplay {
 public:
  VddDisplay() = default;
  ~VddDisplay();
  VddDisplay(const VddDisplay&) = delete;
  VddDisplay& operator=(const VddDisplay&) = delete;

  bool Acquire(const VirtualDisplaySettings& settings, bool for_privacy, std::string* error,
               const std::atomic<bool>& cancelled);
  // Only the device owner creates PnP nodes. The requesting desktop checks
  // the actual target before the temporary mode table can be removed.
  bool Create(const VirtualDisplaySettings& settings, bool for_privacy, std::string* error,
              const std::function<bool(const std::wstring&)>& arrived);
  bool Release(std::string* error);
  bool owned() const { return device_ != nullptr || !instance_.empty(); }

 private:
  bool AcquireRemote(const VirtualDisplaySettings& settings, bool for_privacy, std::string* error,
                     const std::atomic<bool>& cancelled);
  bool WaitForTarget(bool for_privacy, const std::atomic<bool>& cancelled, std::string* error);
  HANDLE lease_ = INVALID_HANDLE_VALUE;
  HSWDEVICE device_ = nullptr;
  std::wstring instance_;
};

// With a client PID this serves one explicitly elevated portable request.
// The Windows service instead serves local requests until its stop event.
enum class VddRole { headless, privacy, viewport, extended };
void RunVddBroker(HANDLE stop_event, VddRole role, DWORD client_pid = 0);

}  // namespace crossdesk

#endif
