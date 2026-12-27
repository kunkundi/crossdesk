/*
 * @Author: DI JUNKUN
 * @Date: 2026-04-21
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SERVICE_HOST_H_
#define _SERVICE_HOST_H_

#include <Windows.h>

#include <cstdint>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_set>

#include "unattended_policy.h"

namespace crossdesk {

inline constexpr wchar_t kCrossDeskServiceName[] = L"CrossDeskService";
inline constexpr wchar_t kCrossDeskServiceDisplayName[] = L"CrossDesk Service";
inline constexpr wchar_t kCrossDeskServicePipeName[] =
    L"\\\\.\\pipe\\CrossDeskService";

class CrossDeskServiceHost {
 public:
  CrossDeskServiceHost();
  ~CrossDeskServiceHost();

  int RunAsService();
  int RunInConsole();

 private:
  int RunServiceLoop(bool as_service);
  int InitializeRuntime();
  void ShutdownRuntime();
  void RequestStop();
  void ClientProcessMonitorLoop();
  bool LaunchUnattendedHost(DWORD session_id);
  void StopUnattendedHost();
  void ReportServiceStatus(DWORD current_state, DWORD win32_exit_code,
                           DWORD wait_hint);
  void IpcServerLoop();
  void SessionStateLoop();
  void RefreshInteractiveState();
  void WakeSessionState();
  std::optional<uint64_t> RefreshSessionState();
  std::string AwaitInteractiveSample(std::unique_lock<std::mutex>& lock,
                                     DWORD client_session_id);
  void EnsureSessionHelper();
  void ReapSessionHelper();
  void StopSessionHelper();
  bool LaunchSessionHelper(DWORD session_id);
  void ReapSecureInputHelper();
  void StopSecureInputHelper();
  bool LaunchSecureInputHelper(DWORD session_id,
                               const std::string& interactive_stage,
                               const std::string& interactive_desktop);
  std::wstring GetSessionHelperPath() const;
  std::wstring GetSessionHelperStopEventName(DWORD session_id) const;
  std::wstring GetSecureInputHelperPath() const;
  std::wstring GetSecureInputHelperStopEventName(DWORD session_id) const;
  void ResetSessionHelperReportedStateLocked(const char* error,
                                             DWORD error_code);
  bool GetEffectiveSessionLockedLocked() const;
  bool IsHelperReportingLockScreenLocked() const;
  bool HasSecureInputUiLocked() const;
  void UpdateSasSecureDesktopGraceLocked(const std::string& observed_stage);
  bool IsSasSecureDesktopGraceActiveLocked() const;
  bool ShouldKeepSecureInputHelperLocked(DWORD target_session_id) const;
  std::string ResolveInteractiveStageLocked() const;
  std::string ResolveInteractiveDesktopLocked(
      const std::string& interactive_stage) const;
  void RefreshSessionHelperReportedState();
  void RecordSessionEvent(DWORD event_type, DWORD session_id);
  std::string HandleIpcCommand(const std::string& command,
                               DWORD client_session_id, HANDLE client_pipe);
  std::string BuildStatusResponse(DWORD client_session_id);
  std::string SendSecureAttentionSequence(DWORD client_session_id);
  struct SecureInputTarget {
    DWORD session_id = 0xFFFFFFFF;
    std::string stage;
    std::string desktop;
  };
  // Returns an error response, or an empty string with a validated snapshot.
  std::string ResolveSecureInputTarget(DWORD client_session_id,
                                        SecureInputTarget& target);
  std::string SendSecureDesktopKeyboardInput(DWORD client_session_id,
                                             int key_code, bool is_down,
                                             uint32_t scan_code = 0,
                                             bool extended = false);
  std::string SendSecureDesktopMouseInput(DWORD client_session_id,
                                          int x, int y, int wheel, int flag,
                                          bool relative);
  std::string SendSecureDesktopTextInput(DWORD client_session_id,
                                         const std::string& text);

  static void WINAPI ServiceMain(DWORD argc, LPWSTR* argv);
  static BOOL WINAPI ConsoleControlHandler(DWORD control_type);
  static DWORD WINAPI ServiceControlHandler(DWORD control, DWORD event_type,
                                            LPVOID event_data, LPVOID context);

 private:
  SERVICE_STATUS_HANDLE status_handle_ = nullptr;
  SERVICE_STATUS service_status_{};
  HANDLE stop_event_ = nullptr;
  std::thread ipc_thread_;
  std::thread session_state_thread_;
  HANDLE session_state_event_ = nullptr;
  // The first protected-window input can arrive immediately after a desktop
  // transition. Let the IPC worker wait for the state worker to finish
  // starting the helper instead of losing that first click or key.
  std::condition_variable secure_input_helper_ready_;
  std::thread client_process_monitor_thread_;
  // Owned exclusively by the monitor, then drained after it joins.
  HANDLE unattended_process_ = nullptr;
  std::atomic<DWORD> unattended_process_id_{0};  // Read by the build query on the IPC thread.
  HANDLE unattended_stop_event_ = nullptr;
  HANDLE unattended_heartbeat_ = nullptr;
  HANDLE unattended_suspended_ = nullptr;
  UnattendedHeartbeat unattended_health_;
  DWORD unattended_session_ = 0xFFFFFFFF;
  std::atomic<uint64_t> unattended_logoff_generation_{0};
  std::mutex state_mutex_;
  // Preserve RDP ownership when Windows clears the protocol after disconnect.
  std::unordered_set<DWORD> rdp_sessions_;
  uint64_t session_state_generation_ = 0;
  std::condition_variable sample_ready_;
  ULONGLONG last_sample_tick_ = 0;
  ULONGLONG fast_poll_until_ = 0;
  ULONGLONG last_session_transition_tick_ = 0;
  bool session_lock_state_known_ = false;
  HANDLE lifetime_mutex_ = nullptr;
  std::wstring lifetime_mutex_name_;
  DWORD active_session_id_ = 0xFFFFFFFF;
  DWORD process_session_id_ = 0xFFFFFFFF;
  DWORD input_desktop_error_code_ = 0;
  DWORD session_helper_process_id_ = 0;
  DWORD session_helper_session_id_ = 0xFFFFFFFF;
  DWORD session_helper_exit_code_ = 0;
  DWORD session_helper_last_error_code_ = 0;
  DWORD session_helper_status_error_code_ = 0;
  DWORD session_helper_report_session_id_ = 0xFFFFFFFF;
  DWORD session_helper_report_process_id_ = 0;
  DWORD session_helper_report_input_desktop_error_code_ = 0;
  DWORD secure_input_helper_process_id_ = 0;
  DWORD secure_input_helper_session_id_ = 0xFFFFFFFF;
  DWORD secure_input_helper_exit_code_ = 0;
  DWORD secure_input_helper_last_error_code_ = 0;
  DWORD last_session_event_type_ = 0;
  DWORD last_session_event_session_id_ = 0xFFFFFFFF;
  ULONGLONG started_at_tick_ = 0;
  ULONGLONG last_sas_tick_ = 0;
  ULONGLONG session_helper_started_at_tick_ = 0;
  ULONGLONG session_helper_report_state_age_ms_ = 0;
  ULONGLONG session_helper_report_uptime_ms_ = 0;
  ULONGLONG secure_input_helper_started_at_tick_ = 0;
  // Short idle grace after a validated user-desktop input request. This keeps
  // the SYSTEM helper available for elevated windows such as Task Manager.
  ULONGLONG user_desktop_input_until_tick_ = 0;
  ULONGLONG sas_secure_desktop_until_tick_ = 0;
  bool session_locked_ = false;
  bool logon_ui_visible_ = false;
  bool consent_ui_visible_ = false;
  bool prelogin_ = false;
  bool secure_desktop_active_ = false;
  bool input_desktop_available_ = false;
  bool session_helper_running_ = false;
  bool session_helper_status_ok_ = false;
  bool session_helper_report_session_locked_ = false;
  bool session_helper_report_input_desktop_available_ = false;
  bool session_helper_report_lock_app_visible_ = false;
  bool session_helper_report_logon_ui_visible_ = false;
  bool session_helper_report_consent_ui_visible_ = false;
  bool session_helper_report_ui_processes_complete_ = false;
  bool session_helper_report_secure_desktop_active_ = false;
  bool session_helper_report_credential_ui_visible_ = false;
  bool session_helper_report_unlock_ui_visible_ = false;
  bool secure_input_helper_running_ = false;
  bool console_mode_ = false;
  bool sas_secure_desktop_seen_ = false;
  DWORD last_sas_error_code_ = 0;
  bool last_sas_success_ = false;
  HANDLE session_helper_process_handle_ = nullptr;
  HANDLE session_helper_stop_event_ = nullptr;
  HANDLE secure_input_helper_process_handle_ = nullptr;
  HANDLE secure_input_helper_stop_event_ = nullptr;
  std::string input_desktop_name_;
  std::string session_username_;
  std::string last_sas_error_;
  std::string session_helper_last_error_;
  std::string session_helper_status_error_;
  std::string session_helper_report_input_desktop_;
  std::string session_helper_report_interactive_stage_;
  std::string secure_input_helper_last_error_;
  std::string secure_input_helper_interactive_stage_;
  std::string secure_input_helper_interactive_desktop_;

  static CrossDeskServiceHost* instance_;
};

enum class ServiceRegistrationState {
  not_installed,
  current,
  repair_required,
  query_failed,
};
// start_type receives the registered start type, or SERVICE_DEMAND_START when
// the service is not installed. matches_binary also identifies an installation
// with a disabled service or missing helper.
ServiceRegistrationState QueryCrossDeskServiceRegistration(
    const std::wstring& binary_path, DWORD* error_code = nullptr,
    DWORD* start_type = nullptr, bool* matches_binary = nullptr);
// Shared by the installer and CrossDesk.exe --service-install. Returns a
// Win32 exit code, including failures before the SCM is reached.
int RunServiceInstallCommand(const std::wstring& binary_path);
// Both CLI entry points must hold the service and GUI leases during cleanup.
int RunServicePurgeCommand(bool include_app_data);
bool InstallCrossDeskService(const std::wstring& binary_path);
bool InstallCrossDeskService(const std::wstring& binary_path, DWORD start_type);
// Switch between boot and on-demand start; a missing service counts as
// disabled.
bool SetCrossDeskServiceAutoStart(bool enabled);
bool SetCrossDeskServiceStartType(DWORD start_type);
bool RepairCrossDeskService(const std::wstring& binary_path);
bool UninstallCrossDeskService();
bool StartCrossDeskService();
bool StartAndWaitForCrossDeskService();
bool StopCrossDeskService(DWORD timeout_ms = 20000);
std::string QueryCrossDeskService(const std::string& command,
                                  DWORD timeout_ms = 1000);
std::string SendCrossDeskSecureDesktopKeyInput(int key_code, bool is_down,
                                               uint32_t scan_code = 0,
                                               bool extended = false,
                                               DWORD timeout_ms = 1000);
std::string SendCrossDeskSecureDesktopMouseInput(int x, int y, int wheel,
                                                 int flag, bool relative,
                                                 DWORD timeout_ms = 1000);
std::string SendCrossDeskSecureDesktopTextInput(const std::string& text,
                                                DWORD timeout_ms = 1000);

}  // namespace crossdesk

#endif
