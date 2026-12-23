#include "dxgi_nv12_frames.h"

#include <d3d10.h>
#include <d3dcompiler.h>
#include <libyuv.h>

#include <algorithm>
#include <chrono>
#include <utility>

#include "capture_frame_pacer.h"
#include "rd_log.h"

namespace crossdesk {
using Microsoft::WRL::ComPtr;

namespace {
constexpr unsigned kReadbackFailureLimit = 3;

// Some Intel video processors sample only the left column of each 2x2
// block, turning ClearType subpixels into colored strokes. Write limited
// range BT.601 directly to NV12 with full-resolution Y and centered UV.
constexpr char kBgraToNv12[] = R"hlsl(
Texture2D<float4> desktop : register(t0);

float4 FullscreenTriangle(uint vertex : SV_VertexID) : SV_Position {
  return float4(float2((vertex << 1) & 2, vertex & 2) * float2(2, -2)
                    + float2(-1, 1), 0, 1);
}

float Luma(float4 position : SV_Position) : SV_Target {
  float3 rgb = desktop.Load(int3(int2(position.xy), 0)).rgb;
  return (dot(rgb, float3(65.481, 128.553, 24.966)) + 16.0) / 255.0;
}

float2 Chroma(float4 position : SV_Position) : SV_Target {
  int3 p = int3(int2(position.xy) * 2, 0);
  float3 rgb = (desktop.Load(p).rgb +
                desktop.Load(p, int2(1, 0)).rgb +
                desktop.Load(p, int2(0, 1)).rgb +
                desktop.Load(p, int2(1, 1)).rgb) * 0.25;
  float u = dot(rgb, float3(-37.797, -74.203, 112.0));
  float v = dot(rgb, float3(112.0, -93.786, -18.214));
  return (float2(u, v) + 128.0) / 255.0;
}
)hlsl";
}  // namespace

bool WmfCaptureDemand::TryNative() {
  if (encoders_.load()) return true;
  auto retry = retry_after_.load();
  if (!retry) return true;
  const auto now = GetTickCount64();
  // Allow a new viewer/codec to discover native input while CPU consumers
  // continue using the original BGRA readback path between probes.
  return now >= retry && retry_after_.compare_exchange_strong(retry, now + 2000);
}

// Shared by the capture slots, but not by the derived textures. Bound the
// retained viewport sizes when independent viewers resize their windows.
struct DxgiNv12Scaler {
  struct Size {
    UINT width = 0, height = 0;
    std::unique_ptr<DxgiNv12Frames> outputs;
  };
  std::mutex mutex;
  std::array<Size, 2> sizes;
  size_t next = 0;
};

const MiniRtcNativeVideoFrame* DxgiNv12Frame::Scale(void* owner, uint32_t width,
                                                    uint32_t height) {
  auto& slot = *static_cast<DxgiNv12Frame*>(owner);
  if (!width || !height || ((width | height) & 1) ||
      width > slot.frame_.width || height > slot.frame_.height || !slot.scaler_)
    return nullptr;
  auto& scaler = *slot.scaler_;
  std::lock_guard lock(scaler.mutex);
  DxgiNv12Frames* outputs = nullptr;
  for (auto& size : scaler.sizes) {
    if (size.width == width && size.height == height)
      outputs = size.outputs.get();
  }
  if (!outputs) {
    ComPtr<ID3D11Device> device;
    slot.texture_->GetDevice(&device);
    auto& size = scaler.sizes[scaler.next];
    scaler.next = (scaler.next + 1) % scaler.sizes.size();
    size = {width, height, std::make_unique<DxgiNv12Frames>(
                               device.Get(), nullptr, slot.readback_failures_)};
    outputs = size.outputs.get();
  }
  if (slot.key_->AcquireSync(0, 100) != S_OK) return nullptr;
  auto scaled = outputs->Convert(slot.texture_.Get(), width, height);
  if (FAILED(slot.key_->ReleaseSync(0)) || !scaled) return nullptr;
  return scaled.Detach()->Descriptor();
}

ULONG DxgiNv12Frame::Release() {
  const ULONG refs = --refs_;
  if (!refs) delete this;
  return refs;
}

