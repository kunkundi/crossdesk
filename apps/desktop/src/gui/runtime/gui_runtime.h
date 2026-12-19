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
#include <memory>
#include <string>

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
#include "features/port_forward/port_forward_engine.h"
#include "features/port_forward/port_forward_rule.h"
#include "features/port_forward/port_forward_store.h"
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
#ifdef __APPLE__
#include "platform/macos/gui/runtime/mac_permission_migration.h"
#endif
#ifdef _WIN32
#include "local_host_channel.h"
#include "platform/windows/gui/application/id_session_router.h"
#include "platform/windows/gui/runtime/session_microphone_defaults.h"
#include "platform/windows/gui/runtime/vb_cable_setup.h"
#include "platform/windows/input/locked_mouse_motion.h"
#include "runtime/host_ip_policy.h"
#include "runtime/local_host_status.h"
#endif

namespace crossdesk {

#ifdef _WIN32
class DeviceRegistration;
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
  std::vector<std::string> ConnectedControllers(uint64_t* newest_epoch = nullptr);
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
  // Port mapping (controller side). UI-facing methods run on the UI thread.
  struct PortForwardRuleUpdate {
    bool ok = false;
    std::string error;
    std::string rule_id;
    std::vector<PortForwardRule> rules;
  };
  std::vector<PortForwardRule> PortForwardRules(const std::string& remote_id);
  PortForwardRuleUpdate SavePortForwardRule(const std::string& remote_id,
                                            const PortForwardRule& draft);
  bool RemovePortForwardRule(const std::string& remote_id,
                             const std::string& rule_id);
  bool SetPortForwardRuleEnabled(const std::string& remote_id,
                                 const std::string& rule_id, bool enabled);
  std::vector<PortForwardRuleStatus> PortForwardStatuses(
      const std::string& remote_id);
  bool PortForwardSessionConnected(const std::string& remote_id);
  bool PortForwardRemoteSupported(const std::string& remote_id);
  bool PortForwardSessionReady(const std::string& remote_id);
  void EnsurePortForwardStoreLoaded();
  std::string PortForwardDeviceKey(const std::string& remote_id);
  void RefreshPortForwardClient(const std::string& remote_id,
                                PeerEventHandler* handler = nullptr);
  void StopPortForwardClient(const std::string& remote_id);
  void StopAllPortForwardClients();
  bool HandlePortForwardFrame(const std::string& remote_id,
                              PeerEventHandler* handler, const char* data,
                              size_t size);
  void StopPortForwardHost(const std::string& remote_id);
  void StopAllPortForwardHosts();
  int SendPortForwardClientFrame(const std::string& remote_id,
                                 const std::string& wire_id,
                                 PeerEventHandler* handler, const char* data,
                                 size_t size);
  int SendPortForwardHostFrame(const std::string& remote_id, const char* data,
                               size_t size);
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
  bool TrustController(const std::string& remote_id, const std::string& expected_key);
  bool AddTrustedDevice(const TrustedDevices::Device& device);
  bool RemoveTrustedDevice(const std::string& public_key);
  int SendTrustMessage(const std::string& remote_id, const nlohmann::json& message);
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
  void HandleDisplayResolutionChanges();
  void RestoreHostDisplayResolutions(bool force = false);
  bool ApplyHostDisplayResolution(const DisplayResolutionChange& change,
                                  std::optional<DisplayResolution> pixel_size = std::nullopt,
                                  DisplayResolutionRestoration::Restore* rollback = nullptr);
  void BeginDisplayResolutionStartup(const std::string& id, PeerEventHandler* source);
  void ReceiveDisplayResolutionStartup(const std::string& id, PeerEventHandler* source,
      std::vector<DisplayResolutionPreference> preferences);
  bool DisplayResolutionsReadyForCapture(const std::string& id = {});

  void CloseRemoteSession(std::shared_ptr<RemoteSession> props);
  void CloseAllRemoteSessions();
  void CloseConnectionPeer();
  void CloseServerController(const std::string& remote_id);
  void ResetRemoteSessionResources(std::shared_ptr<RemoteSession> props);
  void HandleSessionCleanup();
  void WaitForSessionCleanup();
  std::shared_ptr<RemoteSession> FindRemoteSession(
      const std::string& remote_id);
  enum class KeyboardSource { Physical, RemoteCommand };
  // UI thread: send mapped mouse/keyboard input to the current control target,
  // or every connected session while that target leads DeskHub group control.
  void SendRemoteInput(RemoteAction action, float wheel_delta = 0,
                       bool precise_scroll = false, const std::string& relay_target = {},
                       KeyboardSource source = KeyboardSource::Physical);
  InputOutcome ApplyRemoteInput(const std::string& remote_id, const RemoteAction& action);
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
  void RefreshMacPermissionStatus(bool force);
  bool EnsureMacScreenRecordingPermission();
  bool EnsureMacAccessibilityPermission();
#endif

  PrivacyController privacy_;
  // Set before initializing callbacks; immutable for the process lifetime.
  bool unattended_host_ = false;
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
  void AnnounceHostCapabilities(const std::string& id);
  void SendHostInformation(const std::string& id, nlohmann::json information);
  std::mutex host_information_mutex_;
#ifdef __APPLE__
  void SyncMacKeyboardInput(const std::vector<std::string>& controllers);
#endif
#ifdef _WIN32
  bool WaitingForPrivacyDisplay();
  bool DeferDisplayPublication();
  std::atomic<bool> display_publication_pending_{false};
  std::atomic<bool> frontend_auto_display_off_{false};
  std::atomic<bool> frontend_preparing_display_off_{false};
  std::optional<bool> local_display_off_pending_sent_;
  // Accessed only by the serialized remote input worker.
  std::unordered_map<std::string, LockedMouseMotion> locked_mouse_motion_;
  std::shared_ptr<LocalHostChannel> local_host_;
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
#ifdef _WIN32
    uint64_t verify_until = 0;
    DisplayResolutionRestoration::Restore rollback;
#endif
  };
#ifdef _WIN32
  bool VerifyWindowsDisplayResolution(PendingDisplayResolution& command, RemoteAction& reply);
#endif
  static constexpr size_t kMaxDisplayResolutionCommands = 32;
  std::mutex display_resolution_commands_mutex_;
  std::deque<PendingDisplayResolution> display_resolution_commands_;
  struct InitialDisplayResolutions {
    std::weak_ptr<PeerEventHandler> source;
    DisplayResolutionStartup state;
    uint64_t generation = 0;
  };
  std::map<std::string, InitialDisplayResolutions> initial_display_resolutions_;
  uint64_t next_display_resolution_startup_ = 0;
  std::vector<DisplayResolutionInfo> last_display_resolutions_;
  uint64_t next_display_resolution_poll_ = 0;
#ifdef _WIN32
  std::atomic<bool> display_geometry_changed_{false};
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
  SessionDeviceManager devices_;
  FileTransferManager transfers_;
  SettingsManager settings_;
  RemoteDisplaySettingsStore remote_display_settings_;
  PortForwardStore port_forward_store_;
  std::once_flag port_forward_store_once_;
  std::mutex port_forward_mutex_;
  std::map<std::string, std::shared_ptr<PortForwardEngine>> port_forward_clients_;
  std::map<std::string, std::shared_ptr<PortForwardEngine>> port_forward_hosts_;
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
