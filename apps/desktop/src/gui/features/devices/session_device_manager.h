/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-09
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SESSION_DEVICE_MANAGER_H_
#define _SESSION_DEVICE_MANAGER_H_

#include <atomic>
#include <chrono>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <remote_action.h>

#include "device_controller.h"
#include "display_info.h"
#include "features/devices/peer_audio_stream.h"
#include "features/input/captured_keyboard_queue.h"
#include "features/input/remote_mouse_buttons.h"
#include "native_touch_session.h"
#include "screen_sharing_power.h"
#include "speaker_capture_controller.h"
#ifdef __APPLE__
#include "platform/macos/input/mac_keyboard_input_source.h"
#include "platform/macos/virtual_display/headless_display.h"
#endif

#ifdef _WIN32
struct tagMSG;
#endif

namespace crossdesk {

namespace lan { struct Session; }
class GuiRuntime;
class DeviceControllerFactory;
class ScreenCapturerFactory;
class ScreenCapturer;
#ifdef __APPLE__
struct MacWindowKeyMonitor;
#endif

// Owns media capture/playback and remote input devices for the active GUI
// session. GuiRuntime supplies application intent; this class handles device
// creation, updates and teardown.
class SessionDeviceManager {
public:
  explicit SessionDeviceManager(GuiRuntime &owner);
  ~SessionDeviceManager();

  void Initialize();
  void UpdateInteractions(bool window_shortcut_in_progress = false,
                          bool gallery_keyboard_active = false);
  // Called with connection_status_mutex_ held after changing the controller map.
  void OnControllerConnectionsChanged(const std::string& id,
                                      std::weak_ptr<lan::Session> direct = {});
  void DestroyDevices();
  void DestroyFactories();

  int InitializeScreenCapturer();
  int EnsureCaptureReady();
  // The X11 desktop can have fewer active outputs than the greeter negotiated.
  size_t DisplayStreamCount() const { return registered_display_stream_count_.load(); }
  int StartScreenCapturer();
#ifdef __APPLE__
  RemoteDisplayBinding CaptureBinding(int slot) const;
  void UpdateLiveDisplays(const std::vector<std::string>& controllers, bool force);
#endif
#if defined(__APPLE__) || defined(_WIN32)
  bool CancelRemoteDrag(const std::string& id) { return remote_mouse_buttons_.CancelDrag(id); }
#endif
#if defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  void CommitViewport() {
    SyncDisplayInfo();
    capture_restart_pending_ = true;
  }
#endif
  int StopScreenCapturer();
  bool ReleaseRemoteMouseButtons();
  bool ReleaseRemoteMouseButtons(const std::string& remote_id,
                                 unsigned mask = kAllMouseButtons, int stale_target = -1);
  template <typename Send>
  InputOutcome ApplyRemoteMouse(const std::string& remote_id, MouseFlag flag, int display,
                                 Send send) {
#ifdef _WIN32
    // Focus can change between down and up. Clear both injection paths on
    // every release, even for buttons that do not need native reconciliation.
    if (flag == MouseFlag::right_down || IsMouseButtonUp(flag) || IsSideButton(flag))
      return ApplyWindowsButton(remote_id, flag, display, std::move(send));
#endif
    return remote_mouse_buttons_.Apply(remote_id, flag, std::move(send), [] { return false; }, display);
  }
  void SetKeyboardLayoutMode(KeyboardLayoutMode mode, const MappedTypingKeys& keys) {
    if (keyboard_capturer_) keyboard_capturer_->SetMappedKeys(keys);
    if (keyboard_capturer_) keyboard_capturer_->SetLayoutMode(mode);
  }
#ifdef _WIN32
  // Windows cancels power requests on user-initiated sleep. Reacquire them
  // from current settings and controllers at the next UpdateInteractions.
  void OnSystemResume() { screen_sharing_power_.Reset(); }
  void ObserveWindowKeyRelease(const tagMSG& message);
  bool OwnsNativeCursor() const;
  void SetNativeCursorPolicy(bool default_enabled, bool current_enabled);
  std::string SendServiceMouseCommand(int x, int y, const Mouse& mouse);
#endif
  // Requests are asynchronous; Stop drains/revokes audio delivery before
  // returning so the connection peer can be destroyed safely.
  void StartSpeakerCapturer();
  void StopSpeakerCapturer();
  void StopIdleSpeakerCapturer() { speaker_capture_.StopIfIdle(); }
  bool TakeLocalMuteFailure() { return speaker_capture_.TakeMuteFailure(); }
  int StartMouseController();
  // Returns 1 while background releases are pending. force is only used
  // during final destruction after the input dispatcher has been stopped.
  int StopMouseController(bool force = false);
#if defined(__linux__) && !defined(__OHOS__)
  void PreauthorizeWayland();
  void SetXWaylandKeyboardWindow(unsigned long xid) { xwayland_keyboard_window_ = xid; }
#endif
  int StartKeyboardCapturer();
  void SetKeyboardCaptureFilter(std::function<bool()> filter) {
    if (keyboard_capturer_) keyboard_capturer_->SetCaptureFilter(std::move(filter));
  }
  int StopKeyboardCapturer();
  void SetKeyboardWakeup(std::function<void()> wake) { keyboard_wakeup_ = std::move(wake); }
  void DrainCapturedKeyboardInput();
#ifdef __APPLE__
  void UpdateMacRelayTarget(bool active);
  void QueueRelayedText(const std::string& text, const std::string& target) {
    captured_keyboard_inputs_.PushText(text, target);
  }
  void QueueRelayedKey(const KeyboardInput& input) {
    captured_keyboard_inputs_.Push(input);
  }
#endif
  void RequestFullscreenToggle() { ++fullscreen_toggles_; }
  bool TakeFullscreenToggle() { return fullscreen_toggles_.exchange(0) % 2 != 0; }

