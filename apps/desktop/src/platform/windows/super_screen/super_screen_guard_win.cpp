/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-11
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "super_screen_guard_win.h"

#ifdef _WIN32

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <thread>
#include <vector>

#include "../../../gui/features/settings/follow_controller_resolution.h"
#include "../privacy/privacy_cursor_process.h"
#include "../privacy/privacy_display_off.h"
#include "../virtual_display/mttvdd_virtual_display.h"
#include "../virtual_display/usbmmidd_policy.h"
#include "../virtual_display/usbmmidd_virtual_display.h"
#include "../virtual_display/virtual_display_provisioner.h"
#include "../windows_thread_dpi.h"
#include "named_pipe_deadline.h"
#include "rd_log.h"
#include "session_helper_shared.h"

namespace crossdesk {
namespace {

using Json = nlohmann::json;

constexpr wchar_t kSuperScreenActiveEvent[] =
    L"Local\\CrossDesk.SuperScreenActive";
constexpr wchar_t kSuperScreenGuardMutex[] =
    L"Local\\CrossDesk.SuperScreenGuard";
constexpr wchar_t kSuperScreenStopEvent[] =
    L"Local\\CrossDesk.SuperScreenGuardStop";

struct SharedSuperScreenState {
  // Parent -> Guard request
  uint32_t request_seq = 0;
  int req_width = 1920;
  int req_height = 1080;
  int req_refresh_rate = 60;
  bool req_turn_off_physical = true;
  wchar_t req_replace_device[64]{};

  // Guard -> Parent status
  uint32_t applied_seq = 0;
  int state = static_cast<int>(SuperScreenState::starting);
  bool fallback_60hz = false;
  bool physical_displays_off = false;
  bool replaced_in_place = false;
  int actual_width = 0;
  int actual_height = 0;
  int actual_refresh_rate = 60;
  wchar_t device_name[64]{};
  char error_code[64]{};
};

struct Handle {
  HANDLE value = nullptr;
  ~Handle() {
    if (value) CloseHandle(value);
  }
};

std::string Narrow(const std::wstring& value) {
  if (value.empty()) return {};
  const int size = WideCharToMultiByte(
      CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0,
      nullptr, nullptr);
  std::string out(static_cast<size_t>((std::max)(size, 0)), '\0');
  if (size > 0) {
    WideCharToMultiByte(CP_UTF8, 0, value.data(),
                        static_cast<int>(value.size()), out.data(), size,
                        nullptr, nullptr);
  }
  return out;
}

std::wstring Utf8ToWide(const std::string& value) {
  if (value.empty()) return {};
  const int size = MultiByteToWideChar(
      CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0);
  std::wstring out(static_cast<size_t>((std::max)(size, 0)), L'\0');
  if (size > 0) {
    MultiByteToWideChar(CP_UTF8, 0, value.data(),
                        static_cast<int>(value.size()), out.data(), size);
  }
  return out;
}

HANDLE ParseHandle(const char* arg) {
  uintptr_t value = 0;
  const char* end = arg + strlen(arg);
  const auto parsed = std::from_chars(arg, end, value);
  return parsed.ec == std::errc{} && parsed.ptr == end
             ? reinterpret_cast<HANDLE>(value)
             : nullptr;
}

bool HasPrivilege() {
  BYTE admin_sid[SECURITY_MAX_SID_SIZE];
  DWORD size = sizeof(admin_sid);
  BOOL member = FALSE;
  return CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, admin_sid,
                            &size) &&
         CheckTokenMembership(nullptr, admin_sid, &member) && member;
}

std::wstring OwnSessionHelperPipe() {
  DWORD session_id = 0xFFFFFFFF;
  if (!ProcessIdToSessionId(GetCurrentProcessId(), &session_id)) return {};
  return GetCrossDeskSessionHelperPipeName(session_id);
}

bool QueryHelperPipe(const std::wstring& pipe, const std::string& command,
                     DWORD timeout_ms, Json* json, std::string* error) {
  std::vector<uint8_t> response;
  DWORD code = 0;
  if (!QueryNamedPipeWithDeadline(pipe, command, timeout_ms, &response, error,
                                  &code)) {
    if (error) *error += ":" + std::to_string(code);
    return false;
  }
  *json = Json::parse(response.begin(), response.end(), nullptr, false);
  if (json->is_discarded() || !json->is_object()) {
    if (error) *error = "invalid_helper_json";
    return false;
  }
  if (!json->value("ok", false)) {
    if (error) *error = json->value("error", std::string("helper_error"));
    return false;
  }
  return true;
}

bool SameTarget(const DISPLAYCONFIG_PATH_TARGET_INFO& a,
                const DISPLAYCONFIG_PATH_TARGET_INFO& b) {
  return a.id == b.id && a.adapterId.LowPart == b.adapterId.LowPart &&
         a.adapterId.HighPart == b.adapterId.HighPart;
}

struct DisplayLayout {
  std::vector<DISPLAYCONFIG_PATH_INFO> paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes;

  bool Read(UINT32 flags = QDC_ONLY_ACTIVE_PATHS) {
    return ReadWindowsDisplayConfig(flags, paths, modes) && !paths.empty();
  }

  bool Apply() const {
    return SetDisplayConfig(static_cast<UINT32>(paths.size()),
                            const_cast<DISPLAYCONFIG_PATH_INFO*>(paths.data()),
                            static_cast<UINT32>(modes.size()),
                            const_cast<DISPLAYCONFIG_MODE_INFO*>(modes.data()),
                            SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG |
                                SDC_ALLOW_CHANGES) == ERROR_SUCCESS;
  }
};

bool Covers(const RECT& outer, const RECT& inner) {
  return outer.left <= inner.left && outer.top <= inner.top &&
         outer.right >= inner.right && outer.bottom >= inner.bottom;
}

struct MaximizedWindow {
  HWND hwnd = nullptr;
  DWORD thread = 0;
  DWORD process = 0;
  LONG frame_style = 0;
  UINT dpi = 96;
  RECT bounds{};
  MONITORINFOEXW monitor{};
  bool work_area_seen = false;

  bool Read(HWND window) {
    if (!IsWindowVisible(window) || !IsZoomed(window)) return false;
    hwnd = window;
    thread = GetWindowThreadProcessId(hwnd, &process);
    frame_style =
        GetWindowLongW(hwnd, GWL_STYLE) & (WS_OVERLAPPEDWINDOW | WS_POPUP);
    dpi = PrivacyWindowDpi(hwnd);
    monitor.cbSize = sizeof(monitor);
    return thread && (frame_style & WS_THICKFRAME) &&
           !(frame_style & WS_POPUP) && GetWindowRect(hwnd, &bounds) &&
           GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONULL),
                           &monitor);
  }

  static BOOL CALLBACK Save(HWND hwnd, LPARAM context) {
    MaximizedWindow window{};
    if (window.Read(hwnd) && Covers(window.bounds, window.monitor.rcWork) &&
        !Covers(window.bounds, window.monitor.rcMonitor)) {
      reinterpret_cast<std::vector<MaximizedWindow>*>(context)->push_back(
          window);
    }
    return TRUE;
  }

  bool RestoreIfReady() {
    MaximizedWindow current{};
    if (!current.Read(hwnd) || current.thread != thread ||
        current.process != process || current.frame_style != frame_style) {
      return true;
    }
    const bool matched = current.dpi == dpi &&
                         lstrcmpiW(current.monitor.szDevice,
                                   monitor.szDevice) == 0 &&
                         EqualRect(&current.monitor.rcMonitor,
                                   &monitor.rcMonitor) &&
                         EqualRect(&current.monitor.rcWork, &monitor.rcWork);
    const bool ready = matched && work_area_seen;
    work_area_seen = matched;
    if (!ready) return false;
    if (!Covers(current.bounds, monitor.rcMonitor) ||
        EqualRect(&current.bounds, &monitor.rcMonitor)) {
      return true;
    }
    SetWindowPos(hwnd, nullptr, bounds.left, bounds.top,
                 bounds.right - bounds.left, bounds.bottom - bounds.top,
                 SWP_ASYNCWINDOWPOS | SWP_NOACTIVATE | SWP_NOZORDER |
                     SWP_NOOWNERZORDER);
    return true;
  }
};

class DualEngineProvisioner {
 public:
  ~DualEngineProvisioner() { Release(); }

