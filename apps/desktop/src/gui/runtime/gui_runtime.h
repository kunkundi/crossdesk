/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-04
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _GUI_RUNTIME_H_
#define _GUI_RUNTIME_H_

#include <atomic>
#include <functional>
#include <cstdint>
#include <condition_variable>
#include <deque>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>

#if defined(_WIN32) || (defined(__linux__) && !defined(__OHOS__))
namespace crossdesk::unlock { struct HostExchange; }
#endif

#include "desktop_automation.h"
#include "features/clipboard/clipboard_controller.h"
#include "features/devices/session_device_manager.h"
#include "features/devices/microphone_capture.h"
#include "features/devices/virtual_microphone.h"
#include "features/file_transfer/file_transfer_manager.h"
#include "features/input/keyboard_controller.h"
#include "features/input/remote_input_dispatcher.h"
#include "features/settings/settings_manager.h"
#include "features/settings/remote_display_settings_store.h"
#include "network/lan/lan_session_manager.h"
#include "privacy_controller.h"
#include "runtime/gui_state.h"
#include "runtime/disconnect_lock_policy.h"
#include "runtime/display_resolution_restoration.h"
#include "runtime/announcement_inbox.h"
#include "runtime/peer_event_handler.h"
#include "runtime/peer_transport.h"
#include "runtime/roughtime.h"
#include "runtime/privacy_session_policy.h"
#include "runtime/trusted_devices.h"
#include "runtime/wake_manager.h"
#include "runtime/power_manager.h"
#if defined(__linux__) && !defined(__OHOS__)
#include "platform/linux/screen_capturer/display_scale_linux.h"
#include "platform/linux/virtual_display/evdi_display.h"
#endif
#ifdef __APPLE__
#include "platform/macos/gui/runtime/mac_microphone_defaults.h"
#include "platform/macos/gui/runtime/mac_window_layout.h"
#include "platform/macos/privacy/privacy_display_off.h"
#include "platform/macos/virtual_display/headless_display.h"
#include "platform/macos/gui/runtime/mac_permission_migration.h"
#endif
#ifdef _WIN32
#include "local_host_channel.h"
#include "platform/windows/gui/application/id_session_router.h"
#include "platform/windows/gui/runtime/session_microphone_defaults.h"
#include "platform/windows/gui/runtime/vb_cable_setup.h"
#include "platform/windows/input/locked_mouse_motion.h"
#include "platform/windows/privacy/maximized_window_recovery.h"
#include "platform/windows/privacy/privacy_display_off.h"
#include "platform/windows/virtual_display/vdd_display.h"
#include "runtime/host_ip_policy.h"
#include "runtime/local_host_status.h"
#endif

namespace crossdesk {

#ifdef _WIN32
class DeviceRegistration;
#elif defined(__linux__) && !defined(__OHOS__)
class X11Greeter;
class X11SessionHost;
class X11DesktopAgent;
#endif

// Shared GUI runtime. It owns subsystem controllers and cross-cutting session
// state, but no window lifecycle, UI view, or transport callback methods.
class GuiRuntime : protected gui_detail::GuiState {
 protected:
  using FileTransferState = gui_detail::FileTransferState;
  using RemoteSession = gui_detail::RemoteSession;

  GuiRuntime();
  ~GuiRuntime();

  std::filesystem::path LanDirectory() const;
  void InitializeLan();
  void ApplyLanSettings();
  bool LanAvailable() const;
  void TickLan();
  void BeginShutdown();
  bool ShutdownDrained();
  void RegisterStreams(MiniRtcPeerPtr* peer, size_t display_count);
  void RegisterFileStreams(MiniRtcPeerPtr* peer);
  void ConnectLan(const std::string& address, unsigned port,
                  std::string password, bool remember_password, RemoteSession::StartMode mode);
  int WithController(
      const std::string& id,
      const std::function<int(MiniRtcPeerPtr*, const std::string&)>& operation,
      bool require_trusted = true);
  int SendControllerData(const std::string& id, const char* data, size_t size,
                         const char* label);
  // Caller holds remote_sessions_mutex_.
  std::shared_ptr<PeerEventHandler> ControllerEventsLocked(const std::string& id);
  std::shared_ptr<PeerEventHandler> ControllerEvents(const std::string& id);
  std::vector<std::string> ConnectedControllers(uint64_t* newest_epoch = nullptr,
                                                 bool include_files = false);
  bool IsFileController(const std::string& id);
  nlohmann::json FileHostInformation(bool viewer);
  std::unique_ptr<lan::SessionManager> lan_;
  std::string lan_error_, lan_expected_key_;
  bool lan_saved_password_ = false;

