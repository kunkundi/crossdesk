/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-04
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _REMOTE_SESSION_H_
#define _REMOTE_SESSION_H_

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <shared_mutex>
#include <string>
#include <vector>

#include <remote_action.h>
#include <remote_display_catalog.h>
#include <keyboard_mapper.h>
#include <first_frame_retry.h>
#include <preview_subscription.h>
#include <stream_names.h>
#include "display_info.h"
#include "keyboard_layout_mode.h"
#include "features/file_transfer/transfer_rate.h"
#include "features/gallery/preview_resolution.h"
#include "features/input/macos_modifier_swap.h"
#include "features/input/scroll_accumulator.h"
#include "runtime/disconnect_lock_policy.h"
#include "runtime/display_resolution_state.h"
#include "runtime/display_window_frames.h"
#include "runtime/legacy_display_input.h"
#include "runtime/privacy_control_state.h"
#include "cursor_presentation.h"
#include "cursor_image.h"
#include "minirtc.h"
#include "rendering/video_latency.h"
#include "runtime/net_traffic_stats_cache.h"
#include "runtime/received_video_stats.h"
#include "runtime/stream_liveness.h"
#include "runtime/connection_auth_state.h"
#include "runtime/unlock_exchange.h"
#include "runtime/confirmed_video_frame_rate.h"

namespace crossdesk {
class PeerEventHandler;
class Thumbnail;
class VideoRenderer;
namespace lan {
struct Session;
}
}  // namespace crossdesk

namespace crossdesk::gui_detail {

struct FileTransferState {
  std::atomic<bool> file_sending_ = false;
  std::atomic<uint64_t> file_sent_bytes_ = 0;
  std::atomic<uint64_t> file_total_bytes_ = 0;
  std::atomic<bool> file_transfer_window_visible_ = false;
  std::atomic<uint32_t> current_file_id_{0};

  struct QueuedFile {
    std::filesystem::path file_path;
    std::string file_label;
    std::string remote_id;
    uint32_t file_id = 0;
    std::string requested_transfer;
    bool browser_file = false;
    std::string resume_token;
    bool restart = false;
    uint64_t generation = 0;
  };
  std::queue<QueuedFile> file_send_queue_;
  std::mutex file_queue_mutex_;

  enum class FileTransferStatus { Queued, Sending, Completed, Failed, Receiving, Cancelling, Cancelled };

  struct FileCounts {
    size_t files = 0, completed = 0, failed = 0, cancelled = 0;
    size_t waiting = 0, transferring = 0, cancelling = 0;
  };

  struct BatchProgress : FileCounts {
    uint64_t skipped_bytes = 0;
    // 'queued' marks the end of batch preparation. 'waiting' counts pending files.
    bool scanned = false, queued = false, disconnected = false, legacy = false;
    std::string error;
  };

  struct FileTransferInfo {
    std::string file_name;
    std::string remote_id;
    std::filesystem::path file_path;
    uint64_t file_size = 0;
    FileTransferStatus status = FileTransferStatus::Queued;
    uint64_t sent_bytes = 0;
    uint32_t file_id = 0;
    TransferRates rates;
    bool receiving = false;
    uint32_t wire_file_id = 0;
    uint32_t parent_id = 0;
    bool notify_locally = true;
    bool receiver_at_limit = false;
    bool resumable = false, can_restart = false, verifying = false, resume_limit = false;
    std::optional<BatchProgress> batch;

    bool Transferring() const {
      return status == FileTransferStatus::Sending || status == FileTransferStatus::Receiving;
    }

    // Both the browser and the floating notification aggregate top-level rows only.
    void CountFiles(FileCounts& totals) const {
      totals.files += batch ? batch->files : 1;
      totals.transferring += batch ? batch->transferring : size_t(Transferring());
      totals.waiting += batch ? batch->waiting : size_t(status == FileTransferStatus::Queued);
      totals.completed += batch ? batch->completed : size_t(status == FileTransferStatus::Completed);
      totals.cancelling += batch ? batch->cancelling : size_t(status == FileTransferStatus::Cancelling);
      totals.cancelled += batch ? batch->cancelled : size_t(status == FileTransferStatus::Cancelled);
      // A batch can fail before the peer reserves any files.
      totals.failed += batch && batch->failed ? batch->failed : size_t(status == FileTransferStatus::Failed);
    }

