#include "wgc_session_impl.h"

#include <Windows.Graphics.Capture.Interop.h>
#include <winrt/Windows.Security.Authorization.AppCapabilityAccess.h>

#include <string>
#include <utility>

#include "hdr_capture.h"
#include "rd_log.h"
#include "screen_capturer.h"

namespace crossdesk {

namespace {
void ApplyCaptureBorderPreference(
    const winrt::Windows::Graphics::Capture::GraphicsCaptureSession& session) {
#ifdef ____x_ABI_CWindows_CGraphics_CCapture_CIGraphicsCaptureSession3_INTERFACE_DEFINED__
  using namespace winrt::Windows::Security::Authorization::AppCapabilityAccess;
  try {
    auto border = session.try_as<winrt::Windows::Graphics::Capture::IGraphicsCaptureSession3>();
    if (!border) return;
    // Capture also starts unattended. Only use consent already granted in Windows.
    const auto access = AppCapability::Create(L"graphicsCaptureWithoutBorder").CheckAccess();
    if (access == AppCapabilityAccessStatus::Allowed) border.IsBorderRequired(false);
    LOG_INFO("WGC: capture border required={}, access={}", border.IsBorderRequired(), static_cast<int>(access));
  } catch (const winrt::hresult_error& error) {
    LOG_DEBUG("WGC: capture border preference unavailable, hr={}", static_cast<int>(error.code()));
  }
#endif
}
}  // namespace

extern "C" {
HRESULT __stdcall CreateDirect3D11DeviceFromDXGIDevice(
    ::IDXGIDevice* dxgiDevice, ::IInspectable** graphicsDevice);
}

WgcSessionImpl::WgcSessionImpl(int id, std::shared_ptr<winrt::handle> frame_event)
    : id_(id), frame_event_(std::move(frame_event)) {}

WgcSessionImpl::~WgcSessionImpl() {
  Stop();
  CleanUp();
}

void WgcSessionImpl::Release() { delete this; }

int WgcSessionImpl::Initialize(HWND hwnd) {
  std::lock_guard locker(lock_);

  target_.hwnd = hwnd;
  target_.is_window = true;
  return InitializeLocked();
}

int WgcSessionImpl::Initialize(HMONITOR hmonitor) {
  std::lock_guard locker(lock_);

  target_.hmonitor = hmonitor;
  target_.is_window = false;
  return InitializeLocked();
}

void WgcSessionImpl::RegisterObserver(wgc_session_observer* observer) {
  std::lock_guard locker(lock_);
  observer_ = observer;
}

int WgcSessionImpl::Start(bool show_cursor) {
  std::lock_guard locker(lock_);

  return StartLocked(show_cursor);
}

int WgcSessionImpl::Stop() {
  std::lock_guard locker(lock_);

  CleanUpLocked();
  return 0;
}

void WgcSessionImpl::FrameMailbox::Pause() {
  winrt::Windows::Graphics::Capture::Direct3D11CaptureFrame discarded{nullptr};
  std::lock_guard lock(mutex);
  paused = true;
  std::swap(frame, discarded);
}

int WgcSessionImpl::Pause() {
  std::lock_guard locker(lock_);

  is_paused_ = true;
  restart_on_sample_ = false;
  if (mailbox_) mailbox_->Pause();
  repeat_after_ = {};

  if (!is_initialized_) {
    LOG_ERROR("AE_NEED_INIT");
    return 4;
  }
  return 0;
}

int WgcSessionImpl::Resume() {
  std::lock_guard locker(lock_);

  const bool was_paused = is_paused_;
  is_paused_ = false;

  if (!is_initialized_) {
    LOG_ERROR("AE_NEED_INIT");
    return 4;
  }
  if (was_paused && is_running_) {
    // A monitor may stay static indefinitely after being selected. Request a
    // fresh first frame on the sampling thread instead of replaying old pixels.
    restart_on_sample_ = true;
    if (observer_) observer_->FrameAvailable();
  }
  return 0;
}

auto WgcSessionImpl::CreateD3D11Device() {
  winrt::com_ptr<ID3D11Device> d3d_device;
  HRESULT hr;

  WINRT_ASSERT(!d3d_device);

  D3D_DRIVER_TYPE type = D3D_DRIVER_TYPE_HARDWARE;
  UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
  hr = D3D11CreateDevice(nullptr, type, nullptr, flags, nullptr, 0,
                         D3D11_SDK_VERSION, d3d_device.put(), nullptr, nullptr);

  if (DXGI_ERROR_UNSUPPORTED == hr) {
    // change D3D_DRIVER_TYPE
    type = D3D_DRIVER_TYPE_WARP;
    hr = D3D11CreateDevice(nullptr, type, nullptr, flags, nullptr, 0,
                           D3D11_SDK_VERSION, d3d_device.put(), nullptr,
                           nullptr);
  }

  winrt::check_hresult(hr);

  winrt::com_ptr<::IInspectable> d3d11_device;
  winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(
      d3d_device.as<IDXGIDevice>().get(), d3d11_device.put()));
  return d3d11_device
      .as<winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice>();
}

