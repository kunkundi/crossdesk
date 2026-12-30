/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-04
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _GUI_APPLICATION_H_
#define _GUI_APPLICATION_H_

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include <remote_action.h>

#include "application/signal_connection_indicator.h"
#include "rendering/video_geometry.h"
#include "runtime/cursor_state_provider.h"
#include "runtime/cursor_image.h"
#include "runtime/gui_runtime.h"
#if CROSSDESK_HAS_DEVICE_CLI
#include "cli/device_cli.h"
#endif

namespace crossdesk {

class UpdateChecker;
class UnattendedPower;
namespace updater { class Controller; }
namespace feedback { enum class ExportError; }

// Slint application shell. GuiRuntime remains the owner of transport, media,
// device, clipboard, transfer and settings behavior.
class GuiApplication final : private GuiRuntime {
public:
  explicit GuiApplication(std::unique_ptr<ConfigCenter> config = nullptr);
  ~GuiApplication();

  int Run(bool login_launch = false);
#if defined(__linux__) && !defined(__OHOS__)
  int RunX11Login(const X11Greeter& greeter);
  int ServeX11LoginProfile();
#endif
#ifdef _WIN32
  int RunUnattended(void* stop_event, UnattendedPower& power);
#endif

private:
#if defined(__linux__) && !defined(__OHOS__)
  int RunX11Host(const X11Greeter& session);
  std::string X11LoginBinding();
  void SyncX11Desktop(bool stopping = false);
  std::vector<std::string> x11_controllers_;
  std::chrono::steady_clock::time_point x11_binding_check_{};
#endif
  struct SlintUi;
  struct StreamView;
  StreamView* FindStreamView(const std::string& id);
  struct CursorDeliveryState {
    CursorState last_sent{};
    uint64_t connection_epoch = 0;
    CursorImageCache<bool> sent_images;
    bool has_sent = false;
    bool feedback_pending = false;
    std::chrono::steady_clock::time_point last_sent_time{};
  };

