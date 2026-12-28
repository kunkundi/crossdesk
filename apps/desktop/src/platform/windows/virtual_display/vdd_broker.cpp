/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-17
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "vdd_display.h"

#include <cfgmgr32.h>
#include <sddl.h>
#include <shellapi.h>

#include <filesystem>
#include <thread>
#include <utility>

#include "../executable_path.h"
#include "../service/named_pipe_deadline.h"
#include "rd_log.h"

namespace crossdesk {
namespace {
using pipe_deadline_detail::Handle;
using pipe_deadline_detail::Transfer;

// Only pixel dimensions cross this channel. Neither executable paths
// nor PnP IDs come from a client. Keep one connection for the device lifetime.
struct Request {
  DWORD width, height;
  VddViewportModes viewport_modes{};
  VddViewportModes recent_modes{};
};
constexpr DWORD kBasicRequestSize = sizeof(DWORD) * 2;
constexpr DWORD kTwoViewportRequestSize = kBasicRequestSize + 2 * sizeof(VirtualDisplayMode);
constexpr DWORD kViewportRequestSize = kBasicRequestSize + sizeof(VddViewportModes);
struct Reply {
  wchar_t instance[MAX_DEVICE_ID_LEN]{};
  char error[128]{};
};

std::wstring PipeName(VddRole role, DWORD pid) {
  std::wstring name = L"\\\\.\\pipe\\CrossDesk.VDD.";
  switch (role) {
    case VddRole::headless: name += L"Headless"; break;
    case VddRole::privacy: name += L"Privacy"; break;
    case VddRole::viewport: name += L"PrivacyViewport"; break;
    case VddRole::extended: name += L"Extended"; break;
  }
  if (pid) name += L"." + std::to_wstring(pid);
  return name;
}

bool RunsSiblingExecutable(HANDLE process, const wchar_t* executable) {
  const auto expected = platform::SiblingExecutablePath(executable);
  wchar_t path[MAX_PATH]{};
  DWORD size = MAX_PATH;
  return process && !expected.empty() && QueryFullProcessImageNameW(process, 0, path, &size) &&
         !_wcsicmp(path, expected.c_str());
}

bool TrustedClient(HANDLE pipe, DWORD expected_pid, Handle& process) {
  ULONG pid = 0, session = 0;
  if (!GetNamedPipeClientProcessId(pipe, &pid) || (expected_pid && pid != expected_pid) ||
      !GetNamedPipeClientSessionId(pipe, &session) || session != WTSGetActiveConsoleSessionId())
    return false;
  process.value = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
  return RunsSiblingExecutable(process.value, L"CrossDesk.exe");
}

bool MatchingService(HANDLE pipe) {
  ULONG pid = 0;
  if (!GetNamedPipeServerProcessId(pipe, &pid)) return false;
  Handle service(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
  return RunsSiblingExecutable(service.value, L"crossdesk_service.exe");
}

bool WaitForIo(HANDLE pipe, OVERLAPPED& op, HANDLE stop, HANDLE client, DWORD timeout) {
  HANDLE wait[] = {op.hEvent, client, stop};
  if (!client) wait[1] = stop;
  DWORD bytes = 0;
  const DWORD result = WaitForMultipleObjects(1 + !!client + !!stop, wait, FALSE, timeout);
  if (result != WAIT_OBJECT_0) CancelIoEx(pipe, &op);
  const BOOL complete = GetOverlappedResult(pipe, &op, &bytes, TRUE);
  return result == WAIT_OBJECT_0 && complete;
}

void RunBroker(HANDLE stop, VddRole role, DWORD owner);

void Serve(HANDLE pipe, HANDLE event, HANDLE stop, VddRole role, DWORD owner) {
  const bool viewport = role == VddRole::viewport;
  const bool privacy = role == VddRole::privacy || viewport;
  Handle client;
  Request request{};
  DWORD bytes = 0, code = 0;
  if (!TrustedClient(pipe, owner, client) ||
      !Transfer(pipe, event, false, &request, sizeof(request), GetTickCount64() + 2000,
                &bytes, &code) || (bytes != kBasicRequestSize && bytes != kTwoViewportRequestSize &&
                                    bytes != kViewportRequestSize && bytes != sizeof(request)) ||
      !request.width || !request.height ||
      request.width > 16384 || request.height > 16384) return;
  VirtualDisplaySettings settings{{int(request.width), int(request.height)}};
  for (const auto* group : {&request.viewport_modes, &request.recent_modes}) {
    for (auto mode : *group) {
      if (!mode.width && !mode.height) continue;
      if (!privacy || mode.width <= 0 || mode.height <= 0 || mode.width > 16384 ||
          mode.height > 16384 || mode.width % 2 || mode.height % 2) return;
    }
  }
  settings.viewport_modes = request.viewport_modes;
  settings.recent_modes = request.recent_modes;
  settings.viewport_output = viewport;
  settings.extended_output = role == VddRole::extended;

  Reply reply;
  auto send = [&] {
    return Transfer(pipe, event, true, &reply, sizeof(reply), GetTickCount64() + 2000,
                    &bytes, &code) && bytes == sizeof(reply);
  };
  VddDisplay display;
  std::string error;
  bool sent = false;
  // A service only uses a pre-staged package. Setup from a portable folder
  // requires a separate interactive UAC approval, even if the service exists.
  const bool ready = viewport || (owner ? InstallVddDriver(&error) == ERROR_SUCCESS
                                        : IsVddDriverStaged());
  if (!ready && error.empty()) error = "vdd_not_staged";
  if (WaitForSingleObject(client.value, 0) != WAIT_TIMEOUT ||
      (stop && WaitForSingleObject(stop, 0) != WAIT_TIMEOUT) ||
      !PeekNamedPipe(pipe, nullptr, 0, nullptr, nullptr, nullptr)) return;
  if (!ready || !display.Create(settings, privacy, &error,
      [&](const std::wstring& instance) {
        if (instance.size() >= MAX_DEVICE_ID_LEN) return false;
        wcscpy_s(reply.instance, instance.c_str());
        sent = send();
        // The service is in session zero. The client confirms CCD arrival
        // in its own session before we remove any temporary mode table.
        char ack = 0;
        return sent && Transfer(pipe, event, false, &ack, 1, GetTickCount64() + 12000,
                                &bytes, &code) && bytes == 1 && ack == 1;
      })) {
    if (!sent) {
      reply.instance[0] = 0;
      strncpy_s(reply.error, error.c_str(), _TRUNCATE);
      send();
    }
    return;
  }

  // Only an interactive owner can verify the desktop and the old adapter.
  if (owner && role == VddRole::headless) RetireLegacyDisplayAfterVddAttach();

  // Reuse the portable owner's single elevation for both optional
  // connectors. The service already has a separate extension broker.
  Handle finished;
  std::thread secondary, extension;
  if (privacy && !viewport) {
    finished.value = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (finished.value) {
      secondary = std::thread(RunBroker, finished.value, VddRole::viewport, GetProcessId(client.value));
      if (owner) extension = std::thread(RunBroker, finished.value, VddRole::extended, owner);
    }
  }
  // Explicit release closes the pipe. Also watch the original process so a
  // crash or an inherited pipe handle cannot strand a display.
  char end = 0;
  OVERLAPPED op{};
  op.hEvent = event;
  ResetEvent(event);
  // For the portable extension, stop only closes admission. The active
  // lease can outlive the primary and still ends on pipe or process exit.
  const bool portable_extension = owner && role == VddRole::extended;
  if (!ReadFile(pipe, &end, 1, &bytes, &op) && GetLastError() == ERROR_IO_PENDING)
    WaitForIo(pipe, op, portable_extension ? nullptr : stop, client.value, INFINITE);
  if (secondary.joinable()) {
    SetEvent(finished.value);
    secondary.join();
  }
  if (!display.Release(&error)) LOG_WARN("VDD broker: {}", error);
  if (extension.joinable()) extension.join();
}

bool LaunchOwner(VddRole role, Handle& child, std::string* error) {
  static std::atomic<ULONGLONG> denied_until{0};
  if (GetTickCount64() < denied_until.load()) {
    *error = "vdd_elevation_declined";
    return false;
  }
  const auto helper = platform::SiblingExecutablePath(L"crossdesk_session_helper.exe");
  const auto args = L"--vdd-owner " + std::to_wstring(GetCurrentProcessId()) +
                    (role == VddRole::extended ? L" extended" :
                     role == VddRole::privacy ? L" privacy" : L" headless");
  SHELLEXECUTEINFOW info{sizeof(info)};
  info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
  info.lpVerb = L"runas";
  info.lpFile = helper.c_str();
  info.lpParameters = args.c_str();
  info.nShow = SW_HIDE;
  if (helper.empty() || !ShellExecuteExW(&info) || !info.hProcess) {
    *error = "vdd_elevation_failed:" + std::to_string(GetLastError());
    denied_until.store(GetTickCount64() + 60000);
    return false;
  }
  child.value = info.hProcess;
  return true;
}

HANDLE Connect(VddRole role, DWORD pid) {
  return CreateFileW(PipeName(role, pid).c_str(), GENERIC_READ | FILE_WRITE_DATA,
                     0, nullptr, OPEN_EXISTING,
                     FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
}

void RunBroker(HANDLE stop, VddRole role, DWORD owner) {
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
          L"D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;0x12008b;;;IU)", SDDL_REVISION_1,
          &descriptor, nullptr)) return;
  SECURITY_ATTRIBUTES sa{sizeof(sa), descriptor, FALSE};
  const auto name = PipeName(role, owner);
  Handle pipe(CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED |
      FILE_FLAG_FIRST_PIPE_INSTANCE, PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE |
      PIPE_REJECT_REMOTE_CLIENTS, 1, 1024, 1024, 0, &sa));
  LocalFree(descriptor);
  Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
  if (pipe.value == INVALID_HANDLE_VALUE || !event.value) return;
  do {
    OVERLAPPED op{};
    op.hEvent = event.value;
    ResetEvent(event.value);
    if (!ConnectNamedPipe(pipe.value, &op)) {
      const DWORD code = GetLastError();
      if (code == ERROR_IO_PENDING) {
        if (!WaitForIo(pipe.value, op, stop, nullptr, stop ? INFINITE : 10000)) break;
      } else if (code != ERROR_PIPE_CONNECTED) {
        DisconnectNamedPipe(pipe.value);
        if (code != ERROR_NO_DATA) break;
        continue;
      }
    }
    Serve(pipe.value, event.value, stop, role, owner);
    DisconnectNamedPipe(pipe.value);
  } while (stop && WaitForSingleObject(stop, 0) == WAIT_TIMEOUT);
}
}  // namespace

