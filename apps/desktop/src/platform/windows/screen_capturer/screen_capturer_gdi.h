/*
 * @Author: DI JUNKUN
 * @Date: 2026-02-27
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SCREEN_CAPTURER_GDI_H_
#define _SCREEN_CAPTURER_GDI_H_

#include <Windows.h>

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "rd_log.h"
#include "screen_capturer.h"

namespace crossdesk {

class ScreenCapturerGdi : public ScreenCapturer {
 public:
  explicit ScreenCapturerGdi(const std::atomic<int>* live_frame_rate = nullptr);
  ~ScreenCapturerGdi();

 public:
  int Init(const int fps, cb_desktop_data cb) override;
  int Destroy() override;
  int Start(bool show_cursor) override;
  int Stop() override;
  void SetCursorCapture(bool enabled) {
    show_cursor_.store(enabled, std::memory_order_relaxed);
  }

  int Pause(int monitor_index) override;
  int Resume(int monitor_index) override;

  int SwitchTo(int monitor_index) override;
  int ResetToInitialMonitor() override;

  std::vector<DisplayInfo> GetDisplayInfoList() override {
    std::lock_guard lock(displays_mutex_);
    return display_info_list_;
  }
  int GetCurrentMonitorIndex() const override {
    return monitor_index_.load(std::memory_order_relaxed);
  }

 private:
  static BOOL CALLBACK EnumMonitorProc(HMONITOR hMonitor, HDC, LPRECT,
                                       LPARAM data);
  static std::vector<DisplayInfo> EnumerateDisplays();
  bool RefreshDisplayBounds(std::vector<DisplayInfo>& slots);
  void CaptureLoop();

 private:
  std::mutex displays_mutex_;
  std::vector<DisplayInfo> display_info_list_;
  std::atomic<bool> running_{false};
  std::atomic<bool> paused_{false};
  std::atomic<int> monitor_index_{0};
  int initial_monitor_index_ = 0;
  std::atomic<bool> show_cursor_{true};
  std::thread thread_;
  int fps_ = 60;
  const std::atomic<int>* const live_frame_rate_;
  cb_desktop_data callback_ = nullptr;

  unsigned char* nv12_frame_ = nullptr;
  int nv12_width_ = 0;
  int nv12_height_ = 0;
};
}  // namespace crossdesk

#endif
