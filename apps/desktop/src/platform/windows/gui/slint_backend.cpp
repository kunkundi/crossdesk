#include "platform/windows/gui/slint_backend.h"

#include <slint.h>
#include <windows.h>

#include <cstdlib>
#include <iomanip>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>

namespace crossdesk {
namespace {

struct HandleCloser {
  void operator()(HANDLE handle) const noexcept {
    if (handle != INVALID_HANDLE_VALUE) {
      CloseHandle(handle);
    }
  }
};
using ScopedHandle = std::unique_ptr<void, HandleCloser>;

std::string ErrorCode(DWORD code) {
  std::ostringstream text;
  text << "0x" << std::hex << std::uppercase << code;
  return text.str();
}

std::string RunProbeProcess(ULONGLONG deadline, DWORD& exit_code) {
  std::wstring executable(32768, L'\0');
  const DWORD length = GetModuleFileNameW(
      nullptr, executable.data(), static_cast<DWORD>(executable.size()));
  if (length == 0 || length >= executable.size()) {
    return "Unable to locate renderer probe executable";
  }
  executable.resize(length);

  // A job also cleans up the probe if the application is closed while the
  // graphics driver is stuck. Create it suspended so assignment cannot race.
  ScopedHandle job(CreateJobObjectW(nullptr, nullptr));
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
  limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  if (!job ||
      !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation,
                               &limits, sizeof(limits))) {
    return "Unable to create renderer probe job: " + ErrorCode(GetLastError());
  }

  constexpr std::string_view argument = kSlintRendererProbeArgument;
  std::wstring command = L"\"" + executable + L"\" ";
  command.append(argument.begin(), argument.end());
  STARTUPINFOW startup = {sizeof(startup)};
  PROCESS_INFORMATION process = {};
  if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr,
                      FALSE, CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr,
                      nullptr, &startup, &process)) {
    return "Unable to start renderer probe: " + ErrorCode(GetLastError());
  }
  ScopedHandle process_handle(process.hProcess);
  ScopedHandle thread_handle(process.hThread);
  if (!AssignProcessToJobObject(job.get(), process.hProcess) ||
      ResumeThread(process.hThread) == static_cast<DWORD>(-1)) {
    const DWORD error = GetLastError();
    TerminateProcess(process.hProcess, 1);
    return "Unable to run renderer probe: " + ErrorCode(error);
  }

  const auto now = GetTickCount64();
  const DWORD remaining = now < deadline ? static_cast<DWORD>(deadline - now) : 0;
  const DWORD wait = WaitForSingleObject(process.hProcess, remaining);
  if (wait != WAIT_OBJECT_0) {
    // Closing the job kills only our probe, including any stuck driver thread.
    return wait == WAIT_TIMEOUT ? "Slint renderer probe timed out"
                                : "Waiting for renderer probe failed: " +
                                      ErrorCode(GetLastError());
  }
  if (!GetExitCodeProcess(process.hProcess, &exit_code)) {
    return "Unable to read renderer probe result: " + ErrorCode(GetLastError());
  }
  return {};
}

std::string ProbeError(DWORD exit_code, SlintBackendPreference preference) {
  if (exit_code == kSlintProbeNoFrame) {
    return "Slint renderer probe did not complete a frame after showing the window";
  }
  if (exit_code == kSlintProbeSnapshotFailed) {
    return "Slint renderer probe could not read rendered pixels";
  }
  if (exit_code == kSlintProbeWindows10Radeon ||
      exit_code == kSlintProbeWindows11Radeon780M) {
    // The probe completed a frame. Apply compatibility workarounds only in auto mode.
    if (preference == SlintBackendPreference::gpu) return {};
    if (exit_code == kSlintProbeWindows11Radeon780M) {
      return "Selected software rendering to avoid a blank main window on "
             "Windows 11 with Radeon 780M";
    }
    return "Selected software rendering to avoid toolbar flicker on Windows 10 Radeon graphics";
  }
  return exit_code == 0
             ? std::string{}
             : "Slint renderer probe exited with " + ErrorCode(exit_code);
}

}  // namespace

void ConfigureWindowsSlintFontFallback(std::string_view locale) {
  // A launcher can supply its own complete fallback chain.
  if (GetEnvironmentVariableW(L"SLINT_FONT_PATH", nullptr, 0) > 0) return;

  if (locale == "zh-CN") {
    slint::set_extra_font_fallback({"Microsoft YaHei", "DengXian", "Noto Sans CJK SC",
                                    "Source Han Sans SC", "SimHei", "SimSun", "Microsoft JhengHei"});
  } else if (locale == "zh-Hant") {
    slint::set_extra_font_fallback({"Microsoft JhengHei", "Noto Sans CJK TC", "Source Han Sans TC",
                                    "PMingLiU", "MingLiU", "Microsoft YaHei"});
  } else if (locale == "ja") {
    slint::set_extra_font_fallback({"Yu Gothic UI", "Meiryo", "Noto Sans CJK JP", "MS Gothic"});
  } else if (locale == "ko") {
    slint::set_extra_font_fallback({"Malgun Gothic", "Noto Sans CJK KR", "Gulim"});
  } else {
    slint::set_extra_font_fallback({});
  }
}

SlintBackendSelection ConfigureWindowsSlintBackend(SlintBackendPreference preference,
                                                 uint32_t probe_timeout_ms) {
  if (const char* requested = std::getenv("SLINT_BACKEND");
      requested && requested[0] != '\0') {
    return {true, requested, "Using explicitly requested Slint backend"};
  }

  const char* backend = SlintBackendName(preference);
  if (preference != SlintBackendPreference::automatic) {
    if (_putenv_s("SLINT_BACKEND", backend) != 0)
      return {false, {}, "Unable to apply the saved Slint backend"};
    if (preference == SlintBackendPreference::software)
      return {true, backend, "Using saved Slint backend"};
  }

  // Slint creates its own GL context. A successful SDL/WGL capability check
  // cannot validate it, and a Rust panic cannot be caught by C++ exceptions.
  // Exercise Slint in a separate process without touching GL in this process.
  const auto start = GetTickCount64();
  const auto deadline = start + probe_timeout_ms;
  DWORD exit_code = 0;
  auto error = RunProbeProcess(deadline, exit_code);
  // A missed first paint can be transient. Retry only that case and keep
  // both attempts within the original startup budget.
  const bool retry = error.empty() && exit_code == kSlintProbeNoFrame &&
                     GetTickCount64() + kSlintProbeFrameTimeoutMs < deadline;
  if (retry) error = RunProbeProcess(deadline, exit_code);
  if (error.empty()) error = ProbeError(exit_code, preference);
  const auto details = std::string(retry ? " (2 attempts, " : " (1 attempt, ") +
                       std::to_string(GetTickCount64() - start) + " ms)";
  if (error.empty()) {
    return {true, preference == SlintBackendPreference::gpu ? backend : "default",
            "Slint renderer probe rendered successfully" + details};
  }

  // _putenv_s updates the CRT and the OS environment read by slint_cpp.dll.
  // This is process-local so a later launch can retry hardware rendering.
  if (_putenv_s("SLINT_BACKEND", "winit-software") != 0) {
    return {false, {}, "Unable to select Slint software rendering: " + error};
  }
  return {true, "winit-software", error + details};
}

}  // namespace crossdesk