  bool Acquire(int width, int height, int refresh_rate, HANDLE (&watched)[2],
               bool* using_mttvdd, std::string* error_code) {
    if (using_mttvdd) *using_mttvdd = false;

    if (!HasPrivilege()) {
      const std::wstring pipe = OwnSessionHelperPipe();
      Json status_json;
      std::string err;
      if (!pipe.empty() && QueryHelperPipe(pipe, kCrossDeskSuperScreenStatusCommand,
                                           1000, &status_json, &err)) {
        return AcquireViaHelper(pipe, width, height, refresh_rate, watched,
                                using_mttvdd, error_code);
      }
    }

    // Direct local provisioning (admin/SYSTEM or fallback when helper absent).
    if (used_engine_ == Engine::kUsbmmidd && mtt_unavailable_ &&
        usbmmidd_.Provisioned()) {
      if (using_mttvdd) *using_mttvdd = false;
      return true;
    }
    if (used_engine_ == Engine::kUsbmmidd) {
      usbmmidd_.Release();
      used_engine_ = Engine::kNone;
    }
    std::string mtt_err;
    bool enabled = false;
    if (!mtt_unavailable_) {
      if (ProvisionMttVddDisplay(width, height, refresh_rate, &enabled,
                                 &mtt_err)) {
        used_engine_ = Engine::kMttVdd;
        mtt_enabled_locally_ = mtt_enabled_locally_ || enabled;
        if (using_mttvdd) *using_mttvdd = true;
        return true;
      }
      mtt_unavailable_ = true;
      LOG_WARN("SuperScreen: MttVDD unavailable locally ({}), falling back",
               mtt_err);
    }
    std::string usb_err;
    if (usbmmidd_.Provisioned() || true) {
      // Wait cancellable local usbmmidd provision.
      Handle done{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
      std::thread cancel_watch([&] {
        HANDLE handles[] = {done.value, watched[0], watched[1]};
        if (WaitForMultipleObjects(3, handles, FALSE, INFINITE) !=
            WAIT_OBJECT_0) {
          usbmmidd_.RequestCancel();
        }
      });
      usbmmidd_.PrepareAcquire();
      const bool ok =
          usbmmidd_.Acquire({width, height}, &usb_err, /*for_privacy=*/true);
      SetEvent(done.value);
      cancel_watch.join();
      if (ok) {
        used_engine_ = Engine::kUsbmmidd;
        if (using_mttvdd) *using_mttvdd = false;
        return true;
      }
    }
    if (error_code) *error_code = "driver_unavailable";
    return false;
  }

  void Release() {
    if (used_engine_ == Engine::kHelper && !helper_pipe_.empty()) {
      Json json;
      std::string err;
      if (QueryHelperPipe(helper_pipe_, kCrossDeskSuperScreenUnplugCommand, 2000,
                          &json, &err)) {
        const ULONGLONG deadline = GetTickCount64() + 12000;
        while (GetTickCount64() < deadline) {
          Json st;
          if (!QueryHelperPipe(helper_pipe_, kCrossDeskSuperScreenStatusCommand,
                               1000, &st, &err)) {
            break;
          }
          if (!st.value("busy", false)) break;
          Sleep(200);
        }
      }
      helper_pipe_.clear();
    } else if (used_engine_ == Engine::kMttVdd) {
      std::string err;
      ReleaseMttVddDisplay(mtt_enabled_locally_, &err);
      mtt_enabled_locally_ = false;
    } else if (used_engine_ == Engine::kUsbmmidd) {
      usbmmidd_.Release();
    }
    used_engine_ = Engine::kNone;
  }

 private:
  enum class Engine { kNone, kHelper, kMttVdd, kUsbmmidd };

  bool AcquireViaHelper(const std::wstring& pipe, int width, int height,
                        int refresh_rate, HANDLE (&watched)[2],
                        bool* using_mttvdd, std::string* error_code) {
    Json st;
    std::string err;
    const ULONGLONG settle_deadline = GetTickCount64() + 10000;
    while (GetTickCount64() < settle_deadline) {
      if (!QueryHelperPipe(pipe, kCrossDeskSuperScreenStatusCommand, 1000, &st,
                           &err)) {
        break;
      }
      if (!st.value("busy", false)) break;
      if (WaitForMultipleObjects(2, watched, FALSE, 200) != WAIT_TIMEOUT) {
        if (error_code) *error_code = "cancelled";
        return false;
      }
    }
    Json plug_json;
    if (!QueryHelperPipe(pipe,
                         BuildSuperScreenPlugCommand(width, height, refresh_rate),
                         2000, &plug_json, &err)) {
      if (error_code) *error_code = "driver_unavailable";
      return false;
    }
    helper_pipe_ = pipe;
    used_engine_ = Engine::kHelper;
    const ULONGLONG job_deadline = GetTickCount64() + 90000;
    while (GetTickCount64() < job_deadline) {
      if (WaitForMultipleObjects(2, watched, FALSE, 250) != WAIT_TIMEOUT) {
        if (error_code) *error_code = "cancelled";
        return false;
      }
      if (!QueryHelperPipe(pipe, kCrossDeskSuperScreenStatusCommand, 1000, &st,
                           &err)) {
        if (error_code) *error_code = "driver_unavailable";
        return false;
      }
      if (!st.value("busy", false)) {
        const std::string last_err = st.value("last_error", std::string());
        if (!last_err.empty()) {
          if (error_code) *error_code = "driver_unavailable";
          return false;
        }
        if (using_mttvdd) {
          *using_mttvdd = st.value("engine", std::string()) == "mttvdd";
        }
        return true;
      }
    }
    if (error_code) *error_code = "timeout";
    return false;
  }

  class LocalUsbmmiddWrapper : public VirtualDisplayProvisioner {
   public:
    bool Provisioned() const { return NeedsRelease(); }
  };

  Engine used_engine_ = Engine::kNone;
  bool mtt_enabled_locally_ = false;
  bool mtt_unavailable_ = false;
  std::wstring helper_pipe_;
  LocalUsbmmiddWrapper usbmmidd_;
};

std::wstring SourceDeviceNameForPath(const DISPLAYCONFIG_PATH_INFO& path) {
  DISPLAYCONFIG_SOURCE_DEVICE_NAME name{};
  name.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(name),
                 path.sourceInfo.adapterId, path.sourceInfo.id};
  if (DisplayConfigGetDeviceInfo(&name.header) != ERROR_SUCCESS) return {};
  return name.viewGdiDeviceName;
}

bool FindVirtualTargetInConfig(bool prefer_mttvdd,
                               DISPLAYCONFIG_PATH_TARGET_INFO* out_target,
                               bool* is_mttvdd) {
  DisplayLayout all;
  if (!all.Read(QDC_ALL_PATHS)) return false;
  if (prefer_mttvdd) {
    for (const auto& path : all.paths) {
      if (path.targetInfo.targetAvailable &&
          IsMttVddDisplayTarget(path.targetInfo)) {
        *out_target = path.targetInfo;
        *is_mttvdd = true;
        return true;
      }
    }
  }
  for (const auto& path : all.paths) {
    if (path.targetInfo.targetAvailable &&
        IsUsbmmiddDisplayTarget(path.targetInfo)) {
      *out_target = path.targetInfo;
      *is_mttvdd = false;
      return true;
    }
  }
  return false;
}

struct ReplacedMonitorWindow {
  HWND hwnd = nullptr;
  RECT bounds{};
  bool maximized = false;
  double rel_x = 0.0;
  double rel_y = 0.0;
};

struct WindowSnapshotContext {
  DisplayRectBounds target_rect{};
  std::vector<ReplacedMonitorWindow>* windows = nullptr;
  HWND taskbar = nullptr;
};