  int DestroyAudioOutput();
  // Serialized by GuiRuntime::audio_delivery_mutex_. Each peer has its own
  // stream so SDL mixes simultaneous playback and muting clears only that peer.
  // Open the output on the first frame and close it after the last stream ends.
  void ClearAudio(const std::string& remote_id);
  void PushAudio(const std::string& remote_id, const char *data, size_t size);

  bool SupportsTextInput() const;
#if defined(__linux__) && !defined(__OHOS__)
  bool NeedsKeyRepeatRelease() const;
  void FinishWaylandKeyboardSession();
#endif
#ifdef __APPLE__
  bool MacInputMethodActive() const { return mac_keyboard_source_.UsesInputMethod(); }
  bool SendMacKeyboardCommand(const KeyboardKey& key, bool down, uint64_t modifiers);
#endif
  bool SendTextCommand(const std::string& text, const TextInputContext& context = {});
  bool SendKeyboardCommand(int key_code, bool is_down, uint32_t scan_code,
                           bool extended);
  bool SupportsNativePen() const {
#ifdef _WIN32
    // Both devices use the same synthetic pointer API and desktop permission.
    return SupportsNativeTouch();
#else
    return false;
#endif
  }
  bool SupportsNativeTouch() const { return native_touch_available_; }
  const char* CaptureMethod() const { return capture_method_.load(); }
#if defined(__linux__) && !defined(__OHOS__)
  bool HasX11Backend() const { return x11_backend_.load(); }
#endif
  bool WaylandShareEnded() const { return wayland_share_ended_.load(); }
  bool UsesWaylandPointer() const { return uses_wayland_pointer_; }
  InputOutcome ApplyTouch(const std::string& id, const RemoteAction& action, int display);
  bool ReleaseTouch(const std::string& id);
  bool SendMouseCommand(const RemoteAction &action, int selected_display,
                        uint64_t modifier_flags = 0);
  bool SupportsDisplayWindows() const;
  // One additional negotiated stream, populated only after the OS has
  // published an independent output. Keep the primary backend's slots intact.
  bool SetExtendedDisplay(std::optional<DisplayInfo> display);
  int ExtendedDisplaySlot() const;
  int SwitchDisplay(const std::string& remote_id, int display_id);
  InputOutcome ResetToInitialDisplay();