    uint64_t RemainingBytes() const {
      const auto remaining = file_size > sent_bytes ? file_size - sent_bytes : 0;
      const auto skipped = batch ? batch->skipped_bytes : 0;
      return remaining > skipped ? remaining - skipped : 0;
    }
  };
  std::vector<FileTransferInfo> file_transfer_list_;
  std::mutex file_transfer_list_mutex_;
};

// Runtime state for one connected or connecting remote endpoint. It groups the
// connection, media, input, window and transfer data that share one lifetime.
struct RemoteSession {
  enum class SessionPurpose { Desktop, FileTransfer };
  struct StartMode {
    bool background = false;
    bool view_only = false;
    bool load_saved_password = false;
    uint64_t recovery_from = 0;  // Original foreground Join, never a credential.
    SessionPurpose purpose = SessionPurpose::Desktop;
    bool FilesOnly() const { return purpose == SessionPurpose::FileTransfer; }
  };

  explicit RemoteSession(StartMode mode)
      : purpose_(mode.purpose),
        open_files_pending_(mode.FilesOnly()),
        recovery_from_(mode.recovery_from),
        wall_managed_(mode.background && !mode.FilesOnly()),
        enable_mouse_control_(!mode.background && !mode.view_only && !mode.FilesOnly()),
        audio_capture_button_pressed_(!mode.background && !mode.FilesOnly()),
        view_only_(mode.view_only),
        control_mouse_(!mode.background && !mode.view_only && !mode.FilesOnly()),
        stream_window_open_(!mode.background && !mode.FilesOnly()) {}

  const SessionPurpose purpose_;
  bool FilesOnly() const { return purpose_ == SessionPurpose::FileTransfer; }
  // Owned by the UI. Requests die with this connection, including LAN redials.
  bool open_files_pending_ = false;
  std::chrono::steady_clock::time_point file_capability_deadline_{};
  std::atomic<bool> files_unsupported_{false};

