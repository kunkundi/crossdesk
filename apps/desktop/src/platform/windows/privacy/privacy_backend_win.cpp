/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-11
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include <ShlObj.h>
#include <Windows.h>
#include <dwmapi.h>
#include <winternl.h>
#include <wtsapi32.h>

#include <algorithm>
#include <vector>

#include "../screen_capturer/dxgi_cursor_state.h"
#include "../service/interactive_desktop.h"
#include "../windows_thread_dpi.h"
#include "privacy_backend.h"
#include "privacy_band_guard.h"
#include "privacy_capture_exclusion.h"
#include "privacy_cursor_guard.h"
#include "privacy_display_off.h"
#include "privacy_input_guard.h"
#include "privacy_topology.h"
#include "rd_log.h"

namespace crossdesk {
namespace {

constexpr wchar_t kClassName[] = L"CrossDesk.PrivacyWindow";
constexpr UINT kEmergency = WM_APP + 71;

std::string Error(const char* operation, DWORD code = GetLastError()) {
  const std::string result = std::string(operation) +
                             " failed (Windows error " + std::to_string(code) +
                             ")";
  LOG_ERROR("Privacy: {}", result);
  return result;
}

bool RegisterUnlockShortcut(HWND window, int chord) {
  const UINT mods = MOD_NOREPEAT | ((chord & shortcuts::kCtrl) ? MOD_CONTROL : 0) |
      ((chord & shortcuts::kAlt) ? MOD_ALT : 0) | ((chord & shortcuts::kShift) ? MOD_SHIFT : 0) |
      ((chord & shortcuts::kMeta) ? MOD_WIN : 0);
  return RegisterHotKey(window, chord, mods, chord & shortcuts::kKeyMask) != FALSE;
}

bool DesktopName(HDESK desktop, wchar_t (&name)[256]) {
  DWORD needed = 0;
  return desktop && GetUserObjectInformationW(desktop, UOI_NAME, name,
                                              sizeof(name), &needed);
}

enum class PrivacyDesktopUse { cover, start_isolation, keep_isolation };
bool CheckPrivacyDesktop(PrivacyDesktopUse use, bool* locked = nullptr);

struct MonitorEnumeration {
  std::vector<RECT> rects;
  bool ok = true;
};

BOOL CALLBACK EnumMonitor(HMONITOR monitor, HDC, LPRECT, LPARAM data) {
  auto& result = *reinterpret_cast<MonitorEnumeration*>(data);
  MONITORINFO info{sizeof(info)};
  if (!GetMonitorInfoW(monitor, &info)) {
    Error("GetMonitorInfoW");
    result.ok = false;
    return FALSE;
  }
  result.rects.push_back(info.rcMonitor);
  return TRUE;
}

class WindowsPrivacyBackend final : public PrivacyBackend {
  using DisplayState = WindowsPrivacyDisplay::State;
 public:
  explicit WindowsPrivacyBackend(WindowsPrivacyDisplay* display) : display_(display) {
    wake_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!wake_event_) wake_error_ = Error("CreateEventW privacy commands");
  }

  ~WindowsPrivacyBackend() override {
    Recover();
    if (sink_) DestroyWindow(sink_);
    if (registered_) UnregisterClassW(kClassName, GetModuleHandleW(nullptr));
    if (wake_event_) CloseHandle(wake_event_);
  }

