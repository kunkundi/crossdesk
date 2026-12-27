#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

namespace {

std::filesystem::path FindRepoRoot() {
  std::filesystem::path current = std::filesystem::current_path();
  while (!current.empty()) {
    if (std::filesystem::exists(current / "xmake.lua") &&
        std::filesystem::exists(current /
                                "apps/desktop/src/platform/windows/service/service_host.cpp")) {
      return current;
    }
    current = current.parent_path();
  }
  return {};
}

std::string ReadFile(const std::filesystem::path &path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    return {};
  }

  std::ostringstream stream;
  stream << file.rdbuf();
  std::string contents = stream.str();
  // Normalize CRLF checkouts so multi-line expectations match on Windows
  // hosts with core.autocrlf enabled.
  contents.erase(std::remove(contents.begin(), contents.end(), '\r'),
                 contents.end());
  return contents;
}

bool ExpectContains(const char *name, const std::string &value,
                    const std::string &expected) {
  if (value.find(expected) != std::string::npos) {
    return true;
  }

  std::cerr << name << " missing expected text: " << expected << "\n";
  return false;
}

bool ExpectNotContains(const char *name, const std::string &value,
                       const std::string &unexpected) {
  if (value.find(unexpected) == std::string::npos) {
    return true;
  }

  std::cerr << name << " contains unexpected text: " << unexpected << "\n";
  return false;
}

}  // namespace

