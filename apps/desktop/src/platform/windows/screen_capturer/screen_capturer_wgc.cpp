#include "screen_capturer_wgc.h"

#include <Windows.h>
#include <d3d11_4.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.Capture.h>

#include <algorithm>
#include <iostream>
#include <utility>

#include <display_stream_id.h>
#include "capture_frame_pacer.h"
#include "cursor_draw.h"
#include "../winrt_apartment.h"
#include "../windows_thread_dpi.h"
#include "captured_cursor_state.h"
#include "display_label.h"
#include "libyuv.h"
#include "rd_log.h"

namespace crossdesk {

namespace {
BOOL CALLBACK CollectDisplay(HMONITOR monitor, HDC, LPRECT, LPARAM context) {
  MONITORINFOEXW info{};
  info.cbSize = sizeof(info);
  // Discard a partial enumeration while Windows is changing display modes.
  auto& displays = *reinterpret_cast<std::vector<DisplayInfo>*>(context);
  if (!GetMonitorInfoW(monitor, &info)) {
    displays.clear();
    return FALSE;
  }
  const bool primary = (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
  const auto& rect = info.rcMonitor;
  displays.emplace(primary ? displays.begin() : displays.end(), monitor,
                   GetDisplayLabel(info.szDevice), primary,
                   rect.left, rect.top, rect.right, rect.bottom);
  return TRUE;
}

std::vector<DisplayInfo> EnumerateDisplays() {
  ScopedWindowsPhysicalCoordinates coordinates;
  std::vector<DisplayInfo> displays;
  if (!EnumDisplayMonitors(nullptr, nullptr, CollectDisplay,
                           reinterpret_cast<LPARAM>(&displays)))
    displays.clear();
  return displays;
}
}  // namespace

ScreenCapturerWgc::ScreenCapturerWgc(CrossDeskWgcReadFrameRate read_rate, const void* context)
    : read_rate_(read_rate), rate_context_(context) {}

int ScreenCapturerWgc::SetCursorCapture(bool enabled) {
  int result = 0;
  for (auto& session : sessions_) {
    if (!session.inited_ || !session.running_) continue;
    const int ret = session.session_->Start(enabled);
    if (ret != 0) result = ret;
  }
  return result;
}

ScreenCapturerWgc::~ScreenCapturerWgc() {
  CleanUp();

  if (nv12_frame_) {
    delete[] nv12_frame_;
    nv12_frame_ = nullptr;
    nv12_width_ = 0;
    nv12_height_ = 0;
  }

  if (nv12_frame_scaled_) {
    delete[] nv12_frame_scaled_;
    nv12_frame_scaled_ = nullptr;
  }
}

bool ScreenCapturerWgc::IsWgcSupported() {
  try {
    /* no contract for IGraphicsCaptureItemInterop, verify 10.0.18362.0 */
    return winrt::Windows::Foundation::Metadata::ApiInformation::
        IsApiContractPresent(L"Windows.Foundation.UniversalApiContract", 8);
  } catch (const winrt::hresult_error&) {
    return false;
  } catch (...) {
    return false;
  }
}

int ScreenCapturerWgc::Init(const int fps, cb_desktop_data cb) {
  if (inited_ == true) return 0;

  // nv12_frame_ = new unsigned char[rect.right * rect.bottom * 3 / 2];
  // nv12_frame_scaled_ = new unsigned char[1280 * 720 * 3 / 2];

  fps_ = fps;

  on_data_ = cb;

  if (!IsWgcSupported()) {
    LOG_ERROR("WGC not supported");
    return 2;
  }

  return RebuildSessions(monitor_index_);
}

int ScreenCapturerWgc::RebuildSessions(int preferred_monitor_index) {
  CleanUp();

  if (!IsWgcSupported()) {
    LOG_ERROR("WGC not supported");
    return 2;
  }

  auto displays = EnumerateDisplays();
  if (displays.empty()) {
    LOG_ERROR("No display found");
    return -1;
  }

  if (preferred_monitor_index < 0 ||
      preferred_monitor_index >= static_cast<int>(displays.size())) {
    preferred_monitor_index = 0;
  }
  monitor_index_ = preferred_monitor_index;

  int error = 0;
  for (int i = 0; i < static_cast<int>(displays.size()); i++) {
    const auto& display = displays[i];
    LOG_INFO(
        "index: {}, display name: {}, is primary: {}, bounds: ({}, {}) - "
        "({}, {})",
        i, display.name, (display.is_primary ? "yes" : "no"), display.left,
        display.top, display.right, display.bottom);

    sessions_.push_back(
        {std::make_unique<WgcSessionImpl>(i, frame_event_), false, false, false});
    sessions_.back().session_->RegisterObserver(this);
    error = sessions_.back().session_->Initialize((HMONITOR)display.handle);
    if (error != 0) {
      LOG_ERROR("WGC: initialize session {} failed, ret={}", i, error);
      CleanUp();
      return error;
    }
    sessions_[i].inited_ = true;
  }

  LOG_INFO("Default on monitor {}:{}", monitor_index_,
           displays[monitor_index_].name);

  if (initial_monitor_index_ < 0 ||
      initial_monitor_index_ >= static_cast<int>(displays.size())) {
    initial_monitor_index_ = monitor_index_;
  }
  {
    std::lock_guard lock(displays_mutex_);
    display_info_list_ = std::move(displays);
  }
  inited_ = true;
  return 0;
}

void ScreenCapturerWgc::RefreshDisplayBounds(bool resized) {
  // A frame-pool resize does not rebuild the capture sessions. Also check for
  // changes to the origin or another monitor while the active image is static.
  const auto now = std::chrono::steady_clock::now();
  if (!resized && now < next_display_check_) return;
  next_display_check_ = now + std::chrono::milliseconds(500);
  const auto current = EnumerateDisplays();
  if (current.empty()) return;

  bool changed = false;
  {
    std::lock_guard lock(displays_mutex_);
    // Each WGC session keeps its original DisplayN even if Windows reorders
    // monitors or replaces their handles during a mode change.
    for (auto& slot : display_info_list_) {
      const auto found = std::find_if(current.begin(), current.end(),
          [&](const DisplayInfo& display) { return display.name == slot.name; });
      const DisplayInfo next = found != current.end() ? *found
          : DisplayInfo(nullptr, slot.name, false, 0, 0, 0, 0);
      if (slot == next) continue;
      slot = next;
      changed = true;
    }
    if (changed && cached_monitor_ >= 0) {
      // A repeat may detect the resize before the new frame pool delivers.
      const auto& display = display_info_list_[cached_monitor_];
      if ((display.width & ~1) != nv12_width_ ||
          (display.height & ~1) != nv12_height_) {
        cached_monitor_ = -1;
      }
    }
  }
  // The wrapper reads GetDisplayInfoList synchronously in this callback.
  if (changed) on_data_(nullptr, kDisplayTopologyChanged, 0, 0, "", nullptr);
}

int ScreenCapturerWgc::Destroy() {
  CleanUp();
  return 0;
}

int ScreenCapturerWgc::Start(bool show_cursor) {
  if (running_ == true) {
    LOG_ERROR("Screen capturer already running");
    return 0;
  }

  if (inited_ == false) {
    const int ret = RebuildSessions(monitor_index_);
    if (ret != 0) {
      LOG_ERROR("Screen capturer not inited");
      return ret;
    }
  }

  int ret = StartSessions(show_cursor);
  if (ret == 0) {
    return 0;
  }

  LOG_WARN("WGC: start failed, rebuilding sessions");
  ret = RebuildSessions(monitor_index_);
  if (ret != 0) {
    return ret;
  }
  return StartSessions(show_cursor);
}

int ScreenCapturerWgc::StartSessions(bool show_cursor) {
  if (!*frame_event_) return -1;
  bool any_started = false;
  bool active_started = false;
  int last_error = 0;
  int active_monitor = monitor_index_;
  if (active_monitor < 0 ||
      active_monitor >= static_cast<int>(sessions_.size())) {
    active_monitor = 0;
    monitor_index_ = 0;
  }
  for (int i = 0; i < static_cast<int>(sessions_.size()); i++) {
    if (sessions_[i].inited_ == false) {
      LOG_ERROR("Session {} not inited", i);
      continue;
    }

    if (sessions_[i].running_) {
      LOG_ERROR("Session {} is already running", i);
    } else {
      int ret = sessions_[i].session_->Start(show_cursor);
      if (ret != 0) {
        LOG_ERROR("Session {} start failed, ret={}", i, ret);
        last_error = ret;
        continue;
      }

      if (i != active_monitor) {
        sessions_[i].session_->Pause();
        sessions_[i].paused_ = true;
      } else {
        sessions_[i].session_->Resume();
        sessions_[i].paused_ = false;
      }
      sessions_[i].running_ = true;
      any_started = true;
      if (i == active_monitor) {
        active_started = true;
      }
    }
  }

  running_ = active_started;
  if (!active_started) {
    LOG_ERROR("WGC: active session did not start successfully");
    Stop();
    return last_error != 0 ? last_error : -1;
  }
  if (!any_started) {
    LOG_ERROR("WGC: no session started successfully");
    return last_error != 0 ? last_error : -1;
  }
  sampling_thread_ = std::thread([this] {
    ScopedWinRtApartment apartment;
    if (!apartment.ready()) {
      OnFrame({}, 0);
      return;
    }
    CaptureFramePacer pacer;
    std::chrono::steady_clock::time_point next_repeat{};
    const DWORD max_idle_wait_ms = static_cast<DWORD>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            ScreenCapturer::kIdleRefreshInterval)
            .count());
    CURSORINFO previous{sizeof(CURSORINFO)};
    while (running_) {
      if (!refresh_pointer_.load()) {
        if (next_repeat == std::chrono::steady_clock::time_point{}) {
          WaitForSingleObject(frame_event_->get(), INFINITE);
        } else {
          const auto now = std::chrono::steady_clock::now();
          if (now < next_repeat) {
            const auto remaining = next_repeat - now;
            const auto wait_ms = static_cast<DWORD>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    remaining + std::chrono::microseconds(999))
                    .count());
            WaitForSingleObject(
                frame_event_->get(),
                (std::clamp)(wait_ms, DWORD{1}, max_idle_wait_ms));
          }
        }
      }
      if (!running_) break;
      const auto started = CaptureFramePacer::Clock::now();
      const int fps = (std::clamp)(read_rate_ ? read_rate_(rate_context_) : fps_, 1, 1000);
      bool pointer_changed = false;
      if (refresh_pointer_.load()) {
        CURSORINFO cursor{sizeof(CURSORINFO)};
        if (GetCursorInfo(&cursor)) {
          pointer_changed = CursorImageChanged(previous, cursor);
          previous = cursor;
        }
      } else {
        previous = {sizeof(CURSORINFO)};
      }
      next_repeat = {};
      for (const auto& session : sessions_) {
        const auto deadline = session.session_->Sample(fps, pointer_changed);
        if (deadline != std::chrono::steady_clock::time_point{} &&
            (next_repeat == std::chrono::steady_clock::time_point{} ||
             deadline < next_repeat)) {
          next_repeat = deadline;
        }
      }
      pacer.Wait(started, fps);
    }
  });
  return 0;
}

