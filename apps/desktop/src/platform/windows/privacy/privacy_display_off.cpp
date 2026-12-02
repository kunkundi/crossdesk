/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-03
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "privacy_display_off.h"

#include <algorithm>
#include <charconv>
#include <cstring>
#include <thread>
#include <vector>

#include "../virtual_display/usbmmidd_virtual_display.h"
#include "../virtual_display/virtual_display_provisioner.h"
#include "privacy_cursor_process.h"
#include "rd_log.h"

namespace crossdesk {
namespace {
constexpr wchar_t kIsolationEvent[] = L"Local\\CrossDesk.PrivacyIsolatedOutput";

struct Layout {
  std::vector<DISPLAYCONFIG_PATH_INFO> paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes;

  bool Read() {
    for (int retry = 0; retry < 4; ++retry) {
      UINT32 p = 0, m = 0;
      if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &p, &m) || !p) return false;
      paths.resize(p);
      modes.resize(m);
      const LONG result = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &p, paths.data(),
                                             &m, modes.data(), nullptr);
      if (result == ERROR_INSUFFICIENT_BUFFER) continue;
      if (result != ERROR_SUCCESS || !p) return false;
      paths.resize(p);
      modes.resize(m);
      return true;
    }
    return false;
  }
  bool Apply() {
    return SetDisplayConfig(static_cast<UINT32>(paths.size()), paths.data(),
                            static_cast<UINT32>(modes.size()), modes.data(),
                            SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES)
           == ERROR_SUCCESS;
  }
};

bool SameTarget(const DISPLAYCONFIG_PATH_TARGET_INFO& a, const DISPLAYCONFIG_PATH_TARGET_INFO& b) {
  return a.id == b.id && a.adapterId.LowPart == b.adapterId.LowPart &&
         a.adapterId.HighPart == b.adapterId.HighPart;
}

struct Handle {
  HANDLE value = nullptr;
  ~Handle() { if (value) CloseHandle(value); }
};
HANDLE ParseHandle(const char* arg) {
  uintptr_t value = 0;
  const char* end = arg + strlen(arg);
  const auto parsed = std::from_chars(arg, end, value);
  return parsed.ec == std::errc{} && parsed.ptr == end ? reinterpret_cast<HANDLE>(value) : nullptr;
}
}  // namespace

PrivacyOutputState GetWindowsPrivacyOutputState() {
  Handle state{OpenEventW(SYNCHRONIZE, FALSE, kIsolationEvent)};
  if (!state.value) return PrivacyOutputState::inactive;
  return WaitForSingleObject(state.value, 0) == WAIT_OBJECT_0
      ? PrivacyOutputState::isolated : PrivacyOutputState::transitioning;
}