BOOL CALLBACK SnapshotReplacedMonitorWindow(HWND hwnd, LPARAM param) {
  auto* ctx = reinterpret_cast<WindowSnapshotContext*>(param);
  if (!ctx || !ctx->windows) return TRUE;
  if (hwnd == ctx->taskbar) return TRUE;
  if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return TRUE;
  const LONG style = GetWindowLongW(hwnd, GWL_STYLE);
  const LONG ex_style = GetWindowLongW(hwnd, GWL_EXSTYLE);
  if (ex_style & WS_EX_TOOLWINDOW) return TRUE;
  if (!(style & (WS_CAPTION | WS_THICKFRAME))) return TRUE;
  RECT rect{};
  if (!GetWindowRect(hwnd, &rect) || IsRectEmpty(&rect)) return TRUE;
  const int cx = (rect.left + rect.right) / 2;
  const int cy = (rect.top + rect.bottom) / 2;
  if (cx < ctx->target_rect.left || cx >= ctx->target_rect.right ||
      cy < ctx->target_rect.top || cy >= ctx->target_rect.bottom) {
    return TRUE;
  }
  const int orig_w = (std::max)(1, ctx->target_rect.width());
  const int orig_h = (std::max)(1, ctx->target_rect.height());
  ReplacedMonitorWindow saved{};
  saved.hwnd = hwnd;
  saved.bounds = rect;
  saved.maximized = IsZoomed(hwnd) != FALSE;
  saved.rel_x = std::clamp(double(rect.left - ctx->target_rect.left) / orig_w,
                           0.0, 0.9);
  saved.rel_y = std::clamp(double(rect.top - ctx->target_rect.top) / orig_h,
                           0.0, 0.9);
  ctx->windows->push_back(saved);
  return TRUE;
}

std::wstring_view StripWinDevicePrefix(std::wstring_view name) {
  if (name.size() >= 4 &&
      (name.substr(0, 4) == L"\\\\.\\" || name.substr(0, 4) == L"\\\\?\\")) {
    name.remove_prefix(4);
  }
  return name;
}

bool SameDisplayDeviceNameW(const std::wstring& a, const std::wstring& b) {
  const auto sa = StripWinDevicePrefix(a);
  const auto sb = StripWinDevicePrefix(b);
  return !sa.empty() && sa.size() == sb.size() &&
         _wcsnicmp(sa.data(), sb.data(), sa.size()) == 0;
}

bool TryFindOriginalBoundsForDevice(const DisplayLayout& original,
                                    const std::wstring& device_name,
                                    DisplayRectBounds* out_rect) {
  if (!out_rect) return false;
  for (const auto& p : original.paths) {
    if (!SameDisplayDeviceNameW(SourceDeviceNameForPath(p), device_name)) {
      continue;
    }
    const UINT32 mode_idx = p.sourceInfo.modeInfoIdx;
    if (mode_idx != DISPLAYCONFIG_PATH_MODE_IDX_INVALID &&
        mode_idx < original.modes.size() &&
        original.modes[mode_idx].infoType ==
            DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) {
      const auto& src = original.modes[mode_idx].sourceMode;
      out_rect->left = src.position.x;
      out_rect->top = src.position.y;
      out_rect->right = src.position.x + static_cast<int>(src.width);
      out_rect->bottom = src.position.y + static_cast<int>(src.height);
      return out_rect->width() > 0 && out_rect->height() > 0;
    }
  }
  return false;
}