  // UI-owned. Only this Join's replacement may inherit its stream window.
  uint64_t recovery_from_ = 0;
  enum class IceRetry { Idle, Manual, ConsentExpired };
  std::atomic<IceRetry> ice_retry_{IceRetry::Idle};
  std::shared_ptr<Thumbnail> history_store_;
  uint64_t history_generation_ = 0;
  uint64_t history_password_revision_ = 0;
  // Wall membership, stream-window visibility and input ownership are separate.
  std::atomic<bool> wall_managed_{false};
  std::atomic<bool> preview_subscription_supported_{false};
  std::atomic<bool> preview_resolution_supported_{false};
  std::atomic<bool> high_frame_rate_supported_{false};
  std::atomic<bool> preview_fps15_supported_{false};
  std::atomic<bool> preview_bandwidth_supported_{false};
  std::atomic<bool> preview_needs_sync_{true};
  uint32_t preview_request_ = 0;
  PreviewSubscription preview_requested_;
  gallery::PreviewResolutionDebouncer preview_resolution_;
  std::chrono::steady_clock::time_point preview_request_at_{};
  std::atomic<bool> clipboard_sync_enabled_{true};
  std::atomic<bool> clipboard_focused_{false};
  bool CanSyncClipboard() const { return clipboard_sync_enabled_ && clipboard_focused_; }
  // One viewer can queue a local copy while the user is in another app.
  // Only a focused viewer may actually publish it to the remote clipboard.
  enum class ClipboardTarget { Inactive, Stream, Gallery };
  std::atomic<ClipboardTarget> clipboard_target_{ClipboardTarget::Inactive};
  bool IsFileClipboardTarget() const {
    const auto target = clipboard_target_.load();
    return target == ClipboardTarget::Gallery ||
           (target == ClipboardTarget::Stream && stream_window_open_);
  }
  std::atomic<uint64_t> input_generation_{0};
  std::atomic<bool> audio_allowed_{false};
  std::atomic<int> gallery_preview_width_{0};
  std::mutex gallery_frame_mutex_;
  std::shared_ptr<std::vector<unsigned char>> gallery_rgba_;
  int gallery_width_ = 0, gallery_height_ = 0;
  int gallery_display_ = -1;
  uint64_t gallery_sequence_ = 0;
  std::chrono::steady_clock::time_point gallery_frame_at_{};
  VideoLatencyFrame gallery_frame_timing_;
  // Keep preview submission estimates separate from stream presentation times.
  std::shared_ptr<VideoLatencyStats> gallery_video_latency_ =
      std::make_shared<VideoLatencyStats>();
  // Decoder-thread scratch memory, never shared with the UI.
  std::mutex gallery_conversion_mutex_;
  std::vector<unsigned char> gallery_nv12_, gallery_scaled_, gallery_scratch_;
  std::shared_ptr<lan::Session> lan_session_;
  MiniRtcParams params_;
  MiniRtcPeerPtr* peer_ = nullptr;
  std::shared_ptr<PeerEventHandler> peer_events_;
  std::atomic<bool> closing_{false};
  // Transport callbacks request window closure; only the UI thread destroys it.
  std::atomic<bool> remote_close_pending_{false};
  std::atomic<bool> remote_trust_rejected_{false};
  std::string audio_label_ = kAudioStream;
  std::string data_label_ = kDataStream;
  std::string mouse_label_ = kMouseStream;
  std::string keyboard_label_ = kKeyboardStream;
  std::string file_label_ = kFileStream;
  std::string control_data_label_ = kControlStream;
  std::string file_feedback_label_ = kFileFeedbackStream;
  std::string clipboard_label_ = kClipboardStream;
  std::string local_id_;
  std::string remote_id_;
  // LAN uses a separate transport key for each connection to the same endpoint.
  std::string lan_record_id_;
  const std::string& DeviceRecordId() const {
    return lan_record_id_.empty() ? remote_id_ : lan_record_id_;
  }
  // Stable device/server identity; LAN's remote_id_ is a temporary session key.
  std::string device_preference_key_;
  std::atomic<bool> toolbar_save_failed_{false};
  ScrollAccumulator scroll_;  // UI thread, one fractional remainder per axis and session.
  bool exit_ = false;
  bool signal_connected_ = false;
  MiniRtcSignalStatus signal_status_ = MiniRtcSignalClosed;
  std::atomic<bool> connection_established_{false};
  std::atomic<bool> was_connected_{false};
  // Transport callbacks publish changes; the UI thread persists history.
  std::atomic<bool> recent_connection_dirty_{false};
  // Only the UI thread presents the warning, once per connection.
  bool password_save_failed_ = false;
  bool password_save_warning_shown_ = false;
  bool rejoin_ = false;
  bool net_traffic_stats_button_pressed_ = false;
  bool enable_mouse_control_ = true;
  bool mouse_controller_is_started_ = false;
  bool audio_capture_button_pressed_ = true;
  bool resume_audio_after_wall_ = false;
  enum class MicrophoneUi { off, waiting, sending, busy, remote_error, local_error, connection_error };
  MicrophoneUi microphone_ui_ = MicrophoneUi::off;  // UI thread.
  std::atomic<bool> microphone_supported_{false};
  std::atomic<bool> microphone_restore_pending_{false};
  std::mutex microphone_reply_mutex_;
  uint32_t microphone_request_id_ = 0;
  std::optional<MicrophoneState> microphone_reply_;
  // Explicit viewer choice. DeskHub background previews also start without mouse focus.
  std::atomic<bool> view_only_{false};
  bool control_mouse_ = true;
  bool streaming_ = false;
  bool p2p_mode_ = true;
  std::atomic<bool> remember_password_{false};
  unlock::Viewer unlock_;
  bool CanPromptForSessionUnlock() const {
    return remember_password_ && stream_window_open_ && !view_only_ && !wall_managed_ && !closing_;
  }
  char remote_password_[10] = "";
  bool used_temporary_password_ = false;
  std::atomic<bool> used_saved_password_{false};
  ConnectionAuthState connection_auth_;
  // Owned by the UI thread. The immutable attempt ID also identifies its peer on retry.
  uint64_t join_attempt_ = 0;
  bool polling_join_ = false;
  bool join_handed_off_ = false;
  const char* join_error_ = nullptr;
  std::chrono::steady_clock::time_point join_started_{};