auto WgcSessionImpl::CreateCaptureItemForWindow(HWND hwnd) {
  auto activation_factory = winrt::get_activation_factory<
      winrt::Windows::Graphics::Capture::GraphicsCaptureItem>();
  auto interop_factory = activation_factory.as<IGraphicsCaptureItemInterop>();
  winrt::Windows::Graphics::Capture::GraphicsCaptureItem item = {nullptr};
  winrt::check_hresult(interop_factory->CreateForWindow(
      hwnd,
      winrt::guid_of<ABI::Windows::Graphics::Capture::IGraphicsCaptureItem>(),
      reinterpret_cast<void**>(winrt::put_abi(item))));
  return item;
}

auto WgcSessionImpl::CreateCaptureItemForMonitor(HMONITOR hmonitor) {
  auto activation_factory = winrt::get_activation_factory<
      winrt::Windows::Graphics::Capture::GraphicsCaptureItem>();
  auto interop_factory = activation_factory.as<IGraphicsCaptureItemInterop>();
  winrt::Windows::Graphics::Capture::GraphicsCaptureItem item = {nullptr};
  winrt::check_hresult(interop_factory->CreateForMonitor(
      hmonitor,
      winrt::guid_of<ABI::Windows::Graphics::Capture::IGraphicsCaptureItem>(),
      reinterpret_cast<void**>(winrt::put_abi(item))));
  return item;
}

HRESULT WgcSessionImpl::CreateMappedTexture(ID3D11Texture2D* source) {
  D3D11_TEXTURE2D_DESC map_desc{};
  source->GetDesc(&map_desc);
  map_desc.Usage = D3D11_USAGE_STAGING;
  map_desc.BindFlags = 0;
  map_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  map_desc.MiscFlags = 0;

  auto d3dDevice =
      GetDXGIInterfaceFromObject<ID3D11Device>(d3d11_direct_device_);

  return d3dDevice->CreateTexture2D(&map_desc, nullptr,
                                    d3d11_texture_mapped_.put());
}

winrt::Windows::Graphics::DirectX::DirectXPixelFormat
WgcSessionImpl::CapturePixelFormat() const {
  using winrt::Windows::Graphics::DirectX::DirectXPixelFormat;
  return hdr_white_scale_ > 0 ? DirectXPixelFormat::R16G16B16A16Float
                             : DirectXPixelFormat::B8G8R8A8UIntNormalized;
}

