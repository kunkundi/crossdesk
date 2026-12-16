#include "platform/native_cursor.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commctrl.h>
#include <libyuv.h>

#include <list>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>

#include "captured_cursor_image.h"

namespace crossdesk {
namespace {

constexpr UINT_PTR kCursorSubclassId = 1;

struct CursorDeleter {
  bool from_icon_indirect = false;

  void operator()(HCURSOR handle) const {
    if (from_icon_indirect) {
      DestroyIcon(handle);
    } else {
      DestroyCursor(handle);
    }
  }
};
using OwnedCursor = std::unique_ptr<std::remove_pointer_t<HCURSOR>, CursorDeleter>;

struct CursorState {
  std::list<std::pair<NativeCursorKey, OwnedCursor>> bitmaps;
  HCURSOR active = nullptr;
  NativeCursorBounds bounds;
  bool focused = false;
};

float WindowScale(HWND window) {
  return std::max(1u, GetDpiForWindow(window)) / 96.0f;
}

bool IsUnderPointer(HWND window, POINT& point) {
  return GetCursorPos(&point) && WindowFromPoint(point) == window &&
         ScreenToClient(window, &point);
}

bool OwnsPointer(HWND window, const CursorState& state) {
  POINT point;
  if (!state.active || !state.focused || GetForegroundWindow() != window ||
      !IsUnderPointer(window, point)) return false;
  const float scale = WindowScale(window);
  return state.bounds.Contains(point.x / scale, point.y / scale);
}

void RestorePointer(HWND window, HCURSOR previous) {
  if (!previous || GetCursor() != previous) return;
  POINT point;
  if (!GetCursorPos(&point) || WindowFromPoint(point) != window) return;
  const auto hit = SendMessageW(window, WM_NCHITTEST, 0, MAKELPARAM(point.x, point.y));
  // Reuse Winit's selection in the client and Win32's resize cursors on the border.
  SendMessageW(window, WM_SETCURSOR, reinterpret_cast<WPARAM>(window),
               MAKELPARAM(hit, WM_MOUSEMOVE));
}

CursorState* GetState(HWND window);

LRESULT CALLBACK CursorSubclass(HWND window, UINT message, WPARAM wparam, LPARAM lparam,
                                UINT_PTR id, DWORD_PTR data) {
  auto* state = reinterpret_cast<CursorState*>(data);
  if (message == WM_SETCURSOR && LOWORD(lparam) == HTCLIENT && OwnsPointer(window, *state)) {
    SetCursor(state->active);
    return TRUE;
  }
  if (message == WM_MOUSEMOVE) {
    const LRESULT result = DefSubclassProc(window, message, wparam, lparam);
    // Winit may call SetCursor directly while dispatching this move, after
    // WM_SETCURSOR. Reassert ownership with the newly evaluated hover state.
    if (auto* current = GetState(window); current && OwnsPointer(window, *current) &&
        GetCursor() != current->active) SetCursor(current->active);
    return result;
  }
  if (message == WM_KILLFOCUS) {
    state->focused = false;
    RestorePointer(window, state->active);
  }
  if (message == WM_SETFOCUS) {
    state->focused = true;
    if (OwnsPointer(window, *state)) SetCursor(state->active);
  }
  if (message == WM_NCDESTROY) {
    RemoveWindowSubclass(window, CursorSubclass, id);
    if (state->active && GetCursor() == state->active) SetCursor(LoadCursorW(nullptr, IDC_ARROW));
    delete state;
  }
  return DefSubclassProc(window, message, wparam, lparam);
}

CursorState* GetState(HWND window) {
  DWORD_PTR data = 0;
  GetWindowSubclass(window, CursorSubclass, kCursorSubclassId, &data);
  return reinterpret_cast<CursorState*>(data);
}

OwnedCursor MakeTransparentCursor() {
  // AND=1 and XOR=0 stays transparent even when Win32 falls back to a mask.
  const BYTE and_mask[] = {0xff, 0xff};
  const BYTE xor_mask[] = {0, 0};
  return OwnedCursor(CreateCursor(nullptr, 0, 0, 1, 1, and_mask, xor_mask));
}

HCURSOR TransparentCursor() {
  static const OwnedCursor cursor = MakeTransparentCursor();
  return cursor.get();
}

bool WriteCursorPixels(const CapturedCursorImage& bitmap, uint8_t* output, int width, int height) {
  const int source_width = static_cast<int>(bitmap.width);
  const int source_height = static_cast<int>(bitmap.height);
  const bool resize = width != source_width || height != source_height;
  std::vector<uint8_t> source;
  if (resize) source.resize(bitmap.rgba.size());
  auto* bgra = resize ? source.data() : output;
  for (size_t i = 0; i < bitmap.rgba.size(); i += 4) {
    const auto* rgba = bitmap.rgba.data() + i;
    const auto alpha = rgba[3];
    bgra[i] = (rgba[2] * alpha + 127) / 255;
    bgra[i + 1] = (rgba[1] * alpha + 127) / 255;
    bgra[i + 2] = (rgba[0] * alpha + 127) / 255;
    bgra[i + 3] = alpha;
  }
  if (!resize) return true;
  if (width >= source_width && height >= source_height) {
    return libyuv::ARGBScale(bgra, source_width * 4, source_width, source_height,
                             output, width * 4, width, height, libyuv::kFilterBilinear) == 0;
  }

  // Like the thumbnail scaler, filter separate planes for area-based
  // downsampling. ARGBScale can fall back to bilinear and miss thin strokes.
  const auto source_area = size_t(source_width) * source_height;
  const auto output_area = size_t(width) * height;
  std::vector<uint8_t> source_planes(source_area * 4);
  std::vector<uint8_t> output_planes(output_area * 4);
  libyuv::SplitARGBPlane(bgra, source_width * 4,
                         source_planes.data(), source_width,
                         source_planes.data() + source_area, source_width,
                         source_planes.data() + source_area * 2, source_width,
                         source_planes.data() + source_area * 3, source_width,
                         source_width, source_height);
  for (size_t channel = 0; channel < 4; ++channel) {
    if (libyuv::ScalePlane(source_planes.data() + source_area * channel,
                          source_width, source_width, source_height,
                          output_planes.data() + output_area * channel,
                          width, width, height, libyuv::kFilterBox) != 0) return false;
  }
  libyuv::MergeARGBPlane(output_planes.data(), width,
                         output_planes.data() + output_area, width,
                         output_planes.data() + output_area * 2, width,
                         output_planes.data() + output_area * 3, width,
                         output, width * 4, width, height);
  return true;
}

HBITMAP MakeMonochromeMask(const CapturedCursorImage& bitmap, int width, int height) {
  // CreateBitmap expects WORD-aligned rows. Sample the two bits together
  // at pixel centers so scaling never blends distinct cursor operations.
  const size_t stride = size_t((width + 15) / 16) * 2;
  std::vector<uint8_t> bits(stride * height * 2);
  const size_t source_stride = bitmap.MaskStride();
  bool has_invert = false;
  for (int y = 0; y < height; ++y) {
    const int sy = (2 * y + 1) * bitmap.height / (2 * height);
    const auto* source = bitmap.and_xor_mask.data() + sy * source_stride;
    auto* row = bits.data() + y * stride;
    for (int x = 0; x < width; ++x) {
      const int sx = (2 * x + 1) * bitmap.width / (2 * width);
      const uint8_t src_bit = 0x80 >> (sx % 8);
      const uint8_t dst_bit = 0x80 >> (x % 8);
      const bool and_bit = source[sx / 8] & src_bit;
      const bool xor_bit = source[bitmap.height * source_stride + sx / 8] & src_bit;
      if (and_bit) row[x / 8] |= dst_bit;
      if (xor_bit) row[height * stride + x / 8] |= dst_bit;
      has_invert |= and_bit && xor_bit;
    }
  }
  // Very thin strokes can disappear during downsampling. Prefer the
  // area-filtered RGBA fallback if no inverted pixel survives.
  return has_invert ? CreateBitmap(width, height * 2, 1, 1, bits.data()) : nullptr;
}

OwnedCursor MakeCursor(const CapturedCursorImage& bitmap, int width, int height) {
  struct CursorBitmaps : ICONINFO {
    CursorBitmaps() : ICONINFO{} {}
    ~CursorBitmaps() {
      if (hbmColor) DeleteObject(hbmColor);
      if (hbmMask) DeleteObject(hbmMask);
    }
  } info;
  info.xHotspot = std::min(width - 1,
      static_cast<int>(std::lround(double(bitmap.hotspot_x) * width / bitmap.width)));
  info.yHotspot = std::min(height - 1,
      static_cast<int>(std::lround(double(bitmap.hotspot_y) * height / bitmap.height)));
  if (bitmap.and_xor_mask.size() == bitmap.MaskSize()) {
    info.hbmMask = MakeMonochromeMask(bitmap, width, height);
    if (info.hbmMask) {
      if (auto cursor = CreateIconIndirect(&info))
        return OwnedCursor(reinterpret_cast<HCURSOR>(cursor), CursorDeleter{true});
      DeleteObject(std::exchange(info.hbmMask, nullptr));
    }
  }

  BITMAPV5HEADER header{};
  header.bV5Size = sizeof(header);
  header.bV5Width = width;
  header.bV5Height = -height;
  header.bV5Planes = 1;
  header.bV5BitCount = 32;
  header.bV5Compression = BI_BITFIELDS;
  header.bV5RedMask = 0x00ff0000;
  header.bV5GreenMask = 0x0000ff00;
  header.bV5BlueMask = 0x000000ff;
  header.bV5AlphaMask = 0xff000000;
  void* data = nullptr;
  info.hbmColor = CreateDIBSection(nullptr, reinterpret_cast<const BITMAPINFO*>(&header),
                                   DIB_RGB_COLORS, &data, nullptr, 0);
  if (!info.hbmColor) return {};
  std::vector<uint8_t> mask_bits(static_cast<size_t>((width + 15) / 16) * 2 * height);
  info.hbmMask = CreateBitmap(width, height, 1, 1, mask_bits.data());
  if (!info.hbmMask) return {};

  auto* bgra = static_cast<uint8_t*>(data);
  if (!WriteCursorPixels(bitmap, bgra, width, height)) return {};
  bool has_alpha = false;
  for (size_t i = 3; i < size_t(width) * height * 4; i += 4) has_alpha |= bgra[i] != 0;
  if (!has_alpha) return MakeTransparentCursor();
  return OwnedCursor(reinterpret_cast<HCURSOR>(CreateIconIndirect(&info)), CursorDeleter{true});
}

HCURSOR BitmapCursor(CursorState& state, HWND window, const NativeCursorSpec& spec,
                     bool& inserted) {
  const auto& bitmap = *spec.bitmap;
  const float scale = spec.scale * WindowScale(window);
  const NativeCursorKey key{spec.image_id, NativeCursorExtent(bitmap.width, scale),
                           NativeCursorExtent(bitmap.height, scale)};
  auto& entries = state.bitmaps;
  auto found = std::find_if(entries.begin(), entries.end(), [&](const auto& item) { return item.first == key; });
  if (found != entries.end()) {
    entries.splice(entries.begin(), entries, found);
  } else {
    auto cursor = MakeCursor(bitmap, key.width, key.height);
    if (!cursor) return nullptr;
    entries.emplace_front(key, std::move(cursor));
    inserted = true;
  }
  return entries.front().second.get();
}

}  // namespace

NativeCursorMode ApplyNativeStreamCursor(void* opaque, const NativeCursorSpec& spec) {
  auto window = static_cast<HWND>(opaque);
  if (!window) return NativeCursorMode::System;
  auto* state = GetState(window);
  if (!state && spec.mode == NativeCursorMode::System) return NativeCursorMode::System;
  if (!state) {
    auto owned = std::make_unique<CursorState>();
    owned->focused = GetForegroundWindow() == window;
    if (!SetWindowSubclass(window, CursorSubclass, kCursorSubclassId,
                           reinterpret_cast<DWORD_PTR>(owned.get()))) return NativeCursorMode::System;
    state = owned.release();
  }

  HCURSOR cursor = nullptr;
  bool inserted = false;
  if (spec.mode == NativeCursorMode::Transparent) cursor = TransparentCursor();
  if (spec.mode == NativeCursorMode::Bitmap) cursor = BitmapCursor(*state, window, spec, inserted);
  const bool changed = cursor != state->active || spec.bounds != state->bounds;
  if (changed || (cursor && GetCursor() != cursor)) {
    const auto previous = std::exchange(state->active, cursor);
    state->bounds = spec.bounds;
    if (OwnsPointer(window, *state)) {
      SetCursor(cursor);
    } else {
      RestorePointer(window, previous);
    }
  }
  if (inserted) TrimNativeCursorCache(state->bitmaps);
  return cursor ? spec.mode : NativeCursorMode::System;
}

void ClearNativeStreamCursor(void* opaque) {
  auto window = static_cast<HWND>(opaque);
  if (!window) return;
  auto* state = GetState(window);
  if (!state) return;
  RemoveWindowSubclass(window, CursorSubclass, kCursorSubclassId);
  RestorePointer(window, state->active);
  delete state;
}

}  // namespace crossdesk