bool ApplySuperScreenTopologyAndMode(
    const DisplayLayout& original, const DISPLAYCONFIG_PATH_TARGET_INFO& vdd_target,
    bool is_mttvdd, int req_w, int req_h, int req_hz,
    bool turn_off_physical, const std::wstring& replace_device_name,
    HANDLE (&watched)[2], int* actual_w, int* actual_h, int* actual_hz,
    bool* fallback_60hz, bool* out_replaced_in_place,
    std::wstring* out_device_name, std::string* error_code) {
  if (out_replaced_in_place) *out_replaced_in_place = false;
  const bool in_place_replace =
      !turn_off_physical && !replace_device_name.empty();

  // Snapshot current desktop layout and windows on the monitor being replaced.
  std::vector<std::pair<std::wstring, DisplayRectBounds>> orig_monitors;
  std::vector<DisplayRectBounds> orig_rects;
  int replace_idx = -1;
  std::vector<ReplacedMonitorWindow> saved_windows;
  if (in_place_replace) {
    for (DWORD i = 0;; ++i) {
      DISPLAY_DEVICEW dd{sizeof(dd)};
      if (!EnumDisplayDevicesW(nullptr, i, &dd, 0)) break;
      if (!(dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)) continue;
      if (IsUsbmmiddDisplayDevice(dd.DeviceName) &&
          !SameDisplayDeviceNameW(dd.DeviceName, replace_device_name)) {
        continue;
      }
      DEVMODEW dm{};
      dm.dmSize = sizeof(dm);
      if (!EnumDisplaySettingsExW(dd.DeviceName, ENUM_CURRENT_SETTINGS, &dm,
                                  0)) {
        continue;
      }
      DisplayRectBounds rect{dm.dmPosition.x, dm.dmPosition.y,
                             dm.dmPosition.x + static_cast<int>(dm.dmPelsWidth),
                             dm.dmPosition.y + static_cast<int>(dm.dmPelsHeight)};
      if (SameDisplayDeviceNameW(dd.DeviceName, replace_device_name)) {
        replace_idx = static_cast<int>(orig_monitors.size());
      }
      orig_monitors.emplace_back(dd.DeviceName, rect);
      orig_rects.push_back(rect);
    }
    if (replace_idx < 0) {
      DisplayRectBounds fallback_rect{};
      if (TryFindOriginalBoundsForDevice(original, replace_device_name,
                                         &fallback_rect)) {
        replace_idx = static_cast<int>(orig_monitors.size());
        orig_monitors.emplace_back(replace_device_name, fallback_rect);
        orig_rects.push_back(fallback_rect);
      }
    }
    if (replace_idx >= 0) {
      WindowSnapshotContext ctx{};
      ctx.target_rect = orig_rects[replace_idx];
      ctx.windows = &saved_windows;
      ctx.taskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
      EnumWindows(SnapshotReplacedMonitorWindow, reinterpret_cast<LPARAM>(&ctx));
    }
  }

  DisplayLayout all;
  if (!all.Read(QDC_ALL_PATHS)) {
    if (error_code) *error_code = "apply_failed";
    return false;
  }

  // Pick a clean candidate path for our virtual target.
  DISPLAYCONFIG_PATH_INFO vdd_path{};
  bool found_vdd_path = false;
  for (const auto& path : all.paths) {
    if (path.targetInfo.targetAvailable &&
        SameTarget(path.targetInfo, vdd_target)) {
      vdd_path = path;
      found_vdd_path = true;
      break;
    }
  }
  if (!found_vdd_path) {
    if (error_code) *error_code = "apply_failed";
    return false;
  }

  vdd_path.flags = DISPLAYCONFIG_PATH_ACTIVE;
  vdd_path.sourceInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
  vdd_path.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;

  if (turn_off_physical) {
    LONG res = ERROR_BAD_CONFIGURATION;
    for (auto candidate : all.paths) {
      if (!candidate.targetInfo.targetAvailable ||
          !SameTarget(candidate.targetInfo, vdd_target)) {
        continue;
      }
      if (WaitForMultipleObjects(2, watched, FALSE, 0) != WAIT_TIMEOUT) {
        if (error_code) *error_code = "cancelled";
        return false;
      }
      candidate.flags = DISPLAYCONFIG_PATH_ACTIVE;
      candidate.sourceInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
      candidate.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
      res = SetDisplayConfig(
          1, &candidate, 0, nullptr,
          SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);
      if (res == ERROR_SUCCESS) break;
    }
    if (res != ERROR_SUCCESS) {
      LOG_ERROR("SuperScreen: SetDisplayConfig isolate failed, error={}", res);
      if (error_code) *error_code = "apply_failed";
      return false;
    }
  } else if (in_place_replace) {
    // In-place replacement: keep every other original physical path, drop only
    // the target physical monitor (and stale virtual targets), add vdd_path.
    std::vector<DISPLAYCONFIG_PATH_INFO> paths;
    std::vector<DISPLAYCONFIG_MODE_INFO> modes = original.modes;
    for (const auto& p : original.paths) {
      if (SameTarget(p.targetInfo, vdd_target)) continue;
      if (IsMttVddDisplayTarget(p.targetInfo) ||
          IsUsbmmiddDisplayTarget(p.targetInfo)) {
        continue;
      }
      if (SameDisplayDeviceNameW(SourceDeviceNameForPath(p),
                                 replace_device_name)) {
        continue;
      }
      paths.push_back(p);
    }
    paths.push_back(vdd_path);
    LONG res = SetDisplayConfig(
        static_cast<UINT32>(paths.size()), paths.data(),
        static_cast<UINT32>(modes.size()), modes.empty() ? nullptr : modes.data(),
        SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);
    if (res != ERROR_SUCCESS) {
      LOG_WARN("SuperScreen: in-place SetDisplayConfig with modes returned {}, retrying without modes",
               res);
      for (auto& p : paths) {
        p.sourceInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
        p.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
      }
      res = SetDisplayConfig(
          static_cast<UINT32>(paths.size()), paths.data(), 0, nullptr,
          SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);
    }
    if (res != ERROR_SUCCESS) {
      LOG_ERROR("SuperScreen: SetDisplayConfig in-place replace failed, error={}",
                res);
      if (error_code) *error_code = "apply_failed";
      return false;
    }
  } else {
    // Extend mode: retain original physical paths (excluding any stale instance
    // of the virtual target) and append our active virtual path.
    std::vector<DISPLAYCONFIG_PATH_INFO> paths;
    std::vector<DISPLAYCONFIG_MODE_INFO> modes = original.modes;
    for (const auto& p : original.paths) {
      if (SameTarget(p.targetInfo, vdd_target)) continue;
      if (IsMttVddDisplayTarget(p.targetInfo) ||
          IsUsbmmiddDisplayTarget(p.targetInfo)) {
        continue;
      }
      paths.push_back(p);
    }
    paths.push_back(vdd_path);
    const LONG res = SetDisplayConfig(
        static_cast<UINT32>(paths.size()), paths.data(),
        static_cast<UINT32>(modes.size()), modes.empty() ? nullptr : modes.data(),
        SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);
    if (res != ERROR_SUCCESS) {
      LOG_ERROR("SuperScreen: SetDisplayConfig extend failed, error={}", res);
      if (error_code) *error_code = "apply_failed";
      return false;
    }
  }

  // Locate the now-active virtual path and its GDI device name.
  std::wstring device_name;
  for (int attempt = 0; attempt < 15 && device_name.empty(); ++attempt) {
    DisplayLayout active;
    if (active.Read(QDC_ONLY_ACTIVE_PATHS)) {
      for (const auto& p : active.paths) {
        if (SameTarget(p.targetInfo, vdd_target)) {
          device_name = SourceDeviceNameForPath(p);
          break;
        }
      }
    }
    if (device_name.empty()) {
      if (WaitForMultipleObjects(2, watched, FALSE, 100) != WAIT_TIMEOUT) {
        if (error_code) *error_code = "cancelled";
        return false;
      }
    }
  }
  if (device_name.empty()) {
    if (error_code) *error_code = "apply_failed";
    return false;
  }

  const auto modes = EnumerateDisplayModesWithHz(device_name);
  VirtualDisplayModeWithHz chosen{req_w, req_h, is_mttvdd ? req_hz : 60};
  if (!modes.empty()) {
    ChooseDisplayModeWithRefreshRate(modes, req_w, req_h,
                                     is_mttvdd ? req_hz : 60, &chosen);
  }

  // Determine placement coordinates.
  LONG target_pos_x = 0;
  LONG target_pos_y = 0;
  bool used_in_place_layout = false;
  std::vector<DisplayRectBounds> new_layout;
  bool was_primary = false;
  bool other_monitor_shifted = false;

  if (in_place_replace && replace_idx >= 0) {
    used_in_place_layout = true;
    new_layout = ComputeInPlaceReplacementLayout(
        orig_rects, static_cast<size_t>(replace_idx), chosen.width,
        chosen.height);
    target_pos_x = new_layout[replace_idx].left;
    target_pos_y = new_layout[replace_idx].top;
    was_primary =
        orig_rects[replace_idx].left == 0 && orig_rects[replace_idx].top == 0;
    for (size_t i = 0; i < orig_rects.size(); ++i) {
      if (static_cast<int>(i) == replace_idx) continue;
      if (new_layout[i].left != orig_rects[i].left ||
          new_layout[i].top != orig_rects[i].top) {
        other_monitor_shifted = true;
        break;
      }
    }
  } else if (!turn_off_physical) {
    for (DWORD i = 0;; ++i) {
      DISPLAY_DEVICEW dd{sizeof(dd)};
      if (!EnumDisplayDevicesW(nullptr, i, &dd, 0)) break;
      if (!(dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)) continue;
      if (_wcsicmp(dd.DeviceName, device_name.c_str()) == 0) continue;
      if (IsUsbmmiddDisplayDevice(dd.DeviceName) &&
          !SameDisplayDeviceNameW(dd.DeviceName, replace_device_name)) {
        continue;
      }
      DEVMODEW dm{};
      dm.dmSize = sizeof(dm);
      if (EnumDisplaySettingsExW(dd.DeviceName, ENUM_CURRENT_SETTINGS, &dm,
                                 0)) {
        const LONG right =
            dm.dmPosition.x + static_cast<LONG>(dm.dmPelsWidth);
        if (right > target_pos_x) target_pos_x = right;
      }
    }
  }

  DEVMODEW current{};
  current.dmSize = sizeof(current);
  const bool has_current =
      EnumDisplaySettingsExW(device_name.c_str(), ENUM_CURRENT_SETTINGS,
                             &current, 0) != FALSE;

  const bool need_mode_change =
      !has_current ||
      static_cast<int>(current.dmPelsWidth) != chosen.width ||
      static_cast<int>(current.dmPelsHeight) != chosen.height ||
      static_cast<int>(current.dmDisplayFrequency) != chosen.refresh_rate ||
      current.dmPosition.x != target_pos_x ||
      current.dmPosition.y != target_pos_y ||
      (used_in_place_layout && (was_primary || other_monitor_shifted));

  if (need_mode_change) {
    if (used_in_place_layout) {
      // Pure in-memory CCD SetDisplayConfig update: never pass CDS_UPDATEREGISTRY
      // or ChangeDisplaySettingsExW(nullptr, ...), which reloads the registry and
      // resurrects the physical monitor we just replaced.
      DisplayLayout live;
      if (live.Read(QDC_ONLY_ACTIVE_PATHS)) {
        for (auto& p : live.paths) {
          if (p.sourceInfo.modeInfoIdx != DISPLAYCONFIG_PATH_MODE_IDX_INVALID &&
              p.sourceInfo.modeInfoIdx < live.modes.size() &&
              live.modes[p.sourceInfo.modeInfoIdx].infoType ==
                  DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) {
            auto& src = live.modes[p.sourceInfo.modeInfoIdx].sourceMode;
            if (SameTarget(p.targetInfo, vdd_target)) {
              src.width = static_cast<UINT32>(chosen.width);
              src.height = static_cast<UINT32>(chosen.height);
              src.position.x = target_pos_x;
              src.position.y = target_pos_y;
              p.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
            } else {
              const std::wstring src_name = SourceDeviceNameForPath(p);
              for (size_t i = 0; i < orig_monitors.size(); ++i) {
                if (static_cast<int>(i) == replace_idx) continue;
                if (SameDisplayDeviceNameW(src_name, orig_monitors[i].first)) {
                  src.position.x = new_layout[i].left;
                  src.position.y = new_layout[i].top;
                  break;
                }
              }
            }
          }
        }
        LONG cfg_res = SetDisplayConfig(
            static_cast<UINT32>(live.paths.size()), live.paths.data(),
            static_cast<UINT32>(live.modes.size()),
            live.modes.empty() ? nullptr : live.modes.data(),
            SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);
        if (cfg_res != ERROR_SUCCESS) {
          LOG_WARN("SuperScreen: in-place layout SetDisplayConfig returned {}, retrying without target modes",
                   cfg_res);
          for (auto& p : live.paths) {
            p.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
          }
          cfg_res = SetDisplayConfig(
              static_cast<UINT32>(live.paths.size()), live.paths.data(),
              static_cast<UINT32>(live.modes.size()),
              live.modes.empty() ? nullptr : live.modes.data(),
              SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);
          if (cfg_res != ERROR_SUCCESS) {
            LOG_WARN("SuperScreen: in-place layout SetDisplayConfig retry returned {}",
                     cfg_res);
          }
        }
      }
      if (is_mttvdd && chosen.refresh_rate > 1) {
        DEVMODEW applied_hz{};
        applied_hz.dmSize = sizeof(applied_hz);
        if (!EnumDisplaySettingsExW(device_name.c_str(), ENUM_CURRENT_SETTINGS,
                                    &applied_hz, 0) ||
            applied_hz.dmDisplayFrequency !=
                static_cast<DWORD>(chosen.refresh_rate)) {
          DEVMODEW dm_hz{};
          dm_hz.dmSize = sizeof(dm_hz);
          dm_hz.dmFields = DM_DISPLAYFREQUENCY;
          dm_hz.dmDisplayFrequency = static_cast<DWORD>(chosen.refresh_rate);
          ChangeDisplaySettingsExW(device_name.c_str(), &dm_hz, nullptr, 0,
                                   nullptr);
        }
      }
    } else {
      DEVMODEW dm{};
      dm.dmSize = sizeof(dm);
      dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL |
                    DM_DISPLAYFREQUENCY | DM_POSITION;
      dm.dmPelsWidth = static_cast<DWORD>(chosen.width);
      dm.dmPelsHeight = static_cast<DWORD>(chosen.height);
      dm.dmBitsPerPel = 32;
      dm.dmDisplayFrequency = static_cast<DWORD>(chosen.refresh_rate);
      dm.dmPosition.x = target_pos_x;
      dm.dmPosition.y = target_pos_y;
      const LONG chg = ChangeDisplaySettingsExW(device_name.c_str(), &dm,
                                                nullptr, 0, nullptr);
      if (chg != DISP_CHANGE_SUCCESSFUL) {
        LOG_WARN("SuperScreen: ChangeDisplaySettingsExW({}x{}@{}Hz) returned {}",
                 chosen.width, chosen.height, chosen.refresh_rate, chg);
        // Try without forcing frequency in case fallback driver expects default.
        dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL | DM_POSITION;
        ChangeDisplaySettingsExW(device_name.c_str(), &dm, nullptr, 0, nullptr);
      }
    }
  }

  DEVMODEW applied{};
  applied.dmSize = sizeof(applied);
  if (EnumDisplaySettingsExW(device_name.c_str(), ENUM_CURRENT_SETTINGS,
                             &applied, 0)) {
    *actual_w = static_cast<int>(applied.dmPelsWidth);
    *actual_h = static_cast<int>(applied.dmPelsHeight);
    *actual_hz = static_cast<int>(applied.dmDisplayFrequency > 1
                                      ? applied.dmDisplayFrequency
                                      : chosen.refresh_rate);
  } else {
    *actual_w = chosen.width;
    *actual_h = chosen.height;
    *actual_hz = chosen.refresh_rate;
  }
  *fallback_60hz = !is_mttvdd || (*actual_hz <= 60 && req_hz > 60);
  if (out_replaced_in_place) *out_replaced_in_place = used_in_place_layout;
  *out_device_name = device_name;

  // Migrate windows captured from the replaced physical monitor onto its replacement.
  if (used_in_place_layout && !saved_windows.empty()) {
    Sleep(120);
    for (const auto& w : saved_windows) {
      if (!IsWindow(w.hwnd) || !IsWindowVisible(w.hwnd)) continue;
      if (w.maximized) {
        ShowWindow(w.hwnd, SW_RESTORE);
        const int max_w = (std::max)(200, *actual_w - 80);
        const int max_h = (std::max)(150, *actual_h - 80);
        const int orig_win_w =
            (std::min)(max_w, static_cast<int>(w.bounds.right - w.bounds.left));
        const int orig_win_h =
            (std::min)(max_h, static_cast<int>(w.bounds.bottom - w.bounds.top));
        SetWindowPos(w.hwnd, nullptr, target_pos_x + 40, target_pos_y + 40,
                     orig_win_w, orig_win_h,
                     SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
        ShowWindow(w.hwnd, SW_MAXIMIZE);
      } else {
        const int win_w = static_cast<int>(w.bounds.right - w.bounds.left);
        const int win_h = static_cast<int>(w.bounds.bottom - w.bounds.top);
        const int max_x = target_pos_x + (std::max)(0, *actual_w - (std::min)(win_w, *actual_w));
        const int max_y = target_pos_y + (std::max)(0, *actual_h - (std::min)(win_h, *actual_h));
        const int nx = std::clamp(
            static_cast<int>(target_pos_x) + static_cast<int>(w.rel_x * (*actual_w)),
            static_cast<int>(target_pos_x), max_x);
        const int ny = std::clamp(
            static_cast<int>(target_pos_y) + static_cast<int>(w.rel_y * (*actual_h)),
            static_cast<int>(target_pos_y), max_y);
        SetWindowPos(w.hwnd, nullptr, nx, ny, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE |
                         SWP_ASYNCWINDOWPOS);
      }
    }
  }

  std::string active_summary;
  int active_count = 0;
  DisplayLayout verify;
  if (verify.Read(QDC_ONLY_ACTIVE_PATHS)) {
    active_count = static_cast<int>(verify.paths.size());
    for (const auto& p : verify.paths) {
      if (!active_summary.empty()) active_summary += ", ";
      const std::string name = Narrow(SourceDeviceNameForPath(p));
      if (p.sourceInfo.modeInfoIdx != DISPLAYCONFIG_PATH_MODE_IDX_INVALID &&
          p.sourceInfo.modeInfoIdx < verify.modes.size() &&
          verify.modes[p.sourceInfo.modeInfoIdx].infoType ==
              DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) {
        const auto& src = verify.modes[p.sourceInfo.modeInfoIdx].sourceMode;
        active_summary += name + "(" + std::to_string(src.position.x) + "," +
                          std::to_string(src.position.y) + " " +
                          std::to_string(src.width) + "x" +
                          std::to_string(src.height) + ")";
      } else {
        active_summary += name;
      }
    }
  }

  LOG_INFO("SuperScreen: applied '{}' {}x{}@{}Hz (physical_off={}, replaced_in_place={}, replace_target='{}', active_count={}, active=[{}], engine={})",
           Narrow(device_name), *actual_w, *actual_h, *actual_hz,
           turn_off_physical, used_in_place_layout,
           Narrow(replace_device_name), active_count, active_summary,
           is_mttvdd ? "mttvdd" : "usbmmidd");
  return true;
}

void WriteChannelStatus(HANDLE mutex, SharedSuperScreenState* shared,
                        SuperScreenState state, int w, int h, int hz,
                        bool fallback_60hz, bool physical_off,
                        bool replaced_in_place, uint32_t applied_seq,
                        const std::wstring& dev_name,
                        const std::string& error_code) {
  if (!shared || !mutex) return;
  WaitForSingleObject(mutex, 1000);
  shared->state = static_cast<int>(state);
  shared->actual_width = w;
  shared->actual_height = h;
  shared->actual_refresh_rate = hz;
  shared->fallback_60hz = fallback_60hz;
  shared->physical_displays_off = physical_off;
  shared->replaced_in_place = replaced_in_place;
  shared->applied_seq = applied_seq;
  std::memset(shared->device_name, 0, sizeof(shared->device_name));
  if (!dev_name.empty()) {
    wcsncpy_s(shared->device_name, dev_name.c_str(), _TRUNCATE);
  }
  std::memset(shared->error_code, 0, sizeof(shared->error_code));
  if (!error_code.empty()) {
    strncpy_s(shared->error_code, error_code.c_str(), _TRUNCATE);
  }
  ReleaseMutex(mutex);
}

void SnapshotChannelRequest(HANDLE mutex, const SharedSuperScreenState* shared,
                            int* w, int* h, int* hz, bool* physical_off,
                            std::wstring* replace_device, uint32_t* seq) {
  WaitForSingleObject(mutex, 1000);
  *w = shared->req_width;
  *h = shared->req_height;
  *hz = shared->req_refresh_rate;
  *physical_off = shared->req_turn_off_physical;
  if (replace_device) {
    *replace_device = shared->req_replace_device;
  }
  *seq = shared->request_seq;
  ReleaseMutex(mutex);
}

std::filesystem::path SuperScreenMarkerPath() {
  wchar_t local_app_data[MAX_PATH]{};
  const DWORD len = GetEnvironmentVariableW(
      L"LOCALAPPDATA", local_app_data, static_cast<DWORD>(MAX_PATH));
  if (len == 0 || len >= MAX_PATH) return {};
  return std::filesystem::path(local_app_data) / L"CrossDesk" /
         L"super_screen_active.marker";
}

void WriteSuperScreenMarker(const char* engine) {
  const auto path = SuperScreenMarkerPath();
  if (path.empty()) return;
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  std::ofstream out(path, std::ios::trunc);
  if (!out.is_open()) return;
  Json data{{"engine", engine ? engine : "unknown"}};
  out << data.dump();
}

void RemoveSuperScreenMarker() {
  const auto path = SuperScreenMarkerPath();
  if (path.empty()) return;
  std::error_code ec;
  std::filesystem::remove(path, ec);
}

int CountDistinctPhysicalTargets(const DisplayLayout& layout) {
  std::vector<DISPLAYCONFIG_PATH_TARGET_INFO> seen;
  for (const auto& p : layout.paths) {
    if (!p.targetInfo.targetAvailable) continue;
    if (IsMttVddDisplayTarget(p.targetInfo) ||
        IsUsbmmiddDisplayTarget(p.targetInfo)) {
      continue;
    }
    const bool already = std::any_of(
        seen.begin(), seen.end(), [&](const DISPLAYCONFIG_PATH_TARGET_INFO& s) {
          return s.adapterId.LowPart == p.targetInfo.adapterId.LowPart &&
                 s.adapterId.HighPart == p.targetInfo.adapterId.HighPart &&
                 s.id == p.targetInfo.id;
        });
    if (!already) seen.push_back(p.targetInfo);
  }
  return static_cast<int>(seen.size());
}

void RestorePhysicalMonitorsAfterOrphanUnplug() {
  SetDisplayConfig(0, nullptr, 0, nullptr,
                   SDC_APPLY | SDC_USE_DATABASE_CURRENT);
  Sleep(300);
  DisplayLayout all_paths;
  DisplayLayout active_paths;
  if (all_paths.Read(QDC_ALL_PATHS) &&
      active_paths.Read(QDC_ONLY_ACTIVE_PATHS)) {
    const int avail_phys = CountDistinctPhysicalTargets(all_paths);
    const int active_phys = CountDistinctPhysicalTargets(active_paths);
    if (avail_phys > active_phys) {
      LOG_WARN(
          "SuperScreen: restoring missing physical monitors via extend "
          "(available={}, active={})",
          avail_phys, active_phys);
      SetDisplayConfig(0, nullptr, 0, nullptr,
                       SDC_APPLY | SDC_TOPOLOGY_EXTEND);
    }
  }
}

}  // namespace

