/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-03
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "privacy_display_off.h"

#include <algorithm>
#include <charconv>
#include <cstring>
#include <thread>
#include <utility>
#include <vector>

#include "../virtual_display/usbmmidd_virtual_display.h"
#include "../virtual_display/virtual_display_provisioner.h"
#include "../windows_thread_dpi.h"
#include "privacy_cursor_process.h"
#include "rd_log.h"

namespace crossdesk {
namespace {
constexpr wchar_t kIsolationEvent[] = L"Local\\CrossDesk.PrivacyIsolatedOutput";
constexpr wchar_t kRestoreAllowed[] = L"Local\\CrossDesk.PrivacyRestoreAllowed";
constexpr wchar_t kRenewRestoreHold[] = L"Local\\CrossDesk.PrivacyRenewRestoreHold";
constexpr UINT32 kSuppliedPaths = SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_VIRTUAL_MODE_AWARE;

bool SameTarget(const DISPLAYCONFIG_PATH_TARGET_INFO& a, const DISPLAYCONFIG_PATH_TARGET_INFO& b) {
  return a.id == b.id && a.adapterId.LowPart == b.adapterId.LowPart &&
         a.adapterId.HighPart == b.adapterId.HighPart;
}

bool SameRegion(const RECTL& a, const RECTL& b) {
  return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

struct Layout {
  std::vector<DISPLAYCONFIG_PATH_INFO> paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes;

  const DISPLAYCONFIG_MODE_INFO* Mode(UINT32 index, DISPLAYCONFIG_MODE_INFO_TYPE type) const {
    return index < modes.size() && modes[index].infoType == type ? &modes[index] : nullptr;
  }

  const DISPLAYCONFIG_MODE_INFO* SourceMode(const DISPLAYCONFIG_PATH_INFO& path) const {
    const UINT32 index = path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE
        ? path.sourceInfo.sourceModeInfoIdx : path.sourceInfo.modeInfoIdx;
    return Mode(index, DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE);
  }

  const DISPLAYCONFIG_MODE_INFO* TargetMode(const DISPLAYCONFIG_PATH_INFO& path) const {
    const UINT32 index = path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE
        ? path.targetInfo.targetModeInfoIdx : path.targetInfo.modeInfoIdx;
    return Mode(index, DISPLAYCONFIG_MODE_INFO_TYPE_TARGET);
  }

  const DISPLAYCONFIG_DESKTOP_IMAGE_INFO* DesktopImage(const DISPLAYCONFIG_PATH_INFO& path) const {
    if (!(path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE)) return nullptr;
    const auto* mode = Mode(path.targetInfo.desktopModeInfoIdx, DISPLAYCONFIG_MODE_INFO_TYPE_DESKTOP_IMAGE);
    return mode ? &mode->desktopImageInfo : nullptr;
  }

  bool Read(UINT32 flags = QDC_ONLY_ACTIVE_PATHS) {
    // Compatibility paths can present a cloned IDD as an output of the physical GPU.
    return ReadWindowsDisplayConfig(flags | QDC_VIRTUAL_MODE_AWARE, paths, modes) && !paths.empty();
  }

  const DISPLAYCONFIG_PATH_INFO* ConnectedPathTo(const DISPLAYCONFIG_PATH_TARGET_INFO& target) const {
    const auto it = std::find_if(paths.begin(), paths.end(), [&](const auto& path) {
      return path.targetInfo.targetAvailable && SameTarget(path.targetInfo, target);
    });
    return it == paths.end() ? nullptr : &*it;
  }

  bool Isolated(const DISPLAYCONFIG_PATH_TARGET_INFO& target) const {
    return paths.size() == 1 && ConnectedPathTo(target);
  }

  const DISPLAYCONFIG_PATH_INFO* UsbmmiddPath(const Layout* previous = nullptr) const {
    const auto it = std::find_if(paths.begin(), paths.end(), [&](const auto& path) {
      return path.targetInfo.targetAvailable && (!previous || !previous->ConnectedPathTo(path.targetInfo)) &&
             IsUsbmmiddDisplayTarget(path.targetInfo);
    });
    return it == paths.end() ? nullptr : &*it;
  }

  // CCD may reorder paths and mode tables. Compare the desktop and output
  // geometry for each connector, independently of those temporary indices.
  bool Matches(const Layout& actual) const {
    if (paths.size() != actual.paths.size()) return false;
    for (const auto& path : paths) {
      const auto* found = actual.ConnectedPathTo(path.targetInfo);
      if (!found || path.targetInfo.rotation != found->targetInfo.rotation ||
          path.targetInfo.scaling != found->targetInfo.scaling) return false;

      const auto* source = SourceMode(path);
      const auto* current = actual.SourceMode(*found);
      if (!source || !current || source->sourceMode.width != current->sourceMode.width ||
          source->sourceMode.height != current->sourceMode.height ||
          source->sourceMode.position.x != current->sourceMode.position.x ||
          source->sourceMode.position.y != current->sourceMode.position.y) return false;

      const auto* target = TargetMode(path);
      const auto* output = actual.TargetMode(*found);
      if (!target || !output) return false;
      const auto& size = target->targetMode.targetVideoSignalInfo.activeSize;
      const auto& applied = output->targetMode.targetVideoSignalInfo.activeSize;
      if (size.cx != applied.cx || size.cy != applied.cy) return false;

      const auto* image = DesktopImage(path);
      const auto* displayed = actual.DesktopImage(*found);
      if (!image && !displayed) continue;
      if (!image || !displayed || image->PathSourceSize.x != displayed->PathSourceSize.x ||
          image->PathSourceSize.y != displayed->PathSourceSize.y ||
          !SameRegion(image->DesktopImageRegion, displayed->DesktopImageRegion) ||
          !SameRegion(image->DesktopImageClip, displayed->DesktopImageClip)) return false;
    }
    return true;
  }

  LONG Set(UINT32 options) {
    return SetDisplayConfig(static_cast<UINT32>(paths.size()), paths.data(),
                            static_cast<UINT32>(modes.size()), modes.data(),
                            kSuppliedPaths | options);
  }

  bool Apply() {
    // On a different input desktop Windows can deny the write even after
    // unplugging the IDD has already restored the original paths.
    const LONG result = Set(SDC_APPLY | SDC_ALLOW_CHANGES);
    if (result != ERROR_SUCCESS && result != ERROR_ACCESS_DENIED) return false;
    Layout actual;
    return actual.Read() && Matches(actual);
  }
};

LONG ApplySinglePath(DISPLAYCONFIG_PATH_INFO path, DISPLAYCONFIG_MODE_INFO* source, UINT32 options) {
  path.flags |= DISPLAYCONFIG_PATH_ACTIVE;
  if (path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE) {
    // With no supplied source Windows needs a valid group even for one path.
    path.sourceInfo.cloneGroupId = source ? DISPLAYCONFIG_PATH_CLONE_GROUP_INVALID : 0;
    path.sourceInfo.sourceModeInfoIdx = source ? 0 : DISPLAYCONFIG_PATH_SOURCE_MODE_IDX_INVALID;
    path.targetInfo.desktopModeInfoIdx = DISPLAYCONFIG_PATH_DESKTOP_IMAGE_IDX_INVALID;
    path.targetInfo.targetModeInfoIdx = DISPLAYCONFIG_PATH_TARGET_MODE_IDX_INVALID;
  } else {
    path.sourceInfo.modeInfoIdx = source ? 0 : DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
    path.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
  }
  return SetDisplayConfig(1, &path, source ? 1 : 0, source, kSuppliedPaths | SDC_APPLY | options);
}

// CCD can validate and apply a source mode even before a connected output
// has a GDI device on the desktop. Try each possible source for this target.
bool IsolateAtExactMode(const Layout& layout, const DISPLAYCONFIG_PATH_TARGET_INFO& target,
                        VirtualDisplayMode size, HANDLE (&watched)[2]) {
  for (const auto& path : layout.paths) {
    if (!path.targetInfo.targetAvailable || !SameTarget(path.targetInfo, target)) continue;
    if (WaitForMultipleObjects(2, watched, FALSE, 0) != WAIT_TIMEOUT) return false;
    DISPLAYCONFIG_MODE_INFO mode{};
    mode.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
    mode.id = path.sourceInfo.id;
    mode.adapterId = path.sourceInfo.adapterId;
    mode.sourceMode.width = size.width;
    mode.sourceMode.height = size.height;
    mode.sourceMode.pixelFormat = DISPLAYCONFIG_PIXELFORMAT_32BPP;
    if (ApplySinglePath(path, &mode, 0) == ERROR_SUCCESS) return true;
  }
  return false;
}

// DXGI restores the database layout on leaving exclusive fullscreen, even
// at the same resolution. This entry belongs to the monitors connected
// *after* plugging the IDD and can differ from the user's live desktop.
struct FullscreenLayout {
  Layout previous;
  DISPLAYCONFIG_PATH_TARGET_INFO target{};
  UsbmmiddScaleOverride scale;

  bool Isolate(Layout& active) {
    target = active.paths.front().targetInfo;
    Layout database;
    if (!database.Read(QDC_DATABASE_CURRENT)) return false;
    if (database.Isolated(target)) return true;

    // Never overwrite a layout we cannot reapply to these connectors.
    LONG result = database.Set(SDC_VALIDATE);
    if (result != ERROR_SUCCESS) {
      LOG_ERROR("Privacy display: cannot validate saved layout, error={}", result);
      return false;
    }
    result = active.Set(SDC_APPLY | SDC_SAVE_TO_DATABASE);
    if (result != ERROR_SUCCESS) {
      LOG_ERROR("Privacy display: cannot save isolated layout, error={}", result);
      return false;
    }
    previous = std::move(database);
    Layout saved, actual;
    return saved.Read(QDC_DATABASE_CURRENT) && saved.Isolated(target) &&
           actual.Read() && active.Matches(actual);
  }

  void Restore() {
    scale.Restore();
    if (previous.paths.empty()) return;
    Layout current;
    for (int attempt = 0; attempt < 10; ++attempt) {
      if (attempt) Sleep(100);
      if (!current.Read(QDC_DATABASE_CURRENT)) continue;
      if (previous.Matches(current)) return;
      // A hotplug or an explicit settings change can select a different
      // database entry. Only undo our own single-output override.
      if (!current.Isolated(target)) break;
      if (previous.Set(SDC_APPLY | SDC_SAVE_TO_DATABASE) == ERROR_SUCCESS &&
          current.Read(QDC_DATABASE_CURRENT) && previous.Matches(current)) return;
    }
    LOG_WARN("Privacy display: could not verify restoration of the saved display layout");
  }
};

DWORD HoldIsolatedDisplay(const DISPLAYCONFIG_PATH_TARGET_INFO& target, VirtualDisplaySettings settings,
                          HANDLE (&watched)[2], HANDLE state, HANDLE ready, FullscreenLayout& fullscreen) {
  const auto expected = settings.mode;
  Layout active;
  if (!active.Read() || !active.Isolated(target)) return ERROR_INVALID_STATE;
  const auto* applied = active.SourceMode(active.paths.front());
  if (!applied || applied->sourceMode.width != static_cast<UINT32>(expected.width) ||
      applied->sourceMode.height != static_cast<UINT32>(expected.height)) {
    LOG_ERROR("Privacy display did not apply the requested {}x{} source mode",
              expected.width, expected.height);
    return ERROR_BAD_CONFIGURATION;
  }

  if (WaitForMultipleObjects(2, watched, FALSE, 0) != WAIT_TIMEOUT) return ERROR_CANCELLED;
  if (!fullscreen.Isolate(active)) {
    LOG_ERROR("Privacy display: could not isolate the fullscreen restore layout");
    return ERROR_INVALID_STATE;
  }
  fullscreen.scale.Apply(settings.scale_percent, &target);
  LOG_INFO("Privacy display: isolated target {} at {}x{}", target.id, expected.width, expected.height);
  if (!SetEvent(state) || !SetEvent(ready)) return GetLastError();
  while (WaitForMultipleObjects(2, watched, FALSE, 100) == WAIT_TIMEOUT) {
    if (!active.Read() || !active.Isolated(target)) return ERROR_INVALID_STATE;
  }
  return ERROR_SUCCESS;
}

bool Covers(const RECT& outer, const RECT& inner) {
  return outer.left <= inner.left && outer.top <= inner.top &&
         outer.right >= inner.right && outer.bottom >= inner.bottom;
}

// Explorer can publish the reserved taskbar area after an app has already
// maximized against the full monitor. Preserve the app's own frame margins.
struct MaximizedWindow {
  HWND hwnd;
  DWORD thread, process;
  LONG frame_style;
  UINT dpi;
  RECT bounds;
  MONITORINFOEXW monitor;
  bool work_area_seen = false;

  bool Read(HWND window) {
    if (!IsWindowVisible(window) || !IsZoomed(window)) return false;
    hwnd = window;
    thread = GetWindowThreadProcessId(hwnd, &process);
    frame_style = GetWindowLongW(hwnd, GWL_STYLE) & (WS_OVERLAPPEDWINDOW | WS_POPUP);
    dpi = PrivacyWindowDpi(hwnd);
    monitor.cbSize = sizeof(monitor);
    return thread && (frame_style & WS_THICKFRAME) && !(frame_style & WS_POPUP) &&
           GetWindowRect(hwnd, &bounds) &&
           GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONULL), &monitor);
  }

