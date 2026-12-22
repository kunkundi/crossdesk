/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-11
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef CROSSDESK_SUPER_SCREEN_GUARD_WIN_H_
#define CROSSDESK_SUPER_SCREEN_GUARD_WIN_H_

#ifdef _WIN32
#include <Windows.h>
#endif

#include <cstdint>
#include <string>

#include "remote_action.h"

namespace crossdesk {

#ifdef _WIN32

struct SuperScreenBackendStatus {
  SuperScreenState state = SuperScreenState::off;
  bool supported = false;
  bool high_refresh_supported = false;
  bool fallback_60hz = false;
  bool physical_displays_off = false;
  bool replaced_in_place = false;
  int width = 0;
  int height = 0;
  int refresh_rate = 60;
  std::wstring device_name;
  std::string error_code;
};

// True while the Windows Super Screen guard holds an active virtual display.
inline bool IsWindowsSuperScreenActive() {
  HANDLE ev = OpenEventW(SYNCHRONIZE, FALSE, L"Local\\CrossDesk.SuperScreenActive");
  if (!ev) return false;
  const bool active = WaitForSingleObject(ev, 0) == WAIT_OBJECT_0;
  CloseHandle(ev);
  return active;
}

// Queries host support for Super Screen and high refresh rates.
void QueryWindowsSuperScreenCapabilities(bool* supported,
                                         bool* high_refresh_supported);

// Entry point for the out-of-process display guard (`--windows-super-screen-guard`).
int RunWindowsSuperScreenGuard(int argc, char** argv);

// Signals any running Windows Super Screen guard to exit cleanly, waits for it
// to release its guard mutex, and cleans up any orphaned virtual display.
int StopRunningWindowsSuperScreenGuard(DWORD timeout_ms = 8000);

// Recovers orphaned virtual displays left behind if a previous guard process
// was force-killed or crashed before restoring physical monitors.
void RecoverOrphanedWindowsSuperScreen();

class WindowsSuperScreenBackend {
 public:
  WindowsSuperScreenBackend() = default;
  ~WindowsSuperScreenBackend();

  WindowsSuperScreenBackend(const WindowsSuperScreenBackend&) = delete;
  WindowsSuperScreenBackend& operator=(const WindowsSuperScreenBackend&) = delete;

  bool Start(int width, int height, int refresh_rate,
             bool turn_off_physical_displays, std::string* error_code,
             const std::wstring& replace_device_name = {});
  bool Update(int width, int height, int refresh_rate,
              bool turn_off_physical_displays, std::string* error_code,
              const std::wstring& replace_device_name = {});
  void Stop();

  bool active() const { return process_ != nullptr; }
  bool Poll(SuperScreenBackendStatus* status);

 private:
  bool WriteRequest(int width, int height, int refresh_rate,
                    bool turn_off_physical_displays,
                    const std::wstring& replace_device_name = {});
  void CloseHandles();

  HANDLE process_ = nullptr;
  HANDLE stop_ = nullptr;
  HANDLE ready_ = nullptr;
  HANDLE update_ = nullptr;
  HANDLE channel_map_ = nullptr;
  HANDLE channel_mutex_ = nullptr;
  void* channel_view_ = nullptr;
  std::wstring channel_name_;
  uint32_t request_seq_ = 0;
  bool stop_requested_ = false;
};

#endif  // _WIN32

}  // namespace crossdesk

#endif  // CROSSDESK_SUPER_SCREEN_GUARD_WIN_H_
