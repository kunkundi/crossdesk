#include "screen_capturer_gdi.h"

#include <d3d10_1.h>
#include <dxgi1_2.h>

#include <algorithm>
#include <chrono>
#include <memory>
#include <string>
#include <vector>

#include <display_stream_id.h>
#include "capture_frame_pacer.h"
#include "capture_dib.h"
#include "captured_cursor_state.h"
#include "cursor_draw.h"
#include "display_label.h"
#ifndef CROSSDESK_WIN7
#include "dxgi_nv12_frames.h"
#endif
#include "libyuv.h"
#include "rd_log.h"
#include "windows_thread_dpi.h"
#include "../privacy/privacy_display_off.h"

namespace crossdesk {
namespace {
#ifndef CROSSDESK_WIN7
using Microsoft::WRL::ComPtr;
#endif

bool CopyDesktop(HDC target, HDC screen, const DisplayInfo& display, int width,
                 int height, bool show_cursor, bool& cursor_embedded) {
  // CAPTUREBLT briefly hides the host's hardware cursor on each desktop copy.
  if (!BitBlt(target, 0, 0, width, height, screen, display.left, display.top,
              SRCCOPY))
    return false;
  CURSORINFO cursor{sizeof(CURSORINFO)};
  cursor_embedded = show_cursor && GetCursorInfo(&cursor) &&
                    DrawCursorInCapture(target, cursor, display.left, display.top,
                                        width, height);
  return GdiFlush() != FALSE;
}

#ifndef CROSSDESK_WIN7
class GdiGpuSurface {
 public:
  static std::unique_ptr<GdiGpuSurface> Create(int width, int height) {
    // The privacy fallback must not reintroduce shared D3D11 textures via
    // the GDI destination. Use the DIB and CPU NV12 conversion instead.
    if (GetWindowsPrivacyOutputState() != PrivacyOutputState::inactive)
      return nullptr;

    // GDI reads from the virtual desktop DC. D3D is only the destination, so
    // this also works when the selected monitor has no duplicable DXGI output.
    ComPtr<ID3D11Device> device;
    constexpr UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT |
                           D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                 flags, nullptr, 0, D3D11_SDK_VERSION, &device,
                                 nullptr, nullptr)))
      return nullptr;
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC adapter_desc{};
    if (FAILED(device.As(&dxgi)) || FAILED(dxgi->GetAdapter(&adapter)) ||
        FAILED(adapter->GetDesc(&adapter_desc)))
      return nullptr;

    // GetDC holds the capture device during the desktop blit. Give the
    // asynchronous encoder a separate device on the same adapter so it can
    // consume the previous shared NV12 slot while GDI fills the next frame.
    ComPtr<ID3D11Device> consumer;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D10Multithread> multithread;
    if (FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                 flags, nullptr, 0, D3D11_SDK_VERSION, &consumer,
                                 nullptr, &context)) ||
        FAILED(context.As(&multithread)))
      return nullptr;
    multithread->SetMultithreadProtected(TRUE);
    auto gpu = std::make_unique<GdiGpuSurface>();
    gpu->frames_ = DxgiNv12Frames::CreateForCapture(
        device.Get(), adapter_desc.VendorId, gpu->demand_, consumer.Get());
    if (!gpu->frames_) return nullptr;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    desc.MiscFlags = D3D11_RESOURCE_MISC_GDI_COMPATIBLE;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &gpu->texture_)) ||
        FAILED(gpu->texture_.As(&gpu->surface_)))
      return nullptr;
    LOG_INFO("GDI: prepared {}x{} GPU capture surface on '{}'", width, height,
             WideToUtf8(adapter_desc.Description));
    return gpu;
  }

  ComPtr<DxgiNv12Frame> Capture(HDC screen, const DisplayInfo& display,
                                int width, int height, bool show_cursor,
                                bool& cursor_embedded) {
    if (!surface_ || !frames_->HasAvailableOutput() ||
        (demand_ && !demand_->TryNative()))
      return {};
    HDC dc = nullptr;
    HRESULT hr = surface_->GetDC(TRUE, &dc);
    bool copied = false;
    if (SUCCEEDED(hr)) {
      copied = CopyDesktop(dc, screen, display, width, height, show_cursor,
                           cursor_embedded);
      hr = surface_->ReleaseDC(nullptr);
    }
    if (FAILED(hr) || !copied) {
      LOG_WARN("GDI: GPU surface capture failed on '{}', using CPU NV12", display.name);
      surface_.Reset();
      return {};
    }
    return frames_->Convert(texture_.Get());
  }

 private:
  ComPtr<ID3D11Texture2D> texture_;
  ComPtr<IDXGISurface1> surface_;
  ComPtr<WmfCaptureDemand> demand_;
  std::unique_ptr<DxgiNv12Frames> frames_;
};
#endif  // !CROSSDESK_WIN7
}  // namespace