void QueryWindowsSuperScreenCapabilities(bool* supported,
                                         bool* high_refresh_supported) {
  bool sup = false;
  bool high = false;
  if (GetSystemMetrics(SM_REMOTESESSION) == 0) {
    const MttVddPackage mtt = LocateMttVddPackage();
    const UsbmmiddPackage usb = LocateUsbmmiddPackage();
    high = mtt.Available() || IsMttVddDriverInstalled();
    sup = high || usb.Available() || IsUsbmmiddDriverInstalled();
    if (!high || !sup) {
      const std::wstring pipe = OwnSessionHelperPipe();
      Json st;
      std::string err;
      if (!pipe.empty() && QueryHelperPipe(pipe, kCrossDeskSuperScreenStatusCommand,
                                           400, &st, &err)) {
        high = high || st.value("high_refresh_available", false);
        sup = sup || high || st.value("fallback_available", false);
      }
    }
  }
  if (supported) *supported = sup;
  if (high_refresh_supported) *high_refresh_supported = high;
}

int RunWindowsSuperScreenGuard(int argc, char** argv) {
  if (argc != 7) return ERROR_INVALID_PARAMETER;
  HANDLE parent = ParseHandle(argv[2]);
  HANDLE stop = ParseHandle(argv[3]);
  HANDLE ready = ParseHandle(argv[4]);
  HANDLE update = ParseHandle(argv[5]);
  const std::wstring channel_name = Utf8ToWide(argv[6]);
  if (!parent || !stop || !ready || !update || channel_name.empty()) {
    return ERROR_INVALID_HANDLE;
  }
  HANDLE watched[] = {parent, stop};
  if (WaitForMultipleObjects(2, watched, FALSE, 0) != WAIT_TIMEOUT) {
    return ERROR_CANCELLED;
  }

  Handle map{OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, channel_name.c_str())};
  const std::wstring mutex_name = channel_name + L".Mutex";
  Handle mutex{OpenMutexW(SYNCHRONIZE | MUTEX_MODIFY_STATE, FALSE,
                          mutex_name.c_str())};
  if (!map.value || !mutex.value) return ERROR_FILE_NOT_FOUND;

  auto* shared = static_cast<SharedSuperScreenState*>(
      MapViewOfFile(map.value, FILE_MAP_ALL_ACCESS, 0, 0,
                    sizeof(SharedSuperScreenState)));
  if (!shared) return GetLastError();

  auto cleanup_view = [&] { UnmapViewOfFile(shared); };

  Handle owner{CreateMutexW(nullptr, TRUE, kSuperScreenGuardMutex)};
  if (!owner.value || GetLastError() == ERROR_ALREADY_EXISTS) {
    WriteChannelStatus(mutex.value, shared, SuperScreenState::failed, 0, 0, 60,
                       false, false, false, 0, {}, "already_running");
    SetEvent(ready);
    cleanup_view();
    return ERROR_BUSY;
  }

  Handle external_stop{
      CreateEventW(nullptr, TRUE, FALSE, kSuperScreenStopEvent)};
  if (external_stop.value) ResetEvent(external_stop.value);

  if (GetWindowsPrivacyOutputState() != PrivacyOutputState::inactive) {
    WriteChannelStatus(mutex.value, shared, SuperScreenState::failed, 0, 0, 60,
                       false, false, false, 0, {}, "privacy_active");
    SetEvent(ready);
    cleanup_view();
    return ERROR_BUSY;
  }

  DisplayLayout original;
  if (!original.Read(QDC_ONLY_ACTIVE_PATHS)) {
    WriteChannelStatus(mutex.value, shared, SuperScreenState::failed, 0, 0, 60,
                       false, false, false, 0, {}, "apply_failed");
    SetEvent(ready);
    cleanup_view();
    return ERROR_BAD_CONFIGURATION;
  }
  {
    std::vector<DISPLAYCONFIG_PATH_INFO> physical_paths;
    for (const auto& p : original.paths) {
      if (!IsMttVddDisplayTarget(p.targetInfo) &&
          !IsUsbmmiddDisplayTarget(p.targetInfo)) {
        physical_paths.push_back(p);
      }
    }
    if (!physical_paths.empty() &&
        physical_paths.size() < original.paths.size()) {
      LOG_WARN("SuperScreen: filtered {} stale virtual path(s) from original layout",
               original.paths.size() - physical_paths.size());
      original.paths = std::move(physical_paths);
    }
  }

  Handle active_event{
      CreateEventW(nullptr, TRUE, FALSE, kSuperScreenActiveEvent)};
  ScopedWindowsPhysicalCoordinates coordinates;
  std::vector<MaximizedWindow> maximized;
  if (coordinates.active()) {
    EnumWindows(MaximizedWindow::Save, reinterpret_cast<LPARAM>(&maximized));
  }
  RECT taskbar{};
  const bool track_taskbar =
      !maximized.empty() &&
      GetWindowRect(FindWindowW(L"Shell_TrayWnd", nullptr), &taskbar) &&
      !IsRectEmpty(&taskbar);

  DualEngineProvisioner provisioner;
  bool layout_changed = false;
  DISPLAYCONFIG_PATH_TARGET_INFO active_vdd_target{};
  bool have_target = false;
  int exit_code = ERROR_SUCCESS;

  while (WaitForMultipleObjects(2, watched, FALSE, 0) == WAIT_TIMEOUT &&
         (!external_stop.value ||
          WaitForSingleObject(external_stop.value, 0) != WAIT_OBJECT_0)) {
    int req_w = 0, req_h = 0, req_hz = 60;
    bool req_off = true;
    std::wstring req_replace_device;
    uint32_t req_seq = 0;
    SnapshotChannelRequest(mutex.value, shared, &req_w, &req_h, &req_hz,
                           &req_off, &req_replace_device, &req_seq);
    ResetEvent(update);

    bool using_mttvdd = false;
    std::string err_code;
    if (!provisioner.Acquire(req_w, req_h, req_hz, watched, &using_mttvdd,
                             &err_code)) {
      WriteChannelStatus(mutex.value, shared, SuperScreenState::failed, 0, 0,
                         60, false, false, false, req_seq, {},
                         err_code.empty() ? "driver_unavailable" : err_code);
      SetEvent(ready);
      exit_code = ERROR_DEVICE_NOT_AVAILABLE;
      break;
    }
    WriteSuperScreenMarker(using_mttvdd ? "mttvdd" : "usbmmidd");

    DISPLAYCONFIG_PATH_TARGET_INFO target{};
    bool is_mttvdd = false;
    const ULONGLONG deadline = GetTickCount64() + 5000;
    while (!FindVirtualTargetInConfig(using_mttvdd, &target, &is_mttvdd)) {
      if (WaitForMultipleObjects(2, watched, FALSE, 150) != WAIT_TIMEOUT) {
        err_code = "cancelled";
        break;
      }
      if (GetTickCount64() >= deadline) {
        err_code = "timeout";
        break;
      }
    }
    if (!err_code.empty()) {
      WriteChannelStatus(mutex.value, shared, SuperScreenState::failed, 0, 0,
                         60, false, false, false, req_seq, {}, err_code);
      SetEvent(ready);
      exit_code = ERROR_NOT_FOUND;
      break;
    }

    int act_w = 0, act_h = 0, act_hz = 60;
    bool fallback_60 = false;
    bool replaced_in_place = false;
    std::wstring dev_name;
    if (!ApplySuperScreenTopologyAndMode(
            original, target, is_mttvdd, req_w, req_h, req_hz, req_off,
            req_replace_device, watched, &act_w, &act_h, &act_hz, &fallback_60,
            &replaced_in_place, &dev_name, &err_code)) {
      WriteChannelStatus(mutex.value, shared, SuperScreenState::failed, 0, 0,
                         60, false, false, false, req_seq, {},
                         err_code.empty() ? "apply_failed" : err_code);
      SetEvent(ready);
      exit_code = ERROR_BAD_CONFIGURATION;
      break;
    }

    layout_changed = true;
    active_vdd_target = target;
    have_target = true;
    if (active_event.value) SetEvent(active_event.value);
    WriteChannelStatus(mutex.value, shared, SuperScreenState::active, act_w,
                       act_h, act_hz, fallback_60, req_off, replaced_in_place,
                       req_seq, dev_name, {});
    SetEvent(ready);

    // Hold and monitor until stop, parent exit, update_event, or target loss.
    bool should_reconfigure = false;
    while (true) {
      HANDLE wait_handles[4] = {parent, stop, update, external_stop.value};
      const DWORD wait_count = external_stop.value ? 4 : 3;
      const DWORD wres =
          WaitForMultipleObjects(wait_count, wait_handles, FALSE, 250);
      if (wres == WAIT_OBJECT_0 || wres == WAIT_OBJECT_0 + 1 ||
          (external_stop.value && wres == WAIT_OBJECT_0 + 3)) {
        break;
      }
      if (wres == WAIT_OBJECT_0 + 2) {
        should_reconfigure = true;
        break;
      }
      if (have_target) {
        DisplayLayout live;
        if (!live.Read(QDC_ONLY_ACTIVE_PATHS) ||
            std::none_of(live.paths.begin(), live.paths.end(),
                         [&](const DISPLAYCONFIG_PATH_INFO& p) {
                           return p.targetInfo.targetAvailable &&
                                  SameTarget(p.targetInfo, active_vdd_target);
                         })) {
          LOG_WARN("SuperScreen: virtual display target disconnected unexpectedly");
          WriteChannelStatus(mutex.value, shared, SuperScreenState::failed, 0,
                             0, 60, false, false, false, req_seq, {},
                             "target_lost");
          exit_code = ERROR_INVALID_STATE;
          break;
        }
      }
    }
    if (!should_reconfigure) break;
  }

  if (active_event.value) ResetEvent(active_event.value);
  provisioner.Release();

  if (layout_changed) {
    bool restored = original.Apply();
    for (int attempt = 0; !restored && attempt < 10; ++attempt) {
      Sleep(100);
      restored = original.Apply();
    }
    if (!restored) {
      SetDisplayConfig(0, nullptr, 0, nullptr,
                       SDC_APPLY | SDC_USE_DATABASE_CURRENT);
    }
    RemoveSuperScreenMarker();
    if (owner.value) {
      ReleaseMutex(owner.value);
      CloseHandle(owner.value);
      owner.value = nullptr;
    }
    if (restored && !maximized.empty()) {
      for (int attempt = 0; !maximized.empty() && attempt < 30; ++attempt) {
        Sleep(100);
        RECT current{};
        if (track_taskbar &&
            (!GetWindowRect(FindWindowW(L"Shell_TrayWnd", nullptr), &current) ||
             !EqualRect(&current, &taskbar))) {
          for (auto& w : maximized) w.work_area_seen = false;
          continue;
        }
        for (auto it = maximized.begin(); it != maximized.end();) {
          if (it->RestoreIfReady()) it = maximized.erase(it);
          else ++it;
        }
      }
    }
  }

  if (!layout_changed) {
    RemoveSuperScreenMarker();
  }
  cleanup_view();
  return exit_code;
}