  PrivacyCapabilities Query() override { return QueryForMode(false); }
  PrivacyCapabilities QueryForMode(bool display_off) override {
    if (!wake_event_) return {false, false, wake_error_};
    using RtlGetVersionFn = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
    const auto rtl = reinterpret_cast<RtlGetVersionFn>(
        GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"));
    RTL_OSVERSIONINFOW version{};
    version.dwOSVersionInfoSize = sizeof(version);
    if (!rtl || rtl(&version) != 0 || version.dwMajorVersion < 10 ||
        version.dwBuildNumber < 19041) {
      return {false, false, "Requires Windows 10 2004 (build 19041) or later"};
    }
    BOOL composed = FALSE;
    if (FAILED(DwmIsCompositionEnabled(&composed)) || !composed) {
      return {false, false, "Desktop composition is unavailable"};
    }
    if (GetSystemMetrics(SM_REMOTESESSION)) {
      return {false, false, "Privacy screen requires a local console session"};
    }
    bool locked = false;
    if (!IsWindowsPrivacyDesktopAvailable(display_off, &locked)) {
      return {false, false,
              "Privacy screen requires the unlocked Default desktop"};
    }
    if (display_off) return {true, true, "Virtual display privacy available", locked};
    QUERY_USER_NOTIFICATION_STATE shell_state{};
    if (FAILED(SHQueryUserNotificationState(&shell_state)) ||
        shell_state == QUNS_RUNNING_D3D_FULL_SCREEN) {
      return {false, false,
              "Exclusive fullscreen or unknown display presentation cannot "
              "guarantee privacy coverage"};
    }
    std::string high_band_error;
    if (!PrivacyBandGuard::Available(high_band_error))
      return {false, false, high_band_error};
    return {true, true,
            "High-band privacy screen available"};
  }

  bool Enable(bool block_input, const PrivacyScreenText& text,
              std::string& error) override {
    const auto caps = QueryForMode(text.display_off);
    if (!caps.overlay) {
      error = caps.reason;
      return false;
    }
    if (!Initialize(error)) return false;
    emergency_ = false;
    health_error_.clear();
    if (!SetUnlockShortcut(text.unlock_shortcut, error)) return false;
    active_ = true;
    if (!text.display_off) {
      WaitForHostCursor();
      if (!cursor_guard_.Start(error)) return false;
    }
    block_input_ = block_input;
    if (block_input && !input_guard_.Start(sink_, kEmergency, error))
      return false;
    if (text.display_off) {
      if (!display_) return display_off_.StartPrivacy(error);
      // Only request isolation once local input and emergency recovery are ready.
      display_->state = DisplayState::requested;
      return true;
    }
    if (!band_guard_.Start(text, error)) return false;
    return ReconcileMonitors(error);
  }

  void UpdateText(const PrivacyScreenText& text) override {
    if (!active_) return;
    std::string error;
    if (SetUnlockShortcut(text.unlock_shortcut, error))
      band_guard_.UpdateCoverStyle(text);
  }
  void Recover() override {
    display_off_.Stop();
    if (display_) {
      auto state = display_->state.load();
      while (state != DisplayState::idle && state != DisplayState::releasing &&
             !display_->state.compare_exchange_weak(state, state == DisplayState::shared
                 ? DisplayState::releasing : DisplayState::idle)) {}
    }
    std::string band_error;
    band_guard_.Stop(band_error);
    if (band_guard_.stopped()) windows_.clear();
    input_guard_.Stop();
    block_input_ = false;
    active_ = false;
    std::string hotkey_error;
    SetUnlockShortcut(0, hotkey_error);
    // The sink lives across sessions. Do not let an already-posted emergency
    // command from a closed session cancel a subsequent connection.
    if (sink_) {
      MSG discarded{};
      while (PeekMessageW(&discarded, sink_, WM_HOTKEY, WM_HOTKEY, PM_REMOVE)) {
      }
      while (
          PeekMessageW(&discarded, sink_, kEmergency, kEmergency, PM_REMOVE)) {
      }
    }
    last_check_ = 0;
    last_health_ = {};
    layout_changed_ = false;
    topology_pending_ = false;
    topology_pending_since_ = 0;
    emergency_ = false;
    health_error_.clear();
    std::string cursor_error;
    cursor_guard_.Stop(cursor_error);
  }

  bool RecoveryPending() const override {
    return display_off_.active() || (display_ && display_->state == DisplayState::releasing);
  }

  bool IsRecovered() const override {
    return !RecoveryPending() && band_guard_.stopped() && windows_.empty() &&
           input_guard_.stopped() && !unlock_shortcut_ &&
           cursor_guard_.stopped();
  }

  void Wake() override {
    if (wake_event_) SetEvent(wake_event_);
  }

  void WaitForEvents(unsigned timeout_ms) override {
    const DWORD result = MsgWaitForMultipleObjectsEx(
        wake_event_ ? 1 : 0, wake_event_ ? &wake_event_ : nullptr, timeout_ms,
        QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    if (result == WAIT_FAILED)
      health_error_ = Error("MsgWaitForMultipleObjectsEx privacy thread");
  }

  PrivacyHealth Poll() override {
    // Keep cleanup and health checks moving even under sustained input.
    for (int i = 0; i < 64; ++i) {
      if (!PumpMessage()) break;
    }
    if (emergency_) {
      emergency_ = false;
      return {{}, true};
    }
    if (block_input_) {
      std::string error;
      if (!input_guard_.Healthy(error)) return {error, false};
    }
    if (display_ && !display_off_.active()) {
      const auto state = display_->state.load();
      if (state == DisplayState::requested || state == DisplayState::releasing)
        return {{}, false, false};
      if (state == DisplayState::standalone || state == DisplayState::shared) {
        std::string error;
        if (!display_off_.StartPrivacy(error, state == DisplayState::shared))
          return {error, false};
      }
    }
    if (display_off_.active()) {
      if (!health_error_.empty()) return {health_error_, false};
      const auto health = display_off_.Poll();
      if (!health.failure.empty()) return health;
      const auto now = GetTickCount64();
      if (!last_check_ || now - last_check_ >= 100) {
        last_check_ = now;
        const auto use = health.ready || health.verification_pending
            ? PrivacyDesktopUse::keep_isolation : PrivacyDesktopUse::start_isolation;
        if (!CheckPrivacyDesktop(use))
          return {"The local Windows desktop is no longer available", false};
      }
      return health;
    }
    if (band_guard_.stopped()) return {health_error_, false};
    // Input messages wake the thread immediately; expensive health queries
    // must retain their own cadence instead of running once per input event.
    if (!layout_changed_ && GetTickCount64() - last_check_ < 100) {
      return last_health_;
    }
    last_check_ = GetTickCount64();
    last_health_ = CheckHealth();
    return last_health_;
  }

 private:
  bool SetUnlockShortcut(int chord, std::string& error) {
    if (chord == unlock_shortcut_) return true;
    // Use the chord itself as the ID so queued messages from old bindings
    // are ignored. Reserve the new chord before giving up local recovery.
    if (chord && !RegisterUnlockShortcut(sink_, chord)) {
      const auto code = GetLastError();
      error = Error(("RegisterHotKey " + shortcuts::Label(chord)).c_str(), code);
      return false;
    }
    if (unlock_shortcut_ && !UnregisterHotKey(sink_, unlock_shortcut_) &&
        GetLastError() != ERROR_HOTKEY_NOT_REGISTERED) {
      error = Error("UnregisterHotKey");
      if (chord) UnregisterHotKey(sink_, chord);
      return false;
    }
    unlock_shortcut_ = chord;
    input_guard_.SetUnlockShortcut(chord);
    emergency_ = false;
    return true;
  }

  bool PumpMessage() {
    MSG message{};
    if (!PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) return false;
    if (message.message == WM_QUIT) {
      health_error_ = "Privacy message thread is exiting";
      return false;
    }
    TranslateMessage(&message);
    DispatchMessageW(&message);
    return true;
  }

  void WaitForHostCursor() {
    // Only the privacy thread can wait while the GUI exchanges cursor
    // ownership with the persistent host on subsequent ticks.
    const auto& cursor = SharedDxgiCursorState();
    const auto deadline = GetTickCount64() + 1000;
    while (!emergency_ && health_error_.empty() && GetTickCount64() < deadline &&
           cursor.ExternalControllerAvailable() && !cursor.ExternalCursorHidden()) {
      if (!PumpMessage()) Sleep(10);
    }
  }

  // The broker reconciles hotplug asynchronously; while it does, coverage
  // cannot be verified. Preserve intent for a bounded time only: a broker that
  // never settles must not keep privacy "on" without any verification.
  static constexpr uint64_t kTopologyPendingLimitMs = 3000;

  PrivacyHealth TopologyPending() {
    const uint64_t now = GetTickCount64();
    if (topology_pending_since_ == 0) topology_pending_since_ = now;
    if (now - topology_pending_since_ >= kTopologyPendingLimitMs) {
      return {"Privacy cover topology did not settle after a display change",
              false};
    }
    return {{}, false, false};
  }

  PrivacyHealth CheckHealth() {
    if (!health_error_.empty()) return {health_error_, false};
    if (!band_guard_.Healthy(health_error_)) return {health_error_, false};
    if (!IsWindowsPrivacyDesktopAvailable()) {
      std::string cursor_error;
      cursor_guard_.Stop(cursor_error);
      return {
          "Secure desktop, lock screen or unavailable input desktop; "
          "privacy screen will turn off",
          false};
    }
    std::string cursor_error;
    if (cursor_guard_.delegated()) WaitForHostCursor();
    if (!cursor_guard_.Healthy(cursor_error)) return {cursor_error, false};
    QUERY_USER_NOTIFICATION_STATE shell_state{};
    if (FAILED(SHQueryUserNotificationState(&shell_state)) ||
        shell_state == QUNS_RUNNING_D3D_FULL_SCREEN) {
      return {
          "Exclusive fullscreen or unknown display presentation",
          false};
    }
    if (!ReconcileMonitors(health_error_)) return {health_error_, false};
    if (topology_pending_) return TopologyPending();
    BOOL composed = FALSE;
    if (FAILED(DwmIsCompositionEnabled(&composed)) || !composed) {
      return {
          "Desktop composition stopped; privacy coverage cannot be guaranteed",
          false};
    }
    auto coverage = CheckCoverage();
    if (!coverage.failure.empty()) {
      // The broker may replace an HWND after the snapshot above. Refresh once
      // before treating a stale geometry/handle as loss of privacy coverage.
      if (!ReconcileMonitors(health_error_)) return {health_error_, false};
      if (topology_pending_) return TopologyPending();
      coverage = CheckCoverage();
    }
    return coverage;
  }

  PrivacyHealth CheckCoverage() {
    // Other windows may appear above an intact cover while privacy is active.
    const auto get_band = reinterpret_cast<GetPrivacyWindowBand>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetWindowBand"));
    if (!get_band) return {"High-band window API became unavailable", false};
    for (const auto& w : windows_) {
      DWORD band = 0;
      DWORD affinity = 0;
      BYTE alpha = 0;
      DWORD layered_flags = 0;
      RECT rect{};
      DWORD cloaked = 0;
      if (!get_band(w.cover, &band) || band != kPrivacyWindowBand ||
          !IsWindowVisible(w.cover) || !GetWindowRect(w.cover, &rect) ||
          !SameRect(rect, w.rect) ||
          !(GetWindowLongPtrW(w.cover, GWL_EXSTYLE) & WS_EX_TOPMOST) ||
          !GetLayeredWindowAttributes(w.cover, nullptr, &alpha,
                                      &layered_flags) ||
          alpha != 255 || layered_flags != LWA_ALPHA ||
          !GetWindowDisplayAffinity(w.cover, &affinity) ||
          affinity != kPrivacyWindowDisplayAffinity ||
          FAILED(DwmGetWindowAttribute(w.cover, DWMWA_CLOAKED, &cloaked,
                                       sizeof(cloaked))) ||
          cloaked) {
        return {
            "Privacy window visibility, geometry or capture affinity was lost",
            false};
      }
    }
    return {health_error_, false};
  }

  struct Window {
    RECT rect{};
    HWND cover = nullptr;
  };

  bool Initialize(std::string& error) {
    if (sink_) return true;
    // This dedicated thread owns no existing application windows. Never alter
    // process-wide or Slint/SDL DPI awareness.
    if (!dpi_scope_ || !dpi_scope_->active()) {
      dpi_scope_.reset();
      dpi_scope_ = std::make_unique<ScopedWindowsPhysicalCoordinates>();
    }
    if (!dpi_scope_->active()) {
      error = Error("SetThreadDpiAwarenessContext");
      return false;
    }
    WNDCLASSEXW cls{sizeof(cls)};
    cls.lpfnWndProc = WindowProc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = kClassName;
    cls.hCursor = nullptr;
    cls.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    if (!registered_ && !RegisterClassExW(&cls)) {
      error = Error("RegisterClassExW");
      return false;
    }
    registered_ = true;
    sink_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kClassName,
                            L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr,
                            cls.hInstance, this);
    if (!sink_) {
      error = Error("CreateWindowExW message sink");
      return false;
    }
    return true;
  }

  bool ReconcileMonitors(std::string& error) {
    const auto wait_for_broker = [&] {
      topology_pending_ = true;
      // Preserve intent while a healthy broker reconciles hotplug. Broker
      // failure/heartbeat checks still detect real faults independently.
      error.clear();
      return true;
    };
    MonitorEnumeration monitors;
    if (!EnumDisplayMonitors(nullptr, nullptr, EnumMonitor,
                             reinterpret_cast<LPARAM>(&monitors)) || !monitors.ok) {
      error = Error("EnumDisplayMonitors");
      return false;
    }
    std::vector<PrivacyBandWindow> covers;
    if (!band_guard_.Windows(covers, error)) {
      if (GetLastError() == ERROR_RETRY) return wait_for_broker();
      return false;
    }
    if (!MatchPrivacyTopology(monitors.rects, covers)) return wait_for_broker();

    std::vector<Window> updated;
    for (const auto& cover : covers) {
      HWND hwnd = reinterpret_cast<HWND>(cover.hwnd);
      if (std::none_of(windows_.begin(), windows_.end(), [&](const auto& old) {
            return old.cover == hwnd && SameRect(old.rect, cover.rect);
          })) {
        LOG_INFO("Privacy: reconciled local cover without changing session state: "
                 "bounds=({}, {})-({}, {}), affinity=0x11",
                 cover.rect.left, cover.rect.top, cover.rect.right, cover.rect.bottom);
      }
      updated.push_back({cover.rect, hwnd});
    }
    windows_ = std::move(updated);
    layout_changed_ = false;
    topology_pending_ = false;
    topology_pending_since_ = 0;
    return true;
  }

  static LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wp,
                                     LPARAM lp) {
    if (msg == WM_NCCREATE) {
      const auto create = reinterpret_cast<CREATESTRUCTW*>(lp);
      SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                        reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto self = reinterpret_cast<WindowsPrivacyBackend*>(
        GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_HOTKEY || msg == kEmergency) {
      if (self && hwnd == self->sink_ && self->active_ && self->unlock_shortcut_ &&
          wp == static_cast<WPARAM>(self->unlock_shortcut_))
        self->emergency_ = true;
      return 0;
    }
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (msg == WM_SETCURSOR) {
      SetCursor(nullptr);
      return TRUE;
    }
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_CLOSE) return 0;
    if ((msg == WM_DISPLAYCHANGE || msg == WM_DPICHANGED) && self) {
      self->layout_changed_ = true;
      return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
  }

  std::vector<Window> windows_;
  HWND sink_ = nullptr;
  HANDLE wake_event_ = nullptr;
  std::string wake_error_;
  PrivacyInputGuard input_guard_;
  bool block_input_ = false;
  WindowsPrivacyDisplay* display_;
  WindowsPrivacyDisplayOff display_off_;
  PrivacyCursorGuard cursor_guard_;
  PrivacyBandGuard band_guard_;
  std::unique_ptr<ScopedWindowsPhysicalCoordinates> dpi_scope_;
  bool registered_ = false;
  bool active_ = false;
  int unlock_shortcut_ = 0;
  bool emergency_ = false;
  bool layout_changed_ = false;
  bool topology_pending_ = false;
  uint64_t topology_pending_since_ = 0;
  uint64_t last_check_ = 0;
  PrivacyHealth last_health_;
  std::string health_error_;
};

bool CheckPrivacyDesktop(PrivacyDesktopUse use, bool* locked) {
  // LockApp can display the lock screen while OpenInputDesktop still reports
  // Default. Desktop-name checks alone are NOT a session-unlocked check.
  DWORD session = 0;
  if (!ProcessIdToSessionId(GetCurrentProcessId(), &session) ||
      session != WTSGetActiveConsoleSessionId())
    return false;
  LPWSTR buffer = nullptr;
  DWORD bytes = 0;
  if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, session,
                                   WTSSessionInfoEx, &buffer, &bytes))
    return false;
  const auto info = reinterpret_cast<WTSINFOEXW*>(buffer);
  const bool active = info && bytes >= sizeof(WTSINFOEXW) && info->Level == 1 &&
                      info->Data.WTSInfoExLevel1.SessionState == WTSActive;
  const auto flags = active ? static_cast<LONG>(NormalizeWtsSessionFlags(
                                  info->Data.WTSInfoExLevel1.SessionFlags))
                            : WTS_SESSIONSTATE_UNKNOWN;
  WTSFreeMemory(buffer);
  if (locked) *locked = flags == WTS_SESSIONSTATE_LOCK;
  if (flags == WTS_SESSIONSTATE_LOCK) return use != PrivacyDesktopUse::cover;
  if (flags != WTS_SESSIONSTATE_UNLOCK) return false;