void RunVddBroker(HANDLE stop, VddRole role, DWORD owner) {
  RunBroker(stop, role, owner);
}

bool VddDisplay::AcquireRemote(const VirtualDisplaySettings& settings, bool privacy, std::string* error,
                               const std::atomic<bool>& cancelled) {
  const auto role = settings.extended_output ? VddRole::extended :
      privacy ? VddRole::privacy : VddRole::headless;
  Handle child, event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
  if (!event.value) return false;
  Handle pipe;
  if (settings.viewport_output) {
    // A legacy service has no companion endpoint. Never close the primary
    // lease or request elevation in the middle of an isolated session.
    const auto deadline = GetTickCount64() + 1000;
    do {
      pipe.value = Connect(VddRole::viewport, GetCurrentProcessId());
      if (pipe.value != INVALID_HANDLE_VALUE) break;
      Sleep(25);
    } while (!cancelled.load() && GetTickCount64() < deadline);
    ULONG server = 0;
    if (!GetNamedPipeServerProcessId(pipe.value, &server)) {
      *error = "vdd_viewport_unavailable";
      return false;
    }
    Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, server));
    if (!RunsSiblingExecutable(process.value, L"crossdesk_service.exe") &&
        !RunsSiblingExecutable(process.value, L"crossdesk_session_helper.exe")) {
      *error = "vdd_unexpected_viewport_owner";
      return false;
    }
  } else if (IsVddDriverStaged()) {
    pipe.value = Connect(role, 0);
    if (pipe.value == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY) {
      if (WaitNamedPipeW(PipeName(role, 0).c_str(), 1500))
        pipe.value = Connect(role, 0);
      if (pipe.value == INVALID_HANDLE_VALUE) {
        *error = "vdd_device_busy";
        return false;
      }
    }
    // A portable copy can find another installation's machine-wide pipe.
    // That service rejects this client.
    if (pipe.value != INVALID_HANDLE_VALUE && !MatchingService(pipe.value))
      CloseHandle(std::exchange(pipe.value, INVALID_HANDLE_VALUE));
  }
  if (pipe.value == INVALID_HANDLE_VALUE && settings.extended_output && privacy) {
    // Reserving a dormant connector must never show a UAC prompt.
    pipe.value = Connect(role, GetCurrentProcessId());
    ULONG server = 0;
    if (GetNamedPipeServerProcessId(pipe.value, &server)) {
      Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, server));
      if (!RunsSiblingExecutable(process.value, L"crossdesk_session_helper.exe")) {
        *error = "vdd_unexpected_extension_owner";
        return false;
      }
    } else {
      *error = "vdd_extension_unavailable";
      return false;
    }
  }
  if (pipe.value == INVALID_HANDLE_VALUE) {
    if (!settings.allow_setup) {
      *error = "vdd_elevation_required";
      return false;
    }
    if (cancelled.load() || !LaunchOwner(role, child, error)) return false;
    const ULONGLONG deadline = GetTickCount64() + 10000;
    while (!cancelled.load() && GetTickCount64() < deadline) {
      pipe.value = Connect(role, GetCurrentProcessId());
      if (pipe.value != INVALID_HANDLE_VALUE) break;
      if (WaitForSingleObject(child.value, 50) != WAIT_TIMEOUT) break;
    }
    ULONG server = 0;
    if (!GetNamedPipeServerProcessId(pipe.value, &server) || server != GetProcessId(child.value)) {
      *error = "vdd_owner_unavailable";
      return false;
    }
  }
  Request request{DWORD(settings.mode.width), DWORD(settings.mode.height),
                  settings.viewport_modes, settings.recent_modes};
  const DWORD request_size = request.recent_modes.front().width ? sizeof(request) :
      request.viewport_modes.back().width ? kViewportRequestSize :
      request.viewport_modes.front().width ? kTwoViewportRequestSize : kBasicRequestSize;
  Reply reply{};
  DWORD bytes = 0, code = 0;
  if (!Transfer(pipe.value, event.value, true, &request, request_size,
                GetTickCount64() + 2000, &bytes, &code) || bytes != request_size) {
    *error = "vdd_broker_failed:" + std::to_string(code);
    return false;
  }
  // During first-use installation the publisher prompt can remain open.
  // Closing this lease cancels the request even if the owner is still busy.
  const ULONGLONG deadline = GetTickCount64() + 110000;
  DWORD available = 0;
  while (PeekNamedPipe(pipe.value, nullptr, 0, nullptr, &available, nullptr) && !available) {
    if (cancelled.load() || GetTickCount64() >= deadline) {
      *error = cancelled.load() ? "cancelled" : "vdd_broker_timeout";
      return false;
    }
    Sleep(50);
  }
  if (!Transfer(pipe.value, event.value, false, &reply, sizeof(reply),
                GetTickCount64() + 2000, &bytes, &code) || bytes != sizeof(reply)) {
    *error = "vdd_broker_failed:" + std::to_string(code);
    return false;
  }
  reply.error[sizeof(reply.error) - 1] = 0;
  reply.instance[MAX_DEVICE_ID_LEN - 1] = 0;
  const auto expected = settings.extended_output ? kVddExtendedInstance :
      settings.viewport_output ? kVddViewportInstance :
      privacy ? kVddPrivacyInstance : kVddHeadlessInstance;
  if (!reply.instance[0] || _wcsicmp(reply.instance, expected)) {
    *error = reply.error[0] ? reply.error : "vdd_unexpected_instance";
    return false;
  }
  instance_ = reply.instance;
  lease_ = std::exchange(pipe.value, INVALID_HANDLE_VALUE);
  char ack = 1;
  if (!WaitForTarget(privacy, cancelled, error)) {
    Release(nullptr);
    return false;
  }
  if (!Transfer(lease_, event.value, true, &ack, 1, GetTickCount64() + 2000, &bytes, &code)) {
    *error = cancelled.load() ? "cancelled" : "vdd_monitor_not_attached";
    Release(nullptr);
    return false;
  }
  return true;
}
}  // namespace crossdesk