bool DxgiNv12Frame::Init(ID3D11Device* device, ID3D11VideoDevice* video,
                         ID3D11VideoProcessorEnumerator* enumerator, UINT width,
                         UINT height, ID3D11Device* consumer_device) {
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = width;
  desc.Height = height;
  desc.Format = DXGI_FORMAT_NV12;
  desc.ArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
  desc.BindFlags = D3D11_BIND_RENDER_TARGET;
  desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
  ComPtr<IDXGIResource> dxgi;
  HANDLE handle = nullptr;
  ComPtr<ID3D11Texture2D> output_texture;
  if (FAILED(device->CreateTexture2D(&desc, nullptr, &output_texture)) ||
      FAILED(output_texture.As(&output_key_)) || FAILED(output_texture.As(&dxgi)) ||
      FAILED(dxgi->GetSharedHandle(&handle)) || !handle)
    return false;
  if (video) {
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC view{};
    view.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    if (FAILED(video->CreateVideoProcessorOutputView(
            output_texture.Get(), enumerator, &view, &output_)))
      return false;
  } else {
    // D3D11 selects the plane of an NV12 texture by the view format.
    D3D11_RENDER_TARGET_VIEW_DESC view{};
    view.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    view.Format = DXGI_FORMAT_R8_UNORM;
    if (FAILED(device->CreateRenderTargetView(output_texture.Get(), &view,
                                              &y_target_)))
      return false;
    view.Format = DXGI_FORMAT_R8G8_UNORM;
    if (FAILED(device->CreateRenderTargetView(output_texture.Get(), &view,
                                              &uv_target_)))
      return false;
  }
  // Each device uses its own interface to the mutex on the shared NV12 slot.
  if (consumer_device) {
    if (FAILED(consumer_device->OpenSharedResource(handle, IID_PPV_ARGS(&texture_))) ||
        FAILED(texture_.As(&key_)))
      return false;
  } else {
    texture_ = std::move(output_texture);
    key_ = output_key_;
  }
  frame_.struct_size = sizeof(frame_);
  frame_.type = MiniRtcNativeVideoFrameD3D11Nv12;
  frame_.width = width;
  frame_.height = height;
  frame_.payload.d3d11_nv12 = {texture_.Get(), handle};
  frame_.owner = this;
  frame_.retain = [](void* p) { static_cast<DxgiNv12Frame*>(p)->AddRef(); };
  frame_.release = [](void* p) { static_cast<DxgiNv12Frame*>(p)->Release(); };
  frame_.copy_to_nv12 = &Readback;
  feedback_ = minirtc::D3D11CaptureFeedback::Find(consumer_device ? consumer_device : device);
  return true;
}

int DxgiNv12Frame::Readback(void* owner, uint8_t* destination, size_t size) {
  auto& slot = *static_cast<DxgiNv12Frame*>(owner);
  const UINT w = slot.frame_.width, h = slot.frame_.height;
  const size_t pixels = static_cast<size_t>(w) * h;
  if (!destination || size < pixels + pixels / 2) return -1;
  if (slot.feedback_) slot.feedback_->RequestCpuFrames();
  // A software fallback can receive an already queued GPU frame. Bound
  // contention and GPU readiness together, including concurrent viewers.
  using Clock = std::chrono::steady_clock;
  const auto deadline = Clock::now() + std::chrono::milliseconds(16);
  const auto failed = [&](HRESULT hr) {
    if (slot.readback_failures_->fetch_add(1, std::memory_order_relaxed) + 1 ==
        kReadbackFailureLimit) {
      LOG_WARN("DXGI: repeated native NV12 readback failure, size={}x{}, hr=0x{:08X}",
               w, h, static_cast<uint32_t>(hr));
    }
    return -1;
  };
  std::unique_lock lock(slot.readback_mutex_, deadline);
  if (!lock) return failed(DXGI_ERROR_WAS_STILL_DRAWING);
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  slot.texture_->GetDevice(&device);
  device->GetImmediateContext(&context);
  if (!slot.staging_) {
    D3D11_TEXTURE2D_DESC desc{};
    slot.texture_->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = desc.MiscFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    const HRESULT hr = device->CreateTexture2D(&desc, nullptr, &slot.staging_);
    if (FAILED(hr)) return failed(hr);
  }
  // A retained frame is immutable. Retrying Map on the same copy lets a
  // slow transfer finish even when every new copy would exceed the budget.
  HRESULT hr;
  if (!slot.staging_copy_submitted_) {
    const auto remaining =
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
    if (remaining.count() < 0) return failed(DXGI_ERROR_WAS_STILL_DRAWING);
    hr = slot.key_->AcquireSync(0, static_cast<DWORD>(remaining.count()));
    if (hr != S_OK) return failed(hr);
    context->CopyResource(slot.staging_.Get(), slot.texture_.Get());
    hr = slot.key_->ReleaseSync(0);
    if (FAILED(hr)) return failed(hr);
    slot.staging_copy_submitted_ = true;
  }
  D3D11_MAPPED_SUBRESOURCE map{};
  for (bool flush = true;; flush = false) {
    hr = context->Map(slot.staging_.Get(), 0, D3D11_MAP_READ,
                      D3D11_MAP_FLAG_DO_NOT_WAIT, &map);
    if (hr != DXGI_ERROR_WAS_STILL_DRAWING) break;
    // Submit the copy even if the first poll already exhausted the budget.
    if (flush) context->Flush();
    if (Clock::now() >= deadline) return failed(hr);
    if (!flush) {
      // Sleep(1) can consume the entire budget at the default Windows tick.
      thread_local CaptureFramePacer poll;
      poll.WaitUntil((std::min)(deadline, Clock::now() + std::chrono::microseconds(500)));
    }
  }
  if (FAILED(hr)) {
    slot.staging_copy_submitted_ = false;
    slot.staging_.Reset();
    return failed(hr);
  }
  const auto* y = static_cast<const uint8_t*>(map.pData);
  const int result = libyuv::NV12Copy(
      y, map.RowPitch, y + size_t(map.RowPitch) * h, map.RowPitch, destination,
      w, destination + pixels, w, w, h);
  context->Unmap(slot.staging_.Get(), 0);
  if (result != 0) return failed(E_FAIL);
  slot.readback_failures_->store(0, std::memory_order_relaxed);
  return 0;
}