  static BOOL CALLBACK Save(HWND hwnd, LPARAM context) {
    MaximizedWindow window{};
    if (window.Read(hwnd) && Covers(window.bounds, window.monitor.rcWork) &&
        !Covers(window.bounds, window.monitor.rcMonitor))
      reinterpret_cast<std::vector<MaximizedWindow>*>(context)->push_back(window);
    return TRUE;
  }

  // Recheck on the original monitor after its work area and DPI settle.
  // Leave restored, minimized, moved and fullscreen windows alone.
  bool RestoreIfReady() {
    MaximizedWindow current{};
    if (!current.Read(hwnd) || current.thread != thread || current.process != process ||
        current.frame_style != frame_style) return true;
    const bool matched = current.dpi == dpi &&
        lstrcmpiW(current.monitor.szDevice, monitor.szDevice) == 0 &&
        EqualRect(&current.monitor.rcMonitor, &monitor.rcMonitor) &&
        EqualRect(&current.monitor.rcWork, &monitor.rcWork);
    const bool ready = matched && work_area_seen;
    work_area_seen = matched;
    if (!ready) return false;
    if (!Covers(current.bounds, monitor.rcMonitor) ||
        EqualRect(&current.bounds, &monitor.rcMonitor)) return true;
    if (SetWindowPos(hwnd, nullptr, bounds.left, bounds.top,
                     bounds.right - bounds.left, bounds.bottom - bounds.top,
                     SWP_ASYNCWINDOWPOS | SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER)) {
      LOG_INFO("Privacy display: restoring maximized window to work area, pid={}", process);
    } else {
      LOG_WARN("Privacy display: window resize failed, pid={}, error={}", process, GetLastError());
    }
    return true;
  }
};

struct Handle {
  HANDLE value = nullptr;
  void Close() { if (value) CloseHandle(std::exchange(value, nullptr)); }
  ~Handle() { Close(); }
};
HANDLE ParseHandle(const char* arg) {
  uintptr_t value = 0;
  const char* end = arg + strlen(arg);
  const auto parsed = std::from_chars(arg, end, value);
  return parsed.ec == std::errc{} && parsed.ptr == end ? reinterpret_cast<HANDLE>(value) : nullptr;
}

// Keep the borrowed connector plugged. Its original active/inactive state is
// restored by the guard's topology snapshot, including on cancellation.
DWORD IsolateDisplay(HANDLE (&watched)[2], HANDLE state, HANDLE ready,
                     VirtualDisplayProvisioner& display, bool& layout_changed, FullscreenLayout& fullscreen) {
  Layout active;
  if (!active.Read(QDC_ALL_PATHS)) return ERROR_BAD_CONFIGURATION;
  const auto* target = active.UsbmmiddPath();  // CCD lists active paths first.
  // Snapshot the physical desktop before a plug or isolation can change it.
  VirtualDisplaySettings settings;
  settings.mode = QueryAttachedPhysicalDisplayMode(nullptr, &settings.scale_percent);
  const bool have_physical = settings.mode.width > 0;
  const bool choose_resolution = have_physical || !target || !(target->flags & DISPLAYCONFIG_PATH_ACTIVE);
  if (choose_resolution && !have_physical) settings = ResolveVirtualDisplaySettings(false);
  const auto requested = settings.mode;
  const auto isolate_exact = [&]() -> DWORD {
    if (!IsolateAtExactMode(active, target->targetInfo, requested, watched))
      return ERROR_BAD_CONFIGURATION;
    layout_changed = true;
    return HoldIsolatedDisplay(target->targetInfo, settings, watched, state, ready, fullscreen);
  };
  if (target && have_physical) {
    const DWORD result = isolate_exact();
    if (result != ERROR_BAD_CONFIGURATION) return result;
  }
  if (!target || have_physical) {
    if (WaitForMultipleObjects(2, watched, FALSE, 0) != WAIT_TIMEOUT) return ERROR_CANCELLED;
    Layout before;
    std::swap(before, active);  // The borrowed path belongs to this snapshot until reacquisition.
    const auto* borrowed = target;
    std::string error;
    Handle finished{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    if (!finished.value) return GetLastError();
    std::thread cancellation([&] {
      HANDLE handles[] = {finished.value, watched[0], watched[1]};
      if (WaitForMultipleObjects(3, handles, FALSE, INFINITE) != WAIT_OBJECT_0)
        display.RequestCancel();
    });
    const bool acquired = display.Acquire(settings, &error, /*for_privacy=*/true);
    SetEvent(finished.value);
    cancellation.join();
    if (!acquired && !borrowed) {
      LOG_ERROR("Privacy virtual display: {}", error);
      return ERROR_DEVICE_NOT_AVAILABLE;
    }
    if (!acquired)
      LOG_WARN("Privacy display: reusing the connected target after provisioning failed: {}", error);
    const auto deadline = GetTickCount64() + 5000;
    target = nullptr;
    do {
      if (active.Read(QDC_ALL_PATHS)) {
        if (acquired) target = active.UsbmmiddPath(&before);
        if (!target && borrowed) target = active.ConnectedPathTo(borrowed->targetInfo);
      }
      if (target) break;
      if (WaitForMultipleObjects(2, watched, FALSE, 100) != WAIT_TIMEOUT)
        return ERROR_CANCELLED;
    } while (GetTickCount64() < deadline);
    if (!target) return ERROR_NOT_FOUND;
    // A freshly plugged IDD can accept the physical mode directly. Avoid
    // switching to its default mode first and resetting the desktop twice.
    if (have_physical && (!borrowed || !SameTarget(borrowed->targetInfo, target->targetInfo))) {
      const DWORD result = isolate_exact();
      if (result != ERROR_BAD_CONFIGURATION) return result;
    }
  }

  DISPLAYCONFIG_PATH_INFO selected = *target;
  if (!(selected.flags & DISPLAYCONFIG_PATH_ACTIVE)) {
    // Inactive CCD paths have no source or target mode. Let Windows select
    // an initial mode for a valid source/target pair, then size the active IDD.
    LOG_INFO("Privacy display: activating connected usbmmidd target {}", selected.targetInfo.id);
    LONG result = ERROR_BAD_CONFIGURATION;
    for (const auto& path : active.paths) {
      if (!path.targetInfo.targetAvailable || !SameTarget(path.targetInfo, selected.targetInfo))
        continue;
      if (WaitForMultipleObjects(2, watched, FALSE, 0) != WAIT_TIMEOUT) return ERROR_CANCELLED;
      result = ApplySinglePath(path, nullptr, SDC_ALLOW_CHANGES);
      if (result == ERROR_SUCCESS) break;
    }
    if (result != ERROR_SUCCESS) {
      LOG_ERROR("Cannot activate available usbmmidd target {}, Windows error={}",
                selected.targetInfo.id, result);
      return result;
    }
    layout_changed = true;
    if (!active.Read() || !active.Isolated(selected.targetInfo))
      return ERROR_INVALID_STATE;
    selected = active.paths.front();
  }
  const auto* current_mode = active.SourceMode(selected);
  if (!current_mode) return ERROR_BAD_CONFIGURATION;
  auto mode = *current_mode;
  auto& source = mode.sourceMode;
  // Keep a headless session's existing size. When there was a physical
  // desktop, match it even if the selected virtual display was already active.
  if (choose_resolution && (source.width != static_cast<UINT32>(requested.width) ||
                            source.height != static_cast<UINT32>(requested.height))) {
    DISPLAYCONFIG_SOURCE_DEVICE_NAME name{};
    name.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(name),
                   selected.sourceInfo.adapterId, selected.sourceInfo.id};
    VirtualDisplayMode chosen{};
    if (DisplayConfigGetDeviceInfo(&name.header) == ERROR_SUCCESS &&
        ChooseUsbmmiddDisplayMode(name.viewGdiDeviceName, requested, &chosen)) {
      if (chosen != requested)
        LOG_WARN("Privacy display: requested {}x{}, using supported {}x{}",
                 requested.width, requested.height, chosen.width, chosen.height);
      source.width = chosen.width;
      source.height = chosen.height;
    } else {
      LOG_WARN("Privacy display modes unavailable; keeping the active {}x{} mode",
               source.width, source.height);
    }
  }
  // With a single output the desktop starts at (0, 0). Supplying its source
  // mode stops Windows from substituting the IDD's preferred resolution.
  source.position = {0, 0};
  if (WaitForMultipleObjects(2, watched, FALSE, 0) != WAIT_TIMEOUT) return ERROR_CANCELLED;
  if (ApplySinglePath(selected, &mode, SDC_ALLOW_CHANGES) != ERROR_SUCCESS)
    return ERROR_BAD_CONFIGURATION;
  layout_changed = true;
  settings.mode = {static_cast<int>(source.width), static_cast<int>(source.height)};
  return HoldIsolatedDisplay(selected.targetInfo, settings, watched, state, ready, fullscreen);
}
}  // namespace

