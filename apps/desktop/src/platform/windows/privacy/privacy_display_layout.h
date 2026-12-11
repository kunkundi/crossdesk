#pragma once

#include <Windows.h>

#include <algorithm>
#include <vector>

#include "../virtual_display/usbmmidd_virtual_display.h"

namespace crossdesk::privacy_display_detail {

inline bool SameTarget(const DISPLAYCONFIG_PATH_TARGET_INFO& a,
                       const DISPLAYCONFIG_PATH_TARGET_INFO& b) {
  return a.id == b.id && a.adapterId.LowPart == b.adapterId.LowPart &&
         a.adapterId.HighPart == b.adapterId.HighPart;
}

inline void SetSingleSourceMode(DISPLAYCONFIG_PATH_INFO& path) {
  if (path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE) {
    path.sourceInfo.cloneGroupId = DISPLAYCONFIG_PATH_CLONE_GROUP_INVALID;
    path.sourceInfo.sourceModeInfoIdx = 0;
    path.targetInfo.desktopModeInfoIdx = DISPLAYCONFIG_PATH_DESKTOP_IMAGE_IDX_INVALID;
    path.targetInfo.targetModeInfoIdx = DISPLAYCONFIG_PATH_TARGET_MODE_IDX_INVALID;
  } else {
    path.sourceInfo.modeInfoIdx = 0;
    path.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
  }
}

struct Layout {
  std::vector<DISPLAYCONFIG_PATH_INFO> paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes;

  const DISPLAYCONFIG_MODE_INFO* SourceMode(const DISPLAYCONFIG_PATH_INFO& path) const {
    const auto index = path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE
                           ? path.sourceInfo.sourceModeInfoIdx : path.sourceInfo.modeInfoIdx;
    if (index >= modes.size() || modes[index].infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE)
      return nullptr;
    return &modes[index];
  }

  bool Read(UINT32 flags = QDC_ONLY_ACTIVE_PATHS) {
    flags |= QDC_VIRTUAL_MODE_AWARE;
    for (int retry = 0; retry < 4; ++retry) {
      UINT32 p = 0, m = 0;
      if (GetDisplayConfigBufferSizes(flags, &p, &m) || !p) return false;
      paths.resize(p);
      modes.resize(m);
      const LONG result = QueryDisplayConfig(flags, &p, paths.data(), &m, modes.data(), nullptr);
      if (result == ERROR_INSUFFICIENT_BUFFER) continue;
      if (result != ERROR_SUCCESS || !p) return false;
      paths.resize(p);
      modes.resize(m);
      return true;
    }
    return false;
  }

  const DISPLAYCONFIG_PATH_INFO* ConnectedPathTo(const DISPLAYCONFIG_PATH_TARGET_INFO& target) const {
    const auto it = std::find_if(paths.begin(), paths.end(), [&](const auto& path) {
      return path.targetInfo.targetAvailable && SameTarget(path.targetInfo, target);
    });
    return it == paths.end() ? nullptr : &*it;
  }

  const DISPLAYCONFIG_PATH_INFO* UsbmmiddPath(const Layout* previous = nullptr) const {
    const auto it = std::find_if(paths.begin(), paths.end(), [&](const auto& path) {
      return path.targetInfo.targetAvailable && (!previous || !previous->ConnectedPathTo(path.targetInfo)) &&
             IsUsbmmiddDisplayTarget(path.targetInfo);
    });
    return it == paths.end() ? nullptr : &*it;
  }

  bool Matches(const Layout& other) const {
    if (paths.size() != other.paths.size()) return false;
    for (const auto& path : paths) {
      const auto found = std::find_if(other.paths.begin(), other.paths.end(), [&](const auto& candidate) {
        return SameTarget(path.targetInfo, candidate.targetInfo);
      });
      if (found == other.paths.end() || !found->targetInfo.targetAvailable ||
          path.targetInfo.rotation != found->targetInfo.rotation ||
          path.targetInfo.scaling != found->targetInfo.scaling) return false;
      const auto* expected = SourceMode(path);
      const auto* actual = other.SourceMode(*found);
      if (!expected || !actual || expected->sourceMode.width != actual->sourceMode.width ||
          expected->sourceMode.height != actual->sourceMode.height ||
          expected->sourceMode.position.x != actual->sourceMode.position.x ||
          expected->sourceMode.position.y != actual->sourceMode.position.y) return false;
    }
    return true;
  }

  bool Apply() {
    if (SetDisplayConfig(static_cast<UINT32>(paths.size()), paths.data(),
                         static_cast<UINT32>(modes.size()), modes.data(),
                         SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG |
                             SDC_ALLOW_CHANGES | SDC_VIRTUAL_MODE_AWARE) != ERROR_SUCCESS)
      return false;
    Layout actual;
    return actual.Read() && Matches(actual);
  }
};

}  // namespace crossdesk::privacy_display_detail