  struct CloudInviteState {
    std::mutex mutex;
    TemporaryPassword active;
    std::string device, host, request, action;
    int port = 0;
    uint64_t sequence = 0;
    TemporaryPassword::Clock::time_point sent{};
    TemporaryPassword::WallClock::time_point wall_sent{};
    bool confirmed = false;
    bool error = false;
  } cloud_invite_;
  std::atomic<bool> refresh_cloud_invite_{true};
  void ReceiveCloudInvite(const nlohmann::json& message);
  std::shared_ptr<lan::Session> lan_connecting_;
  bool lan_stopping_ = false;
  bool lan_waiting_for_time_ = false;
  bool stopping_ = false;
  std::chrono::steady_clock::time_point shutdown_report_at_{};
  struct LanController {
    std::shared_ptr<lan::Session> session;
    std::shared_ptr<PeerEventHandler> events;
  };
  // Protected by remote_sessions_mutex_; snapshots acquire callback leases
  // before releasing that lock, so removal cannot race a raw Peer use.
  std::map<std::string, LanController> lan_controllers_;
  std::string DiagnosticDirectory() const;
  std::atomic<uint64_t> registration_generation_{0};
  std::atomic<bool> server_switching_{false};
  void HideDeviceIdentity();
  int CreateConnectionPeer();
  // Called only on the owning GUI/host thread. A managed frontend may keep
  // its registered host proxy while the network policy drains its ID peers.
  bool IdConnectionsAllowed() const;
  struct IdPeerClose {
    std::string transmission_id;
    std::function<void()> destroy;
    // An invalid future retains a failed teardown for the next policy change.
    std::shared_future<void> completion;
  };
  std::vector<IdPeerClose> id_peer_closes_;
  std::shared_future<void> QueueIdClose(std::function<void()> destroy, std::string transmission_id);
  std::shared_future<void> QueueIdPeerClose(MiniRtcPeerPtr* peer,
      std::shared_ptr<PeerEventHandler> events, std::string transmission_id);
  IdPeerClose* FindIdPeerClose(const std::string& id);
  void PollIdPeerCloses();
  void RetryFailedIdPeerCloses();
  bool IdPeerCleanupFailed() const;
  bool IdConnectionsStopped() const;
  bool DetachedHostFrontend() const {
#ifdef _WIN32
    return managed_host_frontend_ && local_host_ && !local_host_->Connected();
#else
    return false;
#endif
  }
  int ConnectTo(const std::string& remote_id, const char* password,
                bool remember_password, bool bypass_presence_check = false,
                RemoteSession::StartMode mode = {});
  void InitializeViewerPreferences(RemoteSession& session, std::string device);
  void SaveToolbarPreference(RemoteSession& session, bool ToolbarPreferences::*setting, bool enabled);
  // UI thread: mute this receiver without stopping audio for other controllers.
  void MuteRemoteAudio(const std::shared_ptr<RemoteSession>& props);
  void UnmuteRemoteAudio(const std::shared_ptr<RemoteSession>& props);
  void ToggleMicrophone(const std::shared_ptr<RemoteSession>& session);
  void TickMicrophone();
  MicrophoneInputStatus UpdateMicrophoneDefaults();
  void StopMicrophone(RemoteSession::MicrophoneUi result = RemoteSession::MicrophoneUi::off);
  void HandleMicrophoneRequest(const std::string& id, PeerEventHandler* source,
                               MicrophoneControl request);
  void ReceiveMicrophoneAudio(const std::string& id, PeerEventHandler* source,
                              const char* data, size_t size, uint32_t ipc_request = 0);
  void ReleaseIncomingMicrophone(const std::string& id);
  void HandleMicrophoneDeviceRemoved(uint32_t device);
  void SendMicrophoneStatus(const std::string& id, MicrophoneControl status);
  MicrophoneCapture microphone_capture_;
  std::shared_ptr<RemoteSession> microphone_target_;  // UI thread.
  uint32_t next_microphone_request_ = 0;
  std::chrono::steady_clock::time_point microphone_reply_deadline_{};
  bool microphone_capture_started_ = false;
  std::mutex incoming_microphone_mutex_;
  VirtualMicrophone virtual_microphone_;
  bool microphone_input_failed_ = false;
#ifdef __APPLE__
  MacMicrophoneDefaults session_microphone_defaults_;
#endif
#ifdef _WIN32
  // The setup job is shared by Settings and the authorized controller waiting for it.
  void RefreshVbCableEndpoint();
  void StartVbCableSetupLocked();
  void PollVbCableSetup();
  std::future<VbCableSetup> vb_cable_job_;
  std::atomic<VbCableSetup> vb_cable_state_{VbCableSetup::idle};
  SessionMicrophoneDefaults session_microphone_defaults_;
  struct PendingMicrophone {
    std::string controller;
    uint32_t request;
    std::weak_ptr<PeerEventHandler> source;
  };
  std::optional<PendingMicrophone> pending_microphone_;
#endif
  std::string incoming_microphone_controller_;
  uint32_t incoming_microphone_request_ = 0;
  int RequestSingleDevicePresence(const std::string& remote_id,
                                  const char* password, bool remember_password,
                                  RemoteSession::StartMode mode);
  bool CanRegisterDevice();
  Roughtime roughtime_;
  NetworkTimeStatus network_time_ = NetworkTimeStatus::System;
  bool UpdateNetworkTime();
  void TickSignalReconnect();
  int ForceSignalReconnect(bool register_device = false);