int WgcSessionImpl::StartCaptureLocked(bool show_cursor) {
  if (!is_initialized_) {
    LOG_ERROR("AE_NEED_INIT");
    return 4;
  }
  if (!capture_item_) {
    LOG_ERROR("WGC: capture item is null");
    return 4;
  }

  try {
    if (!capture_session_) {
      auto current_size = capture_item_.Size();
      hdr_white_scale_ = target_.is_window ? 0 : ReadHdrWhiteScale(target_.hmonitor);
      next_hdr_check_ = std::chrono::steady_clock::now() + std::chrono::seconds(1);
      capture_framepool_ =
          winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool::
              CreateFreeThreaded(d3d11_direct_device_, CapturePixelFormat(),
                                 2, current_size);
      if (hdr_white_scale_ > 0)
        LOG_INFO("WGC: HDR session {}, SDR white={:.1f} nits", id_,
                 hdr_white_scale_ * 80.0f);
      capture_session_ = capture_framepool_.CreateCaptureSession(capture_item_);
      capture_frame_size_ = current_size;
      mailbox_ = std::make_shared<FrameMailbox>();
      mailbox_->paused = is_paused_;
      capture_framepool_trigger_ = capture_framepool_.FrameArrived(
          winrt::auto_revoke, [box = mailbox_, event = frame_event_](auto const& pool, auto const&) {
            try {
              auto frame = pool.TryGetNextFrame();
              if (!frame) return;
              bool wake;
              {
                std::lock_guard lock(box->mutex);
                if (box->paused) return;
                wake = !box->frame;
                std::swap(box->frame, frame);
              }
              if (wake) SetEvent(event->get());
            } catch (...) {
              const HRESULT error = winrt::to_hresult();
              std::lock_guard lock(box->mutex);
              box->error = error;
              SetEvent(event->get());
            }
          });
      capture_close_trigger_ = capture_item_.Closed(
          winrt::auto_revoke, [box = mailbox_, event = frame_event_](auto const&, auto const&) {
            std::lock_guard lock(box->mutex);
            box->closed = true;
            SetEvent(event->get());
          });
    }

    if (!capture_framepool_ || !capture_session_) {
      throw std::exception();
    }

    ApplyCaptureBorderPreference(capture_session_);
    capture_session_.IsCursorCaptureEnabled(show_cursor);
    LOG_INFO("WGC: session {} cursor capture enabled={}", id_,
             capture_session_.IsCursorCaptureEnabled());
    capture_session_.StartCapture();
    is_running_ = true;
    return 0;
  } catch (const winrt::hresult_error& error) {
    LOG_ERROR("WGC: start capture failed, hr=0x{:08X}, thread={}",
              static_cast<uint32_t>(error.code().value), GetCurrentThreadId());
    return 86;
  } catch (...) {
    LOG_ERROR("AE_WGC_CREATE_CAPTURER_FAILED");
    return 86;
  }
}

int WgcSessionImpl::StartLocked(bool show_cursor) {
  const bool was_paused = is_paused_;
  if (is_running_) {
    if (last_show_cursor_ == show_cursor) return 0;
    // Replace the pool along with the setting, so buffered frames from the
    // previous cursor mode cannot be labeled with the new mode.
    StopLocked();
  }

  last_show_cursor_ = show_cursor;
  if (!is_initialized_) {
    const int init_ret = InitializeLocked();
    if (init_ret != 0) {
      return init_ret;
    }
  }

  int ret = StartCaptureLocked(show_cursor);
  if (ret == 0) {
    return 0;
  }

  LOG_WARN("WGC: start capture failed, rebuilding capture item");
  CleanUpLocked();
  is_paused_ = was_paused;
  ret = InitializeLocked();
  if (ret != 0) {
    return ret;
  }
  return StartCaptureLocked(show_cursor);
}