bool DxgiNv12Frames::InitBgraShaders() {
  const auto compile = [](const char* entry, const char* profile,
                          ID3DBlob** code) {
    return D3DCompile(kBgraToNv12, sizeof(kBgraToNv12) - 1, nullptr, nullptr,
                      nullptr, entry, profile, 0, 0, code, nullptr);
  };
  ComPtr<ID3DBlob> vertex;
  if (FAILED(device_->CreateShaderResourceView(source_.Get(), nullptr,
                                                &bgra_view_)) ||
      FAILED(compile("FullscreenTriangle", "vs_4_0", &vertex)) ||
      FAILED(device_->CreateVertexShader(vertex->GetBufferPointer(),
                                          vertex->GetBufferSize(), nullptr,
                                          &vertex_shader_)))
    return false;
  const auto create_pixel_shader = [&](const char* entry,
                                       ID3D11PixelShader** shader) {
    ComPtr<ID3DBlob> code;
    return SUCCEEDED(compile(entry, "ps_4_0", &code)) &&
           SUCCEEDED(device_->CreatePixelShader(code->GetBufferPointer(),
                                                 code->GetBufferSize(), nullptr,
                                                 shader));
  };
  return create_pixel_shader("Luma", &y_shader_) &&
         create_pixel_shader("Chroma", &uv_shader_);
}

void DxgiNv12Frames::DrawNv12(const DxgiNv12Frame& slot) {
  context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  context_->VSSetShader(vertex_shader_.Get(), nullptr, 0);
  context_->PSSetShaderResources(0, 1, bgra_view_.GetAddressOf());
  const auto draw = [&](ID3D11RenderTargetView* target,
                        ID3D11PixelShader* shader, float scale) {
    const D3D11_VIEWPORT viewport{0, 0, source_width_ * scale,
                                  source_height_ * scale, 0, 1};
    context_->RSSetViewports(1, &viewport);
    context_->OMSetRenderTargets(1, &target, nullptr);
    context_->PSSetShader(shader, nullptr, 0);
    context_->Draw(3, 0);
  };
  draw(slot.y_target_.Get(), y_shader_.Get(), 1.0f);
  draw(slot.uv_target_.Get(), uv_shader_.Get(), 0.5f);
  ID3D11ShaderResourceView* no_input = nullptr;
  context_->PSSetShaderResources(0, 1, &no_input);
  context_->OMSetRenderTargets(0, nullptr, nullptr);
}

