/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-03
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "privacy_display_off.h"

#include <sddl.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <thread>
#include <utility>
#include <vector>
#include <video_frame_rates.h>

#include "../virtual_display/vdd_display.h"
#include "../virtual_display/virtual_display_provisioner.h"
#include "../windows_thread_dpi.h"
#include "maximized_window_recovery.h"
#include "privacy_cursor_process.h"
#include "rd_log.h"

namespace crossdesk {
namespace {
constexpr wchar_t kIsolationEvent[] = L"Local\\CrossDesk.PrivacyIsolatedOutput";
constexpr wchar_t kRestoreAllowed[] = L"Local\\CrossDesk.PrivacyRestoreAllowed";
constexpr wchar_t kRenewRestoreHold[] = L"Local\\CrossDesk.PrivacyRenewRestoreHold";
// The capture owner can be the persistent host while privacy runs in the GUI.
// Only the original guard owns the device and the pre-plug desktop snapshot.
constexpr wchar_t kFollowReady[] = L"Local\\CrossDesk.VirtualFollowReady";
constexpr wchar_t kFollowPrivacy[] = L"Local\\CrossDesk.VirtualFollowPrivacy";
constexpr UINT32 kSuppliedPaths = SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_VIRTUAL_MODE_AWARE;

bool SameTarget(const DISPLAYCONFIG_PATH_TARGET_INFO& a, const DISPLAYCONFIG_PATH_TARGET_INFO& b) {
  return a.id == b.id && a.adapterId.LowPart == b.adapterId.LowPart &&
         a.adapterId.HighPart == b.adapterId.HighPart;
}

bool SameRefresh(const DISPLAYCONFIG_RATIONAL& expected, const DISPLAYCONFIG_RATIONAL& actual) {
  if (!expected.Numerator || !expected.Denominator) return true;
  if (!actual.Numerator || !actual.Denominator) return false;
  // Accept equivalent fractions and small rounding errors, not 59.94 vs 60.
  return std::abs(double(expected.Numerator) / expected.Denominator -
                  double(actual.Numerator) / actual.Denominator) < 0.01;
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

  const DISPLAYCONFIG_PATH_INFO* VddPath(const wchar_t* instance) const {
    const DISPLAYCONFIG_PATH_INFO* selected = nullptr;
    for (const auto& path : paths) {
      if (!path.targetInfo.targetAvailable ||
          _wcsicmp(VddInstance(path.targetInfo).c_str(), instance)) continue;
      if (!selected || path.targetInfo.id < selected->targetInfo.id) selected = &path;
    }
    return selected;
  }

  bool SameDesktop(const DISPLAYCONFIG_PATH_INFO& path, const Layout& actual,
                   const DISPLAYCONFIG_PATH_INFO& found) const {
    const auto* source = SourceMode(path);
    const auto* current = actual.SourceMode(found);
    return source && current && path.targetInfo.rotation == found.targetInfo.rotation &&
           source->sourceMode.width == current->sourceMode.width &&
           source->sourceMode.height == current->sourceMode.height &&
           source->sourceMode.position.x == current->sourceMode.position.x &&
           source->sourceMode.position.y == current->sourceMode.position.y;
  }

  // The desktop is only an intermediate step when swapping IDDs. Windows
  // may drive the same desktop at the monitor's preferred signal timing.
  // Do not force a second modeset just before disabling that connector.
  // The final disconnect still requires Matches(), including signal timing.
  bool SamePhysicalDesktop(const Layout& actual) const {
    if (paths.size() != 1 || actual.paths.size() != 1) return Matches(actual);
    const auto& saved = paths.front();
    const auto* current = actual.ConnectedPathTo(saved.targetInfo);
    return current && !IsVddDisplayTarget(saved.targetInfo) &&
           SameDesktop(saved, actual, *current);
  }

  // CCD may reorder paths and mode tables. Compare the desktop and output
  // geometry for each connector, independently of those temporary indices.
  bool Matches(const Layout& actual) const {
    if (paths.size() != actual.paths.size()) return false;
    for (const auto& path : paths) {
      const auto* found = actual.ConnectedPathTo(path.targetInfo);
      if (!found || !SameDesktop(path, actual, *found) ||
          path.targetInfo.scaling != found->targetInfo.scaling) return false;

      const auto* target = TargetMode(path);
      const auto* output = actual.TargetMode(*found);
      if (!target || !output) return false;
      const auto& size = target->targetMode.targetVideoSignalInfo.activeSize;
      const auto& applied = output->targetMode.targetVideoSignalInfo.activeSize;
      if (size.cx != applied.cx || size.cy != applied.cy ||
          !SameRefresh(path.targetInfo.refreshRate, found->targetInfo.refreshRate) ||
          !SameRefresh(target->targetMode.targetVideoSignalInfo.vSyncFreq,
                       output->targetMode.targetVideoSignalInfo.vSyncFreq)) return false;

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

  // Ask CCD for the saved modes of these exact connectors. A database
  // snapshot can be valid even when replaying its mode table fails with
  // ERROR_GEN_FAILURE. With no mode table each virtual source needs a group.
  LONG UseSavedTopology(UINT32 action) const {
    auto topology = paths;
    for (auto& path : topology) {
      auto& source = path.sourceInfo;
      if (path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE) {
        // Source indices are shared by clones and distinct for extended
        // outputs, including when two adapters both report source id 0.
        if (SourceMode(path)) source.cloneGroupId = source.sourceModeInfoIdx;
        if (source.cloneGroupId == DISPLAYCONFIG_PATH_CLONE_GROUP_INVALID)
          return ERROR_INVALID_PARAMETER;
        source.sourceModeInfoIdx = DISPLAYCONFIG_PATH_SOURCE_MODE_IDX_INVALID;
      } else {
        source.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
      }
      path.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
    }
    return SetDisplayConfig(static_cast<UINT32>(topology.size()), topology.data(), 0, nullptr,
                            action | SDC_TOPOLOGY_SUPPLIED | SDC_VIRTUAL_MODE_AWARE);
  }

  // QDC_DATABASE_CURRENT can return incomplete signal timings. Keep the
  // source modes, clone relationships and refresh rates. CCD rejects a
  // desktop image without its target mode, so regenerate the pair together.
  Layout WithSourceModes() const {
    Layout result;
    result.paths = paths;
    std::vector<UINT32> indices(modes.size(), DISPLAYCONFIG_PATH_MODE_IDX_INVALID);
    for (size_t i = 0; i < modes.size(); ++i) {
      if (modes[i].infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) continue;
      indices[i] = static_cast<UINT32>(result.modes.size());
      result.modes.push_back(modes[i]);
    }
    const auto remap = [&](UINT32 index) {
      return index < indices.size() ? indices[index] : DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
    };
    for (auto& path : result.paths) {
      if (path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE) {
        path.sourceInfo.sourceModeInfoIdx = remap(path.sourceInfo.sourceModeInfoIdx);
        path.targetInfo.desktopModeInfoIdx = DISPLAYCONFIG_PATH_DESKTOP_IMAGE_IDX_INVALID;
        path.targetInfo.targetModeInfoIdx = DISPLAYCONFIG_PATH_TARGET_MODE_IDX_INVALID;
      } else {
        path.sourceInfo.modeInfoIdx = remap(path.sourceInfo.modeInfoIdx);
        path.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
      }
    }
    return result;
  }

  bool Apply() {
    // Try the saved timing first. Windows may already have restored the
    // original paths on unplug even if another input desktop denies writes.
    for (UINT32 flags : {UINT32(SDC_APPLY), UINT32(SDC_APPLY | SDC_ALLOW_CHANGES)}) {
      auto requested = *this;
      const LONG result = requested.Set(flags);
      if (result != ERROR_SUCCESS && result != ERROR_ACCESS_DENIED) continue;
      Layout actual;
      if (actual.Read() && Matches(actual)) return true;
      if (result == ERROR_ACCESS_DENIED) break;
    }
    return false;
  }

  bool DeactivateForSwap(const Layout& unplug_layout) {
    // Unplug selects the physical-only database entry again. When it
    // describes the same desktop, use its signal for this short handoff
    // instead of switching to the live timing and immediately back.
    if (!unplug_layout.paths.empty()) {
      auto request = unplug_layout;
      Layout actual;
      if (request.Set(SDC_APPLY) == ERROR_SUCCESS && actual.Read() &&
          SamePhysicalDesktop(actual)) return true;
    }
    return Apply();
  }

  void RecheckRestoredOutput() {
    if (paths.size() != 1 || IsVddDisplayTarget(paths.front().targetInfo)) return;
    const auto& path = paths.front();
    const auto* saved = TargetMode(path);
    if (!saved) return;
    const auto& before = saved->targetMode.targetVideoSignalInfo.activeSize;
    DISPLAYCONFIG_TARGET_PREFERRED_MODE preferred{};
    preferred.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_PREFERRED_MODE,
                        sizeof(preferred), path.targetInfo.adapterId, path.targetInfo.id};
    if (DisplayConfigGetDeviceInfo(&preferred.header) != ERROR_SUCCESS ||
        (before.cx == preferred.width && before.cy == preferred.height)) return;

    // After unplug, the driver can switch back to its preferred signal
    // several hundred milliseconds after CCD confirmed the saved timing.
    // Only retry on the same connector with the same desktop geometry.
    Sleep(500);
    Layout actual;
    if (!actual.Read() || !actual.Isolated(path.targetInfo) ||
        !SameDesktop(path, actual, actual.paths.front())) return;
    const auto* current = actual.TargetMode(actual.paths.front());
    if (!current) return;
    const auto& after = current->targetMode.targetVideoSignalInfo.activeSize;
    if (after.cx != preferred.width || after.cy != preferred.height) return;
    LOG_WARN("Privacy display: output changed to {}x{} after restore, retrying {}x{}",
             after.cx, after.cy, before.cx, before.cy);
    if (!Apply()) LOG_WARN("Privacy display: could not restore the original signal timing");
  }
};

LONG ApplySinglePath(DISPLAYCONFIG_PATH_INFO path, DISPLAYCONFIG_MODE_INFO* source,
                     UINT32 options, HANDLE (&watched)[2]) {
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
  const auto apply = [&](UINT32 flags) -> LONG {
    if (WaitForMultipleObjects(2, watched, FALSE, 0) != WAIT_TIMEOUT) return ERROR_CANCELLED;
    return SetDisplayConfig(1, &path, source ? 1 : 0, source, kSuppliedPaths | SDC_APPLY | flags);
  };
  if (source) {
    // Request size and timing together so Windows need not rebuild the
    // isolated desktop a second time just to change its refresh rate.
    path.targetInfo.refreshRate = {static_cast<UINT32>(VddTargetFrameRate()), 1};
    path.targetInfo.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE;
    const LONG result = apply(0);
    if (result != ERROR_BAD_CONFIGURATION && result != ERROR_INVALID_PARAMETER &&
        result != ERROR_GEN_FAILURE) return result;
  }
  // A custom VDD table may offer the size at other rates only. Let CCD
  // pick a timing and match the closest supported rate after isolation.
  path.targetInfo.refreshRate = {};
  path.targetInfo.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_UNSPECIFIED;
  return apply(options);
}

// CCD can validate and apply a source mode even before a connected output
// has a GDI device on the desktop. Try each possible source for this target.
bool IsolateAtExactMode(const Layout& layout, const DISPLAYCONFIG_PATH_TARGET_INFO& target,
                        VirtualDisplayMode size, HANDLE (&watched)[2]) {
  for (const auto& path : layout.paths) {
    if (!path.targetInfo.targetAvailable || !SameTarget(path.targetInfo, target)) continue;
    DISPLAYCONFIG_MODE_INFO mode{};
    mode.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
    mode.id = path.sourceInfo.id;
    mode.adapterId = path.sourceInfo.adapterId;
    mode.sourceMode.width = size.width;
    mode.sourceMode.height = size.height;
    mode.sourceMode.pixelFormat = DISPLAYCONFIG_PIXELFORMAT_32BPP;
    const LONG result = ApplySinglePath(path, &mode, 0, watched);
    if (result == ERROR_SUCCESS) return true;
    if (result == ERROR_CANCELLED) return false;
  }
  return false;
}

// DXGI restores the database layout on leaving exclusive fullscreen, even
// at the same resolution. This entry belongs to the monitors connected
// *after* plugging the IDD and can differ from the user's live desktop.
struct FullscreenLayout {
  Layout previous;
  DISPLAYCONFIG_PATH_TARGET_INFO target{};
  VddScaleOverride scale;
  enum class RestoreMode { exact, topology, sources };
  RestoreMode restore_mode = RestoreMode::exact;

  enum class Result { isolated, unavailable, failed };

  LONG SetSaved(const Layout& layout, RestoreMode mode, UINT32 action) const {
    if (mode == RestoreMode::topology) return layout.UseSavedTopology(action);
    auto request = mode == RestoreMode::exact ? layout : layout.WithSourceModes();
    return request.Set(action == SDC_APPLY ? SDC_APPLY | SDC_SAVE_TO_DATABASE : SDC_VALIDATE);
  }

  bool ValidateSaved(const Layout& layout, int attempt) {
    const bool multi = layout.paths.size() > 1 && layout.ConnectedPathTo(target);
    const bool have_sources = std::all_of(layout.paths.begin(), layout.paths.end(),
        [&](const auto& path) { return layout.SourceMode(path) != nullptr; });
    for (auto mode : {RestoreMode::exact, RestoreMode::topology, RestoreMode::sources}) {
      if (mode == RestoreMode::topology && !multi) continue;
      if (mode != RestoreMode::exact && !have_sources) break;
      const char* method = mode == RestoreMode::exact ? "exact modes" :
                           mode == RestoreMode::topology ? "stored topology" : "source modes";
      const auto result = SetSaved(layout, mode, SDC_VALIDATE);
      if (result == ERROR_SUCCESS) {
        restore_mode = mode;
        if (mode != RestoreMode::exact)
          LOG_INFO("Privacy display: validated {} saved paths using {}", layout.paths.size(), method);
        return true;
      }
      if (attempt == 0)
        LOG_WARN("Privacy display: saved layout validation failed, method={} error={} paths={}",
                 method, result, layout.paths.size());
      if (result == ERROR_ACCESS_DENIED || result == ERROR_NOT_SUPPORTED) break;
      if (mode == RestoreMode::exact && result != ERROR_GEN_FAILURE &&
          result != ERROR_BAD_CONFIGURATION) break;
    }
    return false;
  }

  Result Isolate(const Layout& active, HANDLE (&watched)[2]) {
    target = active.paths.front().targetInfo;
    Layout database;
    bool validated = false;
    for (int attempt = 0; attempt < 4; ++attempt) {
      if (WaitForMultipleObjects(2, watched, FALSE, attempt ? 150 : 0) != WAIT_TIMEOUT)
        return Result::failed;
      Layout current;
      if (!current.Read() || !active.Matches(current)) return Result::failed;
      if (!database.Read(QDC_DATABASE_CURRENT)) continue;
      if (database.Isolated(target)) return Result::isolated;
      // Never overwrite a layout we cannot reapply to these connectors.
      if (ValidateSaved(database, attempt)) {
        validated = true;
        break;
      }
    }
    if (!validated) return Result::unavailable;
    if (WaitForMultipleObjects(2, watched, FALSE, 0) != WAIT_TIMEOUT) return Result::failed;
    auto requested = active;
    const LONG result = requested.Set(SDC_APPLY | SDC_SAVE_TO_DATABASE);
    if (result != ERROR_SUCCESS) {
      LOG_ERROR("Privacy display: cannot save isolated layout, error={}", result);
      return Result::failed;
    }
    previous = std::move(database);
    Layout saved, actual;
    if (!saved.Read(QDC_DATABASE_CURRENT) || !saved.Isolated(target) ||
        !actual.Read() || !active.Matches(actual)) return Result::failed;
    return Result::isolated;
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
      const auto mode = attempt % 2 == 0 ? restore_mode : RestoreMode::exact;
      if (SetSaved(previous, mode, SDC_APPLY) == ERROR_SUCCESS &&
          current.Read(QDC_DATABASE_CURRENT) && previous.Matches(current)) {
        LOG_INFO("Privacy display: verified restoration of {} saved paths", previous.paths.size());
        return;
      }
    }
    LOG_WARN("Privacy display: could not verify restoration of the saved display layout");
  }
};

struct Handle {
  HANDLE value = nullptr;
  void Close() { if (value) CloseHandle(std::exchange(value, nullptr)); }
  ~Handle() { Close(); }
};

// The unattended host runs as SYSTEM. Let the interactive frontend observe
// its readiness in this session without giving it permission to signal it.
HANDLE CreateOutputEvent(const wchar_t* name) {
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
          L"D:P(A;;GA;;;SY)(A;;GA;;;OW)(A;;0x00100000;;;IU)", SDDL_REVISION_1,
          &descriptor, nullptr)) return nullptr;
  SECURITY_ATTRIBUTES attributes{sizeof(attributes), descriptor, FALSE};
  HANDLE event = CreateEventW(&attributes, TRUE, FALSE, name);
  const DWORD error = GetLastError();
  LocalFree(descriptor);
  if (event && error == ERROR_ALREADY_EXISTS) {
    CloseHandle(event);
    return nullptr;
  }
  return event;
}

