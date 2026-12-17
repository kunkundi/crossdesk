/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-25
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "screen_lock.h"
#include "service/interactive_desktop.h"

#include <windows.h>
#include <powrprof.h>

#include <cstring>
#include <utility>

#include "rd_log.h"

namespace crossdesk {
namespace {
constexpr wchar_t kDisplaySleepClass[] = L"CrossDesk.DisplaySleep";
constexpr UINT_PTR kConfirmationTimer = 1;

struct DisplaySleepWatch {
  HPOWERNOTIFY subscription;
  std::shared_ptr<void> restore_hold;
};

// The desktop window can accept a posted WM_SYSCOMMAND without acting on it.
// Let DefWindowProc handle it on our own thread, then wait for Windows to
// report the console display state. This window never takes focus.
LRESULT CALLBACK DisplaySleepProc(HWND window, UINT message, WPARAM wp, LPARAM lp) {
  if (message == WM_POWERBROADCAST && wp == PBT_POWERSETTINGCHANGE) {
    const auto* setting = reinterpret_cast<const POWERBROADCAST_SETTING*>(lp);
    if (setting && setting->PowerSetting == GUID_CONSOLE_DISPLAY_STATE &&
        setting->DataLength == sizeof(DWORD)) {
      DWORD state;
      std::memcpy(&state, setting->Data, sizeof(state));
      if (state == PowerMonitorOff) {
        LOG_INFO("Windows confirmed display sleep after disconnect");
        DestroyWindow(window);
      }
    }
    return TRUE;
  }
  if (message == WM_TIMER && wp == kConfirmationTimer) {
    LOG_WARN("Windows did not confirm display sleep within 3 seconds of disconnect request");
    DestroyWindow(window);
    return 0;
  }
  if (message == WM_NCDESTROY) {
    std::unique_ptr<DisplaySleepWatch> watch(reinterpret_cast<DisplaySleepWatch*>(
        SetWindowLongPtrW(window, GWLP_USERDATA, 0)));
    if (watch && watch->subscription) UnregisterPowerSettingNotification(watch->subscription);
  }
  return DefWindowProcW(window, message, wp, lp);
}
}  // namespace

ScreenLockState QueryScreenLock() {
  DWORD flags;
  if (!QueryActiveSessionFlags(flags)) return ScreenLockState::unknown;
  if (flags == WTS_SESSIONSTATE_LOCK) return ScreenLockState::locked;
  if (flags == WTS_SESSIONSTATE_UNLOCK) return ScreenLockState::unlocked;
  return ScreenLockState::unknown;
}

bool LockScreen() {
  if (LockWorkStation()) return true;
  LOG_WARN("LockWorkStation failed: {}", GetLastError());
  return false;
}

bool CanRequestDisplaySleep() {
  SYSTEM_POWER_CAPABILITIES capabilities{};
  if (!GetPwrCapabilities(&capabilities)) {
    LOG_WARN("Cannot query Windows power capabilities: {}", GetLastError());
    return false;
  }
  return !capabilities.AoAc;
}

void RequestDisplaySleep(std::shared_ptr<void> restore_hold) {
  if (!IsCurrentProcessSession(WTSGetActiveConsoleSessionId())) return;
  WNDCLASSW cls{};
  cls.lpfnWndProc = DisplaySleepProc;
  cls.hInstance = GetModuleHandleW(nullptr);
  cls.lpszClassName = kDisplaySleepClass;
  if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
    LOG_WARN("Cannot register display sleep window: {}", GetLastError());
    return;
  }
  HWND window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, kDisplaySleepClass,
      L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, cls.hInstance, nullptr);
  if (!window) {
    LOG_WARN("Cannot create display sleep window: {}", GetLastError());
    return;
  }
  const auto subscription = RegisterPowerSettingNotification(
      window, &GUID_CONSOLE_DISPLAY_STATE, DEVICE_NOTIFY_WINDOW_HANDLE);
  auto watch = std::make_unique<DisplaySleepWatch>();
  watch->subscription = subscription;
  watch->restore_hold = std::move(restore_hold);
  SetLastError(ERROR_SUCCESS);
  if (!SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(watch.get())) &&
      GetLastError() != ERROR_SUCCESS) {
    if (subscription) UnregisterPowerSettingNotification(subscription);
    DestroyWindow(window);
    return;
  }
  watch.release();
  const bool watching = subscription && SetTimer(window, kConfirmationTimer, 3000, nullptr);
  if (!watching) LOG_WARN("Cannot monitor display sleep confirmation: {}", GetLastError());
  LOG_INFO("Requesting display sleep after privacy screen disconnect and lock");
  SendMessageW(window, WM_SYSCOMMAND, SC_MONITORPOWER, 2);
  if (!watching) DestroyWindow(window);
}

}  // namespace crossdesk