void RecoverOrphanedWindowsSuperScreen() {
  const auto marker = SuperScreenMarkerPath();
  if (marker.empty()) return;
  std::error_code ec;
  if (!std::filesystem::exists(marker, ec)) return;

  Handle owner{CreateMutexW(nullptr, FALSE, kSuperScreenGuardMutex)};
  if (!owner.value) return;
  const DWORD wr = WaitForSingleObject(owner.value, 0);
  if (wr != WAIT_OBJECT_0 && wr != WAIT_ABANDONED) {
    // Another live guard owns the virtual display; do not disturb it.
    return;
  }

  LOG_WARN(
      "SuperScreen: detected orphaned active marker; recovering virtual and "
      "physical displays");
  std::string err;
  const std::wstring pipe = OwnSessionHelperPipe();
  bool used_helper = false;
  if (!pipe.empty()) {
    Json reply;
    if (QueryHelperPipe(pipe, kCrossDeskSuperScreenUnplugCommand, 2000, &reply,
                        &err)) {
      used_helper = true;
      for (int i = 0; i < 20; ++i) {
        Json st;
        if (!QueryHelperPipe(pipe, kCrossDeskSuperScreenStatusCommand, 1000,
                             &st, &err)) {
          break;
        }
        if (!st.value("busy", false)) break;
        Sleep(250);
      }
    }
  }
  if (!used_helper) {
    if (CountConnectedMttVddTargets() > 0) {
      ReleaseMttVddDisplay(true, &err);
    }
    const UsbmmiddPackage pkg = LocateUsbmmiddPackage();
    for (int i = 0; i < 4; ++i) {
      if (CountConnectedUsbmmiddTargets() <= 0 &&
          CountUsbmmiddMonitors() <= 0) {
        break;
      }
      if (!pkg.Available() || !UnplugUsbmmiddMonitor(pkg, 5000, &err)) {
        break;
      }
      Sleep(300);
    }
  }

  RestorePhysicalMonitorsAfterOrphanUnplug();
  RemoveSuperScreenMarker();
  ReleaseMutex(owner.value);
}

