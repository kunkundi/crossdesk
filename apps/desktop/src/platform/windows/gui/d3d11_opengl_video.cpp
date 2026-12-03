#include "d3d11_opengl_video.h"

#include <d3d11.h>
#include <wrl/client.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/wglext.h>

#include <array>
#include <string_view>

namespace crossdesk {
using Microsoft::WRL::ComPtr;

namespace {
constexpr size_t kSharedSlotCount = 3;

template <typename T>
T WglExtension(const char* name) {
  const auto address = wglGetProcAddress(name);
  const auto value = reinterpret_cast<uintptr_t>(address);
  return value > 3 && address != reinterpret_cast<PROC>(-1)
             ? reinterpret_cast<T>(address)
             : nullptr;
}
}  // namespace

struct D3D11OpenGlVideo::Impl {
  struct SharedSlot {
    ComPtr<ID3D11Texture2D> texture_d3d;
    GLuint texture_gl = 0;
    HANDLE object = nullptr;
    bool locked = false;
    bool configured = false;
  };

  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> immediate;
  ComPtr<ID3D11VideoDevice> video;
  ComPtr<ID3D11VideoContext> context;
  ComPtr<ID3D11VideoProcessorEnumerator> enumerator;
  ComPtr<ID3D11VideoProcessor> processor;
  ComPtr<ID3D11Texture2D> converted;
  ComPtr<ID3D11VideoProcessorOutputView> view;
  ComPtr<ID3D11Query> copy_done;
  std::array<SharedSlot, kSharedSlotCount> slots;
  size_t next_slot = 0;
  UINT source_width = 0, source_height = 0, width = 0, height = 0;
  HANDLE interop = nullptr;
  PFNWGLDXCLOSEDEVICENVPROC close = nullptr;
  PFNWGLDXUNREGISTEROBJECTNVPROC unregister_object = nullptr;
  PFNWGLDXLOCKOBJECTSNVPROC lock = nullptr;
  PFNWGLDXUNLOCKOBJECTSNVPROC unlock = nullptr;