ScreenCapturerGdi::ScreenCapturerGdi(const std::atomic<int>* live_frame_rate)
    : live_frame_rate_(live_frame_rate) {}
ScreenCapturerGdi::~ScreenCapturerGdi() {
  Stop();
  Destroy();
}

BOOL CALLBACK ScreenCapturerGdi::EnumMonitorProc(HMONITOR hMonitor, HDC, LPRECT,
                                                 LPARAM data) {
  auto displays = reinterpret_cast<std::vector<DisplayInfo>*>(data);
  MONITORINFOEX mi{};
  mi.cbSize = sizeof(MONITORINFOEX);
  if (GetMonitorInfo(hMonitor, &mi)) {
    std::string name = GetDisplayLabel(mi.szDevice);
    bool is_primary = (mi.dwFlags & MONITORINFOF_PRIMARY) ? true : false;
    DisplayInfo info((void*)hMonitor, name, is_primary, mi.rcMonitor.left,
                     mi.rcMonitor.top, mi.rcMonitor.right, mi.rcMonitor.bottom);
    if (is_primary)
      displays->insert(displays->begin(), info);
    else
      displays->push_back(info);
  }
  return TRUE;
}

std::vector<DisplayInfo> ScreenCapturerGdi::EnumerateDisplays() {
  std::vector<DisplayInfo> displays;
  if (!EnumDisplayMonitors(nullptr, nullptr, EnumMonitorProc,
                           reinterpret_cast<LPARAM>(&displays)))
    displays.clear();
  return displays;
}

bool ScreenCapturerGdi::RefreshDisplayBounds(std::vector<DisplayInfo>& slots) {
  const auto current = EnumerateDisplays();
  bool changed = false;
  // Keep each negotiated DisplayN on its device even if the primary changes
  // or Windows replaces HMONITOR during a mode switch.
  for (auto& slot : slots) {
    const auto found = std::find_if(current.begin(), current.end(),
        [&](const DisplayInfo& display) { return display.name == slot.name; });
    const DisplayInfo next = found != current.end() ? *found
        : DisplayInfo(nullptr, slot.name, false, 0, 0, 0, 0);
    if (next == slot) continue;
    slot = next;
    changed = true;
  }
  if (changed) {
    std::lock_guard lock(displays_mutex_);
    display_info_list_ = slots;
  }
  return changed;
}

int ScreenCapturerGdi::Init(const int fps, cb_desktop_data cb) {
  fps_ = fps;
  callback_ = cb;
  if (!callback_) {
    LOG_ERROR("GDI: callback is null");
    return -1;
  }
  ScopedWindowsPhysicalCoordinates physical_coordinates;
  std::lock_guard lock(displays_mutex_);
  display_info_list_ = EnumerateDisplays();
  if (display_info_list_.empty()) {
    LOG_ERROR("GDI: no displays found");
    return -2;
  }
  monitor_index_ = 0;
  initial_monitor_index_ = monitor_index_;
  return 0;
}

int ScreenCapturerGdi::Destroy() {
  Stop();
  if (nv12_frame_) {
    delete[] nv12_frame_;
    nv12_frame_ = nullptr;
    nv12_width_ = 0;
    nv12_height_ = 0;
  }
  return 0;
}

int ScreenCapturerGdi::Start(bool show_cursor) {
  if (running_) return 0;
  show_cursor_ = show_cursor;
  paused_ = false;
  running_ = true;
  thread_ = std::thread([this]() { CaptureLoop(); });
  return 0;
}

int ScreenCapturerGdi::Stop() {
  if (!running_) return 0;
  running_ = false;
  if (thread_.joinable()) thread_.join();
  return 0;
}

int ScreenCapturerGdi::Pause(int monitor_index) {
  paused_ = true;
  return 0;
}

int ScreenCapturerGdi::Resume(int monitor_index) {
  paused_ = false;
  return 0;
}

int ScreenCapturerGdi::SwitchTo(int monitor_index) {
  std::lock_guard lock(displays_mutex_);
  if (monitor_index < 0 || monitor_index >= (int)display_info_list_.size()) {
    LOG_ERROR("GDI: invalid monitor index {}", monitor_index);
    return -1;
  }
  monitor_index_ = monitor_index;
  LOG_INFO("GDI: switched to monitor {}:{}", monitor_index_.load(),
           display_info_list_[monitor_index_].name);
  return 0;
}

int ScreenCapturerGdi::ResetToInitialMonitor() {
  return SwitchTo(initial_monitor_index_);
}

