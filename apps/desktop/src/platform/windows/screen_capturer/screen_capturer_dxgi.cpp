#include "screen_capturer_dxgi.h"

#include <display_stream_id.h>

#include <algorithm>
#include <chrono>
#include <optional>
#include <string>
#include <vector>

#include "capture_frame_pacer.h"
#include "captured_nv12_frame.h"
#include "captured_cursor_state.h"
#include "cursor_frame_compositor.h"
#include "display_label.h"
#include "dxgi_capture_schedule.h"
#include "dxgi_cursor_state.h"
#include "dxgi_nv12_frames.h"
#include "hdr_capture.h"
#include "libyuv.h"
#include "rd_log.h"
#include "windows_thread_dpi.h"
#include "../privacy/privacy_display_off.h"
#include "../virtual_display/vdd_display.h"

namespace crossdesk {

namespace {
// A mode transition can invalidate duplication once or twice. Repeated losses
// on an unchanged desktop can also occur several seconds apart, with healthy
// presents in between, so the no-frame watchdog alone cannot detect them.
struct AccessLossWindow {
  static constexpr auto kWindow = std::chrono::seconds(20);
  static constexpr unsigned kFallbackThreshold = 4;

  std::chrono::steady_clock::time_point start{};
  unsigned acquire = 0;
  unsigned release = 0;

  bool Record(std::chrono::steady_clock::time_point now, bool on_release) {
    if (acquire + release == 0 || now - start > kWindow) {
      start = now;
      acquire = release = 0;
    }
    ++(on_release ? release : acquire);
    return acquire + release >= kFallbackThreshold;
  }
};

std::wstring GetOutputDeviceId(const std::wstring& device_name) {
  DISPLAY_DEVICEW device{sizeof(device)};
  if (!EnumDisplayDevicesW(device_name.c_str(), 0, &device,
                           EDD_GET_DEVICE_INTERFACE_NAME)) {
    return {};
  }
  return device.DeviceID;
}

bool HasIntelAndNvidiaAdapters(IDXGIAdapter* output_adapter) {
  Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
  if (FAILED(output_adapter->GetParent(IID_PPV_ARGS(&factory)))) return false;
  bool intel = false, nvidia = false;
  Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
  for (UINT index = 0; SUCCEEDED(factory->EnumAdapters1(
           index, adapter.ReleaseAndGetAddressOf())); ++index) {
    DXGI_ADAPTER_DESC1 desc{};
    if (FAILED(adapter->GetDesc1(&desc)) || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
      continue;
    intel |= desc.VendorId == 0x8086;
    nvidia |= desc.VendorId == 0x10de;
    if (intel && nvidia) return true;
  }
  return false;
}

}  // namespace

struct ScreenCapturerDxgi::FrameCursor {
  CURSORINFO info{sizeof(CURSORINFO)};
  bool draw = false;
  bool already_embedded = false;

  FrameCursor() = default;
  FrameCursor(const DisplayInfo& display, bool show_cursor, bool may_contain_cursor,
              std::optional<bool> embedded_in_texture)
      : already_embedded(embedded_in_texture.value_or(false)) {
    if (!GetCursorInfo(&info) || !(info.flags & CURSOR_SHOWING)) return;
    if (!show_cursor && (embedded_in_texture.has_value() || !may_contain_cursor)) return;
    const RECT bounds{display.left, display.top, display.right, display.bottom};
    const bool intersects = PtInRect(&bounds, info.ptScreenPos) ||
        CursorIntersectsCapture(info, display.left, display.top, display.width, display.height);
    if (!embedded_in_texture) {
      already_embedded = may_contain_cursor && intersects &&
                         !SharedDxgiCursorState().PrivacyCursorHidden();
    }
    draw = show_cursor && !already_embedded && intersects;
  }