  void InitializeLogger();
  bool InitializeSettings();
  void LoadHistoryWorkspace();
  bool InitializeSDL();
  void InitializeModules();
  void InitializeUi();
  void ApplyWindowThemes();
  void InitializeSystemTray();
  void PresentInitialMainWindow();
  void ShowMainWindow(const std::string& activation_token = {});
  bool MinimizeMainWindowToTray();
  void BindMainCallbacks(bool gallery_window = false);
  void BindTrustedDeviceCallbacks(bool gallery_window = false);
  void FinishTrustUpdate(bool gallery, bool importing, TrustUpdateResult result);
#ifndef __OHOS__
  bool HandleDisplayDrag(StreamView& view, int button, int kind, VideoPoint position);
  bool DeferDisplayDrop(const std::shared_ptr<RemoteSession>& session, int source,
                        uint64_t layout_generation, const RemoteAction& up);
  bool HandleFileDrag(StreamView& view, int button, int kind, VideoPoint position);
  void FinishFileDrag(StreamView& view);
  void CancelFileDrag(StreamView& view, bool escape_pressed = false);
  void CancelRemoteDrag();
#endif
  void BindKeyboardMapping(StreamView& view);
  void BindStreamCallbacks(StreamView& view);
  void Tick();
  void UpdateTickInterval();
#if CROSSDESK_HAS_DEVICE_CLI
  friend device_cli::Result device_cli::RunStandalone(const device_cli::Command&, bool);
  std::unique_ptr<device_cli::Listener> device_listener_;
  std::optional<device_cli::Operation> device_operation_;
  std::optional<device_cli::Result> device_result_;
  std::chrono::steady_clock::time_point device_deadline_{};
  bool SharedDevice() const;
  void TickDeviceCli();
  void StartDeviceCommand(const device_cli::Command& command);
  void FinishDeviceCommand(device_cli::Code code);
  void FinishDeviceServerSwitch();
  device_cli::Result RunDeviceCommand(const device_cli::Command& command, bool machine);
#endif
#ifdef _WIN32
  bool stop_service_on_tray_exit_ = false;
  void TickLocalHost();
  struct HostTrustUpdate {
    nlohmann::json command;
    std::string controller;
    bool gallery, importing;
    uint64_t deadline;
    uint64_t generation = 0;
    uint64_t retry_at = 0;
  };
  std::optional<HostTrustUpdate> host_trust_update_;
  uint64_t next_trust_request_ = 0;
  void TickHostTrustUpdate();
  void FinishHostTrustUpdate(TrustUpdateResult result);
  // Host thread only. Preserve the original expiry across retries.
  struct DeferredRelay {
    nlohmann::json packet;
    uint64_t expires;
  };
  std::vector<DeferredRelay> deferred_relays_;
  uint64_t relay_generation_ = 0;
  void FinishHostProxySave(uint64_t request, bool accepted);
  uint64_t host_proxy_save_request_ = 0;
  bool host_proxy_save_gallery_ = false;
  int host_proxy_draft_version_ = 0;
  std::string previous_host_proxy_;
  void PollHostPresence(uint64_t now);
  std::unique_ptr<ServiceQueryWorker> host_presence_worker_;
  uint64_t next_host_presence_query_ = 0;
  std::optional<bool> service_host_online_;
  bool service_host_restarting_ = false;
  bool service_host_in_other_session_ = false;
#endif
  void PollUpdateCheck();
  bool SessionWorkPending();
#if CROSSDESK_HAS_UPDATER
  bool IdleForUpdate();
#endif
  std::string DiagnosticReport(bool failure) const;
  void ExportDiagnosticLogs(bool gallery_window);
  void SaveDiagnosticLogs(std::string path);
  void FinishDiagnosticExport(feedback::ExportError error);
  void PollDiagnosticExport();
  void ShareLocalCursorState();
  bool RequestPasswordChange(const std::string &password);
  void HandlePasswordChangeResult();
  void HandleCredentialRecovery();
  void SyncMainWindow();
  bool SendWakeSignal(const nlohmann::json& message);
  void BindWakeCallbacks();
  void TickWake();
  std::string PowerServer() const;
  bool CanGrantLocalPermission();
  power::Context PowerContext();
  power::Endpoint PowerTarget(const std::string& id);
  bool PowerControlAllowed(const std::string& id);
  void OpenPowerSelection();
  void PowerBatch(const std::string& action);
  void OpenPower(const std::string& id);
  void PowerAction(const std::string& action);
  void TickPower();
  void ManageInvite(bool lan, const std::string& action, int minutes = 0,
                    int uses = TemporaryPassword::unlimited);
  void SyncTemporaryPassword();
  bool invite_was_online_ = false;
  void ShowGalleryWindow();
  void CloseGalleryWindow();
  void SyncWindowGeometry(bool gallery_window);
  void ToggleGalleryFullscreen();
  void RestoreWindowGeometry(bool before_show = false,
                             bool gallery_window = false);
  void SyncGallery();
  bool SyncGalleryInputFocus();
  void GalleryAction(const std::string& action, const std::string& value,
                     bool gallery_window = true);
  bool AddGalleryDevice(const std::string& id, const std::string& password,
                        const std::string& group, bool remember_password, bool direct = false);
  bool ImportGalleryRecent(const std::string& group);
  void DeviceGroupAction(const std::string& action, const std::string& value,
                         bool gallery_window);
  bool SaveDeviceGroups(const std::string& new_group, bool gallery_window);
  bool RenameGroup(const std::string& old_name, const std::string& new_name,
                   bool gallery_window);
  bool DeleteGroup(const std::string& name);
  enum class InputReset { All, KeepLocalUi, DisplaySwitch };
  void ReleasePressedInput(InputReset reset = InputReset::All);
  void ReleasePressedMouseButtons(bool relative = false, int only_button = 0, bool cancel_drag = false);
  void EndGameMouse(StreamView& view);
  bool FlushGameMouseMotion(StreamView& view);
  void ReleaseInput(bool preserve_local_ui = false);
  void ReleaseControl(bool preserve_local_ui = false);
  void SyncAudioPlayback();
  void SaveGalleryWindowState();
  void SyncAnnouncements();
  void SyncConnectionDialog();
  void SyncPlatformDialogs();
  void SyncStreamWindows();
  void ResetRemoteCapture(RemoteSession& session);
  void BindStreamSession(StreamView& view);
  void BeginStreamRecovery(StreamView& view, const char* timeout_error);
  void SyncStreamRecovery(StreamView& view);
  void InitializeStreamWindow(StreamView& view);
  void SetStreamFullscreen(StreamView& view, bool fullscreen);
  void SyncStreamWindow(StreamView& view);
  void SyncStreamResolution(StreamView& view, bool other_controllers);
  void SyncStreamDisplayTabs(StreamView& view, bool connected);
  void SyncDisplayWindows(StreamView& view);
  void BindDisplayWindowInput(StreamView& view, int slot);
  bool QueueDisplayTab(StreamView& view, int direction);
  void OpenDisplayWindowForTab(StreamView& view, int tab, uint32_t target_display);
  void HandleDisplayTabDrag(StreamView& view, int source_slot, int tab, bool drop);
  bool SwitchStreamDisplay(StreamView& view, int slot, bool dock = false);
  void SyncSessionUnlock(StreamView& view);
  void SyncStreamCursor(StreamView& view);
  bool SelectStreamCursorMode(StreamView& view, StreamCursorMode mode);
  void ShowStreamWindow(const std::shared_ptr<RemoteSession>& session,
                        const std::string& activation_token = {});
#if defined(__APPLE__)
  void ShowWindowForDockReopen();
#endif
  void SyncStreamVideoFrame(StreamView& view, std::optional<double> timer_lateness_ms);
  void SyncSessionVideoStats();
  void ScheduleNextVideoFrame();
  void PresentPendingVideoFrame(std::optional<double> timer_lateness_ms = std::nullopt);
  // Posted from a decoder thread when a frame becomes presentable. Coalesces
  // multiple wakeups into one event-loop task so a busy UI cannot queue work
  // faster than it drains it.
  void RequestVideoPresent();
  void UpdateVideoFrameScheduler();
  void SyncStreamKeyboardFocus();
  void SyncStreamWindowShortcut();
  bool RequestWindowShortcut(StreamView& view, shortcuts::Action action);
  bool WindowFullscreenKeyDown();
  void SetStreamKeyboardFocus(StreamView& view, bool focused, int slot = -1);
  void CaptureClipboard(const std::shared_ptr<RemoteSession>& viewer,
                        RemoteSession::ClipboardTarget target);
  void RestoreClipboardFocus(RemoteSession& session);
  bool UpdateStreamKeyboardCapture(StreamView& view);
#ifdef _WIN32
  void SyncShortcutRelay(StreamView& view, bool toggle = false);
#endif
  void SyncKeyboardLocks();
  bool AcceptStreamInput(StreamView& view, int slot = -1);
  void SyncIncomingControllers();
  void SyncTrustedDevices();
  void SyncFileTransferNotifications();
  void SyncClipboardNotification();
  void RequestFileTransfer(const std::string& device, bool gallery);
  void SyncFileSessions();
  bool HasPendingFiles(const std::string& remote);
  void OpenFileManager(const std::string& remote, bool expand_tasks = false);
  std::string SessionDisplayName(const std::string& remote);
  void CancelFileTransfer(uint32_t file_id);
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
  void SyncXWaylandWindowActivation();
#endif
  void UpdateLocalization();
  void ResetSettingsUi(bool gallery_window = false);
  bool SaveClipboardSyncSetting(bool enabled);
  bool ValidateSelfHostedSettingsFromUi(bool gallery_window = false);
  bool SaveSettingsFromUi(bool gallery_window = false);
  bool PersistSettingsFromUi(bool gallery_window);
  void StopIdConnections();
  bool CanChangeIpOnlyPolicy() const;
  bool SaveNetworkAccess(bool enable_ip, bool only);
  void SyncIpOnlyPolicyUi();
#if _WIN32
  uint64_t next_ip_only_conflict_check_ = 0;
  bool ip_only_conflict_ = false;
#endif
  void ApplySettingsFromConfig(bool reconnect);