int ScreenCapturerWgc::Pause(int monitor_index) {
  if (monitor_index >= sessions_.size() || monitor_index < 0) {
    LOG_ERROR("Invalid session index: {}", monitor_index);
    return -1;
  }

  if (!sessions_[monitor_index].paused_) {
    sessions_[monitor_index].session_->Pause();
    sessions_[monitor_index].paused_ = true;
    LOG_INFO("Pausing session {}", monitor_index);
  }
  return 0;
}

int ScreenCapturerWgc::Resume(int monitor_index) {
  if (monitor_index >= sessions_.size() || monitor_index < 0) {
    LOG_ERROR("Invalid session index: {}", monitor_index);
    return -1;
  }

  if (sessions_[monitor_index].paused_) {
    sessions_[monitor_index].session_->Resume();
    sessions_[monitor_index].paused_ = false;
    LOG_INFO("Resuming session {}", monitor_index);
  }
  return 0;
}

int ScreenCapturerWgc::Stop() {
  running_ = false;
  if (sampling_thread_.joinable()) {
    FrameAvailable();
    sampling_thread_.join();
  }

  for (auto& session : sessions_) {
    session.session_->Stop();
    session.running_ = false;
  }

  return 0;
}

int ScreenCapturerWgc::SwitchTo(int monitor_index) {
  const auto displays = GetDisplayInfoList();
  if (monitor_index < 0 || monitor_index >= static_cast<int>(displays.size())) {
    LOG_ERROR("Invalid monitor index: {}", monitor_index);
    return -1;
  }
  if (monitor_index_ == monitor_index) {
    LOG_INFO("Already on monitor {}:{}", monitor_index_ + 1,
             displays[monitor_index_].name);
    return 0;
  }

  if (!sessions_[monitor_index].inited_) {
    LOG_ERROR("Monitor {} not inited", monitor_index);
    return -1;
  }

  Pause(monitor_index_);

  monitor_index_ = monitor_index;
  LOG_INFO("Switching to monitor {}:{}", monitor_index_,
           displays[monitor_index_].name);

  Resume(monitor_index);

  return 0;
}