  // Written by the decode callback thread and consumed by the UI thread.
  std::mutex video_frame_mutex_;
  std::shared_ptr<std::vector<unsigned char>> front_frame_;
  std::shared_ptr<std::vector<unsigned char>> back_frame_;
  // Retains the most recent background CPU frame across disconnect cleanup
  // so closing a background window can still update its recent-item thumbnail.
  std::shared_ptr<std::vector<unsigned char>> thumbnail_frame_;
  int thumbnail_width_ = 0;
  int thumbnail_height_ = 0;
  std::chrono::steady_clock::time_point background_snapshot_time_;
  bool render_rect_dirty_ = false;
  bool stream_cleanup_pending_ = false;
  int video_width_ = 0;
  int video_height_ = 0;
  std::atomic<int> selected_display_{0};
  std::atomic<int> received_display_{-1};
  // X11 keeps the RTC peer and stream name when the X server changes.
  // Only the UI can reopen input, after presenting the replacement frame.
  enum class CaptureState { Live, ResetPending, Paused, WaitingForFrame };
  std::atomic<CaptureState> capture_state_{CaptureState::Live};
  std::atomic<int> capture_display_{-1};
  std::shared_mutex capture_delivery_mutex_;
  uint64_t capture_since_us_ = 0;  // Local MiniRTC receive clock, guarded by capture_delivery_mutex_.
  bool CapturePaused() const {
    const auto state = capture_state_.load();
    return state == CaptureState::ResetPending || state == CaptureState::Paused;
  }
  void CapturePresented() {
    if (capture_state_ != CaptureState::WaitingForFrame) return;
    auto waiting = CaptureState::WaitingForFrame;
    capture_state_.compare_exchange_strong(waiting, CaptureState::Live);
  }
  FirstFrameRetry first_frame_retry_;
  bool primary_video_expected_ = false;  // UI thread, including wall previews.
  std::atomic<bool> display_windows_supported_{false};
  std::atomic<bool> display_input_supported_{false};
  std::atomic<bool> separate_display_cursor_supported_{false};
  std::atomic<bool> display_subscription_reset_{false};
  RemoteDisplayCatalog displays_;
  DisplayWindowFrames display_windows_{displays_};
  LegacyDisplayInput legacy_display_input_;
  // Assign before conversion. Only publish a completed frame if its
  // sequence is newer than the last frame or session reset (under the lock).
  std::atomic<uint64_t> video_input_sequence_{0};
  uint64_t video_frame_sequence_ = 0;
  VideoLatencyFrame video_frame_timing_;

  // Caller holds video_frame_mutex_.
  void ClearVideoBuffersLocked(bool keep_thumbnail = false) {
    front_frame_.reset();
    back_frame_.reset();
    if (!keep_thumbnail) {
      thumbnail_frame_.reset();
      thumbnail_width_ = thumbnail_height_ = 0;
      background_snapshot_time_ = {};
    }
  }

  // Invalidate conversions started before the reset.
  void ResetVideoFramesLocked(bool keep_thumbnail = false) {
    ClearVideoBuffersLocked(keep_thumbnail);
    video_frame_sequence_ = ++video_input_sequence_;
    video_frame_timing_ = {};
    video_width_ = video_height_ = 0;
    render_rect_dirty_ = true;
  }

  std::shared_ptr<VideoLatencyStats> video_latency_ =
      std::make_shared<VideoLatencyStats>();
  std::atomic<bool> frame_dirty_{true};
  std::atomic<bool> stream_window_open_{true};
  std::string remote_host_name_;
  // Host metadata and dismissal state belong to this connection and are
  // protected by remote_version_mutex_.
  std::mutex remote_version_mutex_;
  KeyboardMapper key_mapper_;
  KeyboardProfile key_profile_;
  std::string MappingScope(bool device) const {
    std::string name = HostPlatformName(remote_platform_);
    return device ? name + "/" + device_preference_key_ : name;
  }
  template <class Config>
  void LoadKeyboardMapping(const Config& config) {
    auto encoded = config.KeyboardMapping(MappingScope(true));
    if (!encoded) encoded = config.KeyboardMapping(MappingScope(false));
    if (!key_profile_.Decode(encoded.value_or(""))) key_profile_ = {};
  }
  bool remote_host_info_received_ = false;
  std::optional<bool> lock_on_disconnect_;
  bool other_controllers_connected_ = false;
  std::optional<int> fixed_display_;
  std::optional<uint32_t> capture_epoch_;
  DisconnectLockRequest disconnect_lock_request_;
  bool display_windows_reported_ = false;
  // Guarded together with the advertised display list by remote_version_mutex_.
  struct VirtualDisplayRequest {
    bool available = false;
    uint32_t id = 0;
    uint64_t deadline = 0;
    std::optional<int> result;
  } virtual_display_;
  uint32_t next_virtual_display_request_ = 0;
  bool wayland_share_ended_ = false;
  bool vdd_unavailable_ = false;
  std::atomic<bool> relative_mouse_supported_{false};
  std::atomic<bool> precise_wheel_supported_{false};
  std::atomic<bool> side_buttons_supported_{false};
  bool supports_text_input_ = false;  // Guarded by remote_version_mutex_.
  std::atomic<KeyboardLayoutMode> keyboard_layout_mode_{KeyboardLayoutMode::Physical};
#ifdef _WIN32
  // UI thread only. A native hook consumes Caps Lock before Windows can
  // toggle it. Keep that choice across hook lifetimes for this connection,
  // but adopt a local change made while another window owned the keyboard.
  struct {
    bool local = false;
    bool effective = false;