  // UAC can switch an unlocked console to Winlogon or deny access to it.
  // Only keep an already verified output isolated. The guard continues to
  // check the single virtual target, and hooks stay on Default.
  const bool isolated = use == PrivacyDesktopUse::keep_isolation;
  HDESK input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
  if (!input) return isolated && GetLastError() == ERROR_ACCESS_DENIED;
  wchar_t input_name[256]{}, thread_name[256]{};
  const bool named = DesktopName(input, input_name);
  CloseDesktop(input);
  if (!named) return false;
  if (isolated && _wcsicmp(input_name, L"Winlogon") == 0) return true;
  return _wcsicmp(input_name, L"Default") == 0 &&
         DesktopName(GetThreadDesktop(GetCurrentThreadId()), thread_name) &&
         _wcsicmp(input_name, thread_name) == 0;
}

}  // namespace

bool IsWindowsPrivacyShortcutAvailable(int chord) {
  // Probe on the UI thread. Only the privacy worker owns a lasting registration.
  if (!RegisterUnlockShortcut(nullptr, chord)) return false;
  return UnregisterHotKey(nullptr, chord) != FALSE;
}

bool IsWindowsPrivacyDesktopAvailable(bool display_off, bool* locked) {
  return CheckPrivacyDesktop(display_off ? PrivacyDesktopUse::start_isolation
                                         : PrivacyDesktopUse::cover, locked);
}

std::unique_ptr<PrivacyBackend> CreateWindowsPrivacyBackend(WindowsPrivacyDisplay* display) {
  return std::make_unique<WindowsPrivacyBackend>(display);
}

}  // namespace crossdesk