  void HandleRecentConnections();
  void QueueIncomingHistory(const IncomingHistory& history);
  void FlushIncomingHistory();
  void ReloadRecentConnections();
  void HandleConnectionStatusChange();
  void HandlePendingRejoins();
  void PollPendingIdJoins();
  void PollIdJoin(const std::shared_ptr<RemoteSession>& props);
  void CancelPendingConnection(const std::string& remote_id);
  void HandlePendingPresenceProbe();
  void HandlePresenceProbeTimeout();
  bool HasActiveSession();
  bool HasRegistration() const;
  bool ApplyConnectionParams(const MiniRtcConnectionParams& params);
  int SendRegistrationMessage(const char* data, size_t size);
  void HandleServerControllerDisconnected(const std::string& remote_id,
                                          const char* reason);
  void HandleWindowsServiceIntegration();
  void ProcessAutomationRequests();
  void HandlePrivacy();
  void SyncPrivacyScreenSettings();
  void HandleScreenLock();
  bool PrivacyDisplaysOff() const;
  bool HasOtherLockControllers() const {  // Caller holds connection_status_mutex_.
#ifdef _WIN32
    if (frontend_lan_controller_ || (unattended_host_ && id_router_.HasGuiSessions())) return true;
#endif
    return disconnect_lock_.HasMultipleControllers();
  }
  void QueueDisconnectLock(const std::string& id, PeerEventHandler* source, uint32_t request);
  void SendDisconnectLockResult(const std::string& id, uint32_t request, bool accepted);
  bool IsAuthorizedController(const std::string& remote_id);
  void InitializeTrustedDevices(const std::filesystem::path& directory);
  bool PublishSharedIdentity(bool include_config = false);
#ifdef _WIN32
  bool AttachExistingGuiIdentity(bool interactive, std::string& error);
  bool PrepareUnattendedLan();
  bool SetGuiAutostart(bool enabled, std::string& error);
#endif
  bool TrustedControllerAllowed(const std::string& remote_id);
  bool BeginControllerTrust(const std::string& remote_id, PeerEventHandler* events);
  void ForgetControllerTrust(const std::string& remote_id, PeerEventHandler* events);
  static nlohmann::json ParseLargeHostInfo(const char* data, size_t size);
  bool HandleDeviceTrustMessage(const std::string& remote_id, PeerEventHandler* events,
                               const char* data, size_t size);
  void TickControllerTrust();
  void HandleSessionUnlockMessage(const std::string& id, PeerEventHandler* events,
                                  const nlohmann::json& message);
  void SubmitSessionUnlock(const std::shared_ptr<RemoteSession>& session,
                           std::shared_ptr<unlock::Password> password, bool remember);
#if defined(_WIN32) || (defined(__linux__) && !defined(__OHOS__))
  void TickSessionUnlock();
#endif
  std::optional<TrustedDevices::Device> VerifiedController(const std::string& remote_id);
  enum class TrustUpdateResult {
    Saved, Existing, StorageError, SyncError, Unconfirmed, OtherSession, Disconnected
  };
  TrustUpdateResult AddTrustedDevice(const TrustedDevices::Device& device);
  TrustUpdateResult RemoveTrustedDevice(const std::string& public_key);
  int SendTrustMessage(const std::string& remote_id, const nlohmann::json& message);
  wol::WakeManager wake_;
  power::Manager power_;
  std::atomic<bool> power_endpoint_{false};
  std::unique_ptr<TrustedDevices> trusted_devices_;
  struct ControllerTrust {
    PeerEventHandler* events = nullptr;
    std::string nonce;
    std::optional<TrustedDevices::Device> verified;
    std::string early_host_info;
    const char* failure_reason = nullptr;
    std::chrono::steady_clock::time_point deadline{}, next_challenge{};
    std::optional<std::chrono::steady_clock::time_point> rejection_close_at;
    bool supports_rejection_notice = false;
#if defined(_WIN32) || (defined(__linux__) && !defined(__OHOS__))
    std::shared_ptr<unlock::HostExchange> unlock;
#ifdef __linux__
    std::string locked_session;
#endif
    bool locked_on_connect = false;
    bool unlock_requested = false;
    bool supports_blank_password = false;
#endif
    bool pending = false, invalid = false, closing = false, capable = false;
    bool IsTrusted(const TrustedDevices* devices) const {
      return devices && !invalid && !closing && verified &&
             devices->Contains(verified->public_key);
    }
  };
  std::mutex controller_trust_mutex_;
  std::map<std::string, ControllerTrust> controller_trust_;
  void SetControllerPrivacySupport(const std::string& remote_id, bool supported);
  // Caller holds connection_status_mutex_ exclusively. Turns privacy off when
  // any connected controller lacks support, or on for the first automatic one.
  void ApplyPrivacyAdmission(bool automatic_enable);
  void QueuePrivacyCommand(const std::string& remote_id, const PrivacyCommand& command);
  std::vector<DisplayResolutionInfo> QueryHostDisplayResolutions();
  void QueueDisplayResolutionChange(const std::string& id,
                                    PeerEventHandler* source,
                                    const DisplayResolutionChange& change);
  bool CanCreateVirtualDisplay(const std::vector<DisplayResolutionInfo>& modes);
  void QueueVirtualDisplay(const std::string& id, PeerEventHandler* source, uint32_t request);
  void SendVirtualDisplayResult(const std::string& id, uint32_t request, int slot);
  void PollVirtualDisplay();
  void ReleaseVirtualDisplay();
  void HandleDisplayResolutionChanges();
  void RestoreHostDisplayResolutions(bool force = false);
  bool ApplyHostDisplayResolution(const DisplayResolutionChange& change,
                                  std::optional<DisplayResolution> pixel_size = std::nullopt,
                                  DisplayResolutionRestoration::Restore* rollback = nullptr);
  void BeginDisplayResolutionStartup(const std::string& id, PeerEventHandler* source);
  void ReceiveDisplayResolutionStartup(const std::string& id, PeerEventHandler* source,
      std::vector<DisplayResolutionPreference> preferences);
  bool DisplayResolutionsReadyForCapture(const std::string& id = {});
  bool ViewportPending() const {
#if defined(__APPLE__)
    return mac_follow_.pending;
#elif defined(__linux__) && !defined(__OHOS__)
    return linux_viewport_.pending;
#else
    return false;
#endif
  }

