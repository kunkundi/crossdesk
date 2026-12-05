/*
 * @Author: DI JUNKUN
 * @Date: 2026-03-22
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SCREEN_CAPTURER_LINUX_H_
#define _SCREEN_CAPTURER_LINUX_H_

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "screen_capturer.h"

namespace crossdesk {

class ScreenCapturerLinux : public ScreenCapturer {
 public:
  ScreenCapturerLinux();
  ~ScreenCapturerLinux();

 public:
  int Init(const int fps, cb_desktop_data cb) override;
  void SetCaptureFrameRate(int fps) override;
  void SetPrivacyController(PrivacyController* privacy) override { privacy_ = privacy; }
  int Destroy() override;
  int Start(bool show_cursor) override;
  int Stop() override;

  int Pause(int monitor_index) override;
  int Resume(int monitor_index) override;

  // A viewer subscription idles X11 readback while the session stays live.
  int GetCurrentMonitorIndex() const override { return current_monitor_index_.load(); }
  bool UsesWaylandPortal() const { return backend_ == BackendType::kWayland; }
  bool IsWaylandPortalRunning() const;
  bool RefreshIdleDisplays(const std::function<bool(size_t)>& accept) override;
  void SetX11VideoWanted(bool wanted);
  int SwitchTo(int monitor_index) override;
  int ResetToInitialMonitor() override;

  std::vector<DisplayInfo> GetDisplayInfoList() override;

 private:
  enum class BackendType { kNone, kX11, kDrm, kWayland };

 private:
  std::unique_ptr<ScreenCapturer> CreateX11Backend();
  int InitX11();
  int InitDrm();
  int InitWayland();
  int RefreshCurrentBackend();
  bool TryFallbackToDrm(bool show_cursor);
  bool TryFallbackToX11(bool show_cursor);
  bool TryFallbackToWayland(bool show_cursor);
  bool StartFallback(std::unique_ptr<ScreenCapturer> candidate, BackendType type,
                     const char* name, bool show_cursor);
  void UpdateAliasesFromBackend(ScreenCapturer* backend, bool fallback = false);
  int BackendIndex(int slot) const;
  void SelectBackendMonitor(ScreenCapturer* backend, int requested);
  std::string MapStreamId(const char* reported_stream_id) const;

 private:
  std::unique_ptr<ScreenCapturer> impl_;
  PrivacyController* privacy_ = nullptr;
  std::mutex privacy_mutex_;
  bool capture_announced_ = false;
  bool capture_paused_ = false;
  BackendType backend_ = BackendType::kNone;
  int fps_ = 60;
  cb_desktop_data callback_;
  cb_desktop_data callback_orig_;
  std::vector<DisplayInfo> canonical_displays_;
  mutable std::mutex alias_mutex_;
  std::unordered_map<std::string, std::string> stream_id_alias_;
  std::atomic<int> current_monitor_index_{0};
  std::vector<int> backend_indices_;
  std::chrono::steady_clock::time_point next_idle_display_probe_{};
  mutable std::atomic<bool> invalid_stream_id_logged_{false};
};

}  // namespace crossdesk

#endif
