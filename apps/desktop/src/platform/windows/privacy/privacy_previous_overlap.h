#ifndef CROSSDESK_PRIVACY_PREVIOUS_OVERLAP_H_
#define CROSSDESK_PRIVACY_PREVIOUS_OVERLAP_H_

#include <Windows.h>
#include <dwmapi.h>

#include "privacy_band_ipc.h"
#include "privacy_topology.h"
#include "privacy_window_visibility.h"

namespace crossdesk {

struct PreviousPrivacyOverlap {
  HWND window = nullptr;
  DWORD thread = 0;
  DWORD process = 0;
  DWORD band = 0;
  RECT bounds{};
  RECT display{};

  bool StillVisible(GetPrivacyWindowBand get_band) const {
    if (!window || !thread || !process || !get_band || !IsWindowVisible(window) ||
        IsIconic(window))
      return false;
    DWORD current_process = 0, current_band = 0, cloaked = 0;
    RECT current_bounds{};
    if (GetWindowThreadProcessId(window, &current_process) != thread ||
        current_process != process || !get_band(window, &current_band) ||
        current_band != band || !GetWindowRect(window, &current_bounds) ||
        !SameRect(current_bounds, bounds) ||
        IsNonObstructingPrivacyWindow(window, current_bounds))
      return false;
    if (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked,
                                        sizeof(cloaked))) && cloaked)
      return false;
    const auto monitor = MonitorFromRect(&display, MONITOR_DEFAULTTONULL);
    MONITORINFO info{sizeof(info)};
    return monitor && GetMonitorInfoW(monitor, &info) && SameRect(info.rcMonitor, display);
  }
};

}  // namespace crossdesk

#endif  // CROSSDESK_PRIVACY_PREVIOUS_OVERLAP_H_