  enum class SwitchState { Idle, Confirm, Connecting, Rejected, Tls, Failed, Busy, Storage, Recovery };
  enum class SwitchAction { Select, Reuse, Register };
  struct ServerTrial;
  struct ServerSwitch {
    SwitchState state = SwitchState::Idle;
    SignalServer target;
    std::string from, expected_id;
    SwitchAction action = SwitchAction::Select;
    uint64_t request = 0;
    bool sent = false;
    std::chrono::steady_clock::time_point deadline;
    std::shared_ptr<ServerTrial> trial;
  } server_switch_;
  uint64_t next_switch_request_ = 0;
  bool legacy_check_done_ = false;
  bool ServerBusy();
  void SwitchServer(SignalServer target, SwitchAction action = SwitchAction::Select,
                    std::string expected_id = {}, uint64_t request = 0);
  void CancelServerSwitch();
  void FinishServerSwitch(SwitchState state);
  void TickServerSwitch();
  void ResetServerDraft(bool gallery);
  void SelectDraftServer(bool gallery, int index);
  void SyncServerControls();
  std::vector<SignalServer> server_drafts_[2];
  std::string draft_server_key_[2];
  bool server_draft_dirty_[2]{};
  void EditDraftServer(bool gallery, int index);
  void RefreshServerDraft(bool gallery, int index);
  std::string ServerCommand(const std::string& command);
#if _WIN32 && CROSSDESK_PORTABLE
  void CheckPortableWindowsService();
  void StartPortableWindowsServiceInstall();
  void JoinPortableWindowsServiceInstallThread();
#endif
  void ConnectFromUi(const std::string &remote_id, bool view_only);
  void SetSessionViewOnly(const std::shared_ptr<RemoteSession>& session, bool view_only);
  void DisconnectSession(const std::string &remote_id);
  void RemoveRemoteSession(const std::shared_ptr<RemoteSession>& session);
  // True defers disconnect until SyncStreamWindow consumes the lock result.
  bool TryRequestDisconnectLock(StreamView& view);
  uint32_t next_disconnect_lock_request_ = 0;
  void CloseDisconnectedSessions();
  void ResetPointerMotion();
  bool PrepareSensitivityCapture(StreamView& view, VideoPoint local, bool pressed);
  bool FlushSensitivityCapture(StreamView& view);
  void EndSensitivityCapture(StreamView& view, std::optional<VideoPoint> handoff = {},
                             std::optional<VideoEdge> edge = {}, bool keep_drag = false);
  std::optional<VideoPoint> MapRemotePointer(RemoteSession& session, float x, float y,
                                             bool apply_sensitivity = true);
  void SyncPointerShift(bool shift);
  void FlushPointerMove();
  void SendPointerInput(int button, int kind, float x, float y, bool shift,
                        bool relative = false);
  void SendMappedPointer(const std::shared_ptr<RemoteSession>& session, int button, int kind,
                         VideoPoint point, int display, bool shift, bool relative = false);
  void SendScrollInput(float delta_x, float delta_y, float x, float y, bool shift,
                       bool precise, bool relative = false);
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  KeyboardLayoutMode CurrentKeyboardLayoutMode(MappedTypingKeys& keys);
#endif
  void SendKeyInput(const std::string &text, bool pressed, bool control,
                    bool alt, bool shift, bool meta);
  void Cleanup();

