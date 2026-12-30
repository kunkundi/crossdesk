/*
 * @Author: DI JUNKUN
 * @Date: 2026-03-22
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SCREEN_CAPTURER_WAYLAND_H_
#define _SCREEN_CAPTURER_WAYLAND_H_

struct DBusConnection;
struct pw_context;
struct pw_core;
struct pw_buffer;
struct spa_meta;
struct spa_source;
struct pw_stream;
struct pw_thread_loop;

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "screen_capturer.h"
#include "wayland_portal_shared.h"

namespace crossdesk {

class LinuxCursorThemeMatcher;
class PortalConsent;

class ScreenCapturerWayland : public ScreenCapturer {
 public:
  enum class PipeWireConnectMode { kTargetObject, kNodeId, kAny };

 public:
  explicit ScreenCapturerWayland(std::function<void()> on_share_ended = {});
  ~ScreenCapturerWayland();

 public:
  int Init(const int fps, cb_desktop_data cb) override;
  void SetCaptureFrameRate(int fps) override { if (fps > 0) fps_ = fps; }
  int Destroy() override;
  void Preauthorize();
  bool WaitingForController() const { return waiting_for_controller_; }
  int Start(bool show_cursor) override;
  int Stop() override;
  void SetVideoWanted(bool wanted) { video_wanted_ = wanted; }
  bool WorkerExited() const { return worker_exited_.load(); }
  // Only a confirmed legacy share can remain open across reconnects.
  bool KeepActiveShare() const { return legacy_share_ && running_; }
  void RequestStop() { running_ = false; }

  int Pause(int monitor_index) override;
  int Resume(int monitor_index) override;

  int SwitchTo(int monitor_index) override;
  int ResetToInitialMonitor() override;

  std::vector<DisplayInfo> GetDisplayInfoList() override;

 private:
  bool CheckPortalAvailability() const;
  bool ConnectSessionBus();
  bool CreatePortalSession(bool* missing_interface);
  bool SelectPortalDevices(PortalConsent& consent);
  bool SelectPortalSource(PortalConsent& consent);
  bool StartPortalSession(PortalConsent& consent);
  bool EnsurePipeWireRuntimeAvailable() const;
  bool OpenPipeWireRemote();
  bool SetupPipeWireStream(bool relaxed_connect, PipeWireConnectMode mode);

  void StartWorker(bool show_cursor);
  void Run();
  void RunPipeWire(WaylandPortalClosedWatch& closed);
  void CleanupPipeWire();
  void CleanupDbus();
  void ClosePortalSession();
  void HandlePipeWireBuffer();
  const uint8_t* FramePixels(pw_buffer* buffer);
  void HandleCursorMetadata(const spa_meta& metadata);
  void DeliverPendingFrame();
  void OnDeliveryTimer();
  void ScheduleIdleRefresh();
  void SendCurrentFrame();
  void UpdateDisplayGeometry(int width, int height);

 private:
  static constexpr int kFallbackWidth = 1920;
  static constexpr int kFallbackHeight = 1080;

  std::thread thread_;
  std::function<void()> on_share_ended_;
  std::atomic<bool> running_{false};
  std::atomic<bool> waiting_for_controller_{false};
  std::atomic<bool> worker_exited_{false};
  std::atomic<bool> legacy_share_{false};
  std::atomic<bool> paused_{false};
  std::atomic<bool> video_wanted_{true};
  std::atomic<int> monitor_index_{0};
  std::atomic<bool> pipewire_format_ready_{false};
  std::atomic<int64_t> pipewire_stream_start_ms_{0};
  std::atomic<bool> pipewire_has_frame_{false};
  std::atomic<bool> pipewire_failed_{false};
  int initial_monitor_index_ = 0;
  std::atomic<bool> show_cursor_{true};
  std::atomic<int> fps_{60};
  cb_desktop_data callback_ = nullptr;
  std::mutex display_info_mutex_;
  std::vector<DisplayInfo> display_info_list_;

  DBusConnection* dbus_connection_ = nullptr;
  WaylandPortalCapabilities portals_;
  std::string session_handle_;
  std::string display_name_ = "WAYLAND0";
  uint32_t pipewire_node_id_ = 0;
  int pipewire_fd_ = -1;

  pw_thread_loop* pw_thread_loop_ = nullptr;
  pw_context* pw_context_ = nullptr;
  pw_core* pw_core_ = nullptr;
  pw_stream* pw_stream_ = nullptr;
  void* stream_listener_ = nullptr;
  // Owned by the PipeWire loop. Keep the newest image until its deadline,
  // including the final update before a compositor stops producing buffers.
  spa_source* delivery_timer_ = nullptr;
  pw_buffer* pending_frame_ = nullptr;
  std::unordered_map<pw_buffer*, std::shared_ptr<uint8_t>> read_mappings_;
  bool stream_is_streaming_ = false;  // PipeWire loop only.
  std::chrono::steady_clock::time_point next_delivery_{};
  bool pipewire_initialized_ = false;
  bool pipewire_thread_loop_started_ = false;
  bool pointer_granted_ = false;
  bool touch_granted_ = false;
  bool shared_session_registered_ = false;
  bool cursor_metadata_enabled_ = false;
  bool cursor_metadata_seen_ = false;
  uint32_t cursor_metadata_missing_buffers_ = 0;
  uint32_t cursor_id_ = 0;
  uint32_t spa_video_format_ = 0;
  int frame_width_ = 0;
  int frame_height_ = 0;
  int frame_stride_ = 0;
  int logical_width_ = 0;
  int logical_height_ = 0;
  std::unique_ptr<LinuxCursorThemeMatcher> cursor_theme_matcher_;

  std::vector<uint8_t> nv12_;
};

}  // namespace crossdesk

#endif