int StopRunningWindowsSuperScreenGuard(DWORD timeout_ms) {
  HANDLE stop_ev =
      OpenEventW(EVENT_MODIFY_STATE, FALSE, kSuperScreenStopEvent);
  if (stop_ev) {
    SetEvent(stop_ev);
    CloseHandle(stop_ev);
  }
  HANDLE guard_mutex = OpenMutexW(SYNCHRONIZE, FALSE, kSuperScreenGuardMutex);
  if (guard_mutex) {
    const DWORD wr = WaitForSingleObject(guard_mutex, timeout_ms);
    if (wr == WAIT_OBJECT_0 || wr == WAIT_ABANDONED) {
      ReleaseMutex(guard_mutex);
    }
    CloseHandle(guard_mutex);
  }
  RecoverOrphanedWindowsSuperScreen();
  return 0;
}

WindowsSuperScreenBackend::~WindowsSuperScreenBackend() { Stop(); }

bool WindowsSuperScreenBackend::WriteRequest(
    int width, int height, int refresh_rate, bool turn_off_physical_displays,
    const std::wstring& replace_device_name) {
  if (!channel_view_ || !channel_mutex_) return false;
  WaitForSingleObject(channel_mutex_, 1000);
  auto* shared = static_cast<SharedSuperScreenState*>(channel_view_);
  ++request_seq_;
  shared->request_seq = request_seq_;
  shared->req_width = width;
  shared->req_height = height;
  shared->req_refresh_rate = refresh_rate;
  shared->req_turn_off_physical = turn_off_physical_displays;
  std::memset(shared->req_replace_device, 0,
              sizeof(shared->req_replace_device));
  if (!turn_off_physical_displays && !replace_device_name.empty()) {
    wcsncpy_s(shared->req_replace_device, replace_device_name.c_str(),
              _TRUNCATE);
  }
  shared->state = static_cast<int>(SuperScreenState::starting);
  ReleaseMutex(channel_mutex_);
  return true;
}