  // Snapshot of the capture displays. The UI thread refreshes the list every
  // tick while transport threads build host information and map mouse input
  // from it, so callers get a copy taken under the lock.
  std::vector<DisplayInfo> display_info_list() const;
  // The same snapshot in the wire's host information form.
  std::vector<HostDisplay> host_display_list() const;

private:
#if defined(__linux__) && !defined(__OHOS__)
  bool TryDetachEndedWaylandPointer();
  bool WaylandInputBlocked() const;
  void UpdateWaylandKeyboardAuthorization();
  std::atomic<uint64_t> wayland_failed_epoch_{0};
  std::atomic<bool> wayland_portal_capture_{false};
  std::atomic<bool> wayland_share_reset_{false};
  std::atomic<bool> wayland_keyboard_reset_{false};
  std::atomic<bool> wayland_keyboard_pending_{false};
  std::future<void> wayland_keyboard_request_;
  uint64_t wayland_mouse_failed_epoch_ = 0;
  unsigned long xwayland_keyboard_window_ = 0;
#endif
  int InitializeAudioOutput();
  unsigned ReleaseMouseButtonMask(unsigned mask);
  bool ShouldSendCapturedFrame(std::chrono::steady_clock::time_point now,
                               int fps);
  bool ShouldCaptureCursor() const;
  std::vector<DisplayInfo> SyncDisplayInfo();
  void RefreshIdleDisplays();
  void UpdateSpeakerCaptureOptions(const std::vector<std::string>& controllers);
  std::vector<std::string> DisplayViewers(int slot, std::optional<bool> separate_cursor = {}) const;
  int SwitchPrimaryDisplay(int slot);
  void FollowPrimaryDisplay(int slot);
  bool PrepareIndependentDisplay(int slot, bool separate_cursor);
  void UpdateDisplayCaptures();
  struct DisplayCaptureKey {
    int slot;
    bool separate_cursor;
    uint64_t privacy_revision = 0;
    auto operator<=>(const DisplayCaptureKey&) const = default;
  };
  struct DisplayCapture {
    struct Source {
      std::string stream;
#ifdef _WIN32
      ~Source();
      void* cursor_monitor = nullptr;
      bool embedded = false;
      std::atomic<std::chrono::steady_clock::time_point> last_frame{std::chrono::steady_clock::now()};
#endif
    };
    std::optional<DisplayInfo> target;
    std::shared_ptr<Source> source;
    std::chrono::steady_clock::time_point retry_at{};
#ifdef _WIN32
    bool prefer_dxgi = false;
#endif
    std::unique_ptr<ScreenCapturer> capturer;
  };
  bool StartIndependentCapture(DisplayCaptureKey key, DisplayCapture& capture, bool prefer_dxgi, int fps);
  bool StartDisplayWindowCapture(DisplayCaptureKey key, DisplayCapture& capture,
                                 std::unique_ptr<ScreenCapturer> backend, int fps);
  // Serialize the input worker's primary-output switch with auxiliary startup.
  std::mutex display_captures_mutex_;
  std::map<DisplayCaptureKey, DisplayCapture> display_captures_;
  std::chrono::steady_clock::time_point next_primary_retry_{};
  void SetDisplayInfoList(std::vector<DisplayInfo> displays);
  void ResetCaptureMetrics();
  uint64_t RecordCaptureCadence(std::chrono::steady_clock::time_point now,
                                int fps, bool from_secure_desktop);