void WgcSessionImpl::StopLocked() {
  is_running_ = false;
  restart_on_sample_ = false;

  // Release buffered surfaces before closing the pool. An in-flight callback
  // may still own the mailbox, but cannot publish into the next generation.
  if (mailbox_) mailbox_->Pause();
  mailbox_.reset();
  repeat_after_ = {};
  applied_fps_ = 0;

  if (capture_framepool_trigger_) capture_framepool_trigger_.revoke();
  if (capture_close_trigger_) capture_close_trigger_.revoke();

  if (capture_session_) {
    try {
      capture_session_.Close();
    } catch (...) {
      LOG_WARN("WGC: capture session close failed");
    }
    capture_session_ = nullptr;
  }

  if (capture_framepool_) {
    try {
      capture_framepool_.Close();
    } catch (...) {
      LOG_WARN("WGC: frame pool close failed");
    }
    capture_framepool_ = nullptr;
  }

  d3d11_texture_mapped_ = nullptr;
  hdr_tone_mapper_.reset();
}

std::chrono::steady_clock::time_point WgcSessionImpl::Sample(
    int fps, bool pointer_changed) {
  std::lock_guard locker(lock_);
  if (!is_running_) return {};
  try {
    if (restart_on_sample_) {
      StopLocked();
      if (StartLocked(last_show_cursor_) != 0) {
        ReportFrameFailure(E_FAIL);
        return {};
      }
    }
    winrt::Windows::Graphics::Capture::Direct3D11CaptureFrame frame{nullptr};
    HRESULT error;
    bool closed;
    {
      std::lock_guard lock(mailbox_->mutex);
      std::swap(mailbox_->frame, frame);
      error = std::exchange(mailbox_->error, S_OK);
      closed = mailbox_->closed;
    }
    if (closed) {
      frame = nullptr;
      RecoverClosedItemLocked();
      return {};
    }
    if (FAILED(error)) {
      ReportFrameFailure(error);
      return {};
    }
    if (applied_fps_ != fps) {
      applied_fps_ = fps;
#ifdef ____x_ABI_CWindows_CGraphics_CCapture_CIGraphicsCaptureSession5_INTERFACE_DEFINED__
      // On older SDKs and runtimes the sampling thread still limits readback.
      using ABI::Windows::Graphics::Capture::IGraphicsCaptureSession5;
      if (auto session = capture_session_.try_as<IGraphicsCaptureSession5>()) {
        const HRESULT hr = session->put_MinUpdateInterval({10'000'000LL / fps});
        if (FAILED(hr))
          LOG_DEBUG("WGC: native frame interval unavailable, hr={}", static_cast<int>(hr));
      }
#endif
    }
    if (is_paused_) return {};
    if (!frame) {
      // Slower viewers can skip the last update from a shared 60 FPS stream,
      // and static desktops still need periodic 1s idle refreshes so FIR /
      // keyframe requests can recover after packet loss.
      const auto now = std::chrono::steady_clock::now();
      if (pointer_changed) {
        if (observer_) observer_->RepeatFrame(id_);
        repeat_after_ = now + ScreenCapturer::kFinalFrameRefreshDelay;
      } else if (repeat_after_ != std::chrono::steady_clock::time_point{} &&
                 now >= repeat_after_) {
        repeat_after_ = now + ScreenCapturer::kIdleRefreshInterval;
        if (observer_) observer_->RepeatFrame(id_);
      }
    } else {
      // Keep repeat_after_ intact if ReadFrameLocked returns early without
      // delivering a frame (e.g. pool recreate on resize or HDR toggle).
      ReadFrameLocked(frame);
    }
  } catch (const winrt::hresult_error& error) {
    ReportFrameFailure(error.code());
  } catch (...) {
    ReportFrameFailure(E_FAIL);
  }
  return repeat_after_;
}

