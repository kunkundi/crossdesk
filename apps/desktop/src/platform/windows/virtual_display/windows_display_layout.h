/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-26
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _WINDOWS_DISPLAY_LAYOUT_H_
#define _WINDOWS_DISPLAY_LAYOUT_H_

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

#include "rd_log.h"
#include "vdd_display.h"

namespace crossdesk::windows_display {

inline constexpr UINT32 kSuppliedPaths = SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_VIRTUAL_MODE_AWARE;

inline bool SameTarget(const DISPLAYCONFIG_PATH_TARGET_INFO& a, const DISPLAYCONFIG_PATH_TARGET_INFO& b) {
  return a.id == b.id && a.adapterId.LowPart == b.adapterId.LowPart &&
         a.adapterId.HighPart == b.adapterId.HighPart;
}

inline bool SameRefresh(const DISPLAYCONFIG_RATIONAL& expected, const DISPLAYCONFIG_RATIONAL& actual) {
  if (!expected.Numerator || !expected.Denominator) return true;
  if (!actual.Numerator || !actual.Denominator) return false;
  // Accept equivalent fractions and small rounding errors, not 59.94 vs 60.
  return std::abs(double(expected.Numerator) / expected.Denominator -
                  double(actual.Numerator) / actual.Denominator) < 0.01;
}

inline bool SameRegion(const RECTL& a, const RECTL& b) {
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
    if (!ReadWindowsDisplayConfig(flags | QDC_VIRTUAL_MODE_AWARE, paths, modes) || paths.empty())
      return false;
    // CCD can enumerate the extension first after a modeset. Keep the
    // desktop at the origin first, without changing any CCD mode indices.
    if (paths.size() == 2 && flags != QDC_ALL_PATHS &&
        !_wcsicmp(VddInstance(paths.front().targetInfo).c_str(), kVddExtendedInstance))
      std::swap(paths.front(), paths.back());
    return true;
  }

  const DISPLAYCONFIG_PATH_INFO* ConnectedPathTo(const DISPLAYCONFIG_PATH_TARGET_INFO& target) const {
    const auto it = std::find_if(paths.begin(), paths.end(), [&](const auto& path) {
      return path.targetInfo.targetAvailable && SameTarget(path.targetInfo, target);
    });
    return it == paths.end() ? nullptr : &*it;
  }

  bool Isolated(const DISPLAYCONFIG_PATH_TARGET_INFO& target) const {
    if (paths.empty() || !SameTarget(paths.front().targetInfo, target) ||
        !paths.front().targetInfo.targetAvailable) return false;
    if (paths.size() == 1) return true;
    if (paths.size() != 2 || !paths.back().targetInfo.targetAvailable ||
        _wcsicmp(VddInstance(paths.back().targetInfo).c_str(), kVddExtendedInstance)) return false;
    const auto* main = SourceMode(paths.front());
    const auto* extra = SourceMode(paths.back());
    return main && extra && main->sourceMode.position.x == 0 && main->sourceMode.position.y == 0 &&
           extra->sourceMode.position.x >= LONG(main->sourceMode.width) &&
           extra->sourceMode.width && extra->sourceMode.height;
  }

  // Build a supplied source for an independent IDD. Inactive paths have
  // no mode indices. Never copy indices between different CCD snapshots.
  void AppendExtension(DISPLAYCONFIG_PATH_INFO path, VirtualDisplayMode size) {
    DISPLAYCONFIG_MODE_INFO mode{};
    mode.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
    mode.id = path.sourceInfo.id;
    mode.adapterId = path.sourceInfo.adapterId;
    mode.sourceMode.width = size.width;
    mode.sourceMode.height = size.height;
    mode.sourceMode.pixelFormat = DISPLAYCONFIG_PIXELFORMAT_32BPP;
    for (const auto& existing : paths) {
      if (const auto* source = SourceMode(existing))
        mode.sourceMode.position.x = std::max(mode.sourceMode.position.x,
            source->sourceMode.position.x + LONG(source->sourceMode.width));
    }
    path.flags |= DISPLAYCONFIG_PATH_ACTIVE;
    path.sourceInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
    if (path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE)
      path.sourceInfo.sourceModeInfoIdx = UINT32(modes.size());
    else
      path.sourceInfo.modeInfoIdx = UINT32(modes.size());
    path.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
    path.targetInfo.refreshRate = {};
    path.targetInfo.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_UNSPECIFIED;
    modes.push_back(mode);
    paths.push_back(path);
  }

