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

#include "../virtual_display/windows_display_layout.h"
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
constexpr wchar_t kFollowViewport[] = L"Local\\CrossDesk.VirtualFollowViewport";
using windows_display::Layout;
using windows_display::SameTarget;

LONG ApplySinglePath(DISPLAYCONFIG_PATH_INFO path, DISPLAYCONFIG_MODE_INFO* source,
                     UINT32 options, HANDLE (&watched)[2], const Layout* desktop = nullptr) {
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
    Layout request;
    request.paths.push_back(path);
    if (source) request.modes.push_back(*source);
    if (source && desktop) request.CopyExtension(*desktop);
    return request.Set(SDC_APPLY | flags);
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
                        VirtualDisplayMode size, HANDLE (&watched)[2], const Layout& desktop) {
  for (const auto& path : layout.paths) {
    if (!path.targetInfo.targetAvailable || !SameTarget(path.targetInfo, target)) continue;
    DISPLAYCONFIG_MODE_INFO mode{};
    mode.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
    mode.id = path.sourceInfo.id;
    mode.adapterId = path.sourceInfo.adapterId;
    mode.sourceMode.width = size.width;
    mode.sourceMode.height = size.height;
    mode.sourceMode.pixelFormat = DISPLAYCONFIG_PIXELFORMAT_32BPP;
    const LONG result = ApplySinglePath(path, &mode, 0, watched, &desktop);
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
  DISPLAYCONFIG_PATH_TARGET_INFO companion{};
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
        LOG_WARN("Privacy display: saved layout validation failed, method={} error={} saved=[{}]",
                 method, result, layout.Outputs());
      if (result == ERROR_ACCESS_DENIED || result == ERROR_NOT_SUPPORTED) break;
      if (mode == RestoreMode::exact && result != ERROR_GEN_FAILURE &&
          result != ERROR_BAD_CONFIGURATION) break;
    }
    return false;
  }

  // Windows can permute identical IDD connectors in the fullscreen
  // database (including a dormant extension). Accept only our connected
  // connectors there. The live desktop must still match the exact target,
  // independent source and geometry checked by Isolated and Matches.
  bool SavedIsolated(const Layout& saved) const {
    if (saved.paths.empty() || saved.paths.size() > 2) return false;
    return std::all_of(saved.paths.begin(), saved.paths.end(), [&](const auto& path) {
      const auto& output = path.targetInfo;
      if (!output.targetAvailable) return false;
      if (SameTarget(output, target)) return true;
      const auto instance = VddInstance(output);
      if (!_wcsicmp(instance.c_str(), kVddExtendedInstance)) return true;
      return companion.targetAvailable && SameTarget(output, companion) &&
             IsPrivacyVddInstance(instance.c_str()) && IsPrivacyVddInstance(VddInstance(target).c_str());
    });
  }

  // Replugging the same software adapter changes its LUID. Only rebind the
  // companion's original paths, never physical adapters or foreign IDDs.
  void Rebind(const DISPLAYCONFIG_PATH_TARGET_INFO& prior, const DISPLAYCONFIG_PATH_TARGET_INFO& next) {
    const auto rebind = [&](LUID& id) {
      if (id.HighPart == prior.adapterId.HighPart && id.LowPart == prior.adapterId.LowPart)
        id = next.adapterId;
    };
    for (auto& path : previous.paths) {
      rebind(path.sourceInfo.adapterId);
      rebind(path.targetInfo.adapterId);
    }
    for (auto& mode : previous.modes) rebind(mode.adapterId);
  }

  bool Confirm(const Layout& requested, HANDLE (&watched)[2], Layout& actual) const {
    Layout saved;
    // CCD may still report the previous database entry just after a hotplug.
    // Poll reads only, preserving the original snapshot across retries.
    for (int i = 0; i < 12; ++i) {
      if (WaitForMultipleObjects(2, watched, FALSE, i ? 75 : 0) != WAIT_TIMEOUT) return false;
      const bool live = actual.Read() && requested.Matches(actual);
      const bool isolated = saved.Read(QDC_DATABASE_CURRENT) && SavedIsolated(saved);
      if (live && isolated) {
        if (i || !saved.Isolated(target))
          LOG_INFO("Privacy display: verified after {} retries, live=[{}], saved=[{}]",
                   i, actual.Outputs(), saved.Outputs());
        return true;
      }
      if (!i || i == 11)
        LOG_WARN("Privacy display: verify attempt={} requested=[{}] live=[{}] saved=[{}]",
                 i + 1, requested.Outputs(), actual.Outputs(), saved.Outputs());
    }
    return false;
  }

  // The three software adapters have identical EDIDs. Saving two active
  // paths can make CCD synthesize a clone that includes a physical output.
  // Save the isolated primary only, then apply the extension session-locally.
  static LONG SaveIsolated(Layout layout) {
    auto primary = layout;
    primary.paths.resize(1);
    const auto result = primary.Set(SDC_APPLY | SDC_SAVE_TO_DATABASE);
    if (result != ERROR_SUCCESS || layout.paths.size() == 1) return result;
    return layout.Set(SDC_APPLY);
  }

  Result Isolate(const Layout& active, HANDLE (&watched)[2]) {
    target = active.paths.front().targetInfo;
    Layout database;
    bool validated = false;
    for (int attempt = 0; attempt < 4; ++attempt) {
      if (WaitForMultipleObjects(2, watched, FALSE, attempt ? 150 : 0) != WAIT_TIMEOUT)
        return Result::failed;
      Layout current;
      if (!current.Read() || !active.Matches(current)) {
        LOG_WARN("Privacy display: live layout changed during isolation, expected=[{}] live=[{}]",
                 active.Outputs(), current.Outputs());
        return Result::failed;
      }
      if (!database.Read(QDC_DATABASE_CURRENT)) continue;
      if (SavedIsolated(database)) {
        if (companion.targetAvailable) {
          LOG_INFO("Privacy display: checking isolated layout, live=[{}] saved=[{}]",
                   current.Outputs(), database.Outputs());
          // Windows can activate the saved companion after hotplug, even at
          // the same size. Keep the primary active until we explicitly switch
          // outputs. Retain the pair's previous layout for teardown.
          if (!database.Isolated(target) ||
              !active.SameDesktop(active.paths.front(), database, database.paths.front())) {
            validated = true;
            break;
          }
          previous = std::move(database);
        }
        return Result::isolated;
      }
      // Never overwrite a layout we cannot reapply to these connectors.
      if (ValidateSaved(database, attempt)) {
        validated = true;
        break;
      }
    }
    if (!validated) return Result::unavailable;
    if (WaitForMultipleObjects(2, watched, FALSE, 0) != WAIT_TIMEOUT) return Result::failed;
    const LONG result = SaveIsolated(active);
    if (result != ERROR_SUCCESS) {
      LOG_ERROR("Privacy display: cannot save isolated layout, error={}", result);
      return Result::failed;
    }
    previous = std::move(database);
    Layout verified;
    return Confirm(active, watched, verified) ? Result::isolated : Result::failed;
  }

  void Restore() {
    scale.Restore();
    RestoreDatabase();
  }

  void RestoreDatabase() {
    if (previous.paths.empty()) return;
    Layout current;
    for (int attempt = 0; attempt < 10; ++attempt) {
      if (attempt) Sleep(100);
      if (!current.Read(QDC_DATABASE_CURRENT)) continue;
      if (previous.Matches(current)) return;
      // A hotplug or an explicit settings change can select a different
      // database entry. Only undo our own single-output override.
      if (!SavedIsolated(current)) break;
      const auto mode = attempt % 2 == 0 ? restore_mode : RestoreMode::exact;
      if (SetSaved(previous, mode, SDC_APPLY) == ERROR_SUCCESS &&
          current.Read(QDC_DATABASE_CURRENT) && previous.Matches(current)) {
        LOG_INFO("Privacy display: verified restoration of {} saved paths", previous.paths.size());
        return;
      }
    }
    LOG_WARN("Privacy display: could not verify saved layout restoration, before=[{}] saved=[{}]",
             previous.Outputs(), current.Outputs());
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
  bool shared = false;
  bool extend = false;
  HANDLE release_extension = nullptr;

  VirtualDisplaySettings NextSettings(const VirtualDisplaySettings& previous,
                                      VirtualDisplayMode restore = {}) const {
    VirtualDisplaySettings result{mode, 0, viewports};
    // A resize can outlive the privacy request that first created this guard.
    result.allow_setup = false;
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
    remember(restore);
    remember(previous.mode);
    for (auto size : previous.viewport_modes) remember(size);
    for (auto size : previous.recent_modes) remember(size);
    return result;
  }
};