    bool Resolve(bool current, bool native) {
      if (!native || local != current) effective = current;
      local = current;
      return effective;
    }
  } caps_lock_;
#endif
  std::string remote_app_version_;
  HostPlatform remote_platform_ = HostPlatform::Unknown;
  std::optional<bool> remote_service_available_;
  bool remote_elevated_input_blocked_ = false;
  // Retain history metadata after disconnect resets the live capabilities.
  HostPlatform recent_platform_ = HostPlatform::Unknown;
  bool remote_update_dismissed_ = false;
  std::mutex video_settings_mutex_;
  ConfirmedVideoFrameRate confirmed_frame_rate_;
  // Requested and confirmed settings for this remote session only.
  static constexpr VideoSettings kDefaultVideoSettings{2, 60, 1};
  VideoSettings video_settings_ = kDefaultVideoSettings;
  // The initial capability negotiation is automatic. Only later requests
  // come from the user's video settings menu.
  uint32_t initial_video_settings_request_ = 0;
  bool video_settings_supported_ = false;
  VideoSettings applied_video_settings_ = kDefaultVideoSettings;
  bool video_settings_pending_ = false;
  bool video_settings_failed_ = false;
  bool video_settings_save_failed_ = false;
  uint64_t video_settings_request_tick_ = 0;
  std::mutex privacy_status_mutex_;
  PrivacyStatus privacy_status_{};
  bool privacy_status_received_ = false;
  bool privacy_unlock_notice_ = false;
  bool privacy_desktop_available_ = true;
  bool PrivacyAvailable() const {  // Caller holds privacy_status_mutex_.
    return privacy_desktop_available_ || (privacy_status_received_ && privacy_status_.lock_screen_supported);
  }
  bool privacy_restore_pending_ = false;
  PrivacyRequest privacy_request_;
  uint64_t privacy_status_tick_ = 0;
  uint64_t display_view_ = 0;
  std::vector<DisplayInfo> display_info_list_;
  std::mutex display_resolution_mutex_;
  DisplayResolutionState display_resolution_;
  // Cursor snapshots arrive on the transport callback thread and are applied
  // by the Slint UI thread. Keep the snapshot atomic as a unit so visibility
  // and shape cannot briefly come from different protocol messages.
  std::mutex remote_cursor_state_mutex_;
  CursorState remote_cursor_state_{};
  bool remote_cursor_state_received_ = false;
  CursorPresentation cursor_presentation_;
  CursorImageCache<std::shared_ptr<const CapturedCursorImage>> cursor_images_;
  std::function<void()> refresh_cursor_image_;
  // Shared by minirtc callbacks, Slint rendering and SDL audio callbacks.
  std::atomic<MiniRtcConnectionStatus> connection_status_ = MiniRtcConnectionClosed;
  std::atomic<MiniRtcTraversalMode> traversal_mode_{MiniRtcTraversalUnknown};
  int fps_ = 0;
  int frame_count_ = 0;
  std::chrono::steady_clock::time_point fps_sample_start_{};
  // UI-thread snapshot refreshed while the network stats panel is open.
  std::chrono::steady_clock::time_point last_latency_refresh_{};
  std::optional<VideoLatencyStats::Snapshot> video_latency_snapshot_;
  NetTrafficStatsCache net_traffic_stats_;
  StreamLiveness stream_liveness_;
  ReceivedVideoStats received_video_stats_;

  using QueuedFile = FileTransferState::QueuedFile;
  using FileTransferStatus = FileTransferState::FileTransferStatus;
  using FileTransferInfo = FileTransferState::FileTransferInfo;
  FileTransferState file_transfer_;

  void UpdatePresentationFps(bool connected,
                             std::chrono::steady_clock::time_point now) {
    if (!connected) {
      fps_ = 0;
      frame_count_ = 0;
      fps_sample_start_ = {};
      return;
    }
    if (fps_sample_start_ == std::chrono::steady_clock::time_point{}) {
      fps_sample_start_ = now;
      frame_count_ = 0;
      return;
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        now - fps_sample_start_).count();
    if (elapsed >= 1000) {
      fps_ = static_cast<int>(std::lround(frame_count_ * 1000.0 / elapsed));
      frame_count_ = 0;
      fps_sample_start_ = now;
    }
  }

  std::shared_ptr<VideoRenderer> GetVideoRenderer() const {
    std::lock_guard lock(video_renderer_mutex_);
    return video_renderer_;
  }

  void SetVideoRenderer(std::shared_ptr<VideoRenderer> renderer) {
    std::lock_guard lock(video_renderer_mutex_);
    video_renderer_.swap(renderer);
  }

 private:
  mutable std::mutex video_renderer_mutex_;
  std::shared_ptr<VideoRenderer> video_renderer_;
};

using RemoteSessionPtr = std::shared_ptr<RemoteSession>;

}  // namespace crossdesk::gui_detail

#endif