  void CopyExtension(const Layout& from) {
    const auto* path = from.VddPath(kVddExtendedInstance);
    const auto* mode = path ? from.SourceMode(*path) : nullptr;
    if (!mode) return;
    // Users can resize the extension while the primary is on the spare
    // connector. Carry that size back to the anchor and physical desktop.
    if (const auto* existing = VddPath(kVddExtendedInstance)) {
      const auto* before = SourceMode(*existing);
      if (SameTarget(existing->targetInfo, path->targetInfo) && before &&
          (before->sourceMode.width == mode->sourceMode.width &&
           before->sourceMode.height == mode->sourceMode.height)) return;
      paths.erase(paths.begin() + (existing - paths.data()));
    }
    AppendExtension(*path, {int(mode->sourceMode.width), int(mode->sourceMode.height)});
  }

  std::string Outputs() const {
    std::string result;
    for (const auto& path : paths) {
      const auto& to = path.targetInfo;
      const auto instance = VddInstance(to);
      if (!result.empty()) result += ", ";
      result += !_wcsicmp(instance.c_str(), kVddPrivacyInstance) ? "Privacy" :
                !_wcsicmp(instance.c_str(), kVddViewportInstance) ? "Viewport" :
                !_wcsicmp(instance.c_str(), kVddExtendedInstance) ? "Extended" : "other";
      result += "@" + std::to_string(to.adapterId.HighPart) + "/" +
                std::to_string(to.adapterId.LowPart) + "/" + std::to_string(to.id);
      if (!to.targetAvailable) result += "(unavailable)";
      if (const auto* source = SourceMode(path))
        result += " " + std::to_string(source->sourceMode.width) + "x" +
                  std::to_string(source->sourceMode.height);
    }
    return result.empty() ? "none" : result;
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

  // Activate only the new connector. Windows may have loaded a saved
  // single-monitor or clone layout instead of extending the desktop.
  bool Extend(Layout& applied, const std::function<bool()>& cancelled,
              VirtualDisplayMode size = kDefaultVirtualDisplayMode) const {
    if (VddPath(kVddExtendedInstance)) return false;
    Layout all;
    if (!all.Read(QDC_ALL_PATHS)) return false;
    for (const auto& path : all.paths) {
      if (!path.targetInfo.targetAvailable ||
          _wcsicmp(VddInstance(path.targetInfo).c_str(), kVddExtendedInstance)) continue;
      auto request = *this;
      request.AppendExtension(path, size);
      if (cancelled()) return false;
      const auto status = request.Set(SDC_APPLY);
      if (status == ERROR_SUCCESS && applied.Read() && request.Matches(applied) &&
          !FindExtendedVddDeviceName().empty()) return true;
      LOG_WARN("Extended display: failed to apply [{}], error={}, actual=[{}]",
               request.Outputs(), status, applied.Outputs());
    }
    return false;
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
      if (!found || !SameDesktop(path, actual, *found)) return false;
      const auto* target = TargetMode(path);
      // A newly activated extension has no saved signal timing.
      if (!target && !_wcsicmp(VddInstance(path.targetInfo).c_str(), kVddExtendedInstance)) continue;
      if (path.targetInfo.scaling != found->targetInfo.scaling) return false;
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

  // CCD reports a connected IDD before Windows has finished restoring
  // its saved desktop. Recheck the exact sources after the last modeset.
  bool SettleAfterPlug(HANDLE (&watched)[2]) {
    Layout live;
    for (int attempt = 0; attempt < 10; ++attempt) {
      if (WaitForMultipleObjects(2, watched, FALSE, 100) != WAIT_TIMEOUT) return false;
      if (!(live.Read() && Matches(live)) && !Apply()) continue;
      if (WaitForMultipleObjects(2, watched, FALSE, 100) != WAIT_TIMEOUT) return false;
      if (live.Read() && Matches(live)) return true;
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

}  // namespace crossdesk::windows_display

#endif