  void CloseRemoteSession(std::shared_ptr<RemoteSession> props);
  void CloseAllRemoteSessions();
  void CloseConnectionPeer();
  void CloseServerController(const std::string& remote_id);
  void ResetRemoteSessionResources(std::shared_ptr<RemoteSession> props);
  void HandleSessionCleanup();
  void WaitForSessionCleanup();
  std::shared_ptr<RemoteSession> FindRemoteSession(
      const std::string& remote_id);
  enum class InputSource { Physical, RemoteCommand, DragEndpoint };
  void SendDragEscape(uint64_t revision);
  void SendDisplayDrop(const RemoteAction& up);
  // UI thread: send mapped mouse/keyboard input to the current control target,
  // or every connected session while that target leads DeskHub group control.
  void SendRemoteInput(RemoteAction action, float wheel_delta = 0,
                       bool precise_scroll = false, const std::string& relay_target = {},
                       InputSource input_source = InputSource::Physical);
  InputOutcome ApplyRemoteInput(const std::string& remote_id, const RemoteInputDispatcher::Input& action);
  void HandleAutomation(const std::string& remote_id, const nlohmann::json& request);
  DesktopAutomation desktop_automation_;
  std::mutex automation_mutex_;
  std::deque<std::function<void()>> automation_tasks_;
  bool automation_closing_ = false;
  InputOutcome InjectRemoteMouse(const std::string& remote_id, RemoteAction action, int display);
  std::string gallery_group_control_id_;
  uint64_t pointer_sequence_ = 0;  // UI thread, shared by group-control recipients.

