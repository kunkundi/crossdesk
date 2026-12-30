/*
 * @Author: DI JUNKUN
 * @Date: 2026-02-27
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SCREEN_CAPTURER_DXGI_H_
#define _SCREEN_CAPTURER_DXGI_H_

#include <Windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "rd_log.h"
#include "screen_capture_method.h"
#include "screen_capturer.h"
#include "stable_display_slots.h"

namespace crossdesk {

class CursorFrameCompositor;
class DxgiNv12Frames;
class HdrToneMapper;
class WmfCaptureDemand;

class ScreenCapturerDxgi : public ScreenCapturer {
 public:
  explicit ScreenCapturerDxgi(const std::atomic<int>* live_frame_rate = nullptr);
  ~ScreenCapturerDxgi();

 public:
  int Init(const int fps, cb_desktop_data cb) override;
  int Destroy() override;
  int Start(bool show_cursor) override;
  int Stop() override;
  void SetPointerRefresh(bool enabled) { refresh_pointer_.store(enabled); }
  void SetCursorCapture(bool enabled) {
    show_cursor_.store(enabled, std::memory_order_relaxed);
  }
  void SetConstantFrameRate(bool enabled) override {
    constant_frame_rate_.store(enabled, std::memory_order_relaxed);
  }

  int Pause(int monitor_index) override;
  int Resume(int monitor_index) override;

  int SwitchTo(int monitor_index) override;
  int ResetToInitialMonitor() override;

  ScreenCaptureMethod RequestedFallback() const {
    return switch_timed_out_ ? ScreenCaptureMethod::Wgc : requested_fallback_.load();
  }

  bool RequestedCursorFallback() const { return cursor_fallback_.load(); }

  // Rebuild the selected output on the capture thread, never on the caller.
  void RequestTopologyRefresh() { topology_refresh_requested_.store(true); }

  // Called after Init and before Start for an unpinned, single-stream session.
  void FollowSingleOutput() { follow_single_output_ = display_info_list_.size() == 1; }

  std::vector<DisplayInfo> GetDisplayInfoList() override {
    std::lock_guard<std::mutex> lock(switch_mutex_);
    return display_info_list_;
  }
  int GetCurrentMonitorIndex() const override {
    return monitor_index_.load(std::memory_order_relaxed);
  }

 private:
  struct FrameCursor;
  bool EnumerateDisplays();
  bool CreateDuplicationForMonitor(int monitor_index);
  void ApplyMonitorSwitch();
  void CaptureLoop();
  bool QueueReadback(ID3D11Texture2D* texture, bool cursor_embedded,
                     bool cursor_refresh = false);
  HRESULT ConvertFrame(ID3D11Texture2D* staging, int frame_monitor,
                       const FrameCursor& cursor, bool* cursor_embedded,
                       CursorFrameCompositor& compositor);
  void ReleaseDuplication();
  HRESULT ReleaseAcquiredFrame();

 private:
  std::vector<DisplayInfo> display_info_list_;
  std::vector<Microsoft::WRL::ComPtr<IDXGIOutput>> outputs_;
  StableDisplaySlots display_slots_;
  bool follow_single_output_ = false;
  std::atomic<bool> topology_refresh_requested_{false};

  Microsoft::WRL::ComPtr<ID3D11Device> d3d_device_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> d3d_context_;
  Microsoft::WRL::ComPtr<IDXGIOutputDuplication> duplication_;
  bool frame_acquired_ = false;  // Owned by the capture thread while running.
  struct ReadbackSlot {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    bool cursor_embedded = false;
    bool cursor_refresh = false;
  };
  std::array<ReadbackSlot, 2> readback_;
  // Oldest queued slot, or the next write slot when the queue is empty.
  unsigned read_slot_ = 0;
  unsigned pending_readbacks_ = 0;
  std::set<int> cpu_readback_monitors_;
  std::unique_ptr<DxgiNv12Frames> gpu_frames_;
  std::unique_ptr<HdrToneMapper> hdr_tone_mapper_;
  float hdr_white_scale_ = 0;
  std::atomic<bool> cursor_fallback_{false};
  std::atomic<ScreenCaptureMethod> requested_fallback_{ScreenCaptureMethod::Auto};
  Microsoft::WRL::ComPtr<WmfCaptureDemand> wmf_demand_;
  DXGI_MODE_ROTATION rotation_ = DXGI_MODE_ROTATION_IDENTITY;
  std::atomic<int> display_refresh_hz_{0};
  uint64_t duplication_generation_ = 0;
  bool software_cursor_output_ = false;
  std::optional<bool> separate_pointer_visible_;  // Per duplication.
  int last_logged_cursor_embedding_ = -1;

  std::atomic<bool> running_{false};
  std::atomic<bool> paused_{false};
  std::atomic<int> monitor_index_{0};
  std::atomic<bool> show_cursor_{true};
  std::atomic<bool> refresh_pointer_{false};
  std::atomic<bool> constant_frame_rate_{false};
  std::thread thread_;
  int fps_ = 60;
  const std::atomic<int>* const live_frame_rate_;
  cb_desktop_data callback_ = nullptr;
  // Never hold this mutex during a driver call. Only the capture thread
  // changes a live duplication, between frames.
  std::mutex switch_mutex_;
  std::condition_variable switch_finished_;
  int pending_monitor_ = -1;
  int switch_result_ = 0;
  std::atomic<bool> switch_timed_out_{false};
  std::atomic<bool> discard_pending_{false};

  unsigned char* nv12_frame_ = nullptr;
  int nv12_width_ = 0;
  int nv12_height_ = 0;
  std::vector<uint8_t> rotated_frame_;
};
}  // namespace crossdesk

#endif