void WgcSessionImpl::ReadFrameLocked(
    const winrt::Windows::Graphics::Capture::Direct3D11CaptureFrame& frame) {
  const auto frame_size = frame.ContentSize();
  if (frame_size.Width <= 0 || frame_size.Height <= 0) return;

  bool hdr_changed = false;
  const auto now = std::chrono::steady_clock::now();
  if (!target_.is_window && now >= next_hdr_check_) {
    next_hdr_check_ = now + std::chrono::seconds(1);
    const float white_scale = ReadHdrWhiteScale(target_.hmonitor);
    hdr_changed = (hdr_white_scale_ > 0) != (white_scale > 0);
    hdr_white_scale_ = white_scale;
  }
  if (hdr_changed || frame_size.Width != capture_frame_size_.Width ||
      frame_size.Height != capture_frame_size_.Height) {
    // The acquired surface still belongs to the old pool.
    frame.Close();
    d3d11_texture_mapped_ = nullptr;
    if (hdr_changed) hdr_tone_mapper_.reset();
    capture_framepool_.Recreate(d3d11_direct_device_, CapturePixelFormat(),
                                2, frame_size);
    capture_frame_size_ = frame_size;
    return;
  }

  auto frame_captured =
      GetDXGIInterfaceFromObject<ID3D11Texture2D>(frame.Surface());
  D3D11_TEXTURE2D_DESC desc{};
  frame_captured->GetDesc(&desc);
  if (desc.Width != static_cast<UINT>(frame_size.Width) ||
      desc.Height != static_cast<UINT>(frame_size.Height)) {
    return;
  }
  auto* sdr_texture = frame_captured.get();
  if (hdr_white_scale_ > 0) {
    if (!hdr_tone_mapper_) hdr_tone_mapper_ = std::make_unique<HdrToneMapper>();
    const HRESULT result = hdr_tone_mapper_->Convert(
        d3d11_device_context_.get(), sdr_texture, hdr_white_scale_);
    if (FAILED(result)) {
      ReportFrameFailure(result);
      return;
    }
    sdr_texture = hdr_tone_mapper_->Output();
  } else if (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM) {
    return;
  }
  if (!d3d11_texture_mapped_) {
    HRESULT tex_hr = CreateMappedTexture(sdr_texture);
    if (FAILED(tex_hr)) {
      ReportFrameFailure(tex_hr);
      return;
    }
  }

  d3d11_device_context_->CopyResource(d3d11_texture_mapped_.get(), sdr_texture);
  frame.Close();

  D3D11_MAPPED_SUBRESOURCE map_result{};
  HRESULT hr = d3d11_device_context_->Map(d3d11_texture_mapped_.get(), 0,
                                          D3D11_MAP_READ, 0, &map_result);
  if (FAILED(hr)) {
    ReportFrameFailure(hr);
    return;
  }

  {
    struct UnmapOnExit {
      ID3D11DeviceContext* context;
      ID3D11Texture2D* texture;
      ~UnmapOnExit() { context->Unmap(texture, 0); }
    } unmap{d3d11_device_context_.get(), d3d11_texture_mapped_.get()};
    if (map_result.pData && observer_) {
      CURSORINFO cursor{};
      cursor.cbSize = sizeof(cursor);
      const bool cursor_captured =
          last_show_cursor_ && GetCursorInfo(&cursor) && cursor.hCursor &&
          (cursor.flags & CURSOR_SHOWING) != 0 &&
          (target_.is_window ||
           MonitorFromPoint(cursor.ptScreenPos, MONITOR_DEFAULTTONULL) ==
               target_.hmonitor);
      observer_->OnFrame(
          wgc_session_frame{static_cast<unsigned int>(frame_size.Width),
                            static_cast<unsigned int>(frame_size.Height),
                            map_result.RowPitch,
                            static_cast<const unsigned char*>(map_result.pData),
                            cursor_captured},
          id_);
      frame_failure_reported_ = false;
      repeat_after_ = std::chrono::steady_clock::now() + ScreenCapturer::kFinalFrameRefreshDelay;
    }
  }
}