PrivacyOutputState GetWindowsPrivacyOutputState() {
  Handle state{OpenEventW(SYNCHRONIZE, FALSE, kIsolationEvent)};
  if (!state.value) return PrivacyOutputState::inactive;
  return WaitForSingleObject(state.value, 0) == WAIT_OBJECT_0
      ? PrivacyOutputState::isolated : PrivacyOutputState::transitioning;
}

std::shared_ptr<void> HoldWindowsPrivacyDisplayRestore() {
  // The persistent host may be locking on behalf of the GUI that owns the guard.
  HANDLE event = OpenEventW(EVENT_MODIFY_STATE, FALSE, kRestoreAllowed);
  if (!event) return {};
  if (!ResetEvent(event)) {
    CloseHandle(event);
    return {};
  }
  return {event, [](HANDLE handle) {
    SetEvent(handle);
    CloseHandle(handle);
  }};
}

bool RenewWindowsPrivacyDisplayRestoreHold() {
  Handle renew{OpenEventW(EVENT_MODIFY_STATE, FALSE, kRenewRestoreHold)};
  return renew.value && SetEvent(renew.value);
}

int RunWindowsPrivacyDisplayGuard(int argc, char** argv) {
  if (argc != 6) return ERROR_INVALID_PARAMETER;
  HANDLE watched[] = {ParseHandle(argv[2]), ParseHandle(argv[3])};
  HANDLE ready = ParseHandle(argv[4]);
  HANDLE restored_event = ParseHandle(argv[5]);
  if (!ready || !restored_event || WaitForMultipleObjects(2, watched, FALSE, 0) != WAIT_TIMEOUT)
    return ERROR_INVALID_HANDLE;
  Handle owner{CreateMutexW(nullptr, TRUE, L"Local\\CrossDesk.PrivacyDisplayOff")};
  if (!owner.value || GetLastError() == ERROR_ALREADY_EXISTS) return ERROR_BUSY;
  Layout original;
  if (!original.Read()) return ERROR_BAD_CONFIGURATION;
  Handle state{CreateEventW(nullptr, TRUE, FALSE, kIsolationEvent)};
  if (!state.value || GetLastError() == ERROR_ALREADY_EXISTS) return ERROR_BUSY;
  Handle restore{CreateEventW(nullptr, TRUE, TRUE, kRestoreAllowed)};
  if (!restore.value || GetLastError() == ERROR_ALREADY_EXISTS) return ERROR_BUSY;
  Handle renew{CreateEventW(nullptr, FALSE, FALSE, kRenewRestoreHold)};
  if (!renew.value || GetLastError() == ERROR_ALREADY_EXISTS) return ERROR_BUSY;
  ScopedWindowsPhysicalCoordinates coordinates;
  std::vector<MaximizedWindow> maximized;
  if (coordinates.active())
    EnumWindows(MaximizedWindow::Save, reinterpret_cast<LPARAM>(&maximized));
  RECT taskbar{};
  const bool track_taskbar = !maximized.empty() &&
      GetWindowRect(FindWindowW(L"Shell_TrayWnd", nullptr), &taskbar) &&
      !IsRectEmpty(&taskbar);
  VirtualDisplayProvisioner display;
  bool layout_changed = false;
  FullscreenLayout fullscreen;
  const DWORD result = IsolateDisplay(watched, state.value, ready, display, layout_changed, fullscreen);
  if (!layout_changed && !display.NeedsRelease()) return result;
  ResetEvent(state.value);
  SetEvent(watched[1]);
  // Reattaching a live physical path exposes the lock screen. Only a lock
  // disconnect holds this gate. A live runtime can renew the hold while the
  // locked console is idle. Either owner can exit without stranding the output.
  if (result == ERROR_SUCCESS) {
    HANDLE resume[] = {watched[0], restore.value, renew.value};
    auto wait = WaitForMultipleObjects(3, resume, FALSE, 14000);
    while (wait == WAIT_OBJECT_0 + 2)
      wait = WaitForMultipleObjects(3, resume, FALSE, 3000);
    if (wait == WAIT_TIMEOUT)
      LOG_WARN("Privacy display: restore hold timed out; restoring outputs");
  }
  // Restore the database after any lock hold, while the IDD is still connected.
  fullscreen.Restore();
  // Release an owned IDD while the driver can still enumerate it as attached.
  // Its removal may change the default monitor. Reapply the saved topology last.
  display.Release();
  bool restored = original.Apply();
  for (int attempt = 0; !restored && attempt < 10; ++attempt) {
    Sleep(100);
    restored = original.Apply();
  }
  while (!restored) {
    // A removed connector can invalidate the snapshot. The display database
    // selects Windows' saved topology for the devices currently attached.
    if (SetDisplayConfig(0, nullptr, 0, nullptr, SDC_APPLY | SDC_USE_DATABASE_CURRENT)
        == ERROR_SUCCESS) {
      LOG_WARN("Privacy display: could not verify original layout, applied Windows saved topology");
      break;
    }
    Sleep(1000);
    restored = original.Apply();
  }
  if (restored) {
    LOG_INFO("Privacy display: verified {} restored paths, checking {} maximized windows",
             original.paths.size(), maximized.size());
    // Capture and the next activation need the verified outputs, not Explorer's
    // work area. Retain ownership if the provisioner still has an unplug to retry.
    if (!display.NeedsRelease()) {
      renew.Close();
      restore.Close();
      state.Close();
      owner.Close();
      SetEvent(restored_event);
    }
    // rcWork can briefly match while Explorer is still using the IDD's
    // taskbar height. Wait for both, bounded in case the layout changed.
    for (int attempt = 0; !maximized.empty() && attempt < 30; ++attempt) {
      Sleep(100);
      // A new guard owns the desktop now. Its window snapshot takes precedence.
      if (!owner.value && GetWindowsPrivacyOutputState() != PrivacyOutputState::inactive) break;
      RECT current{};
      if (track_taskbar && (!GetWindowRect(FindWindowW(L"Shell_TrayWnd", nullptr), &current) ||
                            !EqualRect(&current, &taskbar))) {
        for (auto& window : maximized) window.work_area_seen = false;
        continue;
      }
      for (auto it = maximized.begin(); it != maximized.end();) {
        if (it->RestoreIfReady()) it = maximized.erase(it);
        else ++it;
      }
    }
  }
  return result;
}