// One fixed-size message at a time on a private inherited pipe. The parent
// waits for a new isolated frame before sending another viewport.
struct FollowUpdate {
  VirtualDisplayMode mode;
  VddViewportModes viewports{};
  int fps = 0;

  VirtualDisplaySettings NextSettings(const VirtualDisplaySettings& previous) const {
    VirtualDisplaySettings result{mode, 0, viewports};
    // Retain recent custom sizes for this guard only. The controller's
    // fullscreen, zoom and immediate return sizes always take priority.
    size_t count = 0;
    auto& recent = result.recent_modes;
    const auto remember = [&](VirtualDisplayMode size) {
      if (count == recent.size() || !size.width || size == mode ||
          std::find(viewports.begin(), viewports.end(), size) != viewports.end() ||
          std::find(recent.begin(), recent.end(), size) != recent.end()) return;
      recent[count++] = size;
    };
    remember(previous.mode);
    for (auto size : previous.viewport_modes) remember(size);
    for (auto size : previous.recent_modes) remember(size);
    return result;
  }
};

struct FollowUpdates {
  HANDLE reader = nullptr;
  FollowUpdate next{};

  bool Receive() {
    DWORD available = 0, bytes = 0;
    FollowUpdate update{};
    if (!reader || !PeekNamedPipe(reader, nullptr, 0, nullptr, &available, nullptr) ||
        available < sizeof(update) || !ReadFile(reader, &update, sizeof(update), &bytes, nullptr) ||
        bytes != sizeof(update) || !IsVideoFrameRate(update.fps) ||
        !ValidVirtualFollowResolution({update.mode.width, update.mode.height})) return false;
    for (const auto& mode : update.viewports) {
      if ((mode.width || mode.height) && !ValidVirtualFollowResolution({mode.width, mode.height}))
        return false;
    }
    next = update;
    return true;
  }
};

