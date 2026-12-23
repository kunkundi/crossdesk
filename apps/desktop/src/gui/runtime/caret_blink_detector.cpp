/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-23
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef __OHOS__
#include "runtime/caret_blink_detector.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#ifdef __APPLE__
#include <CoreVideo/CoreVideo.h>
#elif defined(_WIN32)
#include <d3d11.h>
#include <wrl/client.h>
#include <thread>
#endif

namespace crossdesk {
using namespace std::chrono_literals;

bool CaretBlinkDetector::Sample::Copy(const uint8_t* luma, size_t stride) {
  if (!luma || stride < size_t(region.width)) return false;
  for (int row = 0; row < region.height; ++row)
    std::memcpy(pixels.get() + row * region.width, luma + row * stride, region.width);
  return true;
}

bool CaretBlinkDetector::Sample::Capture(const MiniRtcVideoFrame& frame, Display display,
                                        float tap_x, float tap_y, Clock::time_point now) {
  native.Reset();
  if (!pixels || frame.width < kWidth / 2 || frame.height < kHeight / 2 ||
      frame.width > 32768 || frame.height > 32768 || display.width <= 0 || display.height <= 0 ||
      !std::isfinite(display.scale) || display.scale <= 0 ||
      !(tap_x >= 0 && tap_x <= 1 && tap_y >= 0 && tap_y <= 1)) return false;
  const int width = static_cast<int>(frame.width);
  const int height = static_cast<int>(frame.height);
  time = now;
  region.frame_width = width;
  region.frame_height = height;
  // A desktop DPI factor cancels matching capture downscaling. Use both
  // axes since the encoder may round or resize them independently.
  const auto scale = [&](int pixels, int units) {
    return std::clamp(display.scale * pixels / units, 0.5f, float(kMaxScale));
  };
  region.scale_x = scale(width, display.width);
  region.scale_y = scale(height, display.height);
  // NV12 GPU copies require an even extent and origin. Shift at the edges.
  region.width = std::min(width & ~1, 2 * int(std::lround(kWidth * region.scale_x / 2)));
  region.height = std::min(height & ~1, 2 * int(std::lround(kHeight * region.scale_y / 2)));
  const int x = std::min(width - 1, int(tap_x * width));
  const int y = std::min(height - 1, int(tap_y * height));
  region.left = std::clamp(x - region.width / 2, 0, width - region.width) & ~1;
  region.top = std::clamp(y - region.height / 2, 0, height - region.height) & ~1;
  region.x = x - region.left;
  region.y = y - region.top;
  if (frame.data && frame.size >= size_t(width) * height)
    return Copy(reinterpret_cast<const uint8_t*>(frame.data) + size_t(region.top) * width + region.left, width);
  const auto* src = frame.native_frame;
  if (!src || src->struct_size < sizeof(*src) || src->width != frame.width ||
      src->height != frame.height) return false;
  if (src->type == MiniRtcNativeVideoFrameCpuNv12) {
    const auto& cpu = src->payload.cpu_nv12;
    if (!cpu.y_plane || cpu.y_stride < frame.width) return false;
    return Copy(cpu.y_plane + size_t(region.top) * cpu.y_stride + region.left, cpu.y_stride);
  }
  native = NativeVideoFrameRef(src);
  return bool(native);
}

bool CaretBlinkDetector::Sample::ReadNative() {
  const auto* src = native.Get();
  if (!src) return true;
#ifdef __APPLE__
  if (src->type != MiniRtcNativeVideoFrameCVPixelBuffer) return false;
  auto image = static_cast<CVPixelBufferRef>(src->payload.cv_pixel_buffer);
  if (!image || CVPixelBufferGetPlaneCount(image) != 2 ||
      CVPixelBufferGetWidthOfPlane(image, 0) != src->width ||
      CVPixelBufferGetHeightOfPlane(image, 0) != src->height ||
      CVPixelBufferLockBaseAddress(image, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) return false;
  auto* data = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(image, 0));
  const auto stride = CVPixelBufferGetBytesPerRowOfPlane(image, 0);
  const bool ok = data && stride >= src->width && Copy(data + region.top * stride + region.left, stride);
  CVPixelBufferUnlockBaseAddress(image, kCVPixelBufferLock_ReadOnly);
  return ok;
#elif defined(_WIN32)
  // copy_to_nv12 would read the entire display and request CPU encoding.
  // Copy only the small aligned region, respecting the encoder's keyed mutex.
  if (src->type != MiniRtcNativeVideoFrameD3D11Nv12) return false;
  auto* texture = static_cast<ID3D11Texture2D*>(src->payload.d3d11_nv12.texture);
  if (!texture) return false;
  using Microsoft::WRL::ComPtr;
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  ComPtr<IDXGIKeyedMutex> key;
  ComPtr<ID3D11Texture2D> staging;
  D3D11_TEXTURE2D_DESC desc{};
  texture->GetDesc(&desc);
  if (desc.Format != DXGI_FORMAT_NV12 || desc.Width < src->width || desc.Height < src->height ||
      FAILED(texture->QueryInterface(IID_PPV_ARGS(&key)))) return false;
  texture->GetDevice(&device);
  device->GetImmediateContext(&context);
  desc.Width = region.width;
  desc.Height = region.height;
  desc.BindFlags = desc.MiscFlags = 0;
  desc.Usage = D3D11_USAGE_STAGING;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging)) || key->AcquireSync(0, 2) != S_OK)
    return false;
  D3D11_BOX box{UINT(region.left), UINT(region.top), 0, UINT(region.left + region.width),
                UINT(region.top + region.height), 1};
  context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, texture, 0, &box);
  if (FAILED(key->ReleaseSync(0))) return false;
  D3D11_MAPPED_SUBRESOURCE mapped{};
  const auto deadline = Clock::now() + 8ms;
  for (;;) {
    const auto hr = context->Map(staging.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
    if (hr == S_OK) break;
    if (hr != DXGI_ERROR_WAS_STILL_DRAWING || Clock::now() >= deadline) return false;
    context->Flush();
    std::this_thread::sleep_for(500us);
  }
  const bool ok = Copy(static_cast<const uint8_t*>(mapped.pData), mapped.RowPitch);
  context->Unmap(staging.Get(), 0);
  return ok;
#else
  return false;
#endif
}