  void ResetRemoteServiceStatus(RemoteSession& props);
  void ApplyRemoteServiceStatus(RemoteSession& props,
                                const ServiceStatus& status);
#if _WIN32
  void ResetLocalWindowsServiceState(bool clear_pending_sas);
  std::string WindowsInputStage() const {
    std::lock_guard lock(windows_input_stage_mutex_);
    return windows_input_stage_;
  }
  void PublishWindowsInputStage() {
    std::lock_guard lock(windows_input_stage_mutex_);
    windows_input_stage_ = local_service_status_received_
                               ? local_interactive_stage_ : std::string{};
  }
#endif

#ifdef __APPLE__
  struct MacPermissionNotifications;
  std::shared_ptr<MacPermissionNotifications> mac_permission_notifications_;
  void StartMacPermissionMigration(bool retry);
  std::future<MacPermissionMigrationResult> mac_permission_migration_task_;
  bool mac_permission_migration_failed_ = false;
  bool mac_permission_dialog_dismissed_ = false;
  bool mac_permission_dialog_requested_ = false;
  enum class MacMicrophoneState { missing, restart_required, ready };
  MacMicrophoneState mac_microphone_state_ = MacMicrophoneState::missing;
  bool mac_microphone_installer_available_ = false;
  void OpenMacMicrophoneInstaller();
  bool CheckScreenRecordingPermission();
  bool CheckAccessibilityPermission();
  void OpenScreenRecordingPreferences();
  void OpenAccessibilityPreferences();
  void SyncMacPermissionStatus(void* dialog_view);
  void RefreshMacPermissionStatus(bool force);
  bool EnsureMacScreenRecordingPermission();
  bool EnsureMacAccessibilityPermission();
#endif

#ifdef _WIN32
  WindowsPrivacyDisplay privacy_display_;
  PrivacyController privacy_{[this] { return CreateWindowsPrivacyBackend(&privacy_display_); }};
#else
  PrivacyController privacy_;
#endif
  // Set before initializing callbacks; immutable for the process lifetime.
  bool unattended_host_ = false;
#if defined(__linux__) && !defined(__OHOS__)
  const X11Greeter* greeter_ = nullptr;
  X11SessionHost* x11_host_ = nullptr;
  std::shared_ptr<X11DesktopAgent> x11_desktop_;
  // Guarded by host_information_mutex_. Retry only the current connection.
  struct X11HostInfoRetry {
    uint64_t connection = 0;
    std::chrono::milliseconds delay{250};
    std::chrono::steady_clock::time_point due{};
  };
  std::map<std::string, X11HostInfoRetry> x11_host_info_retries_;
  void RetryX11HostInformation();
#endif
#if CROSSDESK_HAS_DEVICE_CLI
  bool UpdateMaintenanceActive() const;
  bool device_cli_only_ = false;
#endif
  bool managed_host_frontend_ = false;
  bool UsesHostMirror(const std::string& id) const;
#ifdef _WIN32
  enum class EndpointState { Prepared, Active };
  struct EndpointRoute {
    uint64_t epoch;
    EndpointState state;
    std::string device;
    uint64_t audio_tx = 0, audio_rx = 0, file_tx = 0, file_rx = 0;
  };
  mutable std::mutex endpoint_mutex_;
  friend class IdSessionRouter;
  friend class DeviceRegistration;
  std::atomic<std::shared_ptr<DeviceRegistration>> registration_;
  int StartDeviceRegistration(const std::string& diagnostics, const std::string& announcements);
  // A frontend in another Windows session can query presence as a controller.
  // It must never take the service's device registration or enable host commands.
  std::shared_ptr<PeerEventHandler> detached_presence_;
  std::chrono::steady_clock::time_point detached_presence_retry_{};
  void UpdateDetachedPresence(bool other_session_online);
  void CloseDetachedPresence();
  IdSessionRouter id_router_{*this};
  std::map<std::string, EndpointRoute> endpoint_routes_;
  bool endpoint_transport_configured_ = false;
  uint64_t endpoint_attachment_ = 0, endpoint_pipe_generation_ = 0;
  std::atomic<bool> endpoint_reset_requested_{false};
  bool frontend_supports_endpoint_ = false;  // Host thread; reset on pipe loss.
  void AnnounceEndpoint();
  std::string ready_endpoint_device_, initialized_endpoint_device_;
  std::atomic<bool> has_endpoint_routes_{false};
  static std::string SignalRecipient(const nlohmann::json& signal, const std::string& device);
  static int SendEndpointSignal(const char* wire, size_t size, void* context);
  bool HandleEndpointMessage(const nlohmann::json& message);
  void ResetEndpointRoutes();
  // UI thread owns the map. Mutations take remote_sessions_mutex_ exclusively
  // so ControllerEventsLocked can look up a peer on transport workers.
  std::map<std::string, std::shared_ptr<PeerEventHandler>> endpoint_peers_;
  void TickEndpointPeers();
  bool CreateEndpointPeer(const std::string& id, uint64_t epoch, const std::string& device);
  void DeliverEndpointInput(EndpointInput input);
  void RetireEndpointPeer(const std::string& id, bool aborted = false);
  void ResetEndpointPeers();
  void EndpointClosed(const std::string& id, uint64_t epoch, bool aborted);
  void UpdateEndpointReadiness();
  void CountEndpointPayload(const std::string& id, uint64_t epoch, bool tx, bool audio, size_t bytes);
#endif
  static HostPlatform ClientPlatform();
  bool SupportsClipboardWriteAck() const;
  nlohmann::json BuildHostInformation(bool advertise_trust = false,
      const std::vector<DisplayResolutionPreference>& preferences = {},
      const std::vector<DisplayResolutionInfo>* resolutions = nullptr);
  void RefreshHostCapabilities();
  void AnnounceHostCapabilities(const std::string& id, uint64_t retry_connection = 0);
  void SendHostInformation(const std::string& id, nlohmann::json information,
                           uint64_t retry_connection = 0);
  std::mutex host_information_mutex_;
#ifdef __APPLE__
  void SyncMacHostInformation(const std::vector<std::string>& controllers);
#endif
#ifdef _WIN32
  bool WaitingForPrivacyDisplay();
  bool DeferDisplayPublication();
  std::atomic<bool> display_publication_pending_{false};
  std::atomic<bool> frontend_auto_display_off_{false};
  std::atomic<bool> frontend_preparing_display_off_{false};
  std::optional<bool> local_display_off_pending_sent_;
  uint64_t privacy_output_request_ = 0;
  bool RequestHostPrivacyDisplay(const std::string& owner);
  // Accessed only by the serialized remote input worker.
  std::unordered_map<std::string, LockedMouseMotion> locked_mouse_motion_;
  std::shared_ptr<LocalHostChannel> local_host_;
  // GUI thread only. A replacement pipe or signaling login invalidates pending work.
  uint64_t power_pipe_generation_ = 0, power_host_epoch_ = 0;
  std::string power_host_channel_;
  bool ManagedPowerReady() const;
  bool SendManagedPower(const power::Json& message);
  void SyncManagedPower();
  std::atomic<bool> local_gui_ready_{false};
  // The service relays clipboard writes to the attached user's desktop.
  std::atomic<bool> frontend_clipboard_sync_{false};
  std::optional<bool> reported_clipboard_sync_;
  // The persistent host and its user-session frontend can each own LAN connections.
  std::atomic<bool> frontend_lan_controller_{false};
  std::optional<bool> reported_lan_controller_;
  std::mutex local_host_state_mutex_;
  std::map<std::string, nlohmann::json> local_controller_info_;
  std::map<std::string, uint64_t> mirrored_controllers_;
  std::map<std::string, uint64_t> retired_mirrors_;  // UI thread, current attachment only.
  std::map<std::string, std::pair<uint64_t, IncomingHistory>> detached_mirror_history_;
  uint64_t next_controller_epoch_ = 0;
  uint64_t next_local_host_status_ = 0;
  uint64_t local_reconnect_request_ = 0;
  uint64_t local_reconnect_deadline_ = 0;
  bool local_reconnect_on_attach_ = false;
  uint64_t local_status_deadline_ = 0;
  LocalHostStatus local_host_status_;
  std::atomic<bool> local_host_profile_dirty_{true};
  nlohmann::json pending_local_config_;
  HostIpPolicy host_ip_policy_;
  bool reconcile_host_lan_policy_ = false;
  uint64_t host_ip_policy_deadline_ = 0;
  uint64_t next_local_config_request_ = 0;
  bool local_config_sent_ = false;
  std::optional<bool> local_cursor_hidden_sent_;
  std::optional<bool> local_cursor_request_sent_;
  bool local_cursor_policy_ready_ = false;
  bool host_cursor_default_ = true, host_cursor_preference_ = true;
  std::atomic<uint64_t> host_capture_tick_{0};
  bool ForwardUserSessionData(const std::string& id, const std::string& stream,
                              const char* data, size_t size, bool trusted);
  void PublishLocalHostStatus();
  void SendLocalHostHello();
  bool SendLocalHostCommand(nlohmann::json message);
#endif
  bool UserSessionFeaturesAvailable() const {
#ifdef _WIN32
    return !unattended_host_ || local_gui_ready_.load();
#else
    return !unattended_host_;
#endif
  }
  AnnouncementInbox announcements_;
  PrivacySessionPolicy privacy_sessions_;
  DisconnectLockPolicy disconnect_lock_;
#ifdef _WIN32
  std::shared_ptr<void> privacy_restore_hold_;  // connection_status_mutex_
#endif
  struct PendingDisconnectLock {
    std::string id;
    uint32_t request;
    uint64_t epoch;
    std::chrono::steady_clock::time_point deadline;
  };
  std::optional<PendingDisconnectLock> pending_disconnect_lock_;  // connection_status_mutex_
  std::optional<std::pair<bool, bool>> advertised_disconnect_policy_;  // application thread
  std::mutex privacy_commands_mutex_;
  std::deque<std::pair<std::string, PrivacyCommand>> privacy_commands_;
  struct PendingDisplayResolution {
    std::string remote_id;
    std::weak_ptr<PeerEventHandler> source;
    DisplayResolutionChange change;
    uint64_t epoch;
    uint64_t next_check = 0;
#if defined(__linux__) && !defined(__OHOS__)
    bool privacy = false;  // A local activation, with no resolution reply to a peer.
#endif
#ifdef __APPLE__
    bool mac_started = false;
    bool mac_replaced = false;
    MacViewportHistory mac_history;
#endif
#ifdef _WIN32
    uint64_t verify_until = 0;
    DisplayResolutionRestoration::Restore rollback;
    bool virtual_started = false;
    bool extension_started = false;
#endif
  };
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  bool ApplyHostDisplayScale(const DisplayResolutionChange& change);
#endif
#ifdef _WIN32
  DisplayResolutionRestoration display_scale_restoration_;
  VddScaleOverride vdd_scale_override_;
  bool VerifyWindowsDisplayResolution(PendingDisplayResolution& command, RemoteAction& reply);
  bool PrepareVirtualFollow(PendingDisplayResolution& command);
  void StartExtensionWorker(DisplayResolution target = {}, DisplayResolution previous = {});
  void SyncPrivacyDisplay();
  bool PreparePrivacyDisplay(const std::string& owner);
  bool StartVirtualFollow(const std::string& owner, const DisplayResolutionInfo& source,
                          const DisplayResolutionChange* follow);
  void PollVirtualFollow();
  void StopVirtualFollow();
  void SetVirtualFollowFailed(bool failed);
  std::atomic<bool> headless_vdd_unavailable_{false};
  // The application thread owns the guard. Native queries on transport
  // threads also read the slot snapshot under windows_display_mode_mutex.
  struct VirtualFollow {
    // A shared resize can time out after isolation succeeds. Its request
    // may be rejected, but frames must wait for capture confirmation.
    enum class Phase { inactive, starting, resizing, awaiting_frame, live, restoring };
    std::atomic<Phase> phase{Phase::inactive};
    static bool WaitingForVdd(Phase current) {
      return current == Phase::starting || current == Phase::resizing;
    }
    bool Transitioning() const {
      const auto current = phase.load();
      return WaitingForVdd(current) || current == Phase::restoring;
    }
    WindowsPrivacyDisplayOff guard;
    std::optional<DisplayResolutionInfo> source;
    bool following = false;  // Keep the output after privacy only for an active window match.
    std::string owner;
    uint64_t connection = 0;
    std::atomic<uint64_t> failed_connection{0};
    DisplayResolution target;
    uint32_t previous_frame = 0;
    uint64_t next_fallback_probe = 0;
    uint64_t deadline = 0;
  } virtual_follow_;
#endif
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  bool CanFollowDisplay(const std::string& owner, int slot, bool allow_extension_view = false);
#endif
#if defined(__linux__) && !defined(__OHOS__)
  LinuxScaleOverride linux_scale_;
  std::vector<DisplayResolutionInfo> QueryLinuxDisplays(LinuxScaleControl* control = nullptr);
  struct LinuxViewport {
    // Keep the rollback on the device thread even if the transport removes
    // all queued requests when the controller disconnects.
    std::optional<PendingDisplayResolution> command;
    DisplayResolutionRestoration::Restore rollback;
    uint64_t deadline = 0;
    std::atomic<bool> pending{false};
    std::atomic<DisplayResolution> frame{};
    EvdiDisplay evdi;
    std::string owner;  // Window-follow controller, empty for a privacy-only output.
    std::optional<DisplayResolutionInfo> source;  // Protected by native_display_resolution_mutex
    bool waiting_for_evdi = false;
    bool evdi_disabled = false;  // guarded by native_display_resolution_mutex
    uint32_t local_unlock_revision = 0;
  } linux_viewport_;
  bool StartEvdi(const DisplayResolutionInfo& target, PendingDisplayResolution& command);
  void StopEvdi(bool disable = false);
  bool PollLinuxViewport();
#endif
#ifdef __APPLE__
  struct MacFollow {
    MacDisplayLease guard;
    MacWindowLayout windows;
    MacViewportHistory history;
    int startup_scale = 0;
    CGDirectDisplayID source_id = 0;
    // Source is also read by host-info queries under native_display_resolution_mutex.
    std::optional<DisplayResolutionInfo> source;
    std::string owner;
    std::weak_ptr<PeerEventHandler> peer;
    DisplayResolutionChange change;
    DisplayResolutionRestoration::Restore rollback;
    std::atomic<bool> pending{false};
    bool restoring = false;
    bool cleanup_pending = false;
    bool confirmed = false;
    uint64_t revision = 0;
    uint64_t deadline = 0;
    uint64_t next_health = 0;
  } mac_follow_;
  void StopMacFollow(bool shutdown = false, bool replacing = false);
  bool PollMacFollow();
  bool PrepareMacFollow(PendingDisplayResolution& command, bool& accepted);
#endif
  struct VirtualDisplayCommand {
    std::string id;
    uint64_t connection;
    uint32_t request;
  };
  std::optional<VirtualDisplayCommand> queued_virtual_display_;  // display_resolution_commands_mutex_
  // Device-thread state. The output belongs to the whole connected session.
  struct ExtendedDesktop {
    std::optional<VirtualDisplayCommand> pending;
    uint64_t epoch = 0;
    uint64_t deadline = 0;
    uint64_t next_probe = 0;
#ifdef __APPLE__
    MacHeadlessDisplay display;
    MacHeadlessDisplay replacement;
    MacViewportHistory history;
    uint64_t resize_deadline = 0;
#elif defined(_WIN32)
    std::shared_ptr<void> isolated_lease;
    std::shared_ptr<void> pending_lease;
    std::shared_ptr<void> handoff;
    std::atomic<DisplayResolution> resize{};
    bool resizing = false;
    VddScaleOverride scale;
    std::atomic<bool> cancelled{false};
    std::atomic<bool> ready{false};
    std::future<void> worker;
#elif defined(__linux__) && !defined(__OHOS__)
    EvdiDisplay display;
#endif
  } extension_;
  static constexpr size_t kMaxDisplayResolutionCommands = 32;
  std::mutex display_resolution_commands_mutex_;
  std::deque<PendingDisplayResolution> display_resolution_commands_;
  struct InitialDisplayResolutions {
    std::weak_ptr<PeerEventHandler> source;
    DisplayResolutionStartup state;
#ifdef _WIN32
    // These outputs can arrive only after capture or privacy has started.
    std::vector<DisplayResolutionPreference> deferred_vdd;
#endif
    uint64_t generation = 0;
  };
  std::map<std::string, InitialDisplayResolutions> initial_display_resolutions_;
  uint64_t next_display_resolution_startup_ = 0;
  std::vector<DisplayResolutionInfo> last_display_resolutions_;
  uint64_t next_display_resolution_poll_ = 0;
  std::atomic<bool> display_geometry_changed_{false};
#ifdef __APPLE__
  void ProjectDisplayInformation(const std::string& id, nlohmann::json& host);
  bool CheckDisplayAction(const std::string& id, const RemoteAction& action);
#endif
#ifdef _WIN32
  bool resolution_used_privacy_display_ = false;
  std::map<std::string, MaximizedWindowRecovery> pending_window_recovery_;
#endif
#if defined(__linux__) && !defined(__OHOS__)
  uint64_t last_randr_generation_ = 0;
#endif
  // Incremented when the last incoming controller disconnects. Keep the
  // boundary even if a new connection arrives before the application tick.
  std::atomic<uint64_t> display_resolution_epoch_{0};
  uint64_t handled_display_resolution_epoch_ = 0;
  uint64_t next_display_resolution_restore_ = 0;
  DisplayResolutionRestoration display_resolution_restoration_;
  bool privacy_settings_changed_ = false;
  uint32_t last_privacy_revision_ = 0;
  uint64_t last_privacy_status_tick_ = 0;
  ClipboardController clipboard_;
#ifndef __OHOS__
  // A desktop has one input focus. A newer click from any peer invalidates
  // an outstanding query, but only its originator can receive the reply.
  struct FocusQuery {
    std::string id;
    uint64_t epoch;
    uint32_t request;
    int display;
    float x, y;
    std::chrono::steady_clock::time_point started;
  };
  // The capture callback may run until devices_ is destroyed.
  std::atomic<int> caret_display_{-1};
  std::mutex focus_mutex_;
  std::condition_variable focus_changed_;
  std::optional<FocusQuery> pending_focus_;
  std::thread focus_worker_;
  bool focus_stopping_ = false;
  uint64_t focus_revision_ = 0;
  struct CaretWatch;
  CaretWatch* caret_watch_ = nullptr;  // Borrowed under focus_mutex_.
  void OfferCaretFrame(const std::string& id, int slot, const MiniRtcVideoFrame& frame);
  bool CanQueryTextFocus() const;
  void QueueTextFocus(const std::string& id, const RemoteAction& action);
  void RunTextFocus();
  void StopTextFocus();
#endif
  SessionDeviceManager devices_;
  FileTransferManager transfers_;
  SettingsManager settings_;
  RemoteDisplaySettingsStore remote_display_settings_;
  KeyboardController keyboard_;
  RemoteInputDispatcher remote_input_;
  std::shared_ptr<PeerEventHandler> peer_events_;
  // Wakes the UI thread so a decoded frame is presented immediately instead of
  // waiting for the next fallback timer tick. Set once by the application shell
  // (macOS uses its display scheduler, other platforms post to the Slint event
  // loop) and cleared during shutdown.
  std::shared_ptr<const std::function<void()>> video_frame_wakeup_;
  void NotifyVideoFrameReady(RemoteSession& session) {
    session.frame_dirty_ = true;
    if (auto wake = std::atomic_load_explicit(&video_frame_wakeup_,
                                              std::memory_order_acquire))
      (*wake)();
  }

 private:
  friend class ClipboardController;
  friend class SessionDeviceManager;
  friend class FileTransferManager;
  friend class SettingsManager;
  friend class KeyboardController;
  friend class PeerEventHandler;
};

}  // namespace crossdesk

#endif