WindowsPrivacyDisplayOff::~WindowsPrivacyDisplayOff() {
  Stop();
  if (process_) {
    CloseHandle(process_);
    CloseHandle(stop_);
    CloseHandle(ready_);
    CloseHandle(restored_);
  }
}

bool WindowsPrivacyDisplayOff::Start(std::string& error) {
  Handle parent, stop, ready, restored;
  SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
  stop.value = CreateEventW(&security, TRUE, FALSE, nullptr);
  ready.value = CreateEventW(&security, TRUE, FALSE, nullptr);
  restored.value = CreateEventW(&security, TRUE, FALSE, nullptr);
  if (!stop.value || !ready.value || !restored.value ||
      !DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(),
                       &parent.value, SYNCHRONIZE, TRUE, 0)) {
    error = "Cannot create display recovery channel";
    return false;
  }
  std::vector<wchar_t> path(32768);
  DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
  if (!length || length >= path.size()) { error = "Cannot locate the display guard"; return false; }
  HANDLE inherited[] = {parent.value, stop.value, ready.value, restored.value};
  SIZE_T bytes = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
  std::vector<BYTE> storage(bytes);
  STARTUPINFOEXW startup{};
  startup.StartupInfo.cb = sizeof(startup);
  startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
  if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &bytes)) {
    error = "Cannot prepare display recovery channel";
    return false;
  }
  std::wstring command = L"\"" + std::wstring(path.data()) + L"\" --windows-privacy-display-guard";
  for (auto handle : inherited) command += L" " + std::to_wstring(reinterpret_cast<uintptr_t>(handle));
  PROCESS_INFORMATION child{};
  bool fallback = false;
  bool ok = UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
      inherited, sizeof(inherited), nullptr, nullptr) &&
      CreatePrivacyCursorProcess(path.data(), command, startup, child, fallback);
  DeleteProcThreadAttributeList(startup.lpAttributeList);
  if (!ok) { error = "Cannot start Windows display recovery guard"; return false; }
  CloseHandle(child.hThread);
  process_ = child.hProcess;
  stop_ = stop.value;
  ready_ = ready.value;
  restored_ = restored.value;
  stop.value = ready.value = restored.value = nullptr;
  return true;
}

PrivacyHealth WindowsPrivacyDisplayOff::Poll() const {
  DWORD code = 0;
  if (!GetExitCodeProcess(process_, &code) || code != STILL_ACTIVE)
    return {"Cannot maintain virtual display isolation (Windows error " + std::to_string(code) + ")", false};
  if (WaitForSingleObject(stop_, 0) == WAIT_OBJECT_0)
    return {"Windows display isolation interrupted", false};
  return {{}, false, WaitForSingleObject(ready_, 0) == WAIT_OBJECT_0};
}

void WindowsPrivacyDisplayOff::Stop() {
  if (!process_) return;
  SetEvent(stop_);
  HANDLE finished[] = {process_, restored_};
  const DWORD wait = WaitForMultipleObjects(2, finished, FALSE, 100);
  if (wait != WAIT_OBJECT_0 && wait != WAIT_OBJECT_0 + 1) return;
  CloseHandle(process_); process_ = nullptr;
  CloseHandle(stop_); stop_ = nullptr;
  CloseHandle(ready_); ready_ = nullptr;
  CloseHandle(restored_); restored_ = nullptr;
}
}  // namespace crossdesk