bool CaretBlinkDetector::Observe(Sample& sample) {
  if (!baseline_ || !sample.pixels || !sample.ReadNative()) return false;
  const auto& area = sample.region;
  const auto reset = [&] {
    region_ = area;
    baseline_.swap(sample.pixels);
    initial_ = sample.time;
    changed_ = {};
    return false;
  };
  if (area != region_) return reset();

  const auto dx = [&](float logical) { return std::max(1, int(std::lround(logical * area.scale_x))); };
  const auto dy = [&](float logical) { return std::max(1, int(std::lround(logical * area.scale_y))); };
  const int max_width = dx(6), max_height = dy(80);

  // Look for A -> B -> A. A may be either phase of the caret. A moving edge,
  // scrolling text or a second animated region invalidates this observation.
  int left = area.width, top = area.height, right = -1, bottom = -1;
  int count = 0, lighter = 0;
  for (int y = 0; y < area.height; ++y) {
    for (int x = 0; x < area.width; ++x) {
      const int i = y * area.width + x;
      const int delta = int(sample.pixels[i]) - baseline_[i];
      if (std::abs(delta) < 32) continue;
      left = std::min(left, x);
      right = std::max(right, x);
      top = std::min(top, y);
      bottom = y;
      if (right - left >= max_width || bottom - top >= max_height) return reset();
      ++count;
      if (delta > 0) ++lighter;
    }
  }
  const bool pending = changed_ != Clock::time_point{};
  const auto elapsed = pending ? sample.time - changed_ : Clock::duration::zero();
  if (count == 0) {
    if (!pending) return false;
    changed_ = {};
    initial_ = sample.time;
    return elapsed >= 230ms && elapsed <= 820ms;
  }
  const int w = right - left + 1, h = bottom - top + 1;
  const float logical_height = h / area.scale_y;
  const bool vertical = h >= dy(8) && logical_height >= 4 * w / area.scale_x &&
                        count * 3 >= w * h * 2;
  const bool nearby = std::abs(left - area.x) <= dx(std::clamp(2 * logical_height, 16.f, 48.f)) &&
                      top <= area.y + dy(6) && bottom >= area.y - dy(6);
  if (!vertical || !nearby || std::min(lighter, count - lighter) * 5 > count) return reset();
  if (!pending) {
    // Discard a brief transient while the clicked control settles.
    if (sample.time - initial_ < 120ms) return reset();
    changed_ = sample.time;
    left_ = left;
    top_ = top;
    right_ = right;
    bottom_ = bottom;
    lighter_ = lighter > count / 2;
  } else if (elapsed > 820ms || lighter_ != (lighter > count / 2) ||
             std::abs(left_ - left) > dx(1) || std::abs(right_ - right) > dx(1) ||
             std::abs(top_ - top) > dy(2) || std::abs(bottom_ - bottom) > dy(2)) {
    return reset();
  }
  return false;
}

}  // namespace crossdesk
#endif