  bool Initialize(ID3D11Device* source_device, UINT sw, UINT sh, UINT w,
                  UINT h) {
    auto extensions = WglExtension<PFNWGLGETEXTENSIONSSTRINGARBPROC>(
        "wglGetExtensionsStringARB");
    if (!extensions || !wglGetCurrentDC()) return false;
    const char* list = extensions(wglGetCurrentDC());
    if (!list || std::string_view(list).find("WGL_NV_DX_interop2") ==
                     std::string_view::npos)
      return false;
    auto open = WglExtension<PFNWGLDXOPENDEVICENVPROC>("wglDXOpenDeviceNV");
    auto register_object =
        WglExtension<PFNWGLDXREGISTEROBJECTNVPROC>("wglDXRegisterObjectNV");
    close = WglExtension<PFNWGLDXCLOSEDEVICENVPROC>("wglDXCloseDeviceNV");
    unregister_object =
        WglExtension<PFNWGLDXUNREGISTEROBJECTNVPROC>("wglDXUnregisterObjectNV");
    lock = WglExtension<PFNWGLDXLOCKOBJECTSNVPROC>("wglDXLockObjectsNV");
    unlock = WglExtension<PFNWGLDXUNLOCKOBJECTSNVPROC>("wglDXUnlockObjectsNV");
    if (!open || !close || !register_object || !unregister_object || !lock ||
        !unlock)
      return false;
    device = source_device;
    // Open fails cleanly when WGL and the decoder use incompatible adapters.
    interop = open(device.Get());
    if (!interop) return false;
    device->GetImmediateContext(&immediate);
    if (FAILED(device.As(&video)) || FAILED(immediate.As(&context)))
      return false;

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC content{};
    content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    content.InputWidth = source_width = sw;
    content.InputHeight = source_height = sh;
    content.OutputWidth = width = w;
    content.OutputHeight = height = h;
    content.InputFrameRate = content.OutputFrameRate = {60, 1};
    content.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
    if (FAILED(video->CreateVideoProcessorEnumerator(&content, &enumerator)) ||
        FAILED(video->CreateVideoProcessor(enumerator.Get(), 0, &processor)))
      return false;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = w;
    desc.Height = h;
    desc.ArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC view_desc{};
    view_desc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &converted)) ||
        FAILED(video->CreateVideoProcessorOutputView(
            converted.Get(), enumerator.Get(), &view_desc, &view)))
      return false;
    desc.BindFlags |= D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
    D3D11_QUERY_DESC query_desc{D3D11_QUERY_EVENT, 0};
    if (FAILED(device->CreateQuery(&query_desc, &copy_done))) return false;
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE rgb{};
    rgb.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
    context->VideoProcessorSetOutputColorSpace(processor.Get(), &rgb);
    context->VideoProcessorSetStreamFrameFormat(processor.Get(), 0,
                                                content.InputFrameFormat);
    context->VideoProcessorSetStreamAutoProcessingMode(processor.Get(), 0,
                                                       FALSE);
    for (auto& slot : slots) {
      if (FAILED(device->CreateTexture2D(&desc, nullptr, &slot.texture_d3d)))
        return false;
      glGenTextures(1, &slot.texture_gl);
      if (!slot.texture_gl) return false;
      slot.object = register_object(interop, slot.texture_d3d.Get(),
                                    slot.texture_gl, GL_TEXTURE_2D,
                                    WGL_ACCESS_READ_ONLY_NV);
      if (!slot.object) return false;
    }
    return true;
  }

  SharedSlot* Convert(ID3D11Texture2D* input,
                      const MiniRtcNativeVideoFrame& frame) {
    auto& slot = slots[next_slot];
    if (slot.locked && !unlock(interop, 1, &slot.object)) return nullptr;
    slot.locked = false;
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC desc{};
    desc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11VideoProcessorInputView> source_view;
    if (FAILED(video->CreateVideoProcessorInputView(input, enumerator.Get(),
                                                    &desc, &source_view)))
      return nullptr;
    const auto& src = frame.payload.d3d11_decoded_nv12;
    const RECT source{LONG(src.crop_x), LONG(src.crop_y),
                      LONG(src.crop_x + width), LONG(src.crop_y + height)};
    const RECT destination{0, 0, LONG(width), LONG(height)};
    context->VideoProcessorSetStreamSourceRect(processor.Get(), 0, TRUE,
                                               &source);
    context->VideoProcessorSetStreamDestRect(processor.Get(), 0, TRUE,
                                             &destination);
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE color{};
    color.YCbCr_Matrix = src.bt709 != 0;
    color.Nominal_Range = src.full_range
                              ? D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255
                              : D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
    context->VideoProcessorSetStreamColorSpace(processor.Get(), 0, &color);
    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = source_view.Get();
    if (FAILED(context->VideoProcessorBlt(processor.Get(), view.Get(), 0, 1,
                                          &stream)))
      return nullptr;
    // WGL can sample tiles from two frames when the video processor writes
    // directly into the registered texture, or when OpenGL samples a shared
    // texture while D3D11 is still copying into it. Rotate across shared slots
    // and wait for the D3D11 copy to finish before transferring ownership.
    immediate->CopyResource(slot.texture_d3d.Get(), converted.Get());
    immediate->End(copy_done.Get());
    immediate->Flush();
    BOOL done = FALSE;
    while (true) {
      const HRESULT hr =
          immediate->GetData(copy_done.Get(), &done, sizeof(done), 0);
      if (hr == S_OK && done) break;
      if (FAILED(hr)) return nullptr;
      SwitchToThread();
    }
    slot.locked = lock(interop, 1, &slot.object) != FALSE;
    if (!slot.locked) return nullptr;
    next_slot = (next_slot + 1) % slots.size();
    return &slot;
  }

  void Reset() {
    for (auto& slot : slots) {
      if (slot.locked) unlock(interop, 1, &slot.object);
      if (slot.object) unregister_object(interop, slot.object);
      if (slot.texture_gl) glDeleteTextures(1, &slot.texture_gl);
    }
    if (interop) close(interop);
    *this = {};
  }
};

D3D11OpenGlVideo::D3D11OpenGlVideo() : impl_(std::make_unique<Impl>()) {}
D3D11OpenGlVideo::~D3D11OpenGlVideo() = default;
void D3D11OpenGlVideo::Reset() { impl_->Reset(); }

unsigned int D3D11OpenGlVideo::Convert(const MiniRtcNativeVideoFrame& frame) {
  auto* input =
      static_cast<ID3D11Texture2D*>(frame.payload.d3d11_decoded_nv12.texture);
  ComPtr<ID3D11Device> device;
  input->GetDevice(&device);
  D3D11_TEXTURE2D_DESC desc{};
  input->GetDesc(&desc);
  const auto& aperture = frame.payload.d3d11_decoded_nv12;
  if (desc.Format != DXGI_FORMAT_NV12 || frame.width > desc.Width ||
      frame.height > desc.Height || aperture.crop_x > desc.Width - frame.width ||
      aperture.crop_y > desc.Height - frame.height)
    return 0;
  auto& state = *impl_;
  const bool changed =
      device.Get() != state.device.Get() || state.source_width != desc.Width ||
      state.source_height != desc.Height || state.width != frame.width ||
      state.height != frame.height;
  if (changed) state.Reset();
  if (changed && !state.Initialize(device.Get(), desc.Width, desc.Height,
                                   frame.width, frame.height)) {
    state.Reset();
    return 0;
  }
  auto* slot = state.Convert(input, frame);
  if (!slot) {
    state.Reset();
    return 0;
  }
  if (!slot->configured) {
    glBindTexture(GL_TEXTURE_2D, slot->texture_gl);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    if (glGetError() != GL_NO_ERROR) {
      state.Reset();
      return 0;
    }
    slot->configured = true;
  }
  return slot->texture_gl;
}

}  // namespace crossdesk