  bool SameImageAs(const FrameCursor& other) const {
    return already_embedded == other.already_embedded && draw == other.draw &&
           (!draw || (info.hCursor == other.info.hCursor &&
                      info.ptScreenPos.x == other.info.ptScreenPos.x &&
                      info.ptScreenPos.y == other.info.ptScreenPos.y));
  }
};

ScreenCapturerDxgi::ScreenCapturerDxgi(const std::atomic<int>* live_frame_rate)
    : live_frame_rate_(live_frame_rate) {}
ScreenCapturerDxgi::~ScreenCapturerDxgi() {
  Destroy();
}

int ScreenCapturerDxgi::Init(const int fps, cb_desktop_data cb) {
  fps_ = fps;
  callback_ = cb;
  if (!callback_) {
    LOG_ERROR("DXGI: callback is null");
    return -1;
  }

  display_slots_.Reset();
  follow_single_output_ = false;
  display_info_list_.clear();
  topology_refresh_requested_.store(false);
  EnumerateDisplays();
  if (display_info_list_.empty()) {
    LOG_ERROR("DXGI: no displays found");
    return -3;
  }

  monitor_index_ = 0;
  return 0;
}

int ScreenCapturerDxgi::Destroy() {
  Stop();
  ReleaseDuplication();
  outputs_.clear();
  display_info_list_.clear();
  display_slots_.Reset();
  d3d_context_.Reset();
  d3d_device_.Reset();
  if (nv12_frame_) {
    delete[] nv12_frame_;
    nv12_frame_ = nullptr;
    nv12_width_ = 0;
    nv12_height_ = 0;
  }
  return 0;
}

int ScreenCapturerDxgi::Start(bool show_cursor) {
  if (running_) return 0;
  show_cursor_ = show_cursor;
  cpu_readback_monitors_.clear();

  switch_timed_out_ = false;
  pending_monitor_ = -1;
  if (!CreateDuplicationForMonitor(monitor_index_)) {
    if (RequestedFallback() == ScreenCaptureMethod::Auto)
      LOG_ERROR("DXGI: create duplication failed for monitor {}",
                monitor_index_.load());
    return -1;
  }

  paused_ = false;
  running_ = true;
  thread_ = std::thread([this]() { CaptureLoop(); });
  return 0;
}

int ScreenCapturerDxgi::Stop() {
  if (!running_) return 0;
  running_ = false;
  if (thread_.joinable()) thread_.join();
  ReleaseDuplication();
  return 0;
}

int ScreenCapturerDxgi::Pause(int monitor_index) {
  paused_ = true;
  discard_pending_ = true;
  return 0;
}

int ScreenCapturerDxgi::Resume(int monitor_index) {
  paused_ = false;
  return 0;
}

int ScreenCapturerDxgi::SwitchTo(int monitor_index) {
  std::unique_lock lock(switch_mutex_);
  if (monitor_index < 0 || monitor_index >= (int)display_info_list_.size()) {
    LOG_ERROR("DXGI: invalid monitor index {}", monitor_index);
    return -1;
  }
  if (switch_timed_out_ || pending_monitor_ >= 0) return -2;
  if (monitor_index == monitor_index_) return 0;
  if (!running_) {
    monitor_index_ = monitor_index;
    return 0;
  }

  pending_monitor_ = monitor_index;
  if (!switch_finished_.wait_for(lock, std::chrono::milliseconds(500),
                                 [this] { return pending_monitor_ < 0; })) {
    // Keep the last committed display. The wrapper can immediately select
    // another backend even if AcquireNextFrame or DuplicateOutput is stuck.
    switch_timed_out_ = true;
    LOG_WARN("DXGI: switching to monitor {} timed out", monitor_index);
    return -2;
  }
  return switch_result_;
}

void ScreenCapturerDxgi::ApplyMonitorSwitch() {
  int target;
  {
    std::lock_guard lock(switch_mutex_);
    if (pending_monitor_ < 0 || switch_timed_out_) return;
    target = pending_monitor_;
  }
  const int previous = monitor_index_.load();
  ReleaseDuplication();
  const bool selected = CreateDuplicationForMonitor(target) ||
                        RequestedFallback() != ScreenCaptureMethod::Auto;
  if (!selected && !CreateDuplicationForMonitor(previous))
    LOG_WARN("DXGI: could not restore duplication for monitor {}", previous);
  {
    std::lock_guard lock(switch_mutex_);
    if (switch_timed_out_) return;
    if (selected) monitor_index_ = target;
    switch_result_ = selected ? 0 : -2;
    pending_monitor_ = -1;
  }
  switch_finished_.notify_one();
}

int ScreenCapturerDxgi::ResetToInitialMonitor() {
  return SwitchTo(0);
}

bool ScreenCapturerDxgi::EnumerateDisplays() {
  ScopedWindowsPhysicalCoordinates physical_coordinates;
  // Factories cache adapter topology. Refresh the factory as well as outputs.
  Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
  const HRESULT factory_result =
      CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf()));
  if (FAILED(factory_result)) {
    LOG_ERROR("DXGI: CreateDXGIFactory1 failed, hr={}", (int)factory_result);
    return false;
  }
  struct Output {
    DisplayInfo display;
    Microsoft::WRL::ComPtr<IDXGIOutput> output;
    std::string identity;
  };
  std::vector<Output> current;
  Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
  for (UINT a = 0;
       factory->EnumAdapters(a, adapter.ReleaseAndGetAddressOf()) !=
       DXGI_ERROR_NOT_FOUND; ++a) {
    if (!adapter) break;
    Microsoft::WRL::ComPtr<IDXGIOutput> output;
    for (UINT o = 0; adapter->EnumOutputs(o, output.ReleaseAndGetAddressOf()) !=
                       DXGI_ERROR_NOT_FOUND; ++o) {
      if (!output) break;
      DXGI_OUTPUT_DESC desc{};
      if (FAILED(output->GetDesc(&desc)) || !desc.AttachedToDesktop) continue;
      MONITORINFOEX mi{};
      mi.cbSize = sizeof(mi);
      if (!GetMonitorInfo(desc.Monitor, &mi)) continue;
      const auto device_id = GetOutputDeviceId(desc.DeviceName);
      current.push_back({
          DisplayInfo(desc.Monitor, GetDisplayLabel(desc.DeviceName),
                       (mi.dwFlags & MONITORINFOF_PRIMARY) != 0,
                       mi.rcMonitor.left, mi.rcMonitor.top,
                       mi.rcMonitor.right, mi.rcMonitor.bottom),
          output, WideToUtf8(device_id.empty() ? desc.DeviceName : device_id)});
    }
  }
  std::stable_partition(current.begin(), current.end(),
                         [](const auto& item) { return item.display.is_primary; });
  std::vector<std::string> identities;
  for (const auto& item : current) identities.push_back(item.identity);
  const bool rebound = follow_single_output_ && identities.size() == 1 &&
                       display_slots_.BindSoleOutput(identities.front());
  const auto slots = display_slots_.Update(identities);
  std::vector<DisplayInfo> displays;
  std::vector<Microsoft::WRL::ComPtr<IDXGIOutput>> outputs;
  bool changed = rebound || slots.size() != display_info_list_.size();
  for (size_t slot = 0; slot < slots.size(); ++slot) {
    if (slots[slot] < 0) {
      auto missing = display_info_list_[slot];
      missing.handle = nullptr;
      missing.left = missing.top = missing.right = missing.bottom = 0;
      missing.width = missing.height = 0;
      missing.is_primary = false;
      displays.push_back(std::move(missing));
      outputs.emplace_back();
    } else {
      const auto& item = current[slots[slot]];
      displays.push_back(item.display);
      outputs.push_back(item.output);
    }
    if (slot >= display_info_list_.size()) continue;
    const auto& before = display_info_list_[slot];
    const auto& after = displays.back();
    changed = changed || before.handle != after.handle ||
              before.left != after.left || before.top != after.top ||
              before.right != after.right || before.bottom != after.bottom ||
              before.is_primary != after.is_primary || before.name != after.name;
  }
  {
    std::lock_guard lock(switch_mutex_);
    display_info_list_ = std::move(displays);
  }
  outputs_ = std::move(outputs);
  if (changed) {
    for (size_t slot = 0; slot < display_info_list_.size(); ++slot) {
      const auto& display = display_info_list_[slot];
      LOG_INFO("DXGI: session display slot={} name='{}' available={} "
               "bounds=({},{};{},{}), selected={}",
               slot, display.name, outputs_[slot] != nullptr,
               display.left, display.top, display.right, display.bottom,
               static_cast<int>(slot) == monitor_index_.load());
    }
  }
  return changed;
}