void WgcSessionImpl::ReportFrameFailure(HRESULT error) {
  repeat_after_ = {};
  if (frame_failure_reported_) return;
  frame_failure_reported_ = true;
  LOG_WARN("WGC: frame processing failed, hr=0x{:08X}", static_cast<uint32_t>(error));
  // Let both normal and secure capture advance to GDI rather than replay a
  // stale image indefinitely after a readback/device failure.
  if (observer_) observer_->OnFrame({}, id_);
}

void WgcSessionImpl::RecoverClosedItemLocked() {
  if (observer_) observer_->OnFrame({}, id_);
  const bool was_paused = is_paused_;
  try {
    CleanUpLocked();
    is_paused_ = was_paused;
    if (InitializeLocked() == 0) {
      int ret = StartCaptureLocked(last_show_cursor_);
      if (ret == 0) {
        OutputDebugStringW(L"WgcSessionImpl::OnClosed: auto recovered");
      } else {
        OutputDebugStringW(L"WgcSessionImpl::OnClosed: recover Start failed");
      }
    } else {
      OutputDebugStringW(
          L"WgcSessionImpl::OnClosed: recover Initialize failed");
    }
  } catch (...) {
    OutputDebugStringW(L"WgcSessionImpl::OnClosed: exception during recover");
  }
}

int WgcSessionImpl::InitializeLocked() {
  if (is_initialized_) return 0;

  d3d11_texture_mapped_ = nullptr;
  d3d11_device_context_ = nullptr;
  d3d11_direct_device_ = nullptr;
  capture_frame_size_ = {};

  try {
    d3d11_direct_device_ = CreateD3D11Device();
    if (target_.is_window)
      capture_item_ = CreateCaptureItemForWindow(target_.hwnd);
    else
      capture_item_ = CreateCaptureItemForMonitor(target_.hmonitor);
    if (!capture_item_) {
      LOG_ERROR("WGC: create capture item returned null");
      return 86;
    }

    // Set up
    auto d3d11_device =
        GetDXGIInterfaceFromObject<ID3D11Device>(d3d11_direct_device_);
    d3d11_device->GetImmediateContext(d3d11_device_context_.put());

  } catch (const winrt::hresult_error& error) {
    LOG_ERROR("WGC: initialize capture failed, hr=0x{:08X}, thread={}",
              static_cast<uint32_t>(error.code().value), GetCurrentThreadId());
    return 86;
  } catch (...) {
    return 86;
  }

  is_initialized_ = true;

  return 0;
}

void WgcSessionImpl::CleanUp() {
  std::lock_guard locker(lock_);

  CleanUpLocked();
}

void WgcSessionImpl::CleanUpLocked() {
  StopLocked();

  capture_item_ = nullptr;
  d3d11_device_context_ = nullptr;
  d3d11_direct_device_ = nullptr;
  capture_frame_size_ = {};
  is_initialized_ = false;
  is_paused_ = false;
}

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM w_param,
                            LPARAM l_param) {
  return DefWindowProc(window, message, w_param, l_param);
}

// void WgcSessionImpl::message_func() {
//   const std::wstring kClassName = L"am_fake_window";

//   WNDCLASS wc = {};

//   wc.style = CS_HREDRAW | CS_VREDRAW;
//   wc.lpfnWndProc = DefWindowProc;
//   wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
//   wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW);
//   wc.lpszClassName = kClassName.c_str();

//   if (!::RegisterClassW(&wc)) return;

//   hwnd_ = ::CreateWindowW(kClassName.c_str(), nullptr, WS_OVERLAPPEDWINDOW,
//   0,
//                           0, 0, 0, nullptr, nullptr, nullptr, nullptr);
//   MSG msg;
//   while (is_running_) {
//     while (PeekMessage(&msg, NULL, 0, 0, PM_REMOVE)) {
//       if (!is_running_) break;
//       TranslateMessage(&msg);
//       DispatchMessage(&msg);
//     }
//     Sleep(10);
//   }

//   ::CloseWindow(hwnd_);
//   ::DestroyWindow(hwnd_);
// }
}  // namespace crossdesk