int main() {
  const std::filesystem::path repo_root = FindRepoRoot();
  if (repo_root.empty()) {
    std::cerr << "failed to locate repository root\n";
    return 1;
  }

  const std::string service_host =
      ReadFile(repo_root / "apps/desktop/src/platform/windows/service/service_host.cpp");
  const std::string service_host_h =
      ReadFile(repo_root / "apps/desktop/src/platform/windows/service/service_host.h");
  const std::string session_helper =
      ReadFile(repo_root / "apps/desktop/src/platform/windows/service/session_helper_main.cpp");
  const std::string session_processes = ReadFile(
      repo_root / "apps/desktop/src/platform/windows/service/session_ui_processes.h");
  const std::string targets = ReadFile(repo_root / "apps/desktop/xmake/targets.lua");
  const std::string interactive_state =
      ReadFile(repo_root / "apps/desktop/src/platform/windows/service/interactive_state.h");
  const std::string gui_input_sources =
      ReadFile(repo_root / "apps/desktop/src/gui/runtime/peer_data_callbacks.cpp") + "\n" +
      ReadFile(repo_root / "apps/desktop/src/gui/features/input/keyboard_controller.cpp");
  const std::string windows_service_runtime =
      ReadFile(repo_root / "apps/desktop/src/platform/windows/gui/runtime/windows_service_runtime.cpp");
  const std::string windows_input_injector = ReadFile(
      repo_root / "apps/desktop/src/platform/windows/input/windows_input_injector.cpp");
  const std::string windows_input_injector_h = ReadFile(
      repo_root / "apps/desktop/src/platform/windows/input/windows_input_injector.h");
  const std::string screen_capturer_cpp = ReadFile(
      repo_root / "apps/desktop/src/platform/windows/screen_capturer/screen_capturer_win.cpp");

  bool ok = true;
  ok &= ExpectContains("service_host.cpp", service_host,
                       "ParseSecureDesktopMouseIpcCommand");
  ok &= ExpectContains("service_host.cpp", service_host,
                       "BuildSecureInputHelperMouseCommand");
  ok &= ExpectContains("targets.lua", targets,
                       "target(\"crossdesk_session_helper\")");
  ok &= ExpectContains("targets.lua", targets,
                       "add_files(crossdesk_windows_resource,");
  ok &= ExpectContains("session_helper_main.cpp", session_helper,
                       "EnablePerMonitorDpiAwareness");
  ok &= ExpectContains("session_helper_main.cpp", session_helper,
                       "SetProcessDpiAwarenessContext(\n"
                       "      DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)");
  ok &= ExpectContains("session_helper_main.cpp", session_helper,
                       "EnablePerMonitorDpiAwareness();\n\n"
                       "  InitializeHelperLogger();");
  ok &= ExpectContains("service_host.cpp", service_host,
                       "QueryNamedPipeWithDeadline(pipe_name, command, timeout_ms");
  ok &= ExpectNotContains("service_host.cpp", service_host,
                          "constexpr int kPipeConnectRetryCount = 3");
  ok &= ExpectContains("service_host.cpp", service_host,
                       "BuildSecureInputHelperKeyboardCommand(");
  ok &= ExpectContains("service_host.cpp", service_host,
                       "const std::string& interactive_stage");
  ok &= ExpectContains(
      "service_host.h", service_host_h,
      "bool LaunchSecureInputHelper(DWORD session_id,\n"
      "                               const std::string& interactive_stage,\n"
      "                               const std::string& interactive_desktop)");
  ok &= ExpectContains("service_host.h", service_host_h,
                       "std::string secure_input_helper_interactive_stage_");
  ok &= ExpectContains("service_host.cpp", service_host,
                       "SecureInputHelperDesktopForStage");
  ok &= ExpectContains("service_host.cpp", service_host,
                       "consent_ui_visible_ = processes.consent");
  ok &= ExpectContains("session_ui_processes.h", session_processes, "L\"Consent.exe\"");
  ok &= ExpectContains("session_helper_main.cpp", session_helper,
                       "helper_state->consent_ui_visible = processes.consent");
  ok &= ExpectContains("service_host.cpp", service_host,
                       "session_helper_report_input_desktop_available_ &&");
  ok &= ExpectContains("service_host.cpp", service_host,
                       "session_helper_report_consent_ui_visible_");
  ok &= ExpectContains("service_host.cpp", service_host,
                       "secure_input_helper_interactive_desktop_");
  ok &= ExpectContains("service_host.cpp", service_host,
                       "SecureInputHelperDesktopForStage("
                       "interactive_stage, interactive_desktop)");
  ok &= ExpectContains("service_host.cpp", service_host,
                       "return L\"winsta0\\\\\" + interactive_desktop_w");
  ok &= ExpectContains("service_host.cpp", service_host,
                       "return L\"winsta0\\\\Winlogon\"");
  ok &= ExpectContains("service_host.cpp", service_host,
                       "return L\"winsta0\\\\default\"");
  ok &= ExpectContains(
      "service_host.cpp", service_host,
      "secure_input_helper_interactive_stage_ = interactive_stage");
  ok &= ExpectContains("service_host.cpp", service_host,
                       "secure_input_helper_interactive_stage_.clear()");
  ok &= ExpectContains("service_host.cpp", service_host,
                       "LaunchSecureInputHelper(secure_input_target_session_id,");
  ok &= ExpectContains("service_host.cpp", service_host,
                       "\\\"secure_input_helper_stage\\\":\\\"");
  ok &= ExpectContains("service_host.cpp", service_host,
                       "session_helper_report_interactive_stage_");
  ok &= ExpectContains("service_host.cpp", service_host,
                       "return SendSecureDesktopMouseInput");
  ok &= ExpectContains("windows_service_runtime.cpp", windows_service_runtime,
                       "constexpr DWORD kWindowsServiceQueryTimeoutMs = 500");
  ok &=
      ExpectContains("screen_capturer_win.cpp", screen_capturer_cpp,
                     "constexpr DWORD kSecureDesktopStatusPipeTimeoutMs = 500");
  ok &= ExpectContains("windows_service_runtime.cpp", windows_service_runtime,
                       "IsTransientWindowsServiceStatusError(status.error)");
  ok &= ExpectContains("screen_capturer_win.cpp", screen_capturer_cpp,
                       "IsTransientWindowsServiceStatusError(status.error)");
  ok &= ExpectContains("windows_service_runtime.cpp", windows_service_runtime,
                       "Local Windows service temporarily unavailable");
  ok &= ExpectContains("windows_input_injector.cpp", windows_input_injector,
                       "RequiresWindowsInputService");
  ok &= ExpectContains("windows_input_injector.cpp", windows_input_injector,
                       "GetWindowModuleFileNameW");
  ok &= ExpectContains("windows_input_injector.cpp", windows_input_injector,
                       "dde server window");
  ok &= ExpectContains("windows_input_injector.cpp", windows_input_injector,
                       "系统错误");
  ok &= ExpectContains("windows_input_injector.cpp", windows_input_injector,
                       "system_modal_or_protected");
  ok &= ExpectContains("windows_input_injector.cpp", windows_input_injector,
                       "if (denied) return route(Path::service");
  ok &= ExpectContains("windows_input_injector.h", windows_input_injector_h,
                       "bool RequiresWindowsInputService();");
  ok &= ExpectContains("service_host.cpp", service_host,
                       "secure_input_helper_ready_.wait_for");
  ok &= ExpectContains(
      "screen_capturer_win.cpp", screen_capturer_cpp,
      "Windows capturer secure desktop service temporarily \"\n"
      "              \"unavailable");
  ok &= ExpectContains(
      "screen_capturer_win.cpp", screen_capturer_cpp,
      "Windows capturer secure desktop transient frame query failed");
  ok &= ExpectContains("screen_capturer_win.cpp", screen_capturer_cpp,
                       "if (transient_error) {\n"
                       "          LOG_INFO(");
  ok &= ExpectContains("gui_input_sources.cpp", gui_input_sources,
                       "IsTransientSecureDesktopInputFailure");
  ok &= ExpectContains("gui_input_sources.cpp", gui_input_sources,
                       "Secure desktop keyboard injection transient failure");
  ok &= ExpectContains("session_helper_main.cpp", session_helper,
                       "MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE");
  ok &= ExpectContains("session_helper_main.cpp", session_helper,
                       "MOUSEEVENTF_VIRTUALDESK");
  ok &= ExpectContains("session_helper_main.cpp", session_helper,
                       "std::vector<INPUT> inputs");
  ok &= ExpectContains("session_helper_main.cpp", session_helper,
                       "SendInput(static_cast<UINT>(inputs.size())");
  ok &= ExpectNotContains("session_helper_main.cpp", session_helper,
                          "SetCursorPos(request.x, request.y)");
  ok &= ExpectContains("session_helper_main.cpp", session_helper,
                       "NormalizeAbsoluteMouseCoordinate");
  ok &= ExpectContains("session_helper_main.cpp", session_helper,
                       "EnsureThreadInteractiveDesktop");
  ok &= ExpectContains("session_helper_main.cpp", session_helper,
                       "OpenInputDesktop");
  ok &= ExpectContains("session_helper_main.cpp", session_helper,
                       "DesktopNameForInteractiveStage");
  ok &= ExpectContains("session_helper_main.cpp", session_helper,
                       "interactive_stage == \"credential-ui\"");
  ok &= ExpectContains("session_helper_main.cpp", session_helper,
                       "return L\"Winlogon\"");
  ok &= ExpectContains("session_helper_main.cpp", session_helper,
                       "interactive_stage == \"lock-screen\"");
  ok &= ExpectContains("session_helper_main.cpp", session_helper,
                       "return L\"Default\"");
  ok &= ExpectContains("session_helper_main.cpp", session_helper,
                       "EnsureThreadInteractiveDesktopForStage");
  ok &= ExpectContains("session_helper_main.cpp", session_helper,
                       "switch_interactive_desktop_failed");
  ok &= ExpectContains("session_helper_main.cpp", session_helper,
                       "Json BuildInputFailureJson");
  ok &= ExpectContains("session_helper_main.cpp", session_helper,
                       "json[\"target_desktop\"]");
  ok &= ExpectContains("session_helper_main.cpp", session_helper,
                       "json[\"current_desktop\"]");
  ok &= ExpectContains("session_helper_main.cpp", session_helper,
                       "json[\"stage\"]");
  ok &= ExpectContains(
      "session_helper_main.cpp", session_helper,
      "ParseSecureInputKeyboardCommand(command, &key_code, &is_down, "
      "&scan_code,\n"
      "                                      &extended, &interactive_stage,\n"
      "                                      &interactive_desktop)");
  ok &= ExpectContains(
      "session_helper_main.cpp", session_helper,
      "InjectKeyboardInput(key_code, is_down, scan_code, extended,\n"
      "                            interactive_stage, interactive_desktop)");
  ok &= ExpectContains("session_helper_main.cpp", session_helper,
                       "InjectMouseInput(mouse_request)");
  ok &=
      ExpectNotContains("session_helper_main.cpp", session_helper,
                        "EnsureThreadDesktop(L\"Winlogon\", &secure_desktop)");
  ok &= ExpectContains("service_host.cpp", service_host, "winsta0\\\\default");
  ok &= ExpectNotContains(
      "service_host.cpp", service_host,
      "startup_info.lpDesktop = const_cast<LPWSTR>(L\"winsta0\\\\Winlogon\")");
  ok &= ExpectContains("interactive_state.h", interactive_state,
                       "interactive_stage == \"lock-screen\"");
  ok &= ExpectContains("gui_input_sources.cpp", gui_input_sources,
                       "RemoteAction remote_action{};");
  ok &= ExpectContains("windows_service_runtime.cpp", windows_service_runtime,
                       "previous_secure_desktop_interaction");
  ok &= ExpectNotContains(
      "gui_input_sources.cpp", gui_input_sources,
      "runtime->local_service_available_ &&\n"
      "        "
      "IsSecureDesktopInteractionRequired(runtime->local_interactive_stage_)");
  ok &= ExpectContains("screen_capturer_win.cpp", screen_capturer_cpp,
                       "const std::string& stage");
  return ok ? 0 : 1;
}