bool ScreenCapturerDxgi::CreateDuplicationForMonitor(int monitor_index) {
  ScopedWindowsPhysicalCoordinates physical_coordinates;
  if (monitor_index < 0 || monitor_index >= (int)outputs_.size() ||
      !outputs_[monitor_index]) return false;

  // Outputs may move between GPU adapters when the display topology changes.
  // Desktop Duplication requires the D3D device to be created from the same
  // adapter as the selected IDXGIOutput.
  Microsoft::WRL::ComPtr<IDXGIAdapter> output_adapter;
  HRESULT hr = outputs_[monitor_index]->GetParent(
      IID_PPV_ARGS(output_adapter.GetAddressOf()));
  if (FAILED(hr) || !output_adapter) {
    LOG_ERROR("DXGI: get adapter for output {} failed, hr={}", monitor_index,
              (int)hr);
    return false;
  }

  DXGI_ADAPTER_DESC adapter_desc{};
  output_adapter->GetDesc(&adapter_desc);
  DXGI_OUTPUT_DESC output_desc{};
  const bool has_output_desc =
      SUCCEEDED(outputs_[monitor_index]->GetDesc(&output_desc));
  software_cursor_output_ =
      has_output_desc && IsVddDisplayDevice(output_desc.DeviceName);

  UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
#ifdef _DEBUG
  flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif
  D3D_FEATURE_LEVEL feature_levels[] = {
      D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
      D3D_FEATURE_LEVEL_10_0};
  D3D_FEATURE_LEVEL out_level{};
  Microsoft::WRL::ComPtr<ID3D11Device> output_device;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> output_context;
  hr = D3D11CreateDevice(
      output_adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags,
      feature_levels, ARRAYSIZE(feature_levels), D3D11_SDK_VERSION,
      output_device.GetAddressOf(), &out_level, output_context.GetAddressOf());
  if (FAILED(hr)) {
    LOG_ERROR("DXGI: create D3D device for output adapter {} failed, hr={}",
              monitor_index, (int)hr);
    return false;
  }
  d3d_context_ = std::move(output_context);
  d3d_device_ = std::move(output_device);

  auto* output = outputs_[monitor_index].Get();
  hdr_white_scale_ = ReadHdrWhiteScale(output);
  duplication_.Reset();
  hr = DuplicateDesktopOutput(output, d3d_device_.Get(), hdr_white_scale_ > 0,
                               duplication_.GetAddressOf());
  if (FAILED(hr)) {
    LOG_ERROR("DXGI: DuplicateOutput failed, hr=0x{:08X}", static_cast<uint32_t>(hr));
    if (hdr_white_scale_ > 0) {
      requested_fallback_ = ScreenCaptureMethod::Wgc;
    } else if (hr == DXGI_ERROR_UNSUPPORTED &&
               HasIntelAndNvidiaAdapters(output_adapter.Get())) {
      LOG_WARN("DXGI: unsupported SDR output on Intel/NVIDIA system; requesting GDI capture");
      requested_fallback_ = ScreenCaptureMethod::Gdi;
    }
    return false;
  }

  DXGI_OUTDUPL_DESC desc{};
  duplication_->GetDesc(&desc);
  rotation_ = desc.Rotation;
  if (hdr_white_scale_ > 0) {
    hdr_tone_mapper_ = std::make_unique<HdrToneMapper>();
    LOG_INFO("DXGI: HDR output {}, format={}, SDR white={:.1f} nits",
             monitor_index, static_cast<int>(desc.ModeDesc.Format),
             hdr_white_scale_ * 80.0f);
  }
  if (cpu_readback_monitors_.count(monitor_index) == 0 &&
      (rotation_ == DXGI_MODE_ROTATION_IDENTITY || rotation_ == DXGI_MODE_ROTATION_UNSPECIFIED)) {
    gpu_frames_ = DxgiNv12Frames::CreateForCapture(
        d3d_device_.Get(), adapter_desc.VendorId, wmf_demand_);
  }
  int refresh_hz = 0;
  if (has_output_desc) {
    DEVMODEW display_mode{};
    display_mode.dmSize = sizeof(display_mode);
    if (EnumDisplaySettingsW(output_desc.DeviceName, ENUM_CURRENT_SETTINGS,
                             &display_mode) &&
        display_mode.dmDisplayFrequency > 1) {
      refresh_hz = static_cast<int>(display_mode.dmDisplayFrequency);
    }
  }
  display_refresh_hz_.store(refresh_hz, std::memory_order_relaxed);
  separate_pointer_visible_.reset();
  last_logged_cursor_embedding_ = -1;
  LOG_INFO("DXGI: duplication ready, monitor={}, rotation={}, refresh_hz={}, "
           "adapter='{}'",
           monitor_index, static_cast<int>(rotation_), refresh_hz,
           WideToUtf8(adapter_desc.Description));
  return true;
}

void ScreenCapturerDxgi::ReleaseDuplication() {
  ++duplication_generation_;
  gpu_frames_.reset();
  hdr_tone_mapper_.reset();
  hdr_white_scale_ = 0;
  display_refresh_hz_.store(0, std::memory_order_relaxed);
  requested_fallback_ = ScreenCaptureMethod::Auto;
  cursor_fallback_ = false;
  wmf_demand_.Reset();
  readback_ = {};
  read_slot_ = pending_readbacks_ = 0;
  ReleaseAcquiredFrame();
  duplication_.Reset();
}

HRESULT ScreenCapturerDxgi::ReleaseAcquiredFrame() {
  if (!frame_acquired_) return S_OK;
  frame_acquired_ = false;
  const HRESULT result = duplication_->ReleaseFrame();
  if (FAILED(result) && result != DXGI_ERROR_ACCESS_LOST)
    LOG_WARN("DXGI: ReleaseFrame failed, hr=0x{:08X}",
             static_cast<uint32_t>(result));
  return result;
}