int RunWindowsPrivacyDisplayGuard(int argc, char** argv) {
  if (argc != 5) return ERROR_INVALID_PARAMETER;
  HANDLE watched[] = {ParseHandle(argv[2]), ParseHandle(argv[3])};
  HANDLE ready = ParseHandle(argv[4]);
  if (!ready || WaitForMultipleObjects(2, watched, FALSE, 0) != WAIT_TIMEOUT)
    return ERROR_INVALID_HANDLE;
  Handle owner{CreateMutexW(nullptr, TRUE, L"Local\\CrossDesk.PrivacyDisplayOff")};
  if (!owner.value || GetLastError() == ERROR_ALREADY_EXISTS) return ERROR_BUSY;
  Layout original;
  if (!original.Read()) return ERROR_BAD_CONFIGURATION;
  Handle state{CreateEventW(nullptr, TRUE, FALSE, kIsolationEvent)};
  if (!state.value || GetLastError() == ERROR_ALREADY_EXISTS) return ERROR_BUSY;
  VirtualDisplayProvisioner display;
  std::string error;
  const auto usable_target = [](const auto& path) {
    return path.targetInfo.targetAvailable && IsUsbmmiddDisplayTarget(path.targetInfo);
  };
  // The capture host or the user may already own an attached IDD. A second
  // helper acquisition could release their display during privacy recovery.
  if (std::none_of(original.paths.begin(), original.paths.end(), usable_target)) {
    Handle finished{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    if (!finished.value) return GetLastError();
    std::thread cancellation([&] {
      HANDLE handles[] = {finished.value, watched[0], watched[1]};
      if (WaitForMultipleObjects(3, handles, FALSE, INFINITE) != WAIT_OBJECT_0)
        display.RequestCancel();
    });
    const bool acquired = display.Acquire(ResolveVirtualDisplayMode(false), &error);
    SetEvent(finished.value);
    cancellation.join();
    if (!acquired) {
      LOG_ERROR("Privacy virtual display: {}", error);
      return ERROR_DEVICE_NOT_AVAILABLE;
    }
  }
  Layout active;
  DISPLAYCONFIG_PATH_INFO selected{};
  const auto deadline = GetTickCount64() + 5000;
  do {
    if (active.Read()) {
      const auto target = std::find_if(active.paths.begin(), active.paths.end(), usable_target);
      if (target != active.paths.end()) { selected = *target; break; }
    }
    if (WaitForMultipleObjects(2, watched, FALSE, 100) != WAIT_TIMEOUT)
      return ERROR_CANCELLED;
  } while (GetTickCount64() < deadline);
  if (!(selected.flags & DISPLAYCONFIG_PATH_ACTIVE)) return ERROR_NOT_FOUND;
  selected.sourceInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
  selected.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
  if (WaitForMultipleObjects(2, watched, FALSE, 0) != WAIT_TIMEOUT) return ERROR_CANCELLED;
  if (SetDisplayConfig(1, &selected, 0, nullptr,
      SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES) != ERROR_SUCCESS)
    return ERROR_BAD_CONFIGURATION;
  DWORD result = ERROR_SUCCESS;
  bool announced = false;
  do {
    if (!active.Read() || active.paths.size() != 1 || !active.paths[0].targetInfo.targetAvailable ||
        !SameTarget(active.paths.front().targetInfo, selected.targetInfo)) {
      result = ERROR_INVALID_STATE;
      break;
    }
    if (!announced && (!SetEvent(state.value) || !SetEvent(ready))) { result = GetLastError(); break; }
    announced = true;
  } while (WaitForMultipleObjects(2, watched, FALSE, 100) == WAIT_TIMEOUT);
  ResetEvent(state.value);
  SetEvent(watched[1]);
  // Release an owned IDD while the driver can still enumerate it as attached.
  // Its removal may change the default monitor. Reapply the saved topology last.
  display.Release();
  bool restored = original.Apply();
  for (int attempt = 0; !restored && attempt < 10; ++attempt) {
    Sleep(100);
    restored = original.Apply();
  }
  while (!restored) {
    // A removed connector can invalidate the snapshot. The display database
    // selects Windows' saved topology for the devices currently attached.
    if (SetDisplayConfig(0, nullptr, 0, nullptr, SDC_APPLY | SDC_USE_DATABASE_CURRENT)
        == ERROR_SUCCESS) break;
    Sleep(1000);
    restored = original.Apply();
  }
  return result;
}

WindowsPrivacyDisplayOff::~WindowsPrivacyDisplayOff() {
  Stop();
  if (process_) {
    CloseHandle(process_);
    CloseHandle(stop_);
    CloseHandle(ready_);
  }
}

bool WindowsPrivacyDisplayOff::Start(std::string& error) {
  Handle parent, stop, ready;
  SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
  stop.value = CreateEventW(&security, TRUE, FALSE, nullptr);
  ready.value = CreateEventW(&security, TRUE, FALSE, nullptr);
  if (!stop.value || !ready.value || !DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(),
      GetCurrentProcess(), &parent.value, SYNCHRONIZE, TRUE, 0)) {
    error = "Cannot create display recovery channel";
    return false;
  }
  std::vector<wchar_t> path(32768);
  DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
  if (!length || length >= path.size()) { error = "Cannot locate the display guard"; return false; }
  HANDLE inherited[] = {parent.value, stop.value, ready.value};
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
  PROCESS_INFORMATION child{};
  bool fallback = false;
  bool ok = UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
      inherited, sizeof(inherited), nullptr, nullptr) &&
      CreatePrivacyCursorProcess(path.data(), command, startup, child, fallback);
  DeleteProcThreadAttributeList(startup.lpAttributeList);
  if (!ok) { error = "Cannot start Windows display recovery guard"; return false; }
  CloseHandle(child.hThread);
  process_ = child.hProcess;
  stop_ = stop.value;
  ready_ = ready.value;
  stop.value = ready.value = nullptr;
  return true;
}

PrivacyHealth WindowsPrivacyDisplayOff::Poll() const {
  DWORD code = 0;
  if (!GetExitCodeProcess(process_, &code) || code != STILL_ACTIVE)
    return {"Cannot maintain virtual display isolation (Windows error " + std::to_string(code) + ")", false};
  if (WaitForSingleObject(stop_, 0) == WAIT_OBJECT_0)
    return {"Windows display isolation interrupted", false};
  return {{}, false, WaitForSingleObject(ready_, 0) == WAIT_OBJECT_0};
}

void WindowsPrivacyDisplayOff::Stop() {
  if (!process_) return;
  SetEvent(stop_);
  if (WaitForSingleObject(process_, 100) != WAIT_OBJECT_0) return;
  CloseHandle(process_); process_ = nullptr;
  CloseHandle(stop_); stop_ = nullptr;
  CloseHandle(ready_); ready_ = nullptr;
}
}  // namespace crossdesk