void ScreenCapturerGdi::CaptureLoop() {
  ScopedWindowsPhysicalCoordinates physical_coordinates;
  CaptureFramePacer pacer;
  CaptureFramePacer::Clock::time_point last_sample{};
  CaptureFramePacer::Clock::time_point next_display_check{};
  auto displays = GetDisplayInfoList();
  CaptureDib surface;
#ifndef CROSSDESK_WIN7
  std::unique_ptr<GdiGpuSurface> gpu;
  int gpu_monitor = -1;
#endif
  HDC screen_dc = nullptr;
  bool dc_error_logged = false;
  bool capture_error_logged = false;
  while (running_) {
    if (paused_) {
      last_sample = {};
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
      continue;
    }
    const int fps = live_frame_rate_ ? live_frame_rate_->load(std::memory_order_relaxed) : fps_;
    if (last_sample != CaptureFramePacer::Clock::time_point{})
      pacer.Wait(last_sample, fps);
    if (!running_ || paused_) continue;
    last_sample = CaptureFramePacer::Clock::now();
    if (last_sample >= next_display_check) {
      next_display_check = last_sample + std::chrono::milliseconds(500);
      if (RefreshDisplayBounds(displays)) {
        if (screen_dc) ReleaseDC(nullptr, screen_dc);
        screen_dc = nullptr;
        surface.Reset();
#ifndef CROSSDESK_WIN7
        gpu.reset();
        gpu_monitor = -1;
#endif
        callback_(nullptr, kDisplayTopologyChanged, 0, 0, "", nullptr);
      }
    }
    if (!screen_dc) screen_dc = GetDC(nullptr);
    if (!screen_dc) {
      // The screen DC can be unavailable during a desktop switch; retry so
      // capture resumes once the desktop is reachable again.
      if (!dc_error_logged) {
        LOG_WARN("GDI: GetDC(nullptr) failed, error={}; retrying",
                 GetLastError());
        dc_error_logged = true;
      }
      continue;
    }
    dc_error_logged = false;

    int idx = monitor_index_.load();
    if (idx < 0 || idx >= static_cast<int>(displays.size())) {
      LOG_ERROR("GDI: CaptureLoop invalid monitor_index {} (list size {})",
                idx, displays.size());
      continue;
    }
    const auto& di = displays[idx];
    int width = di.width & ~1;
    int height = di.height & ~1;
    if (width <= 0 || height <= 0) {
      continue;
    }

    // BitBlt reads from the entire virtual desktop. A stale rectangle could
    // include an adjacent monitor between topology checks.
    MONITORINFO monitor{sizeof(monitor)};
    const RECT bounds{di.left, di.top, di.right, di.bottom};
    if (!GetMonitorInfoW(static_cast<HMONITOR>(di.handle), &monitor) ||
        !EqualRect(&monitor.rcMonitor, &bounds)) {
      next_display_check = {};
      continue;
    }

    const bool show_cursor = show_cursor_.load(std::memory_order_relaxed);
    bool cursor_embedded = false;
    const int nv12_size = width * height * 3 / 2;
#ifndef CROSSDESK_WIN7
    if (gpu_monitor != idx) {
      gpu = GdiGpuSurface::Create(width, height);
      gpu_monitor = idx;
    }
    ComPtr<DxgiNv12Frame> native;
    if (gpu)
      native = gpu->Capture(screen_dc, di, width, height, show_cursor,
                            cursor_embedded);
    if (!native) {
#endif
      if (!surface.EnsureSize(width, height, screen_dc)) {
        LOG_WARN("GDI: frame buffer allocation failed ({}x{}), error={}", width,
                 height, GetLastError());
        continue;
      }
      if (!CopyDesktop(surface.dc(), screen_dc, di, width, height, show_cursor,
                       cursor_embedded)) {
        if (!capture_error_logged) {
          LOG_WARN("GDI: desktop copy failed, error={}; reacquiring desktop DC", GetLastError());
          capture_error_logged = true;
        }
        surface.Reset();
        ReleaseDC(nullptr, screen_dc);
        screen_dc = nullptr;
        continue;
      }
      if (!nv12_frame_ || nv12_width_ != width || nv12_height_ != height) {
        delete[] nv12_frame_;
        nv12_frame_ = new unsigned char[nv12_size];
        nv12_width_ = width;
        nv12_height_ = height;
      }
      libyuv::ARGBToNV12(surface.bits(), width * 4, nv12_frame_, width,
                         nv12_frame_ + width * height, width, width, height);
#ifndef CROSSDESK_WIN7
    }
#endif
    capture_error_logged = false;
    if (callback_) {
      CapturedFrameScope frame_scope({cursor_embedded, false, "GDI"});
      const std::string stream_id = MakeDisplayStreamId(idx);
#ifdef CROSSDESK_WIN7
      callback_(nv12_frame_, nv12_size, width, height, stream_id.c_str(),
                nullptr);
#else
      callback_(native ? nullptr : nv12_frame_, nv12_size, width, height,
                stream_id.c_str(), native ? native->Descriptor() : nullptr);
#endif
    }
  }
  if (screen_dc) ReleaseDC(nullptr, screen_dc);
}

}  // namespace crossdesk