int ScreenCapturerWgc::ResetToInitialMonitor() {
  const auto displays = GetDisplayInfoList();
  if (initial_monitor_index_ < 0 ||
      initial_monitor_index_ >= static_cast<int>(displays.size())) {
    return -1;
  }
  if (monitor_index_ == initial_monitor_index_) {
    return 0;
  }
  if (running_) {
    Pause(monitor_index_);
  }
  monitor_index_ = initial_monitor_index_;
  LOG_INFO("Reset to initial monitor {}:{}", monitor_index_,
           displays[monitor_index_].name);
  if (running_) {
    Resume(monitor_index_);
  }
  return 0;
}
void ScreenCapturerWgc::OnFrame(const WgcSession::wgc_session_frame& frame,
                                int id) {
  if (!frame.data && frame.width == 0 && frame.height == 0) {
    if (on_data_) on_data_(nullptr, ScreenCapturer::kBackendReset, 0, 0, "", nullptr);
    return;
  }
  if (!running_ || !on_data_) {
    return;
  }

  std::lock_guard<std::mutex> lock(frame_mutex_);
  cached_monitor_ = -1;

  if (on_data_) {
    if (id < 0 || id >= static_cast<int>(sessions_.size())) {
      LOG_ERROR("WGC OnFrame invalid display index: {}", id);
      return;
    }

    if (!frame.data || frame.row_pitch == 0) {
      LOG_ERROR("WGC OnFrame received invalid frame: data={}, row_pitch={}",
                (void*)frame.data, frame.row_pitch);
      return;
    }

    // calculate the maximum width that can be contained in one row according to
    // row_pitch (BGRA: 4 bytes per pixel), and take the minimum with logical
    // width to avoid out-of-bounds access.
    unsigned int max_width_by_pitch = frame.row_pitch / 4u;
    int logical_width = static_cast<int>(
        frame.width < max_width_by_pitch ? frame.width : max_width_by_pitch);

    // libyuv::ARGBToNV12 requires even width/height
    int even_width = logical_width & ~1;
    int even_height = static_cast<int>(frame.height) & ~1;

    if (even_width <= 0 || even_height <= 0) {
      LOG_ERROR(
          "WGC OnFrame invalid frame size after adjust: width={} "
          "(frame.width={}, max_by_pitch={}), height={}",
          logical_width, frame.width, max_width_by_pitch, frame.height);
      return;
    }

    const bool resized = nv12_width_ != even_width || nv12_height_ != even_height;
    RefreshDisplayBounds(resized);
    int nv12_size = even_width * even_height * 3 / 2;

    if (!nv12_frame_ || resized) {
      auto* buffer = new unsigned char[nv12_size];
      delete[] nv12_frame_;
      nv12_frame_ = buffer;
      nv12_width_ = even_width;
      nv12_height_ = even_height;
    }

    if (libyuv::ARGBToNV12(frame.data, static_cast<int>(frame.row_pitch),
                           nv12_frame_, even_width,
                           nv12_frame_ + even_width * even_height, even_width,
                           even_width, even_height) != 0) return;

    const std::string stream_id = MakeDisplayStreamId(id);
    cached_monitor_ = id;
    cached_cursor_embedded_ = frame.cursor_captured;
    CapturedFrameScope frame_scope({frame.cursor_captured});
    on_data_(nv12_frame_, nv12_size, even_width, even_height,
             stream_id.c_str(), nullptr);
  }
}

void ScreenCapturerWgc::RepeatFrame(int id) {
  std::lock_guard lock(frame_mutex_);
  if (!running_ || !on_data_) return;
  RefreshDisplayBounds(false);
  if (cached_monitor_ < 0 || cached_monitor_ != id) return;
  const auto stream_id = MakeDisplayStreamId(id);
  CapturedFrameScope frame_scope({cached_cursor_embedded_, true});
  on_data_(nv12_frame_, nv12_width_ * nv12_height_ * 3 / 2, nv12_width_, nv12_height_,
           stream_id.c_str(), nullptr);
}

void ScreenCapturerWgc::CleanUp() {
  Stop();
  sessions_.clear();
  cached_monitor_ = -1;
  {
    std::lock_guard lock(displays_mutex_);
    display_info_list_.clear();
  }
  inited_ = false;
}
}  // namespace crossdesk