void WindowsSuperScreenBackend::CloseHandles() {
  if (channel_view_) {
    UnmapViewOfFile(channel_view_);
    channel_view_ = nullptr;
  }
  if (channel_map_) {
    CloseHandle(channel_map_);
    channel_map_ = nullptr;
  }
  if (channel_mutex_) {
    CloseHandle(channel_mutex_);
    channel_mutex_ = nullptr;
  }
  if (update_) {
    CloseHandle(update_);
    update_ = nullptr;
  }
  if (ready_) {
    CloseHandle(ready_);
    ready_ = nullptr;
  }
  if (stop_) {
    CloseHandle(stop_);
    stop_ = nullptr;
  }
  if (process_) {
    CloseHandle(process_);
    process_ = nullptr;
  }
  channel_name_.clear();
  stop_requested_ = false;
}

bool WindowsSuperScreenBackend::Start(
    int width, int height, int refresh_rate, bool turn_off_physical_displays,
    std::string* error_code, const std::wstring& replace_device_name) {
  if (process_) {
    if (stop_requested_) {
      WaitForSingleObject(process_, 4000);
      CloseHandles();
    } else {
      return Update(width, height, refresh_rate, turn_off_physical_displays,
                    error_code, replace_device_name);
    }
  }
  static std::atomic<uint32_t> counter{0};
  const uint32_t id = ++counter;
  channel_name_ = L"Local\\CrossDesk.SuperScreenState-" +
                  std::to_wstring(GetCurrentProcessId()) + L"-" +
                  std::to_wstring(id);
  const std::wstring mutex_name = channel_name_ + L".Mutex";

  channel_map_ = CreateFileMappingW(
      INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
      sizeof(SharedSuperScreenState), channel_name_.c_str());
  channel_mutex_ = CreateMutexW(nullptr, FALSE, mutex_name.c_str());
  if (!channel_map_ || !channel_mutex_) {
    CloseHandles();
    if (error_code) *error_code = "channel_init_failed";
    return false;
  }
  channel_view_ = MapViewOfFile(channel_map_, FILE_MAP_ALL_ACCESS, 0, 0,
                                sizeof(SharedSuperScreenState));
  if (!channel_view_) {
    CloseHandles();
    if (error_code) *error_code = "channel_init_failed";
    return false;
  }
  std::memset(channel_view_, 0, sizeof(SharedSuperScreenState));
  WriteRequest(width, height, refresh_rate, turn_off_physical_displays,
               replace_device_name);

  Handle parent;
  SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
  stop_ = CreateEventW(&security, TRUE, FALSE, nullptr);
  ready_ = CreateEventW(&security, TRUE, FALSE, nullptr);
  update_ = CreateEventW(&security, TRUE, FALSE, nullptr);
  if (!stop_ || !ready_ || !update_ ||
      !DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(),
                       GetCurrentProcess(), &parent.value, SYNCHRONIZE, TRUE,
                       0)) {
    CloseHandles();
    if (error_code) *error_code = "channel_init_failed";
    return false;
  }

  std::vector<wchar_t> exe_path(32768);
  DWORD len = GetModuleFileNameW(nullptr, exe_path.data(),
                                 static_cast<DWORD>(exe_path.size()));
  if (!len || len >= exe_path.size()) {
    CloseHandles();
    if (error_code) *error_code = "guard_launch_failed";
    return false;
  }

  HANDLE inherited[] = {parent.value, stop_, ready_, update_};
  SIZE_T attr_bytes = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_bytes);
  std::vector<BYTE> attr_storage(attr_bytes);
  STARTUPINFOEXW startup{};
  startup.StartupInfo.cb = sizeof(startup);
  startup.lpAttributeList =
      reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_storage.data());
  if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0,
                                         &attr_bytes)) {
    CloseHandles();
    if (error_code) *error_code = "guard_launch_failed";
    return false;
  }

  std::wstring cmd =
      L"\"" + std::wstring(exe_path.data()) + L"\" --windows-super-screen-guard";
  for (HANDLE h : inherited) {
    cmd += L" " + std::to_wstring(reinterpret_cast<uintptr_t>(h));
  }
  cmd += L" " + channel_name_;

  PROCESS_INFORMATION child{};
  bool job_fallback = false;
  const bool ok =
      UpdateProcThreadAttribute(startup.lpAttributeList, 0,
                                PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited,
                                sizeof(inherited), nullptr, nullptr) &&
      CreatePrivacyCursorProcess(exe_path.data(), cmd, startup, child,
                                 job_fallback);
  DeleteProcThreadAttributeList(startup.lpAttributeList);
  if (!ok) {
    CloseHandles();
    if (error_code) *error_code = "guard_launch_failed";
    return false;
  }
  CloseHandle(child.hThread);
  process_ = child.hProcess;
  stop_requested_ = false;
  return true;
}

bool WindowsSuperScreenBackend::Update(
    int width, int height, int refresh_rate, bool turn_off_physical_displays,
    std::string* error_code, const std::wstring& replace_device_name) {
  if (!process_) {
    return Start(width, height, refresh_rate, turn_off_physical_displays,
                 error_code, replace_device_name);
  }
  if (stop_requested_) {
    WaitForSingleObject(process_, 4000);
    CloseHandles();
    return Start(width, height, refresh_rate, turn_off_physical_displays,
                 error_code, replace_device_name);
  }
  ResetEvent(ready_);
  if (!WriteRequest(width, height, refresh_rate, turn_off_physical_displays,
                    replace_device_name)) {
    if (error_code) *error_code = "channel_init_failed";
    return false;
  }
  SetEvent(update_);
  return true;
}

void WindowsSuperScreenBackend::Stop() {
  if (!process_) return;
  if (!stop_requested_ && stop_) {
    SetEvent(stop_);
    stop_requested_ = true;
  }
  if (WaitForSingleObject(process_, 100) != WAIT_OBJECT_0) return;
  CloseHandles();
}

bool WindowsSuperScreenBackend::Poll(SuperScreenBackendStatus* status) {
  if (!status) return false;
  if (!process_) {
    status->state = SuperScreenState::off;
    return false;
  }
  DWORD code = 0;
  const bool exited =
      !GetExitCodeProcess(process_, &code) || code != STILL_ACTIVE;

  if (channel_view_ && channel_mutex_) {
    WaitForSingleObject(channel_mutex_, 1000);
    const auto* shared =
        static_cast<const SharedSuperScreenState*>(channel_view_);
    status->state = static_cast<SuperScreenState>(shared->state);
    status->width = shared->actual_width;
    status->height = shared->actual_height;
    status->refresh_rate = shared->actual_refresh_rate;
    status->fallback_60hz = shared->fallback_60hz;
    status->physical_displays_off = shared->physical_displays_off;
    status->replaced_in_place = shared->replaced_in_place;
    status->device_name = shared->device_name;
    status->error_code = shared->error_code;
    ReleaseMutex(channel_mutex_);
  }

  if (exited) {
    const bool was_stop_requested = stop_requested_;
    CloseHandles();
    if (was_stop_requested) {
      status->state = SuperScreenState::off;
      status->error_code.clear();
    } else if (status->state != SuperScreenState::failed) {
      status->state = SuperScreenState::failed;
      if (status->error_code.empty()) status->error_code = "apply_failed";
    }
    return true;
  }

  if (stop_requested_) {
    status->state = SuperScreenState::stopping;
    return false;
  }
  if (WaitForSingleObject(ready_, 0) == WAIT_OBJECT_0) {
    return true;
  }
  status->state = SuperScreenState::starting;
  return false;
}

}  // namespace crossdesk

#endif  // _WIN32