DWORD HoldIsolatedDisplay(const DISPLAYCONFIG_PATH_TARGET_INFO& target, VirtualDisplaySettings settings,
                          HANDLE (&watched)[2], HANDLE state, HANDLE ready, FullscreenLayout& fullscreen,
                          FollowUpdates* updates = nullptr) {
  const auto expected = settings.mode;
  Layout active;
  if (!active.Read() || !active.Isolated(target)) return ERROR_INVALID_STATE;
  // CCD can pick a low default timing when activating a previously inactive
  // target. Verify the resulting layout before saving it for fullscreen exit.
  std::string error;
  if (!SyncVddRefreshRate(/*for_privacy=*/true, &error))
    LOG_WARN("Privacy display: keeping current refresh rate, error={}", error);
  if (!active.Read() || !active.Isolated(target)) return ERROR_INVALID_STATE;
  const auto* applied = active.SourceMode(active.paths.front());
  if (!applied || applied->sourceMode.width != static_cast<UINT32>(expected.width) ||
      applied->sourceMode.height != static_cast<UINT32>(expected.height)) {
    LOG_ERROR("Privacy display did not apply the requested {}x{} source mode",
              expected.width, expected.height);
    return ERROR_BAD_CONFIGURATION;
  }

  if (WaitForMultipleObjects(2, watched, FALSE, 0) != WAIT_TIMEOUT) return ERROR_CANCELLED;
  using Result = FullscreenLayout::Result;
  auto isolation = fullscreen.Isolate(active, watched);
  if (isolation == Result::unavailable && updates) {
    // Matching alone makes no privacy guarantee. Leave the database untouched
    // and continue watching the live path. Privacy must verify both layouts.
    LOG_WARN("Virtual follow: saved layout unavailable, keeping only the live VDD layout");
  } else if (isolation != Result::isolated) {
    LOG_ERROR("Privacy display: could not isolate the fullscreen restore layout");
    return ERROR_INVALID_STATE;
  }
  fullscreen.scale.Apply(settings.scale_percent, &target);
  if (!active.Read() || !active.Isolated(target)) return ERROR_INVALID_STATE;
  OffscreenWindowRecovery windows;
  windows.Poll();
  const auto rate = active.paths.front().targetInfo.refreshRate;
  LOG_INFO("Privacy display: isolated target {} at {}x{}, refresh={}/{} Hz for {} fps",
           target.id, expected.width, expected.height, rate.Numerator, rate.Denominator,
           VddTargetFrameRate());
  if (!SetEvent(state) || !SetEvent(ready)) return GetLastError();
  ULONGLONG retry_promotion = 0;
  while (WaitForMultipleObjects(2, watched, FALSE, 100) == WAIT_TIMEOUT) {
    if (!active.Read() || !active.Isolated(target)) return ERROR_INVALID_STATE;
    if (updates && WaitForSingleObject(ready, 0) == WAIT_TIMEOUT) {
      if (updates->Receive()) return ERROR_SUCCESS;
      continue;
    }
    windows.Poll();
    if (!updates) continue;
    Handle request{OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, kFollowPrivacy)};
    if (!request.value) {
      retry_promotion = 0;
      continue;
    }
    // A claim opened during a replacement must be checked against the
    // new output, even if it arrived after the check at the top of the loop.
    if (WaitForSingleObject(ready, 0) != WAIT_OBJECT_0 ||
        WaitForSingleObject(request.value, 0) == WAIT_OBJECT_0 ||
        GetTickCount64() < retry_promotion) continue;
    retry_promotion = GetTickCount64() + 500;
    if (isolation == Result::unavailable) {
      isolation = fullscreen.Isolate(active, watched);
      if (isolation == Result::failed) return ERROR_INVALID_STATE;
    }
    Layout saved, confirmed;
    if (isolation == Result::isolated && saved.Read(QDC_DATABASE_CURRENT) &&
        saved.Isolated(target) && confirmed.Read() && confirmed.Isolated(target) &&
        active.Matches(confirmed)) {
      // The controller may have switched this same output to another
      // advertised viewport since the guard was started.
      const auto* current = confirmed.SourceMode(confirmed.paths.front());
      if (!current) continue;
      LOG_INFO("Privacy display: sharing matched VDD target {} at {}x{}",
               target.id, current->sourceMode.width, current->sourceMode.height);
      SetEvent(request.value);
      retry_promotion = 0;
    }
  }
  return ERROR_SUCCESS;
}