bool AcquireOutput(VirtualDisplayProvisioner& display, VirtualDisplaySettings settings,
                   HANDLE (&watched)[2], std::string& error) {
  Handle finished{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
  if (!finished.value) return false;
  display.PrepareAcquire();
  std::thread cancellation([&] {
    HANDLE handles[] = {finished.value, watched[0], watched[1]};
    if (WaitForMultipleObjects(3, handles, FALSE, INFINITE) != WAIT_OBJECT_0)
      display.RequestCancel();
  });
  const bool acquired = display.Acquire(settings, &error, /*for_privacy=*/true);
  SetEvent(finished.value);
  cancellation.join();
  return acquired;
}

// Windows selects a different fullscreen restore layout for each set of
// connected monitors. Prepare BOTH sets before admitting privacy. Privacy
// remains plugged for the whole session. Only PrivacyViewport is replaceable.
struct SharedViewport {
  VirtualDisplayProvisioner output;
  FullscreenLayout pair;
  Layout anchor;
  DISPLAYCONFIG_PATH_TARGET_INFO viewport{};
  Handle prepared;

  bool Verify(const DISPLAYCONFIG_PATH_TARGET_INFO& target, Layout& active) const {
    Layout saved;
    return active.Read() && active.Isolated(target) &&
           IsPrivacyVddInstance(VddInstance(target).c_str()) && saved.Read(QDC_DATABASE_CURRENT) &&
           (saved.Isolated(target) || (pair.SavedIsolated(active) && pair.SavedIsolated(saved))) &&
           active.SourceMode(active.paths.front());
  }

  // Reserve the original companion timing on every replacement, even if
  // normal window-size history would have evicted it before teardown.
  VirtualDisplayMode RestoreMode() const {
    if (!viewport.targetAvailable || !pair.previous.Isolated(viewport)) return {};
    const auto* source = pair.previous.SourceMode(pair.previous.paths.front());
    if (!source) return {};
    VirtualDisplayMode mode{int(source->sourceMode.width), int(source->sourceMode.height)};
    return ValidVirtualFollowResolution({mode.width, mode.height}) ? mode : VirtualDisplayMode{};
  }

  bool Attach(VirtualDisplaySettings settings, HANDLE (&watched)[2], Layout& all,
              std::string& error) {
    settings.viewport_output = true;
    if (!AcquireOutput(output, settings, watched, error)) return false;
    for (int i = 0; i < 10; ++i) {
      if (WaitForMultipleObjects(2, watched, FALSE, i ? 50 : 0) != WAIT_TIMEOUT) break;
      if (!all.Read(QDC_ALL_PATHS)) continue;
      const auto* second = all.VddPath(kVddViewportInstance);
      if (!second || SameTarget(second->targetInfo, anchor.paths.front().targetInfo)) continue;
      if (viewport.targetAvailable) pair.Rebind(viewport, second->targetInfo);
      viewport = second->targetInfo;
      pair.companion = viewport;
      return true;
    }
    error = "companion path not found";
    return false;
  }

  bool Prepare(const Layout& active, VirtualDisplaySettings settings, HANDLE (&watched)[2],
               Layout* first_viewport = nullptr) {
    anchor = active;
    const auto& target = anchor.paths.front().targetInfo;
    const auto* source = anchor.SourceMode(anchor.paths.front());
    if (!source || _wcsicmp(VddInstance(target).c_str(), kVddPrivacyInstance)) return false;
    // Privacy admission preflights the current size. When a resize itself
    // triggers preparation, provision the requested size on the first plug.
    if (!first_viewport)
      settings.mode = {int(source->sourceMode.width), int(source->sourceMode.height)};
    std::string error;
    Layout all, current;
    if (Attach(settings, watched, all, error)) {
      if (!anchor.SettleAfterPlug(watched)) {
        error = "cannot isolate original VDD";
      } else if (pair.Isolate(anchor, watched) != FullscreenLayout::Result::isolated) {
        error = "fullscreen layout not isolated";
      } else if (!Verify(target, current)) {
        error = "post-attach verification failed";
      } else {
        prepared.value = CreateOutputEvent(kFollowViewport);
        if (prepared.value) {
          if (first_viewport) *first_viewport = std::move(all);
          LOG_INFO("Virtual follow: prepared isolated viewport replacement, live=[{}] companion={}/{}",
                   current.Outputs(), viewport.adapterId.LowPart, viewport.id);
          return true;
        }
        error = "cannot reserve viewport event";
      }
    }
    // No claim has been acknowledged yet. Older brokers and drivers with
    // only one IDD can still share the original output for in-place changes.
    LOG_WARN("Virtual follow: isolated replacement unavailable, keeping single VDD ({})", error);
    Restore();
    return ((current.Read() && anchor.Matches(current)) || anchor.Apply()) &&
           Verify(target, current);
  }

  // Persist only a verified single virtual path. DXGI may restore the
  // database at any point, including between removal and re-enumeration.
  bool Select(Layout layout, Layout& active, HANDLE (&watched)[2]) {
    if (layout.paths.empty()) return false;
    const auto& target = layout.paths.front().targetInfo;
    if (!layout.Isolated(target)) return false;
    if (!IsPrivacyVddInstance(VddInstance(target).c_str()) ||
        FullscreenLayout::SaveIsolated(layout) != ERROR_SUCCESS) return false;
    pair.target = target;
    pair.companion = SameTarget(target, viewport) ? anchor.paths.front().targetInfo : viewport;
    // Confirm already checks both the exact live modes and the saved layout.
    // Recheck the device identity after the modeset, using that same snapshot.
    return pair.Confirm(layout, watched, active) && IsPrivacyVddInstance(VddInstance(target).c_str());
  }

  bool Recover(HANDLE (&watched)[2], DISPLAYCONFIG_PATH_TARGET_INFO& target, Layout& active) {
    // A failed eject, PnP notification or late modeset can make CCD
    // temporarily unavailable. Recover exclusively onto our permanent IDD.
    const auto& primary = anchor.paths.front().targetInfo;
    for (int attempt = 0; attempt < 10; ++attempt) {
      if (WaitForMultipleObjects(2, watched, FALSE, attempt ? 100 : 0) != WAIT_TIMEOUT)
        return false;
      if (Verify(primary, active) || Select(anchor, active, watched) ||
          (anchor.Apply() && Verify(primary, active))) {
        target = primary;
        return true;
      }
    }
    return false;
  }

  bool Replace(const VirtualDisplaySettings& settings, HANDLE (&watched)[2],
               DISPLAYCONFIG_PATH_TARGET_INFO& target, Layout& active, Layout all) {
    if (!prepared.value) return Verify(target, active);
    if (!Verify(target, active)) return Recover(watched, target, active);
    const auto primary = anchor.paths.front().targetInfo;
    if (all.paths.empty()) {
      pair.scale.Restore();
      if (SameTarget(primary, target)) {
        anchor = active;
      } else {
        anchor.CopyExtension(active);
        if (!Select(anchor, active, watched))
          return Verify(target, active) || Recover(watched, target, active);
      }
      target = primary;
      // Switch to the pre-verified single-output layout while the spare
      // adapter is unplugged. Keep the extension lease and its requested mode.
      if (anchor.paths.size() > 1) {
        auto single = anchor;
        single.paths.resize(1);
        if (!Select(single, active, watched)) return Recover(watched, target, active);
      }
      output.Release();
      if (output.NeedsRelease() || (!Verify(primary, active) && !Recover(watched, target, active)))
        return Recover(watched, target, active);
      if (WaitForMultipleObjects(2, watched, FALSE, 0) != WAIT_TIMEOUT) return false;
    }
    std::string error;
    Layout candidate;
    if (!all.paths.empty() || Attach(settings, watched, all, error)) {
      // A remembered single-IDD topology may activate the new companion
      // as soon as it arrives. Only proceed if both layouts are still
      // confined to our two devices. The final live target remains exact.
      if (!Verify(primary, active) && !Verify(viewport, active) && !Recover(watched, target, active)) {
        error = "primary not isolated after replug";
      } else if (!IsolateAtExactMode(all, viewport, settings.mode, watched, anchor)) {
        error = "driver declined mode";
      } else if (!candidate.Read() || !candidate.Isolated(viewport)) {
        error = "new output not isolated";
      } else {
        const auto* source = candidate.SourceMode(candidate.paths.front());
        if (!source || source->sourceMode.width != UINT32(settings.mode.width) ||
            source->sourceMode.height != UINT32(settings.mode.height)) {
          error = "driver substituted mode";
        } else if (!Select(candidate, active, watched)) {
          error = "cannot save isolated viewport";
        } else {
          target = viewport;
          pair.scale.Apply(settings.scale_percent, &target);
          LOG_INFO("Virtual follow: isolated viewport replaced at {}x{}",
                   settings.mode.width, settings.mode.height);
          return Verify(target, active) || Recover(watched, target, active);
        }
      }
    }
    LOG_WARN("Virtual follow: cannot apply {}x{}, retaining isolated primary VDD ({}) live=[{}]",
             settings.mode.width, settings.mode.height, error, active.Outputs());
    // Never restore the physical layout to satisfy a failed resize.
    return Recover(watched, target, active);
  }

  void Restore() {
    prepared.Close();
    if (output.active()) {
      pair.Restore();
      Layout current;
      if (current.Read() && current.Isolated(viewport)) anchor.Apply();
    }
    output.Release();
    pair = {};
    viewport = {};
  }
};

struct FollowUpdates {
  HANDLE reader = nullptr;
  FollowUpdate next{};
  SharedViewport shared;
  VirtualDisplayProvisioner extension;
  bool extended = false;
  std::optional<DISPLAYCONFIG_PATH_TARGET_INFO> retired_extension;

  // Plug the optional connector before acknowledging privacy. Windows
  // selects a different saved desktop on hotplug, which could otherwise
  // bring a physical panel back while privacy is already on.
  bool ReserveExtension(Layout& active, HANDLE (&watched)[2], FullscreenLayout& fullscreen,
                        FullscreenLayout::Result& isolation) {
    if (extension.active() || active.VddPath(kVddExtendedInstance)) return true;
    // Undo our temporary override while the original set of connectors
    // still exists. A hotplug selects a different database entry.
    fullscreen.RestoreDatabase();
    fullscreen.previous = {};
    VirtualDisplaySettings settings{kDefaultVirtualDisplayMode};
    settings.extended_output = true;
    std::string error;
    if (!AcquireOutput(extension, settings, watched, error)) {
      LOG_WARN("Virtual display: no spare extension connector: {}", error);
      extension.Release();
    }
    if (!active.SettleAfterPlug(watched)) return false;
    isolation = fullscreen.Isolate(active, watched);
    return isolation != FullscreenLayout::Result::failed;
  }

  bool Extend(Layout& active, HANDLE (&watched)[2]) {
    Layout result;
    if (!extension.active() || !active.Extend(result, [&] {
          return WaitForMultipleObjects(2, watched, FALSE, 0) != WAIT_TIMEOUT;
        }) || !result.Isolated(active.paths.front().targetInfo)) return false;
    // The permanent anchor is also the recovery path during a replug.
    if (shared.prepared.value) {
      if (SameTarget(shared.anchor.paths.front().targetInfo, active.paths.front().targetInfo))
        shared.anchor = result;
      else
        shared.anchor.CopyExtension(result);
    }
    extended = true;
    active = std::move(result);
    LOG_INFO("Virtual display: extended isolated desktop [{}]", active.Outputs());
    return true;
  }

  // Only Extended changes its mode table. The permanent primary and its
  // companion stay connected, including when the primary is on the spare.
  bool ResizeExtension(Layout& active, HANDLE (&watched)[2], FullscreenLayout& fullscreen,
                       const FollowUpdate& update) {
    const auto* path = active.VddPath(kVddExtendedInstance);
    const auto* mode = path ? active.SourceMode(*path) : nullptr;
    if (!mode || !update.release_extension) return true;
    const VirtualDisplayMode prior{int(mode->sourceMode.width), int(mode->sourceMode.height)};
    const auto previous = path->targetInfo;
    const auto target = active.paths.front().targetInfo;
    auto desktop = active;
    desktop.paths.resize(1);
    if (!shared.Select(desktop, active, watched)) return shared.Verify(target, active);
    // CCD validates every supplied mode, even unused rows for a retired adapter.
    desktop = active;
    // An extension created before isolation can belong to the original
    // GUI worker. Transfer ownership only after its path is off the desktop.
    if (!SetEvent(update.release_extension)) return false;
    if (!retired_extension) retired_extension = previous;
    if (extension.active()) extension.Release();
    Layout all;
    for (int i = 0; i < 160; ++i) {
      if (WaitForMultipleObjects(2, watched, FALSE, 50) != WAIT_TIMEOUT) return false;
      if (all.Read(QDC_ALL_PATHS) && !all.VddPath(kVddExtendedInstance)) break;
    }
    shared.anchor.paths.resize(1);
    if (!desktop.SettleAfterPlug(watched)) return false;
    for (const auto size : {update.mode, prior}) {
      VirtualDisplaySettings settings{size};
      settings.extended_output = true;
      std::string error;
      if (AcquireOutput(extension, settings, watched, error) && desktop.SettleAfterPlug(watched)) {
        Layout result;
        if (desktop.Extend(result, [&] {
              return WaitForMultipleObjects(2, watched, FALSE, 0) != WAIT_TIMEOUT;
            }, size) && result.Isolated(target)) {
          const auto& output = result.paths.back().targetInfo;
          shared.pair.Rebind(previous, output);
          fullscreen.Rebind(previous, output);
          shared.anchor.CopyExtension(result);
          extended = true;
          active = std::move(result);
          LOG_INFO("Virtual display: resized isolated extension [{}]", active.Outputs());
          return true;
        }
      }
      LOG_WARN("Virtual display: extension mode {}x{} unavailable: {}", size.width, size.height, error);
      extension.Release();
    }
    // A failed extension must never cause a shared primary to be retired.
    return desktop.Apply() && shared.Verify(target, active);
  }

  bool Receive() {
    DWORD available = 0, bytes = 0;
    FollowUpdate update{};
    if (!reader || !PeekNamedPipe(reader, nullptr, 0, nullptr, &available, nullptr) ||
        available < sizeof(update) || !ReadFile(reader, &update, sizeof(update), &bytes, nullptr) ||
        bytes != sizeof(update) || !IsVideoFrameRate(update.fps) ||
        ((!update.extend || update.mode.width || update.mode.height) &&
         !ValidVirtualFollowResolution({update.mode.width, update.mode.height})))
      return false;
    for (const auto& mode : update.viewports) {
      if ((mode.width || mode.height) && !ValidVirtualFollowResolution({mode.width, mode.height}))
        return false;
    }
    next = update;
    return true;
  }
};

DWORD HoldIsolatedDisplay(DISPLAYCONFIG_PATH_TARGET_INFO target, VirtualDisplaySettings settings,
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
  bool prepare_companion = updates && updates->reader;
  Layout observed;
  while (WaitForMultipleObjects(2, watched, FALSE, 100) == WAIT_TIMEOUT) {
    if (!observed.Read()) return ERROR_INVALID_STATE;
    if (observed.Isolated(target) && observed.paths.size() >= active.paths.size()) {
      std::swap(active, observed);
    } else {
      // Leaving exclusive fullscreen can load the single-IDD database
      // entry. Reapply the last verified desktop only if every remaining
      // output is ours. Never accept a newly attached physical path.
      if (!ResetEvent(state) || !active.Isolated(target) ||
          !(fullscreen.SavedIsolated(observed) ||
            (updates && updates->shared.prepared.value && updates->shared.pair.SavedIsolated(observed))) ||
          !active.Apply() || !SetEvent(state)) return ERROR_INVALID_STATE;
    }
    if (updates && WaitForSingleObject(ready, 0) == WAIT_TIMEOUT) {
      if (!updates->Receive()) continue;
      if (updates->next.extend && updates->next.mode.width) {
        const auto requested = std::exchange(updates->next, FollowUpdate{});
        Handle release{requested.release_extension};
        if (!ResetEvent(state)) return GetLastError();
        if (!updates->shared.prepared.value && !WindowsPrivacyUsesVirtualFollow() &&
            isolation == Result::isolated) {
          if (!updates->shared.Prepare(active, settings, watched)) return ERROR_INVALID_STATE;
          prepare_companion = false;
        }
        if (updates->shared.prepared.value && active.VddPath(kVddExtendedInstance) &&
            !updates->ResizeExtension(active, watched, fullscreen, requested)) return ERROR_INVALID_STATE;
        if (!SetEvent(state) || !SetEvent(ready)) return GetLastError();
        continue;
      }
      if (updates->next.extend) {
        updates->next = {};
        if (!ResetEvent(state)) return GetLastError();
        if (!WindowsPrivacyUsesVirtualFollow() &&
            !updates->ReserveExtension(active, watched, fullscreen, isolation)) return ERROR_INVALID_STATE;
        if (!updates->Extend(active, watched)) {
          LOG_WARN("Virtual display: cannot extend the isolated desktop");
          Layout current;
          if (!(current.Read() && active.Matches(current)) && !active.Apply()) return ERROR_INVALID_STATE;
        }
        if (!SetEvent(state) || !SetEvent(ready)) return GetLastError();
        continue;
      }
      if (!ResetEvent(state)) return GetLastError();
      auto next = updates->next.NextSettings(settings, updates->shared.RestoreMode());
      next.scale_percent = settings.scale_percent;
      SetVddTargetFrameRate(updates->next.fps);
      Layout first_viewport;
      if (!updates->next.shared && !updates->shared.prepared.value) {
        // Keep both live displays in place while sizing the spare. Without
        // an extension or a spare, use the ordinary single-IDD swap below.
        if (active.paths.size() == 1 || isolation != Result::isolated) return ERROR_SUCCESS;
        if (!updates->shared.Prepare(active, next, watched, &first_viewport))
          return ERROR_INVALID_STATE;
        if (!updates->shared.prepared.value) return ERROR_SUCCESS;
        prepare_companion = false;
      }
      updates->next = {};
      bool isolated = updates->shared.Replace(next, watched, target, active, std::move(first_viewport));
      if (!isolated && WindowsPrivacyUsesVirtualFollow())
        LOG_WARN("Virtual follow: waiting for isolation before resuming capture");
      // A temporarily inaccessible CCD database must not send a shared
      // resize through the physical teardown path. Stay cancellable even
      // when the active desktop is locked or the driver is still settling.
      while (!isolated && WindowsPrivacyUsesVirtualFollow() &&
             WaitForMultipleObjects(2, watched, FALSE, 500) == WAIT_TIMEOUT)
        isolated = updates->shared.Recover(watched, target, active);
      // A disconnect during PnP is still an ordinary stop. Let the original
      // guard honor a pending lock/restore hold before touching any panel.
      if (WaitForMultipleObjects(2, watched, FALSE, 0) != WAIT_TIMEOUT) return ERROR_SUCCESS;
      if (!isolated) return ERROR_INVALID_STATE;
      const auto& actual = active.SourceMode(active.paths.front())->sourceMode;
      next.mode = {int(actual.width), int(actual.height)};
      settings = next;
      if (!SetEvent(state) || !SetEvent(ready)) return GetLastError();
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
    if (isolation == Result::isolated && prepare_companion) {
      prepare_companion = false;
      if (!ResetEvent(state)) return GetLastError();
      if (!updates->ReserveExtension(active, watched, fullscreen, isolation) ||
          isolation != Result::isolated) return ERROR_INVALID_STATE;
      const bool prepared = updates->shared.Prepare(active, settings, watched);
      if (WaitForMultipleObjects(2, watched, FALSE, 0) != WAIT_TIMEOUT) return ERROR_SUCCESS;
      if (!prepared || !active.Read() || !active.Isolated(target)) return ERROR_INVALID_STATE;
      if (!SetEvent(state)) return GetLastError();
    }
    Layout saved, confirmed;
    if (isolation == Result::isolated && saved.Read(QDC_DATABASE_CURRENT) &&
        (fullscreen.SavedIsolated(saved) || (updates->shared.prepared.value &&
                                    updates->shared.pair.SavedIsolated(saved))) &&
        confirmed.Read() && confirmed.Isolated(target) &&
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
                     const VirtualDisplaySettings& follow, FollowUpdates& updates, const Layout& original) {
  Layout active;
  if (!active.Read(QDC_ALL_PATHS)) return ERROR_BAD_CONFIGURATION;
  const auto* target = active.VddPath(kVddHeadlessInstance);  // Only borrow our own headless output.
  // Snapshot the physical desktop before a plug or isolation can change it.
  auto settings = follow;
  const auto physical = QueryAttachedPhysicalDisplayMode(nullptr, &settings.scale_percent);
  const bool have_physical = physical.width > 0;
  if (follow.mode.width) {
    // Never borrow or resize a headless session for automatic matching.
    if (!have_physical || target) return ERROR_INVALID_STATE;
  } else {
    settings.mode = physical;
  }
  const bool choose_resolution = have_physical || !target || !(target->flags & DISPLAYCONFIG_PATH_ACTIVE);
  if (choose_resolution && !have_physical) settings = ResolveVirtualDisplaySettings(false);
  const auto requested = settings.mode;
  const auto isolate_exact = [&]() -> DWORD {
    const auto isolated = target->targetInfo;
    if (!IsolateAtExactMode(active, isolated, requested, watched, original)) return ERROR_BAD_CONFIGURATION;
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
    const bool acquired = AcquireOutput(display, settings, watched, error);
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
  const LONG result = ApplySinglePath(selected, &mode, SDC_ALLOW_CHANGES, watched, &original);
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
  VirtualDisplaySettings follow;
  if (argc >= 10 && !std::strcmp(argv[argc - 1], "--no-vdd-setup")) {
    follow.allow_setup = false;
    --argc;
  }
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
  // A previous guard can have released its outputs but still be repairing
  // window placements. Wait for that snapshot to finish on rapid reconnect.
  Handle owner;
  const auto until = GetTickCount64() + 5000;
  for (;;) {
    owner.value = CreateMutexW(nullptr, TRUE, L"Local\\CrossDesk.PrivacyDisplayOff");
    if (owner.value && GetLastError() != ERROR_ALREADY_EXISTS) break;
    owner.Close();
    if (GetTickCount64() >= until ||
        (follow.mode.width && GetWindowsPrivacyOutputState() != PrivacyOutputState::inactive))
      return ERROR_BUSY;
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
                            fullscreen, follow, updates, original);
    if (updates.retired_extension) {
      const auto retired = *updates.retired_extension;
      original.paths.erase(std::remove_if(original.paths.begin(), original.paths.end(),
          [&](const auto& path) { return SameTarget(retired, path.targetInfo); }), original.paths.end());
      updates.retired_extension.reset();
    }
    if (updates.extended || original.VddPath(kVddExtendedInstance)) {
      Layout live;
      if (live.Read()) original.CopyExtension(live);
    }
    if (result != ERROR_SUCCESS || !updates.next.mode.width) break;
    // Keep the isolation event alive (but unsignalled) throughout the swap.
    // The capturer stays on the same logical slot. Neither the user window
    // snapshot nor the baseline signal timing is taken from an interim mode.
    ResetEvent(state.value);
    const auto started = GetTickCount64();
    updates.shared.Restore();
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
    const bool reapply = !physical.Read() || !original.SamePhysicalDesktop(physical);
    if (reapply && !original.Apply() && !original.SettleAfterPlug(watched)) {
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
  updates.shared.Restore();
  fullscreen.Restore();
  if (!updates.extended) updates.extension.Release();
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
  const bool released = !display.NeedsRelease() && !updates.shared.output.NeedsRelease();
  if (released) {
    renew.Close();
    restore.Close();
    state.Close();
    // Resume physical capture immediately. Keep only the snapshot lock so
    // the next guard cannot save transient Restore Down coordinates.
    SetEvent(restored_event);
  }
  for (;;) {
    // The final controller may disconnect before window recovery finishes.
    if (updates.extended && !PeekNamedPipe(updates.reader, nullptr, 0, nullptr, nullptr, nullptr)) {
      updates.extension.Release();
      updates.extended = false;
    }
    const bool checking_maximized = restored && maximized.Poll();
    if (released && !checking_maximized) owner.Close();
    // A delayed reopen must not hold up the next session or outlive the
    // capture owner. The primary guard no longer owns the desktop here.
    const bool watching = released && restored && !checking_maximized && maximized.PollReopened();
    if (!checking_maximized && !settling && !watching) break;
    if (watching && !settling) {
      if (WaitForSingleObject(watched[0], 200) != WAIT_TIMEOUT) break;
    } else {
      Sleep(100);
    }
    if (!owner.value && GetWindowsPrivacyOutputState() != PrivacyOutputState::inactive) {
      LOG_INFO("Window recovery: superseded by another privacy session");
      break;
    }
    settling = windows.Poll();
  }
  // The control pipe has a second writer only while the session owns
  // this extension. A parent exit also releases it without a stop message.
  owner.Close();
  if (updates.extended && released) {
    while (PeekNamedPipe(updates.reader, nullptr, 0, nullptr, nullptr, nullptr) &&
           WaitForSingleObject(watched[0], 200) == WAIT_TIMEOUT) {}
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

bool WindowsPrivacyDisplayOff::StartPrivacy(std::string& error, bool require_shared) {
  Handle existing{OpenEventW(SYNCHRONIZE, FALSE, kFollowReady)};
  if (!existing.value && !require_shared) return Start(error, {}, /*allow_setup=*/true);
  if (!existing.value || active() || !(borrowed_ = CreateOutputEvent(kFollowPrivacy))) {
    error = "Cannot claim the matched virtual display";
    return false;
  }
  borrow_deadline_ = GetTickCount64() + 20000;
  LOG_INFO("Privacy display: requesting reuse of the virtual follow guard");
  return true;
}

bool WindowsPrivacyDisplayOff::Start(std::string& error, DisplayResolution follow, bool allow_setup,
                                     const std::vector<DisplayResolution>& viewport_modes) {
  if (active() || (follow.width && !ValidVirtualFollowResolution(follow)) ||
      viewport_modes.size() > VddViewportModes{}.size() ||
      (!follow.width && !viewport_modes.empty())) {
    error = "Invalid display guard request";
    return false;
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
      LOG_WARN("Virtual follow: resize channel unavailable, limited to advertised modes");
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
  if (!allow_setup) command += L" --no-vdd-setup";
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
                                       const std::vector<DisplayResolution>& viewport_modes,
                                       bool shared) {
  FollowUpdate update{{follow.width, follow.height}, {}, VddTargetFrameRate(), shared};
  if (!updates_ || !matched_ || !ValidVirtualFollowResolution(follow) ||
      viewport_modes.size() > update.viewports.size() ||
      WaitForSingleObject(matched_, 0) != WAIT_OBJECT_0) return false;
  const auto health = Poll();
  if (!health.failure.empty() || !health.ready) return false;
  Handle companion{shared ? OpenEventW(SYNCHRONIZE, FALSE, kFollowViewport) : nullptr};
  if (shared && !companion.value) return false;
  for (size_t i = 0; i < viewport_modes.size(); ++i) {
    const auto mode = viewport_modes[i];
    if (!ValidVirtualFollowResolution(mode)) return false;
    update.viewports[i] = {mode.width, mode.height};
  }
  // Block new privacy admission before checking for an existing lease.
  // A request arriving after this check must wait for the next fresh frame.
  if (!ResetEvent(matched_)) return false;
  const bool reset = ResetEvent(ready_);
  Handle claim{OpenEventW(SYNCHRONIZE, FALSE, kFollowPrivacy)};
  const bool confirmed = claim.value && WaitForSingleObject(claim.value, 0) == WAIT_OBJECT_0;
  if (!reset || (shared ? !confirmed : claim.value != nullptr)) {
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

std::shared_ptr<void> WindowsPrivacyDisplayOff::Extend(DisplayResolution size,
                                                      std::shared_ptr<void>* handoff) {
  if (!updates_ || !matched_ || WaitForSingleObject(matched_, 0) != WAIT_OBJECT_0 ||
      WaitForSingleObject(ready_, 0) != WAIT_OBJECT_0) return {};
  HANDLE lease = nullptr;
  if (!DuplicateHandle(GetCurrentProcess(), updates_, GetCurrentProcess(), &lease, 0,
                       FALSE, DUPLICATE_SAME_ACCESS)) return {};
  std::shared_ptr<void> extension(lease, CloseHandle);
  FollowUpdate update{};
  update.extend = true;
  update.mode = {size.width, size.height};
  update.fps = VddTargetFrameRate();
  DWORD bytes = 0;
  // Extension activation never replaces the captured primary. Its
  // completion must not depend on the requesting viewer still being here.
  if (size.width) {
    if (!ValidVirtualFollowResolution(size) || !handoff) return {};
    handoff->reset(CreateEventW(nullptr, TRUE, FALSE, nullptr), CloseHandle);
    if (!*handoff || !DuplicateHandle(GetCurrentProcess(), handoff->get(), process_,
                                     &update.release_extension, EVENT_MODIFY_STATE, FALSE, 0)) return {};
  }
  if (ResetEvent(ready_)) {
    if (WriteFile(updates_, &update, sizeof(update), &bytes, nullptr) && bytes == sizeof(update))
      return extension;
    SetEvent(ready_);
  }
  if (update.release_extension) {
    // The guard never received its event handle.
    HANDLE local = nullptr;
    if (DuplicateHandle(process_, update.release_extension, GetCurrentProcess(), &local,
                        0, FALSE, DUPLICATE_CLOSE_SOURCE | DUPLICATE_SAME_ACCESS))
      CloseHandle(local);
  }
  return {};
}

void WindowsPrivacyDisplayOff::ConfirmFollowCapture() {
  if (matched_) SetEvent(matched_);
}

PrivacyHealth WindowsPrivacyDisplayOff::Poll() {
  if (borrowed_) {
    Handle follow{OpenEventW(SYNCHRONIZE, FALSE, kFollowReady)};
    if (!follow.value) return {"Virtual follow ended during privacy", false};
    const bool claimed = WaitForSingleObject(borrowed_, 0) == WAIT_OBJECT_0;
    const auto output = GetWindowsPrivacyOutputState();
    const bool matched = WaitForSingleObject(follow.value, 0) == WAIT_OBJECT_0;
    if (claimed && borrowed_ready_ && output != PrivacyOutputState::inactive &&
        (!matched || output == PrivacyOutputState::transitioning)) {
      // The guard retains the isolated primary. Do not apply the initial
      // admission deadline to later changes of the shared viewport.
      return {{}, false, false, true};
    }
    if (!claimed || !matched) {
      if (GetTickCount64() >= borrow_deadline_)
        return {"Cannot verify fullscreen isolation on the matched virtual display", false};
      return {{}, false, false};
    }
    // The capture owner may have signalled follow between the two reads.
    // In that case the earlier output snapshot can still be transitioning.
    if (output != PrivacyOutputState::isolated &&
        GetWindowsPrivacyOutputState() != PrivacyOutputState::isolated)
      return {"Shared virtual display isolation interrupted", false};
    PrivacyHealth health;
    borrowed_ready_ = true;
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
    borrowed_ready_ = false;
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