  GuiRuntime &owner_;
  uint32_t output_device_ = 0;
  std::unordered_map<std::string, PeerAudioStream> output_streams_;
  std::chrono::steady_clock::time_point next_audio_output_retry_{};
  ScreenCapturerFactory *screen_capturer_factory_ = nullptr;
  ScreenCapturer *screen_capturer_ = nullptr;
  std::atomic<const char*> capture_method_{""};
#if defined(__linux__) && !defined(__OHOS__)
  // Host information can be requested before capture starts and between sessions.
  std::atomic<bool> x11_backend_{false};
#endif
  std::atomic<bool> wayland_share_ended_{false};
  bool capture_stop_pending_ = false;  // Device thread only.
  ScreenSharingPower screen_sharing_power_;
#ifdef __APPLE__
  MacHeadlessDisplay headless_display_;
  uint64_t extension_binding_ = 0;
  // Device thread only. Callbacks signal live_displays_dirty_.
  std::chrono::steady_clock::time_point next_live_update_{};
  uint64_t mac_permission_epoch_ = 0;
  MacKeyboardInputSource mac_keyboard_source_;
  std::shared_ptr<MacWindowKeyMonitor> window_key_monitor_;
  void MonitorMacWindowKeys();
#endif
  std::atomic<bool> cursor_capture_dirty_{true};
  struct CaptureDemand;
  std::shared_ptr<CaptureDemand> capture_demand_;
  SpeakerCaptureController speaker_capture_;
  DeviceControllerFactory *device_controller_factory_ = nullptr;
  MouseController *mouse_controller_ = nullptr;
  RemoteMouseButtons remote_mouse_buttons_;
  // Input is executed on a worker while the UI starts/stops this controller.
  std::mutex mouse_controller_mutex_;
  std::atomic<bool> native_touch_available_{false};
  std::atomic<bool> uses_wayland_pointer_{false};
  std::chrono::steady_clock::time_point next_touch_probe_{};
  NativeTouchSession touch_;
  KeyboardCapturer *keyboard_capturer_ = nullptr;
  // Guards display_info_list_ (UI thread writes, transport threads read).
  mutable std::mutex display_info_mutex_;
  std::vector<DisplayInfo> display_info_list_;
  std::optional<DisplayInfo> extended_display_;  // display_info_mutex_
  std::atomic<size_t> registered_display_stream_count_{0};
  CapturedKeyboardQueue captured_keyboard_inputs_;
  std::function<void()> keyboard_wakeup_;  // Installed before capture starts.
  std::atomic<unsigned> fullscreen_toggles_{0};
#if defined(_WIN32) || defined(__OHOS__) || defined(__APPLE__)
  std::chrono::steady_clock::time_point next_keyboard_capture_retry_{};
#endif
#ifdef _WIN32
  InputOutcome ApplyWindowsButton(const std::string& id, MouseFlag flag, int display,
                                  const std::function<InputOutcome()>& send);
  bool ReconcileWindowsButton(unsigned index);
  void ForgetWindowsButton(unsigned bit);
  unsigned observed_windows_buttons_ = 0;  // Protected by remote_mouse_buttons_.
  std::mutex service_mouse_mutex_;
  unsigned service_mouse_buttons_ = 0;
  int service_mouse_x_ = 0, service_mouse_y_ = 0;
#endif
  std::mutex capture_delivery_mutex_;
  std::atomic<bool> capture_restart_pending_{true};
  bool last_frame_from_secure_desktop_ = false;
  std::atomic<int> capture_frame_rate_{60};
  std::chrono::steady_clock::time_point next_frame_deadline_{};
  std::chrono::steady_clock::time_point next_capture_start_retry_{};
  std::mutex capture_metrics_mutex_;
  uint64_t capture_metrics_generation_ = 0;
  std::chrono::steady_clock::time_point capture_metrics_started_{};
  std::chrono::steady_clock::time_point last_capture_callback_{};
  uint64_t capture_callbacks_ = 0, capture_rate_drops_ = 0;
  uint64_t capture_secure_callbacks_ = 0;
  uint64_t capture_forwarded_ = 0, capture_send_errors_ = 0;
  int64_t capture_max_gap_us_ = 0;
  int64_t capture_send_us_ = 0, capture_max_send_us_ = 0;
  std::string last_video_frame_stream_id_;
  bool invalid_video_stream_id_logged_ = false;
};

} // namespace crossdesk

#endif
