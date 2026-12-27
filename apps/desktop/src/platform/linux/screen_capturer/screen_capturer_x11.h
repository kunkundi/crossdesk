/*
 * @Author: DI JUNKUN
 * @Date: 2025-05-07
 * Copyright (c) 2025 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SCREEN_CAPTURER_X11_H_
#define _SCREEN_CAPTURER_X11_H_

// forward declarations for X11 types
struct _XDisplay;
typedef struct _XDisplay Display;
typedef unsigned long Window;
struct _XImage;
typedef struct _XImage XImage;

#include <atomic>
#include <cctype>
#include <chrono>
#include <cstring>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "screen_capturer.h"

namespace crossdesk {

class ScreenCapturerX11 : public ScreenCapturer {
 public:
  // The login service negotiates its streams once, before the desktop
  // enables all connected outputs. Other callers track active outputs only.
  explicit ScreenCapturerX11(size_t reserve_outputs_up_to = 0);
  ~ScreenCapturerX11();

 public:
  int Init(const int fps, cb_desktop_data cb) override;
  void SetCaptureFrameRate(int fps) override;
  int Destroy() override;
  int Start(bool show_cursor) override;
  int Stop() override;

  int Pause(int monitor_index) override;
  int Resume(int monitor_index) override;

  int SwitchTo(int monitor_index) override;
  int ResetToInitialMonitor() override;

  std::vector<DisplayInfo> GetDisplayInfoList() override;

  using AcceptLayout = std::function<bool(const std::vector<DisplayInfo>&)>;
  bool RefreshDisplays(const AcceptLayout& accept = {}, bool probe_outputs = false);
  // Detached windows must only capture their own RandR output.
  void RequireOutput() { require_output_ = true; }
  // A verified single-output EVDI lease redirects only the original slot.
  static void FollowOutput(uint32_t id) { follow_output_ = id; }
  static uint32_t FollowOutput() { return follow_output_.load(); }
  // A same-sized frame already in flight when FollowOutput changes must
  // not confirm a switch. Valid only inside this thread's frame callback.
  static uint32_t CurrentFrameOutput() { return frame_output_; }
  static uint64_t DisplayGeneration() { return display_generation_.load(); }
  void SetVideoWanted(bool wanted);

 private:
  void CaptureLoop();
  void Wake();
  void OnFrame();
  XImage* ReadImage(int& x11_error);
  void DrawCursor(XImage* image, int x, int y);
  bool ProbeCapture();
  bool ConsumeDisplayEvents();
  bool HandleDisplayEvents();
  void CaptureFailed(const char* reason, int x11_error = 0);

 private:
  Display* display_ = nullptr;
  Window root_ = 0;
  int randr_event_base_ = -1;
  int left_ = 0;
  int top_ = 0;
  int width_ = 0;
  int height_ = 0;
  const int wake_fd_;
  std::thread thread_;
  std::atomic<bool> running_{false};
  std::atomic<bool> paused_{false};
  std::atomic<bool> video_wanted_{true};
  std::atomic<int> monitor_index_{0};
  int initial_monitor_index_ = 0;
  const size_t reserve_outputs_up_to_;
  bool require_output_ = false;
  std::atomic<bool> show_cursor_{true};
  std::atomic<int> fps_{60};
  cb_desktop_data callback_;
  std::vector<DisplayInfo> display_info_list_;
  std::mutex display_info_mutex_;
  int capture_error_count_ = 0;
  bool displays_need_refresh_ = false;
  bool root_fallback_ = false;
  inline static std::atomic<uint32_t> follow_output_{0};
  inline static thread_local uint32_t frame_output_ = 0;
  uint32_t redirected_output_ = 0;
  uint32_t observed_follow_output_ = 0;
  std::chrono::steady_clock::time_point next_display_refresh_{};
  std::chrono::steady_clock::time_point next_recovery_probe_{};
  std::chrono::steady_clock::time_point next_capture_error_log_{};
  bool use_abgr_to_nv12_ = false;
  inline static std::atomic<uint64_t> display_generation_{0};
  struct SharedImage;
  std::unique_ptr<SharedImage> shared_image_;
  bool shm_available_ = false;

  std::vector<uint8_t> nv12_;
};
}  // namespace crossdesk
#endif
