/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-03
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "privacy_display_off.h"

#include <algorithm>
#include <charconv>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>

#include "../virtual_display/usbmmidd_virtual_display.h"
#include "../virtual_display/virtual_display_provisioner.h"
#include "privacy_cursor_process.h"
#include "privacy_display_observation.h"
#include "rd_log.h"

namespace crossdesk {
namespace {
constexpr wchar_t kIsolationEvent[] = L"Local\\CrossDesk.PrivacyIsolatedOutput";

struct Layout {
  std::vector<DISPLAYCONFIG_PATH_INFO> paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes;

  const DISPLAYCONFIG_MODE_INFO* SourceMode(const DISPLAYCONFIG_PATH_INFO& path) const {
    const auto index = path.sourceInfo.modeInfoIdx;
    if (index >= modes.size() || modes[index].infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE)
      return nullptr;
    return &modes[index];
  }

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

std::wstring FitMutexName(const DISPLAYCONFIG_PATH_TARGET_INFO& target) {
  return L"Local\\CrossDesk.PrivacyFit." + std::to_wstring(target.adapterId.HighPart) +
         L"." + std::to_wstring(target.adapterId.LowPart) + L"." + std::to_wstring(target.id);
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

std::optional<bool> WithOwnedPrivacyDisplay(const std::wstring& device, const std::function<bool()>& apply) {
  const auto state = GetWindowsPrivacyOutputState();
  if (state == PrivacyOutputState::inactive) return std::nullopt;
  if (state != PrivacyOutputState::isolated) return false;
  Layout active;
  if (!active.Read() || active.paths.size() != 1) return false;
  const auto target = active.paths.front().targetInfo;
  Handle fit{OpenMutexW(SYNCHRONIZE | MUTEX_MODIFY_STATE, FALSE,
                        FitMutexName(target).c_str())};
  const bool borrowed = !fit.value && GetLastError() == ERROR_FILE_NOT_FOUND;
  if (!fit.value && !borrowed) return false;
  // Advertisements are hints. Serialize actual changes with guard teardown
  // and re-read the target after obtaining the lock.
  std::unique_ptr<void, decltype(&ReleaseMutex)> held(nullptr, ReleaseMutex);
  if (apply && !borrowed) {
    const auto wait = WaitForSingleObject(fit.value, 100);
    if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) return false;
    held.reset(fit.value);
    if (!active.Read() || active.paths.size() != 1 ||
        !SameTarget(target, active.paths.front().targetInfo)) return false;
  }
  const auto& path = active.paths.front();
  DISPLAYCONFIG_SOURCE_DEVICE_NAME name{};
  name.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(name),
                 path.sourceInfo.adapterId, path.sourceInfo.id};
  const bool matches = GetWindowsPrivacyOutputState() == PrivacyOutputState::isolated &&
      path.targetInfo.targetAvailable && IsUsbmmiddDisplayTarget(path.targetInfo) &&
      DisplayConfigGetDeviceInfo(&name.header) == ERROR_SUCCESS &&
      _wcsicmp(device.c_str(), name.viewGdiDeviceName) == 0;
  if (!matches) return false;
  if (borrowed) return std::nullopt;
  return !apply || apply();
}

int RunWindowsPrivacyDisplayGuard(int argc, char** argv) {
  if (argc != 5 && argc != 6) return ERROR_INVALID_PARAMETER;
  const bool follow = argc == 6;
  VirtualDisplayMode requested{};
  if (follow && (!ParseVirtualDisplayPlugCommand(
          std::string(kCrossDeskVirtualDisplayPlugCommandPrefix) + argv[5], &requested) ||
      !ValidPrivacyFitMode({requested.width, requested.height}))) return ERROR_INVALID_PARAMETER;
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
  const bool needs_display = std::none_of(original.paths.begin(), original.paths.end(), usable_target);
  if (needs_display) {
    if (!follow) requested = ResolveVirtualDisplayMode();
    Handle finished{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    if (!finished.value) return GetLastError();
    std::thread cancellation([&] {
      HANDLE handles[] = {finished.value, watched[0], watched[1]};
      if (WaitForMultipleObjects(3, handles, FALSE, INFINITE) != WAIT_OBJECT_0)
        display.RequestCancel();
    });
    const bool acquired = display.Acquire(requested, &error, follow);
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
  const auto* current_mode = active.SourceMode(selected);
  if (!current_mode) return ERROR_BAD_CONFIGURATION;
  auto mode = *current_mode;
  auto& source = mode.sourceMode;
  // Preserve a borrowed display's desktop size. A freshly plugged IDD may
  // still be at its driver default while a physical output is active.
  if (needs_display && (!follow || display.CreatedMonitor()) &&
      (source.width != static_cast<UINT32>(requested.width) ||
       source.height != static_cast<UINT32>(requested.height))) {
    DISPLAYCONFIG_SOURCE_DEVICE_NAME name{};
    name.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(name),
                   selected.sourceInfo.adapterId, selected.sourceInfo.id};
    VirtualDisplayMode chosen{};
    if (DisplayConfigGetDeviceInfo(&name.header) == ERROR_SUCCESS &&
        ChooseUsbmmiddDisplayMode(name.viewGdiDeviceName, requested, &chosen, follow)) {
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
  selected.sourceInfo.modeInfoIdx = 0;
  selected.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
  if (WaitForMultipleObjects(2, watched, FALSE, 0) != WAIT_TIMEOUT) return ERROR_CANCELLED;
  if (SetDisplayConfig(1, &selected, 1, &mode,
      SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES) != ERROR_SUCCESS)
    return ERROR_BAD_CONFIGURATION;
  DWORD result = ERROR_SUCCESS;
  Handle fit;
  if (needs_display && display.CreatedMonitor() && CountUsbmmiddMonitors() == 1) {
    fit.value = CreateMutexW(nullptr, FALSE, FitMutexName(selected.targetInfo).c_str());
  }
  bool announced = false;
  do {
    const auto observation = ObservePrivacyDisplay(announced ? fit.value : nullptr, [&] {
      if (!active.Read() || active.paths.empty()) return PrivacyObservation::unavailable;
      if (active.paths.size() != 1 || !SameTarget(active.paths.front().targetInfo, selected.targetInfo))
        return PrivacyObservation::different_output;
      return active.paths.front().targetInfo.targetAvailable
          ? PrivacyObservation::isolated : PrivacyObservation::unavailable;
    });
    if (observation == PrivacyObservation::switching) continue;
    if (observation != PrivacyObservation::isolated) {
      result = ERROR_INVALID_STATE;
      break;
    }
    if (!announced) {
      const auto* applied = active.SourceMode(active.paths.front());
      if (!applied) { result = ERROR_BAD_CONFIGURATION; break; }
      if (applied->sourceMode.width != source.width || applied->sourceMode.height != source.height) {
        const DisplayResolution actual{int(applied->sourceMode.width), int(applied->sourceMode.height)};
        if (!follow || !display.CreatedMonitor() || !ValidPrivacyFitMode(actual)) {
          result = ERROR_BAD_CONFIGURATION;
          break;
        }
        LOG_WARN("Isolated privacy display applied {}x{} for requested {}x{}",
                 actual.width, actual.height, source.width, source.height);
      }
      if (!SetEvent(state.value) || !SetEvent(ready)) { result = GetLastError(); break; }
      announced = true;
    }
  } while (WaitForMultipleObjects(2, watched, FALSE, 100) == WAIT_TIMEOUT);
  ResetEvent(state.value);
  SetEvent(watched[1]);
  // Drain a mode switch after revoking fit, then unplug while the driver can
  // still enumerate the target. Restore the saved physical topology last.
  if (fit.value) {
    const DWORD wait = WaitForSingleObject(fit.value, INFINITE);
    if (wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED) ReleaseMutex(fit.value);
  }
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

bool WindowsPrivacyDisplayOff::Start(std::string& error, DisplayResolution target) {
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
  if (ValidPrivacyFitMode(target))
    command += L" " + std::to_wstring(target.width) + L"x" + std::to_wstring(target.height);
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