  void OpenFileDialog(const std::string& title,
                      std::function<void(std::string)> completion);
#if _WIN32
  void PollWindowsPathDialog();
  void CancelWindowsPathDialog();
#endif
  bool OpenUrl(const std::string &url);

  std::unique_ptr<SlintUi> ui_;
  std::shared_ptr<std::function<void()>> drain_keyboard_;
  std::unique_ptr<UpdateChecker> update_checker_;
#if CROSSDESK_HAS_UPDATER
  std::unique_ptr<updater::Controller> updater_;
#endif
  CursorStateProvider cursor_state_provider_;
  std::unordered_map<std::string, CursorDeliveryState>
      cursor_delivery_states_;
  std::shared_ptr<const CapturedCursorImage> last_captured_cursor_image_;
  CursorImageCache<std::string> encoded_cursor_images_;
  uint64_t last_captured_cursor_image_id_ = 0;
  uint32_t cursor_state_sequence_ = 0;
  std::chrono::steady_clock::time_point next_video_frame_time_{};
  std::chrono::steady_clock::time_point last_video_frame_gap_log_time_{};
  std::atomic<bool> video_present_queued_{false};
  std::atomic<bool> video_present_enabled_{false};
  SignalConnectionIndicator signal_connection_indicator_;
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
  bool use_xwayland_gui_ = false;
  bool use_x11_custom_titlebar_ = false;
#endif
};

} // namespace crossdesk

#endif