bool ScreenCapturerDxgi::QueueReadback(ID3D11Texture2D* texture, bool cursor_embedded,
                                       bool cursor_refresh) {
  D3D11_TEXTURE2D_DESC desc{};
  texture->GetDesc(&desc);
  const auto matches = [&](ID3D11Texture2D* target) {
    D3D11_TEXTURE2D_DESC existing{};
    if (target) target->GetDesc(&existing);
    return target && existing.Width == desc.Width && existing.Height == desc.Height &&
           existing.Format == desc.Format;
  };
  if (pending_readbacks_ && !matches(readback_[read_slot_].texture.Get()))
    pending_readbacks_ = 0;
  // Preserve the oldest pending copy until it can be mapped. If the GPU is
  // late, coalesce newer presents in the other slot, including the final one.
  auto& slot = readback_[pending_readbacks_ ? 1 - read_slot_ : read_slot_];
  if (!matches(slot.texture.Get())) {
    slot.texture.Reset();
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = desc.MiscFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(d3d_device_->CreateTexture2D(&desc, nullptr, &slot.texture))) return false;
  }
  d3d_context_->CopyResource(slot.texture.Get(), texture);
  slot.cursor_embedded = cursor_embedded;
  slot.cursor_refresh = cursor_refresh;
  pending_readbacks_ = pending_readbacks_ ? 2 : 1;
  return true;
}

