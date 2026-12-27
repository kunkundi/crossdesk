/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-24
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _VIRTUAL_DISPLAY_POLICY_H_
#define _VIRTUAL_DISPLAY_POLICY_H_

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <cwchar>
#include <cwctype>
#include <string>
#include <vector>

namespace crossdesk {

inline constexpr wchar_t kVddHeadlessInstance[] = L"SWD\\CrossDeskVDD\\Headless";
inline constexpr wchar_t kVddExtendedInstance[] = L"SWD\\CrossDeskVDD\\Extended";
inline constexpr wchar_t kVddPrivacyInstance[] = L"SWD\\CrossDeskVDD\\Privacy";
inline constexpr wchar_t kVddViewportInstance[] = L"SWD\\CrossDeskVDD\\PrivacyViewport";
inline constexpr char kVddHeadlessKey[] = "CrossDeskVDD/Headless";
inline constexpr char kVddExtendedKey[] = "CrossDeskVDD/Extended";
inline constexpr char kVddPrivacyKey[] = "CrossDeskVDD/Privacy";

inline bool IsPrivacyVddInstance(const wchar_t* id) {
  return !_wcsicmp(id, kVddPrivacyInstance) || !_wcsicmp(id, kVddViewportInstance);
}

inline bool IsManagedVddKey(const std::string& key) {
  const auto separator = key.find_last_of('/');
  if (separator == std::string::npos || separator + 1 == key.size()) return false;
  return (key.compare(0, separator, kVddHeadlessKey) == 0 ||
          key.compare(0, separator, kVddExtendedKey) == 0 ||
          key.compare(0, separator, kVddPrivacyKey) == 0) &&
         key.find_first_not_of("0123456789", separator + 1) == std::string::npos;
}

// Headless and extension outputs are owned by CrossDesk and can change their
// own mode without isolating or touching a physical desktop. Privacy outputs
// deliberately stay out of this category because their lifetime is controlled
// by the privacy display guard.
inline bool IsIndependentVddKey(const std::string& key) {
  const auto is_role = [&](const char* role) {
    const size_t length = std::char_traits<char>::length(role);
    return key.size() > length && key.compare(0, length, role) == 0 &&
           key[length] == '/';
  };
  return is_role(kVddHeadlessKey) || is_role(kVddExtendedKey);
}

struct VirtualDisplayMode {
  int width = 0;
  int height = 0;
  bool operator==(const VirtualDisplayMode& other) const {
    return width == other.width && height == other.height;
  }
  bool operator!=(const VirtualDisplayMode& other) const {
    return !(*this == other);
  }
};

inline constexpr VirtualDisplayMode kDefaultVirtualDisplayMode{1920, 1080};

inline bool ContainsCaseInsensitive(const std::wstring& haystack,
                                    const std::wstring& needle) {
  if (needle.empty()) return true;
  if (haystack.size() < needle.size()) return false;
  const auto it = std::search(
      haystack.begin(), haystack.end(), needle.begin(), needle.end(),
      [](wchar_t a, wchar_t b) { return std::towlower(a) == std::towlower(b); });
  return it != haystack.end();
}

// Match complete PnP IDs only. Other IDDs use similar descriptions.
inline bool IsVddHardwareId(const wchar_t* id) {
  return _wcsicmp(id, L"MttVDD") == 0 || _wcsicmp(id, L"Root\\MttVDD") == 0;
}

// Match the stream cadence exactly when possible. Otherwise take the lowest
// refresh rate that can carry every frame, or the fastest mode below it.
inline bool PreferVddRefreshRate(int candidate, int selected, int fps) {
  if (candidate <= 1) return false;
  if (selected <= 1) return true;
  if (candidate >= fps && selected >= fps) return candidate < selected;
  return candidate > selected;
}

// Exact match first; otherwise the largest mode that fits inside the request,
// so a 4K request on a 1080p-only package still yields the best available
// picture; otherwise the smallest mode the driver offers.
inline bool ChooseVirtualDisplayMode(
    const std::vector<VirtualDisplayMode>& supported,
    VirtualDisplayMode requested, VirtualDisplayMode* chosen) {
  if (chosen == nullptr || supported.empty()) return false;
  const VirtualDisplayMode* best = nullptr;
  const VirtualDisplayMode* smallest = nullptr;
  auto area = [](const VirtualDisplayMode& mode) {
    return static_cast<long long>(mode.width) * mode.height;
  };
  for (const auto& mode : supported) {
    if (mode.width <= 0 || mode.height <= 0) continue;
    if (mode == requested) {
      *chosen = mode;
      return true;
    }
    if (mode.width <= requested.width && mode.height <= requested.height &&
        (best == nullptr || area(mode) > area(*best))) {
      best = &mode;
    }
    if (smallest == nullptr || area(mode) < area(*smallest)) smallest = &mode;
  }
  if (best != nullptr) {
    *chosen = *best;
    return true;
  }
  if (smallest != nullptr) {
    *chosen = *smallest;
    return true;
  }
  return false;
}

}  // namespace crossdesk

#endif