HANDLE ParseHandle(const char* arg) {
  uintptr_t value = 0;
  const char* end = arg + strlen(arg);
  const auto parsed = std::from_chars(arg, end, value);
  return parsed.ec == std::errc{} && parsed.ptr == end ? reinterpret_cast<HANDLE>(value) : nullptr;
}

// Keep the borrowed connector plugged. Its original active/inactive state is
// restored by the guard's topology snapshot, including on cancellation.
DWORD IsolateDisplay(HANDLE (&watched)[2], HANDLE state, HANDLE ready,
                     VirtualDisplayProvisioner& display, bool& layout_changed, FullscreenLayout& fullscreen,
                     const VirtualDisplaySettings& follow, FollowUpdates& updates) {
  Layout active;
  if (!active.Read(QDC_ALL_PATHS)) return ERROR_BAD_CONFIGURATION;
  const auto* target = active.VddPath(kVddHeadlessInstance);  // Only borrow our own headless output.
  // Snapshot the physical desktop before a plug or isolation can change it.
  VirtualDisplaySettings settings;
  settings.mode = QueryAttachedPhysicalDisplayMode(nullptr, &settings.scale_percent);
  const bool have_physical = settings.mode.width > 0;
  if (follow.mode.width) {
    // Never borrow or resize a headless session for automatic matching.
    if (!have_physical || target) return ERROR_INVALID_STATE;
    settings.mode = follow.mode;
    settings.viewport_modes = follow.viewport_modes;
    settings.recent_modes = follow.recent_modes;
  }
  const bool choose_resolution = have_physical || !target || !(target->flags & DISPLAYCONFIG_PATH_ACTIVE);
  if (choose_resolution && !have_physical) settings = ResolveVirtualDisplaySettings(false);
  const auto requested = settings.mode;
  const auto isolate_exact = [&]() -> DWORD {
    const auto isolated = target->targetInfo;
    if (!IsolateAtExactMode(active, isolated, requested, watched)) return ERROR_BAD_CONFIGURATION;
    layout_changed = true;
    const DWORD result = HoldIsolatedDisplay(isolated, settings, watched, state, ready, fullscreen,
                                             follow.mode.width ? &updates : nullptr);
    // The mode request changed the layout. Re-read it before trying a supported size.
    if (result == ERROR_BAD_CONFIGURATION &&
        (!active.Read() || !(target = active.ConnectedPathTo(isolated)))) return ERROR_INVALID_STATE;
    return result;
  };
  if (target && choose_resolution) {
    const DWORD result = isolate_exact();
    if (result != ERROR_BAD_CONFIGURATION) return result;
  }

  // VDD reads its modes at device creation. If our headless output cannot
  // match the physical desktop, give a fresh privacy device the requested size.
  if (!target || have_physical) {
    const bool can_borrow = target != nullptr;
    if (WaitForMultipleObjects(2, watched, FALSE, 0) != WAIT_TIMEOUT) return ERROR_CANCELLED;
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
    if (!acquired && !can_borrow) {
      LOG_ERROR("Privacy virtual display: {}", error);
      return ERROR_DEVICE_NOT_AVAILABLE;
    }
    if (!acquired)
      LOG_WARN("Privacy display: reusing the headless output after provisioning failed: {}", error);
    const auto* instance = acquired ? kVddPrivacyInstance : kVddHeadlessInstance;
    target = nullptr;
    const auto deadline = GetTickCount64() + 5000;
    do {
      if (active.Read(QDC_ALL_PATHS)) target = active.VddPath(instance);
      if (target) break;
      if (WaitForMultipleObjects(2, watched, FALSE, 100) != WAIT_TIMEOUT)
        return ERROR_CANCELLED;
    } while (GetTickCount64() < deadline);
    if (!target) return ERROR_NOT_FOUND;
    if (acquired) {
      const DWORD result = isolate_exact();
      // A different size defeats the purpose of blanking the physical
      // monitors. Restore them and let the controller use a native mode.
      if (follow.mode.width || result != ERROR_BAD_CONFIGURATION) return result;
    }
  }

  DISPLAYCONFIG_PATH_INFO selected = *target;
  if (!(selected.flags & DISPLAYCONFIG_PATH_ACTIVE)) {
    // Inactive CCD paths have no source or target mode. Let Windows select
    // an initial mode for a valid source/target pair, then size the active IDD.
    LOG_INFO("Privacy display: activating connected VDD target {}", selected.targetInfo.id);
    LONG result = ERROR_BAD_CONFIGURATION;
    for (const auto& path : active.paths) {
      if (!path.targetInfo.targetAvailable || !SameTarget(path.targetInfo, selected.targetInfo))
        continue;
      result = ApplySinglePath(path, nullptr, SDC_ALLOW_CHANGES, watched);
      if (result == ERROR_CANCELLED) return result;
      if (result == ERROR_SUCCESS) break;
    }
    if (result != ERROR_SUCCESS) {
      LOG_ERROR("Cannot activate available VDD target {}, Windows error={}",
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
        ChooseVddDisplayMode(name.viewGdiDeviceName, requested, &chosen)) {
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
  const LONG result = ApplySinglePath(selected, &mode, SDC_ALLOW_CHANGES, watched);
  if (result != ERROR_SUCCESS) return result;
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

bool WindowsPrivacyUsesVirtualFollow() {
  Handle claim{OpenEventW(SYNCHRONIZE, FALSE, kFollowPrivacy)};
  return claim.value != nullptr;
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
  FollowUpdates updates;
  if (argc >= 11 && !std::strcmp(argv[argc - 2], "--resize-pipe")) {
    updates.reader = ParseHandle(argv[argc - 1]);
    if (!updates.reader || GetFileType(updates.reader) != FILE_TYPE_PIPE) return ERROR_INVALID_HANDLE;
    argc -= 2;
  }
  if (argc != 6 && (argc < 7 || (argc - 7) % 2 ||
                    argc > 9 + 2 * static_cast<int>(VddViewportModes{}.size())))
    return ERROR_INVALID_PARAMETER;
  const auto read_number = [](const char* arg, int& value) {
    const auto end = arg + std::strlen(arg);
    const auto parsed = std::from_chars(arg, end, value);
    return parsed.ec == std::errc{} && parsed.ptr == end;
  };
  if (argc >= 7) {
    int fps = 0;
    if (!read_number(argv[6], fps) || !IsVideoFrameRate(fps))
      return ERROR_INVALID_PARAMETER;
    SetVddTargetFrameRate(fps);
  }
  VirtualDisplaySettings follow;
  for (int i = 7; i < argc; i += 2) {
    auto& mode = i == 7 ? follow.mode : follow.viewport_modes[(i - 9) / 2];
    if (!read_number(argv[i], mode.width) || !read_number(argv[i + 1], mode.height) ||
        !ValidVirtualFollowResolution({mode.width, mode.height})) return ERROR_INVALID_PARAMETER;
  }
  HANDLE watched[] = {ParseHandle(argv[2]), ParseHandle(argv[3])};
  HANDLE ready = ParseHandle(argv[4]);
  HANDLE restored_event = ParseHandle(argv[5]);
  if (!ready || !restored_event || WaitForMultipleObjects(2, watched, FALSE, 0) != WAIT_TIMEOUT)
    return ERROR_INVALID_HANDLE;
  // A previous guard may still be finishing an unplug on rapid reconnect.
  Handle owner;
  const auto until = GetTickCount64() + 5000;
  for (;;) {
    owner.value = CreateMutexW(nullptr, TRUE, L"Local\\CrossDesk.PrivacyDisplayOff");
    if (owner.value && GetLastError() != ERROR_ALREADY_EXISTS) break;
    owner.Close();
    if (follow.mode.width || GetTickCount64() >= until) return ERROR_BUSY;
    if (WaitForMultipleObjects(2, watched, FALSE, 50) != WAIT_TIMEOUT) return ERROR_CANCELLED;
  }
  Layout original;
  if (!original.Read()) return ERROR_BAD_CONFIGURATION;
  Layout unplug_layout;
  if (updates.reader && original.paths.size() == 1) {
    Layout saved;
    if (saved.Read(QDC_DATABASE_CURRENT) && original.SamePhysicalDesktop(saved) &&
        !original.Matches(saved))
      unplug_layout = std::move(saved);
  }
  Handle state{CreateOutputEvent(kIsolationEvent)};
  if (!state.value) return ERROR_BUSY;
  Handle restore{CreateEventW(nullptr, TRUE, TRUE, kRestoreAllowed)};
  if (!restore.value || GetLastError() == ERROR_ALREADY_EXISTS) return ERROR_BUSY;
  Handle renew{CreateEventW(nullptr, FALSE, FALSE, kRenewRestoreHold)};
  if (!renew.value || GetLastError() == ERROR_ALREADY_EXISTS) return ERROR_BUSY;
  ScopedWindowsPhysicalCoordinates coordinates;
  MaximizedWindowRecovery maximized;
  VirtualDisplayProvisioner display;
  bool layout_changed = false;
  FullscreenLayout fullscreen;
  DWORD result = ERROR_SUCCESS;
  for (;;) {
    updates.next = {};
    result = IsolateDisplay(watched, state.value, ready, display, layout_changed,
                            fullscreen, follow, updates);
    if (result != ERROR_SUCCESS || !updates.next.mode.width) break;
    // Keep the isolation event alive (but unsignalled) throughout the swap.
    // The capturer stays on the same logical slot. Neither the user window
    // snapshot nor the baseline signal timing is taken from an interim mode.
    ResetEvent(state.value);
    const auto started = GetTickCount64();
    fullscreen.Restore();
    fullscreen = {};
    if (!display.active() || !original.DeactivateForSwap(unplug_layout)) {
      result = ERROR_INVALID_STATE;
      break;
    }
    const auto deactivated_at = GetTickCount64();
    display.Release();
    const auto released_at = GetTickCount64();
    if (display.NeedsRelease() || WaitForMultipleObjects(2, watched, FALSE, 0) != WAIT_TIMEOUT) {
      result = ERROR_CANCELLED;
      break;
    }
    // Unplug may change the physical timing. The same guard retains the
    // original for the final verified restore, so there is no need to wait
    // for a late signal reset or reposition windows between two VDD sizes.
    Layout physical;
    if (!physical.Read()) {
      result = ERROR_INVALID_STATE;
      break;
    }
    const bool reapply = !original.SamePhysicalDesktop(physical);
    if (reapply && !original.Apply()) {
      result = ERROR_INVALID_STATE;
      break;
    }
    follow = updates.next.NextSettings(follow);
    SetVddTargetFrameRate(updates.next.fps);
    const auto now = GetTickCount64();
    LOG_INFO("Virtual follow: old output released in {} ms, replacing with {}x{}, "
             "deactivate_ms={} removal_ms={} verify_ms={} reapplied={}",
             now - started, follow.mode.width, follow.mode.height, deactivated_at - started,
             released_at - deactivated_at, now - released_at, reapply);
  }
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
  const auto captured_windows = maximized.size();
  maximized.BeforeRestore(/*leaving_virtual_display=*/true);
  // Restore the database after any lock hold, while the IDD is still connected.
  fullscreen.Restore();
  // DWM can veto ejection while it still presents to the IDD. Take an
  // owned output off the desktop first so duplication and the driver's
  // swap chain can drain. Borrowed outputs stay in the original layout.
  const bool deactivated = display.active() && original.Apply();
  if (deactivated) Sleep(500);  // One DXGI topology polling interval.
  display.Release();
  // Unplug can select a different database entry even after a successful
  // handoff. Check the actual paths before issuing another mode change.
  Layout current;
  bool restored = (deactivated && current.Read() && original.Matches(current)) ||
                  original.Apply();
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
    LOG_INFO("Privacy display: verified {} restored paths, window candidates={} retained={}",
             original.paths.size(), captured_windows, maximized.size());
    original.RecheckRestoredOutput();
  }
  // Even a fallback topology can strand windows. Check it once before a
  // fast reconnect can take its snapshot, then let Explorer finish settling.
  OffscreenWindowRecovery windows;
  bool settling = windows.Poll();
  if (!display.NeedsRelease()) {
    renew.Close();
    restore.Close();
    state.Close();
    owner.Close();
    SetEvent(restored_event);
  }
  for (;;) {
    const bool checking_maximized = restored && maximized.Poll();
    if (!checking_maximized && !settling) break;
    Sleep(100);
    if (!owner.value && GetWindowsPrivacyOutputState() != PrivacyOutputState::inactive) {
      LOG_INFO("Window recovery: superseded by another privacy session");
      break;
    }
    settling = windows.Poll();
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

bool WindowsPrivacyDisplayOff::Start(std::string& error, DisplayResolution follow,
                                     const std::vector<DisplayResolution>& viewport_modes) {
  if (active() || (follow.width && !ValidVirtualFollowResolution(follow)) ||
      viewport_modes.size() > VddViewportModes{}.size() ||
      (!follow.width && !viewport_modes.empty())) {
    error = "Invalid display guard request";
    return false;
  }
  if (!follow.width) {
    Handle existing{OpenEventW(SYNCHRONIZE, FALSE, kFollowReady)};
    if (existing.value) {
      Handle claim{CreateOutputEvent(kFollowPrivacy)};
      if (!claim.value) {
        error = "Cannot claim the matched virtual display";
        return false;
      }
      borrowed_ = std::exchange(claim.value, nullptr);
      borrow_deadline_ = GetTickCount64() +
          (WaitForSingleObject(existing.value, 0) == WAIT_OBJECT_0 ? 5000 : 20000);
      LOG_INFO("Privacy display: requesting reuse of the virtual follow guard");
      return true;
    }
  }
  // Do not pass the named event to the child. Its post-restore window checks
  // can outlive the capture owner and overlap the next follow request.
  Handle matched;
  if (follow.width) {
    matched.value = CreateOutputEvent(kFollowReady);
    if (!matched.value) {
      error = "Cannot reserve the virtual follow output";
      return false;
    }
  }
  Handle parent, stop, ready, restored;
  SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
  Handle reader, writer;
  if (follow.width) {
    if (!CreatePipe(&reader.value, &writer.value, &security, 0)) {
      reader.value = writer.value = nullptr;
      LOG_WARN("Virtual follow: resize channel unavailable, using separate display guards");
    } else {
      SetHandleInformation(writer.value, HANDLE_FLAG_INHERIT, 0);
    }
  }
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
  std::vector<HANDLE> inherited{parent.value, stop.value, ready.value, restored.value};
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
  command += L" " + std::to_wstring(VddTargetFrameRate());
  if (follow.width)
    command += L" " + std::to_wstring(follow.width) + L" " + std::to_wstring(follow.height);
  for (const auto& mode : viewport_modes) {
    if (mode == follow || !ValidVirtualFollowResolution(mode)) continue;
    command += L" " + std::to_wstring(mode.width) + L" " + std::to_wstring(mode.height);
  }
  if (reader.value) {
    inherited.push_back(reader.value);
    command += L" --resize-pipe " + std::to_wstring(reinterpret_cast<uintptr_t>(reader.value));
  }
  PROCESS_INFORMATION child{};
  bool fallback = false;
  bool ok = UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
      inherited.data(), inherited.size() * sizeof(HANDLE), nullptr, nullptr) &&
      CreatePrivacyCursorProcess(path.data(), command, startup, child, fallback);
  DeleteProcThreadAttributeList(startup.lpAttributeList);
  if (!ok) { error = "Cannot start Windows display recovery guard"; return false; }
  CloseHandle(child.hThread);
  process_ = child.hProcess;
  matched_ = std::exchange(matched.value, nullptr);
  updates_ = std::exchange(writer.value, nullptr);
  stop_ = stop.value;
  ready_ = ready.value;
  restored_ = restored.value;
  stop.value = ready.value = restored.value = nullptr;
  return true;
}

bool WindowsPrivacyDisplayOff::Replace(DisplayResolution follow,
                                       const std::vector<DisplayResolution>& viewport_modes) {
  FollowUpdate update{{follow.width, follow.height}, {}, VddTargetFrameRate()};
  if (!updates_ || !matched_ || !ValidVirtualFollowResolution(follow) ||
      viewport_modes.size() > update.viewports.size() ||
      WaitForSingleObject(matched_, 0) != WAIT_OBJECT_0) return false;
  const auto health = Poll();
  if (!health.failure.empty() || !health.ready) return false;
  for (size_t i = 0; i < viewport_modes.size(); ++i) {
    const auto mode = viewport_modes[i];
    if (!ValidVirtualFollowResolution(mode)) return false;
    update.viewports[i] = {mode.width, mode.height};
  }
  // Block new privacy admission before checking for an existing lease.
  // A request arriving after this check must wait for the next fresh frame.
  if (!ResetEvent(matched_)) return false;
  if (!ResetEvent(ready_) || WindowsPrivacyUsesVirtualFollow()) {
    SetEvent(ready_);
    SetEvent(matched_);
    return false;
  }
  DWORD bytes = 0;
  if (WriteFile(updates_, &update, sizeof(update), &bytes, nullptr) &&
      bytes == sizeof(update)) return true;
  SetEvent(ready_);
  SetEvent(matched_);
  return false;
}

void WindowsPrivacyDisplayOff::ConfirmFollowCapture() {
  if (matched_) SetEvent(matched_);
}

PrivacyHealth WindowsPrivacyDisplayOff::Poll() const {
  if (borrowed_) {
    Handle follow{OpenEventW(SYNCHRONIZE, FALSE, kFollowReady)};
    if (!follow.value) return {"Virtual follow ended during privacy", false};
    if (WaitForSingleObject(borrowed_, 0) != WAIT_OBJECT_0 ||
        WaitForSingleObject(follow.value, 0) != WAIT_OBJECT_0) {
      if (GetTickCount64() >= borrow_deadline_)
        return {"Cannot verify fullscreen isolation on the matched virtual display", false};
      return {{}, false, false};
    }
    if (GetWindowsPrivacyOutputState() != PrivacyOutputState::isolated)
      return {"Shared virtual display isolation interrupted", false};
    PrivacyHealth health;
    health.reusing_captured_output = true;
    return health;
  }
  DWORD code = 0;
  if (!GetExitCodeProcess(process_, &code) || code != STILL_ACTIVE)
    return {"Cannot maintain virtual display isolation (Windows error " + std::to_string(code) + ")", false};
  if (WaitForSingleObject(stop_, 0) == WAIT_OBJECT_0)
    return {"Windows display isolation interrupted", false};
  return {{}, false, WaitForSingleObject(ready_, 0) == WAIT_OBJECT_0};
}

void WindowsPrivacyDisplayOff::Stop(DWORD wait_ms) {
  if (borrowed_) {
    CloseHandle(std::exchange(borrowed_, nullptr));
    LOG_INFO("Privacy display: released shared output, keeping virtual follow");
    return;
  }
  if (!process_) return;
  if (updates_) CloseHandle(std::exchange(updates_, nullptr));
  if (matched_) CloseHandle(std::exchange(matched_, nullptr));
  SetEvent(stop_);
  HANDLE finished[] = {process_, restored_};
  const DWORD wait = WaitForMultipleObjects(2, finished, FALSE, wait_ms);
  if (wait != WAIT_OBJECT_0 && wait != WAIT_OBJECT_0 + 1) return;
  CloseHandle(process_); process_ = nullptr;
  CloseHandle(stop_); stop_ = nullptr;
  CloseHandle(ready_); ready_ = nullptr;
  CloseHandle(restored_); restored_ = nullptr;
}
}  // namespace crossdesk