HRESULT ScreenCapturerDxgi::ConvertFrame(ID3D11Texture2D* staging, int frame_monitor,
                                         const FrameCursor& cursor, bool* cursor_embedded,
                                         CursorFrameCompositor& compositor) {
  *cursor_embedded = false;
  D3D11_TEXTURE2D_DESC src_desc{};
  staging->GetDesc(&src_desc);
  D3D11_MAPPED_SUBRESOURCE mapped{};
  const HRESULT hr =
      d3d_context_->Map(staging, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
  if (FAILED(hr)) return hr;

  auto pixels = static_cast<const uint8_t*>(mapped.pData);
  int stride = static_cast<int>(mapped.RowPitch);
  int logical_width = static_cast<int>(src_desc.Width);
  int logical_height = static_cast<int>(src_desc.Height);
  libyuv::RotationMode rotation = libyuv::kRotate0;
  switch (rotation_) {
    case DXGI_MODE_ROTATION_ROTATE90:
      rotation = libyuv::kRotate90;
      break;
    case DXGI_MODE_ROTATION_ROTATE180:
      rotation = libyuv::kRotate180;
      break;
    case DXGI_MODE_ROTATION_ROTATE270:
      rotation = libyuv::kRotate270;
      break;
    default:
      break;
  }
  if (rotation != libyuv::kRotate0) {
    const bool swap_axes = rotation != libyuv::kRotate180;
    const int rotated_width = swap_axes ? logical_height : logical_width;
    rotated_frame_.resize(static_cast<size_t>(logical_width) * logical_height *
                          4);
    if (libyuv::ARGBRotate(pixels, stride, rotated_frame_.data(),
                           rotated_width * 4, logical_width, logical_height,
                           rotation) != 0) {
      d3d_context_->Unmap(staging, 0);
      return E_FAIL;
    }
    pixels = rotated_frame_.data();
    stride = rotated_width * 4;
    if (swap_axes) std::swap(logical_width, logical_height);
  }
  int even_width = logical_width & ~1;
  int even_height = logical_height & ~1;
  if (even_width <= 0 || even_height <= 0) {
    d3d_context_->Unmap(staging, 0);
    return E_INVALIDARG;
  }

  *cursor_embedded = cursor.already_embedded;
  if (cursor.draw) {
    const auto& display = display_info_list_[frame_monitor];
    if (const auto* composited =
            compositor.Draw(pixels, stride, even_width, even_height,
                            cursor.info, display.left, display.top)) {
      pixels = composited;
      stride = even_width * 4;
      *cursor_embedded = true;
    }
  }

  int nv12_size = even_width * even_height * 3 / 2;
  if (!nv12_frame_ || nv12_width_ != even_width ||
      nv12_height_ != even_height) {
    delete[] nv12_frame_;
    nv12_frame_ = new unsigned char[nv12_size];
    nv12_width_ = even_width;
    nv12_height_ = even_height;
  }

  const int converted =
      libyuv::ARGBToNV12(pixels, stride, nv12_frame_, even_width,
                         nv12_frame_ + even_width * even_height, even_width,
                         even_width, even_height);

  d3d_context_->Unmap(staging, 0);
  return converted == 0 ? S_OK : E_FAIL;
}

void ScreenCapturerDxgi::CaptureLoop() {
  ScopedWindowsPhysicalCoordinates physical_coordinates;
  CursorFrameCompositor cursor_compositor;
  CaptureFramePacer pacer;
  CaptureFramePacer::Clock::time_point last_sample{};
  DxgiAcquireOutcome last_outcome = DxgiAcquireOutcome::kNone;
  int sample_fps = 0;
  bool cached_frame_valid = false;
  bool cached_cursor_embedded = false;
  FrameCursor cached_cursor;
  Microsoft::WRL::ComPtr<DxgiNv12Frame> cached_gpu;
  auto cpu_pool = CapturedNv12FramePool::Create();
  const auto release_cpu = [](CapturedNv12Frame* frame) { frame->Release(); };
  std::unique_ptr<CapturedNv12Frame, decltype(release_cpu)> cached_cpu(nullptr, release_cpu);
  const auto deliver = [&](const std::string& stream_id, bool embedded) {
    CapturedFrameScope frame_scope({embedded, false, "DXGI"});
    if (!cached_gpu && !cached_cpu) {
      const size_t bytes = static_cast<size_t>(nv12_width_) * nv12_height_ * 3 / 2;
      cached_cpu.reset(cpu_pool->CopyFrom(nv12_frame_, bytes, nv12_width_, nv12_height_));
    }
    const auto* frame = cached_gpu ? cached_gpu->Descriptor()
                                   : cached_cpu ? cached_cpu->Descriptor() : nullptr;
    if (frame) {
      callback_(nullptr, frame->width * frame->height * 3 / 2, frame->width,
                frame->height, stream_id.c_str(), frame);
    } else {
      callback_(nv12_frame_, nv12_width_ * nv12_height_ * 3 / 2, nv12_width_,
                nv12_height_, stream_id.c_str(), nullptr);
    }
  };
  std::chrono::steady_clock::time_point last_delivery{};
  bool final_refresh_pending = false;
  std::optional<bool> last_desktop_cursor_embedded;
  // A physical output can present before it reports its hardware pointer plane.
  // Withhold ambiguous pixels while waiting for a clean desktop present.
  std::optional<CaptureFramePacer::Clock::time_point> cursor_probe_deadline;
  int cached_monitor = -1;
  uint64_t cached_generation = 0;
  auto next_topology_check = std::chrono::steady_clock::now();
  bool retrying = false;
  CaptureFramePacer::Clock::time_point next_loss_log{};
  AccessLossWindow losses;
  struct LostOutput {
    uint64_t generation;
    bool hdr;
    bool on_release;
  };
  std::optional<LostOutput> lost_output;
  const auto invalidate_duplication = [&](HRESULT hr, bool on_release) {
    const bool current = cached_generation == duplication_generation_;
    const bool hdr = hdr_white_scale_ > 0;
    ReleaseDuplication();
    const auto now = CaptureFramePacer::Clock::now();
    if (hr == DXGI_ERROR_ACCESS_LOST) {
      // Pause or a monitor switch can invalidate an in-flight acquire first.
      if (current) lost_output = LostOutput{duplication_generation_, hdr, on_release};
      if (now >= next_loss_log) {
        LOG_INFO("DXGI: {} returned DXGI_ERROR_ACCESS_LOST on monitor {}, hr=0x{:08X}",
                 on_release ? "ReleaseFrame" : "AcquireNextFrame",
                 monitor_index_.load(), static_cast<uint32_t>(hr));
        next_loss_log = now + std::chrono::seconds(10);
      }
    }
    // Retry immediately once, then use the normal 500 ms topology cadence.
    if (!retrying) next_topology_check = now;
    retrying = true;
  };
  const auto release_frame = [&] {
    const HRESULT result = ReleaseAcquiredFrame();
    if (FAILED(result)) {
      invalidate_duplication(result, true);
      return false;
    }
    retrying = false;
    return true;
  };
  const auto queue_cached_desktop = [&](bool cursor_refresh) {
    if (!QueueReadback(gpu_frames_->CleanDesktop(), cached_cursor.already_embedded,
                       cursor_refresh))
      return false;
    cached_gpu.Reset();
    cached_frame_valid = false;
    return true;
  };
  auto cursor_revision = SharedDxgiCursorState().CursorVisibilityRevision();
  while (running_) {
    ApplyMonitorSwitch();
    if (switch_timed_out_) break;
    if (discard_pending_.exchange(false)) {
      pending_readbacks_ = 0;
      ++duplication_generation_;
    }
    if (paused_) {
      cached_gpu.Reset();
      cached_cpu.reset();
      cached_frame_valid = false;
      last_sample = {};
      last_outcome = DxgiAcquireOutcome::kNone;
      pacer.Reset();
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
      continue;
    }

    const int fps = live_frame_rate_
        ? live_frame_rate_->load(std::memory_order_relaxed) : fps_;
    if (fps != sample_fps) {
      sample_fps = fps;
      LOG_INFO("DXGI: sampling desktop at {} fps", fps);
    }
    // Leave desktop updates pending in DXGI while capping high-refresh outputs,
    // and let blocking AcquireNextFrame phase-lock to DWM VSync when idle or
    // streaming at native refresh.
    const auto pace_plan = ComputeDxgiPacePlan(
        last_outcome, fps, display_refresh_hz_.load(std::memory_order_relaxed));
    if (last_sample != CaptureFramePacer::Clock::time_point{}) {
      if (pace_plan.mode == DxgiPaceMode::kFullFrame) {
        pacer.Wait(last_sample, fps);
      } else if (pace_plan.mode == DxgiPaceMode::kMinInterval) {
        pacer.WaitUntil(last_sample + pace_plan.min_interval);
      } else {
        pacer.Reset();
      }
    } else {
      pacer.Reset();
    }

    if (paused_ || discard_pending_ || !running_) continue;
    if (show_cursor_.load(std::memory_order_relaxed)) cursor_probe_deadline.reset();
    if (cached_generation != duplication_generation_) {
      // A switched or lost output may never deliver another present.
      if (!lost_output || lost_output->generation != duplication_generation_) {
        lost_output.reset();
        losses = {};
      }
      cached_generation = duplication_generation_;
      cached_gpu.Reset();
      cached_cpu.reset();
      cached_frame_valid = false;
      last_desktop_cursor_embedded.reset();
      cursor_probe_deadline.reset();
      last_sample = {};
      last_outcome = DxgiAcquireOutcome::kNone;
      pacer.Reset();
    }
    const auto now = std::chrono::steady_clock::now();
    const auto revision = SharedDxgiCursorState().CursorVisibilityRevision();
    // An IDD can bake the pointer into the last desktop texture. Retire that
    // cached texture when the user helper hides/restores the system cursor;
    // pointer-only updates must not keep replaying its old image.
    const bool refresh = topology_refresh_requested_.exchange(false) ||
                         revision != cursor_revision;
    cursor_revision = revision;
    bool remap_hdr = false;
    if (refresh || now >= next_topology_check) {
      next_topology_check = now + std::chrono::milliseconds(500);
      // ScreenCapturerWin pins the isolated output after the guard has
      // verified it. Do not let the old session follow the IDD first.
      const auto isolation = GetWindowsPrivacyOutputState();
      if (isolation == PrivacyOutputState::transitioning ||
          (isolation == PrivacyOutputState::isolated && follow_single_output_)) {
        lost_output.reset();
        losses = {};
        if (duplication_) ReleaseDuplication();
        continue;
      }
      // Capture callbacks can keep arriving even when the encoder can no
      // longer read their textures. Check the device independently of presents.
      const HRESULT device_status = d3d_device_ ? d3d_device_->GetDeviceRemovedReason() : S_OK;
      const bool recover_frames = RequestedFallback() == ScreenCaptureMethod::Auto &&
          (FAILED(device_status) || (gpu_frames_ && gpu_frames_->HasPersistentReadbackFailure()));
      const bool changed = EnumerateDisplays();
      const int selected = monitor_index_.load();
      const float white_scale =
          selected >= 0 && selected < static_cast<int>(outputs_.size())
              ? ReadHdrWhiteScale(outputs_[selected].Get()) : 0;
      const bool was_hdr = lost_output ? lost_output->hdr : hdr_white_scale_ > 0;
      const bool hdr_changed = was_hdr != (white_scale > 0);
      // A static desktop may never present again after DuplicateOutput.
      // On a healthy, unchanged output keep the pending/valid CPU frame or
      // queue the last clean BGRA image before retiring the NV12 pool.
      const bool same_desktop = duplication_ && !changed && !refresh &&
                                white_scale == hdr_white_scale_;
      if (recover_frames && SUCCEEDED(device_status) && same_desktop &&
          (pending_readbacks_ || (cached_frame_valid && cached_monitor == selected)) &&
          (!cached_gpu || queue_cached_desktop(false))) {
        cpu_readback_monitors_.insert(selected);
        gpu_frames_.reset();
        wmf_demand_.Reset();
        final_refresh_pending = true;
        LOG_WARN("DXGI: switching output {} to CPU readback without rebuilding", selected);
        if (callback_) callback_(nullptr, ScreenCapturer::kBackendReset, 0, 0, "", nullptr);
        continue;
      }
      if (changed || refresh || hdr_changed || recover_frames ||
          (!duplication_ && RequestedFallback() == ScreenCaptureMethod::Auto)) {
        cached_frame_valid = false;
        last_sample = {};
        last_outcome = DxgiAcquireOutcome::kNone;
        pacer.Reset();
        if (recover_frames && cpu_readback_monitors_.insert(selected).second) {
          LOG_WARN("DXGI: rebuilding output {} with CPU readback, device status=0x{:08X}",
                   selected, static_cast<uint32_t>(device_status));
        }
        const auto previous_rotation = rotation_;
        if (!lost_output) ReleaseDuplication();
        const bool ready = CreateDuplicationForMonitor(selected);
        // An invalid duplication leaves the encoder's references intact.
        // A topology notification would force a keyframe on each recovery.
        const bool same_output = lost_output && ready && !changed && !refresh &&
            !hdr_changed && !recover_frames && previous_rotation == rotation_ &&
            was_hdr == (hdr_white_scale_ > 0) && isolation == PrivacyOutputState::inactive;
        if (!same_output) {
          losses = {};
        } else if (losses.Record(now, lost_output->on_release)) {
          LOG_WARN("DXGI: repeated access loss on monitor {} (acquire={}, release={}), "
                   "requesting WGC", selected, losses.acquire, losses.release);
          requested_fallback_ = ScreenCaptureMethod::Wgc;
        }
        lost_output.reset();
        if (!same_output && callback_)
          callback_(nullptr, ScreenCapturer::kDisplayTopologyChanged,
                    0, 0, "", nullptr);
        continue;
      }
      remap_hdr = white_scale != hdr_white_scale_ && hdr_tone_mapper_ &&
                  (cached_frame_valid || pending_readbacks_);
      hdr_white_scale_ = white_scale;
    }
    if (!duplication_ || RequestedFallback() != ScreenCaptureMethod::Auto) {
      cached_frame_valid = false;
      last_sample = {};
      last_outcome = DxgiAcquireOutcome::kNone;
      pacer.Reset();
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
      continue;
    }

    const int frame_monitor = monitor_index_.load();
    DXGI_OUTDUPL_FRAME_INFO frame_info{};
    const auto read_cursor = [&](std::optional<bool> embedded = std::nullopt) {
      const bool compose = show_cursor_.load(std::memory_order_relaxed);
      // A driver can deliver its first desktop image without a pointer update.
      // For a cursor-free stream, only an explicit hardware plane is evidence
      // that a visible pointer is separate from this output's pixels.
      const bool may_contain_cursor = !separate_pointer_visible_.value_or(
          compose && !software_cursor_output_);
      return FrameCursor(display_info_list_[frame_monitor], compose, may_contain_cursor, embedded);
    };
    const auto publish = [&](const FrameCursor& cursor, bool embedded, bool changed) {
      if (last_logged_cursor_embedding_ != static_cast<int>(embedded)) {
        LOG_DEBUG("DXGI cursor: monitor={} VDD={} mouse_update={} "
                  "separate_pointer_visible={} pointer_shape_bytes={} "
                  "compose_cursor={} embedded={}",
                  frame_monitor, software_cursor_output_, frame_info.LastMouseUpdateTime.QuadPart,
                  frame_info.PointerPosition.Visible != FALSE, frame_info.PointerShapeBufferSize,
                  show_cursor_.load(std::memory_order_relaxed), embedded);
        last_logged_cursor_embedding_ = static_cast<int>(embedded);
      }
      cached_cursor = cursor;
      cached_cursor_embedded = embedded;
      cached_monitor = frame_monitor;
      cached_frame_valid = true;
      final_refresh_pending = changed;
      last_delivery = std::chrono::steady_clock::now();
      const auto stream_id = MakeDisplayStreamId(frame_monitor);
      if (callback_ && running_ && !paused_ && !discard_pending_ && !switch_timed_out_)
        deliver(stream_id, embedded);
    };
    // Report only cursor-driven publications to the pacer. A desktop readback
    // was paced when it was submitted, and a static refresh leaves us idle.
    const auto drain_readback = [&]() -> bool {
      const auto& slot = readback_[read_slot_];
      const auto cursor = read_cursor(slot.cursor_embedded);
      bool embedded = false;
      const HRESULT hr = ConvertFrame(slot.texture.Get(), frame_monitor, cursor,
                                      &embedded, cursor_compositor);
      if (hr == DXGI_ERROR_WAS_STILL_DRAWING) {
        // An idle desktop may never submit another copy. Submit outstanding
        // work and retry this same slot at the next tick without blocking.
        d3d_context_->Flush();
        return false;
      }
      read_slot_ = 1 - read_slot_;
      --pending_readbacks_;
      cached_frame_valid = SUCCEEDED(hr);
      if (cached_frame_valid) {
        const bool cursor_refresh = slot.cursor_refresh;
        cached_cpu.reset();
        publish(cursor, embedded, true);
        return cursor_refresh;
      }
      return false;
    };
    const auto deliver_cached = [&](bool pointer_shape_changed) -> bool {
      // Drain before the static refresh gate. A timeout or pointer-only
      // acquire may be the first opportunity to deliver the last present.
      if (pending_readbacks_) {
        return drain_readback();
      }
      if (!cached_frame_valid || cached_monitor != frame_monitor || !callback_) return false;
      const auto& last_read = readback_[1 - read_slot_];
      // Pointer-only updates can change the hardware plane while these desktop
      // pixels stay unchanged. Keep the embedding of the source texture.
      const auto cursor = read_cursor(cached_gpu ? cached_cursor.already_embedded
                                                : last_read.cursor_embedded);
      const bool redraw = !cursor.SameImageAs(cached_cursor) ||
                          (cursor.draw && pointer_shape_changed);
      const bool refresh_pointer = refresh_pointer_.load(std::memory_order_relaxed) &&
          (pointer_shape_changed || CursorImageChanged(cached_cursor.info, cursor.info));
      const bool need_cpu = cached_gpu && wmf_demand_ && wmf_demand_->PrefersCpu();
      // A throttled viewer may have missed the last present. Offer it once
      // after a 15 fps preview period, then use the idle cadence.
      const bool constant_fps = constant_frame_rate_.load(std::memory_order_relaxed);
      const auto idle_interval = constant_fps
          ? std::chrono::nanoseconds(1000000000LL / (std::clamp)(fps, 1, 240))
          : std::chrono::duration_cast<std::chrono::nanoseconds>(kIdleRefreshInterval);
      const auto interval = final_refresh_pending
          ? std::chrono::duration_cast<std::chrono::nanoseconds>(kFinalFrameRefreshDelay)
          : idle_interval;
      if (!redraw && !refresh_pointer && !need_cpu && std::chrono::steady_clock::now() - last_delivery < interval)
        return false;
      if (cached_gpu && ((redraw && cursor.draw) || need_cpu)) {
        return queue_cached_desktop(redraw || refresh_pointer) && drain_readback();
      }
      bool embedded = cached_cursor_embedded;
      if (!cached_gpu && (redraw || (cursor.draw && !embedded))) {
        const HRESULT hr = ConvertFrame(last_read.texture.Get(), frame_monitor,
                                        cursor, &embedded, cursor_compositor);
        if (FAILED(hr)) {
          if (hr != DXGI_ERROR_WAS_STILL_DRAWING) cached_frame_valid = false;
          return false;
        }
        cached_cpu.reset();
      }
      publish(cursor, embedded, redraw || refresh_pointer);
      return redraw || refresh_pointer;
    };
    Microsoft::WRL::ComPtr<IDXGIResource> desktop_resource;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> acquired_tex;
    const auto request_wgc_fallback = [&](bool cursor = false) {
      acquired_tex.Reset();
      desktop_resource.Reset();
      ReleaseAcquiredFrame();
      pending_readbacks_ = 0;
      cached_frame_valid = false;
      cursor_fallback_ = cursor;
      requested_fallback_ = ScreenCaptureMethod::Wgc;
      if (callback_)
        callback_(nullptr, ScreenCapturer::kBackendReset, 0, 0, "", nullptr);
    };
    const auto submit_desktop = [&](ID3D11Texture2D* texture, const FrameCursor& cursor) -> bool {
      cached_gpu.Reset();
      if (!cursor.draw && gpu_frames_ && (!wmf_demand_ || wmf_demand_->TryNative()))
        cached_gpu = gpu_frames_->Convert(texture);
      const bool submitted = cached_gpu || QueueReadback(texture, cursor.already_embedded);
      acquired_tex.Reset();
      desktop_resource.Reset();
      // All GPU reads of the acquired surface have been submitted. Release it
      // before mapping, converting, or calling back with either staging slot.
      if (!release_frame()) return false;
      if (!submitted) {
        pending_readbacks_ = 0;
        cached_frame_valid = false;
        return false;
      }
      if (cached_gpu) {
        pending_readbacks_ = 0;  // This newer native frame supersedes queued CPU frames.
        cached_cpu.reset();
        publish(cursor, cursor.already_embedded, true);
      } else if (pending_readbacks_ == 2 || !cached_frame_valid) {
        drain_readback();
      }
      return true;
    };
    if (remap_hdr) {
      // An idle desktop may never present again after the brightness slider stops.
      // Replace both queued readbacks and the published cache using the retained FP16 input.
      const HRESULT result = hdr_tone_mapper_->Remap(d3d_context_.Get(), hdr_white_scale_);
      if (FAILED(result)) {
        LOG_WARN("DXGI: HDR conversion unavailable, hr=0x{:08X}", static_cast<uint32_t>(result));
        last_outcome = DxgiAcquireOutcome::kError;
        request_wgc_fallback();
        continue;
      }
      pending_readbacks_ = 0;
      cached_frame_valid = false;
      last_sample = CaptureFramePacer::Clock::now();
      last_outcome = submit_desktop(hdr_tone_mapper_->Output(),
                                    read_cursor(last_desktop_cursor_embedded))
                         ? DxgiAcquireOutcome::kPresented
                         : DxgiAcquireOutcome::kError;
      continue;
    }
    DxgiAcquireTimeoutInput timeout_input{};
    timeout_input.last_outcome = last_outcome;
    timeout_input.has_pending_readback = pending_readbacks_ > 0;
    timeout_input.cached_frame_valid =
        cached_frame_valid && cached_monitor == frame_monitor;
    timeout_input.final_refresh_pending = final_refresh_pending;
    timeout_input.now = CaptureFramePacer::Clock::now();
    timeout_input.next_topology_check = next_topology_check;
    timeout_input.last_delivery = last_delivery;
    timeout_input.final_refresh_delay = kFinalFrameRefreshDelay;
    timeout_input.idle_refresh_interval =
        constant_frame_rate_.load(std::memory_order_relaxed)
            ? std::chrono::milliseconds((std::max)(1, 1000 / (std::clamp)(fps, 1, 240)))
            : std::chrono::duration_cast<std::chrono::milliseconds>(kIdleRefreshInterval);
    const uint32_t acquire_timeout_ms =
        ComputeDxgiAcquireTimeoutMs(timeout_input);
    const HRESULT hr = duplication_->AcquireNextFrame(
        acquire_timeout_ms, &frame_info, desktop_resource.GetAddressOf());
    last_sample = CaptureFramePacer::Clock::now();
    frame_acquired_ = SUCCEEDED(hr);
    // Pause followed by Resume can invalidate the sample while DXGI waits.
    if (!running_ || paused_ || discard_pending_ || switch_timed_out_ ||
        cached_generation != duplication_generation_) {
      desktop_resource.Reset();
      release_frame();
      last_outcome = DxgiAcquireOutcome::kNone;
      continue;
    }
    if (cursor_probe_deadline && last_sample >= *cursor_probe_deadline &&
        (hr == DXGI_ERROR_WAIT_TIMEOUT || (SUCCEEDED(hr) && !frame_info.LastPresentTime.QuadPart))) {
      LOG_INFO("DXGI: no confirmed cursor-free desktop before timeout on monitor {}", frame_monitor);
      request_wgc_fallback(true);
      continue;
    }
    if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
      // DXGI explicitly reports an unchanged desktop. Re-emit only a frame
      // successfully acquired for this monitor to keep delivering static frames.
      last_outcome = deliver_cached(false) ? DxgiAcquireOutcome::kCursorFrame
                                           : DxgiAcquireOutcome::kTimeout;
      continue;
    }
    // Never replay a cached image after an acquisition/conversion failure or
    // a backend rebuild. Display recovery retains the session privacy state.
    if (FAILED(hr)) {
      cached_frame_valid = false;
      last_outcome = DxgiAcquireOutcome::kError;
      if (hr != DXGI_ERROR_ACCESS_LOST) {
        LOG_ERROR("DXGI: AcquireNextFrame failed, hr=0x{:08X}", static_cast<uint32_t>(hr));
      }
      invalidate_duplication(hr, false);
      continue;
    }

    if (frame_info.LastMouseUpdateTime.QuadPart != 0)
      separate_pointer_visible_ = frame_info.PointerPosition.Visible != FALSE;

    // A successful acquire can contain only a cursor update. It is not a new
    // desktop image; in particular, do not seed a newly rebuilt capture with
    // its surface. Keep the last confirmed desktop until a present arrives.
    if (frame_info.LastPresentTime.QuadPart == 0) {
      if (!release_frame()) {
        cached_frame_valid = false;
        last_outcome = DxgiAcquireOutcome::kError;
      } else {
        last_outcome = deliver_cached(frame_info.PointerShapeBufferSize != 0)
                           ? DxgiAcquireOutcome::kCursorFrame
                           : DxgiAcquireOutcome::kCursorOnly;
      }
      continue;
    }
    if (!desktop_resource || FAILED(desktop_resource.As(&acquired_tex))) {
      pending_readbacks_ = 0;
      cached_frame_valid = false;
      last_outcome = DxgiAcquireOutcome::kError;
      release_frame();
      continue;
    }

    const auto cursor = read_cursor();
    if (!show_cursor_.load(std::memory_order_relaxed) && cursor.already_embedded) {
      if (!software_cursor_output_) {
        // GetCursorInfo and the last DXGI pointer update are not atomic.
        // A transient hidden plane can overlap the first visible OS cursor.
        // Never publish the ambiguous desktop. Wait for a clean present,
        // with a single deadline even if more hidden updates arrive.
        if (!cursor_probe_deadline) {
          const int grace_ms = separate_pointer_visible_.has_value() ? 120 : 500;
          cursor_probe_deadline = last_sample + std::chrono::milliseconds(grace_ms);
          LOG_DEBUG("DXGI: waiting for a clean cursor-free present on monitor {} ({} ms)",
                    frame_monitor, grace_ms);
        }
        if (last_sample < *cursor_probe_deadline) {
          pending_readbacks_ = 0;
          cached_frame_valid = false;
          release_frame();
          last_outcome = DxgiAcquireOutcome::kPresented;
          continue;
        }
      }
      // DXGI cannot remove a software pointer. Do not publish this texture or
      // queue it for an idle repeat. WGC can explicitly exclude the pointer.
      LOG_INFO("DXGI: requesting cursor-free capture for monitor {}", frame_monitor);
      last_outcome = DxgiAcquireOutcome::kError;
      request_wgc_fallback(true);
      continue;
    }
    if (cursor_probe_deadline)
      LOG_DEBUG("DXGI: confirmed cursor-free present on monitor {}", frame_monitor);
    cursor_probe_deadline.reset();
    ID3D11Texture2D* sdr_texture = acquired_tex.Get();
    if (hdr_tone_mapper_) {
      const HRESULT result = hdr_tone_mapper_->Convert(
          d3d_context_.Get(), sdr_texture, hdr_white_scale_);
      if (FAILED(result)) {
        LOG_WARN("DXGI: HDR conversion unavailable, hr=0x{:08X}", static_cast<uint32_t>(result));
        last_outcome = DxgiAcquireOutcome::kError;
        request_wgc_fallback();
        continue;
      }
      sdr_texture = hdr_tone_mapper_->Output();
    }

    last_desktop_cursor_embedded = cursor.already_embedded;
    last_outcome = submit_desktop(sdr_texture, cursor)
                       ? DxgiAcquireOutcome::kPresented
                       : DxgiAcquireOutcome::kError;
  }
}

}  // namespace crossdesk