bool DxgiNv12Frames::Init(const D3D11_TEXTURE2D_DESC& desc, UINT width,
                          UINT height) {
  device_->GetImmediateContext(&context_);
  ComPtr<ID3D10Multithread> multithread;
  if (FAILED(context_.As(&multithread))) return false;
  // Software/scaled consumers can materialize a retained frame on another
  // thread.
  multithread->SetMultithreadProtected(TRUE);
  source_width_ = desc.Width;
  source_height_ = desc.Height;
  if (desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM) {
    const bool intel = minirtc::D3D11AdapterVendorId(device_.Get()) ==
                       minirtc::kIntelAdapterVendorId;
    auto source_desc = desc;
    source_desc.Usage = D3D11_USAGE_DEFAULT;
    source_desc.CPUAccessFlags = source_desc.MiscFlags = 0;
    source_desc.BindFlags = intel ? D3D11_BIND_SHADER_RESOURCE
                                  : D3D11_BIND_RENDER_TARGET;
    if (FAILED(device_->CreateTexture2D(&source_desc, nullptr, &source_)))
      return false;
    scaler_ = std::make_shared<DxgiNv12Scaler>();
    if (intel) return InitBgraShaders();
  }

  // Keep the video processor for other adapters and NV12 scaling.
  if (FAILED(device_.As(&video_)) || FAILED(context_.As(&video_context_)))
    return false;
  D3D11_VIDEO_PROCESSOR_CONTENT_DESC content{};
  content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
  content.InputWidth = desc.Width;
  content.InputHeight = desc.Height;
  content.OutputWidth = width;
  content.OutputHeight = height;
  content.InputFrameRate = content.OutputFrameRate = {60, 1};
  content.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
  UINT input = 0, output = 0;
  if (FAILED(video_->CreateVideoProcessorEnumerator(&content, &enumerator_)) ||
      FAILED(enumerator_->CheckVideoProcessorFormat(desc.Format, &input)) ||
      !(input & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT) ||
      FAILED(
          enumerator_->CheckVideoProcessorFormat(DXGI_FORMAT_NV12, &output)) ||
      !(output & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT) ||
      FAILED(video_->CreateVideoProcessor(enumerator_.Get(), 0, &processor_)))
    return false;

  if (source_) {
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC view{};
    view.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    if (FAILED(video_->CreateVideoProcessorInputView(
            source_.Get(), enumerator_.Get(), &view, &input_)))
      return false;
  }
  D3D11_VIDEO_PROCESSOR_COLOR_SPACE rgb{}, yuv{};
  rgb.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
  yuv.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
  yuv.YCbCr_Matrix = 0;  // BT.601, matching libyuv::ARGBToNV12.
  video_context_->VideoProcessorSetStreamColorSpace(
      processor_.Get(), 0, desc.Format == DXGI_FORMAT_NV12 ? &yuv : &rgb);
  video_context_->VideoProcessorSetOutputColorSpace(processor_.Get(), &yuv);
  video_context_->VideoProcessorSetStreamFrameFormat(
      processor_.Get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
  const RECT src{0, 0, static_cast<LONG>(desc.Width),
                 static_cast<LONG>(desc.Height)};
  const RECT dst{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
  video_context_->VideoProcessorSetStreamSourceRect(processor_.Get(), 0, TRUE,
                                                    &src);
  video_context_->VideoProcessorSetStreamDestRect(processor_.Get(), 0, TRUE,
                                                  &dst);
  video_context_->VideoProcessorSetOutputTargetRect(processor_.Get(), TRUE,
                                                    &dst);
  video_context_->VideoProcessorSetStreamAutoProcessingMode(processor_.Get(), 0,
                                                            FALSE);
  return true;
}

std::unique_ptr<DxgiNv12Frames> DxgiNv12Frames::CreateForCapture(
    ID3D11Device* device, UINT vendor_id, ComPtr<WmfCaptureDemand>& demand,
    ID3D11Device* consumer) {
  demand.Reset();
  // GDI passes a separate consumer device. Keep its AMD path on CPU until
  // NV12 sharing and keyed-mutex handoff across devices are validated there.
  if (vendor_id == minirtc::kIntelAdapterVendorId ||
      (!consumer && minirtc::UsesCaptureAdapterMft(vendor_id))) {
    auto feedback = Microsoft::WRL::Make<WmfCaptureDemand>();
    if (!feedback ||
        FAILED((consumer ? consumer : device)->SetPrivateDataInterface(
            __uuidof(minirtc::D3D11CaptureFeedback), feedback.Get())))
      return nullptr;
    demand = std::move(feedback);
    return std::make_unique<DxgiNv12Frames>(device, consumer);
  }
#if USE_CUDA
  if (vendor_id == 0x10DE) return std::make_unique<DxgiNv12Frames>(device, consumer);
#endif
  return nullptr;
}

bool DxgiNv12Frames::HasAvailableOutput() const {
  if (disabled_ || HasPersistentReadbackFailure()) return false;
  return std::any_of(slots_.begin(), slots_.end(), [](const auto& slot) {
    return !slot || slot->refs_.load() == 1;
  });
}

bool DxgiNv12Frames::HasPersistentReadbackFailure() const {
  return readback_failures_->load(std::memory_order_relaxed) >= kReadbackFailureLimit;
}

HRESULT DxgiNv12Frames::ProcessFrame(ID3D11Texture2D* texture,
                                    const DxgiNv12Frame& slot) {
  if (source_) context_->CopyResource(source_.Get(), texture);
  if (bgra_view_) {
    DrawNv12(slot);
    return S_OK;
  }
  ComPtr<ID3D11VideoProcessorInputView> view = input_;
  if (!view) {
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC desc{};
    desc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    const HRESULT hr = video_->CreateVideoProcessorInputView(
        texture, enumerator_.Get(), &desc, &view);
    if (FAILED(hr)) return hr;
  }
  D3D11_VIDEO_PROCESSOR_STREAM stream{};
  stream.Enable = TRUE;
  stream.pInputSurface = view.Get();
  return video_context_->VideoProcessorBlt(processor_.Get(), slot.output_.Get(),
                                            0, 1, &stream);
}

ComPtr<DxgiNv12Frame> DxgiNv12Frames::Convert(ID3D11Texture2D* desktop) {
  D3D11_TEXTURE2D_DESC desc{};
  desktop->GetDesc(&desc);
  if (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM ||
      ((desc.Width | desc.Height) & 1))
    return {};
  return Convert(desktop, desc.Width, desc.Height);
}

ComPtr<DxgiNv12Frame> DxgiNv12Frames::Convert(ID3D11Texture2D* texture,
                                              UINT width, UINT height) {
  if (disabled_) return {};
  D3D11_TEXTURE2D_DESC desc{};
  texture->GetDesc(&desc);
  if (context_ &&
      (source_width_ != desc.Width || source_height_ != desc.Height))
    *this = DxgiNv12Frames(device_.Get(), consumer_device_.Get(), readback_failures_);
  if (!context_ && !Init(desc, width, height)) {
    disabled_ = true;
    LOG_WARN(
        "DXGI: BGRA to NV12 video processing unavailable; using CPU "
        "conversion");
    return {};
  }
  for (auto& slot : slots_) {
    if (!slot) {
      slot.Attach(new DxgiNv12Frame);
      if (!slot->Init(device_.Get(), video_.Get(), enumerator_.Get(), width,
                      height, consumer_device_.Get())) {
        disabled_ = true;
        LOG_WARN("DXGI: shared NV12 output unavailable; using CPU conversion");
        return {};
      }
      slot->scaler_ = scaler_;
      slot->readback_failures_ = readback_failures_;
      if (scaler_)
        slot->frame_.payload.d3d11_nv12.scale = &DxgiNv12Frame::Scale;
    }
    // Only the pool's reference remains when all asynchronous consumers are
    // done.
    if (slot->refs_.load() != 1) continue;
    const HRESULT acquired = slot->output_key_->AcquireSync(0, 0);
    if (acquired == WAIT_TIMEOUT) continue;
    if (acquired != S_OK) {
      // A failed or abandoned mutex can leave the shared surface unusable.
      // Fall back to CPU conversion as on a failed ReleaseSync.
      disabled_ = true;
      LOG_WARN("DXGI: acquiring the shared NV12 surface failed ({:#x}); using CPU conversion",
               static_cast<unsigned>(acquired));
      return {};
    }
    // The pool owns the slot exclusively until the new frame is published.
    slot->staging_copy_submitted_ = false;
    const HRESULT blt = ProcessFrame(texture, *slot.Get());
    const HRESULT released = slot->output_key_->ReleaseSync(0);
    if (FAILED(blt) || FAILED(released)) {
      disabled_ = true;
      LOG_WARN(
          "DXGI: NV12 video processing failed ({:#x}, {:#x}); using CPU "
          "conversion",
          static_cast<unsigned>(blt), static_cast<unsigned>(released));
      return {};
    }
    return slot;
  }
  return {};
}

}  // namespace crossdesk
