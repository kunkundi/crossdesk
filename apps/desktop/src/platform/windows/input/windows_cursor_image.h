#ifndef CROSSDESK_WINDOWS_CURSOR_IMAGE_H_
#define CROSSDESK_WINDOWS_CURSOR_IMAGE_H_

#include <windows.h>

#include <memory>
#include <remote_action.h>

#include "common/captured_cursor_image.h"

namespace crossdesk {

inline std::shared_ptr<const CapturedCursorImage> ReadWindowsCursorImage(
    HCURSOR cursor) {
  struct IconBitmaps : ICONINFO {
    IconBitmaps() : ICONINFO{} {}
    ~IconBitmaps() {
      if (hbmColor) DeleteObject(hbmColor);
      if (hbmMask) DeleteObject(hbmMask);
    }
  } icon;
  if (!GetIconInfo(cursor, &icon)) return {};

  BITMAP bitmap{};
  if (!GetObject(icon.hbmColor ? icon.hbmColor : icon.hbmMask, sizeof(bitmap), &bitmap))
    return {};
  const int width = bitmap.bmWidth;
  const int height = icon.hbmColor ? bitmap.bmHeight : bitmap.bmHeight / 2;
  if (width <= 0 || height <= 0 || width > int(kMaxCursorImageEdge) ||
      height > int(kMaxCursorImageEdge))
    return {};

  struct ScreenDC {
    HDC dc = GetDC(nullptr);
    ~ScreenDC() { if (dc) ReleaseDC(nullptr, dc); }
  } screen;
  if (!screen.dc) return {};

  const size_t count = size_t(width) * height;
  std::vector<uint8_t> color;
  bool has_alpha = false;
  if (icon.hbmColor) {
    BITMAPINFO info{};
    auto& header = info.bmiHeader;
    header.biSize = sizeof(header);
    header.biWidth = width;
    header.biHeight = -height;
    header.biPlanes = 1;
    header.biBitCount = 32;
    color.resize(count * 4);
    if (GetDIBits(screen.dc, icon.hbmColor, 0, height, color.data(), &info, DIB_RGB_COLORS) != height)
      return {};
    for (size_t i = 3; i < color.size(); i += 4) has_alpha |= color[i] != 0;
  }

  const int mask_height = icon.hbmColor ? height : height * 2;
  const size_t mask_stride = ((width + 31) / 32) * 4;
  std::vector<uint8_t> mask;
  if (!has_alpha) {
    struct {
      BITMAPINFOHEADER header{};
      RGBQUAD palette[2]{};
    } info;
    info.header.biSize = sizeof(info.header);
    info.header.biWidth = width;
    info.header.biHeight = -mask_height;
    info.header.biPlanes = 1;
    info.header.biBitCount = 1;
    info.header.biClrUsed = 2;
    mask.resize(mask_stride * mask_height);
    if (!icon.hbmMask ||
        GetDIBits(screen.dc, icon.hbmMask, 0, mask_height, mask.data(),
                  reinterpret_cast<BITMAPINFO*>(&info), DIB_RGB_COLORS) != mask_height)
      return {};
  }
  const auto bit = [&](int x, int y) {
    return (mask[size_t(y) * mask_stride + x / 8] >> (7 - x % 8)) & 1;
  };

  auto image = std::make_shared<CapturedCursorImage>();
  image->width = width;
  image->height = height;
  image->hotspot_x = std::min(icon.xHotspot, static_cast<DWORD>(width));
  image->hotspot_y = std::min(icon.yHotspot, static_cast<DWORD>(height));
  image->scale_factor = 1.0f;
  image->rgba.resize(count * 4);
  std::vector<size_t> invert;
  bool has_fixed_black = false;
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      const size_t index = size_t(y) * width + x;
      auto* out = image->rgba.data() + index * 4;
      if (has_alpha) {
        const auto* bgra = color.data() + index * 4;
        const uint8_t alpha = bgra[3];
        out[0] = StraightCursorChannel(bgra[2], alpha);
        out[1] = StraightCursorChannel(bgra[1], alpha);
        out[2] = StraightCursorChannel(bgra[0], alpha);
        out[3] = alpha;
        continue;
      }

      const auto* bgra = icon.hbmColor ? color.data() + index * 4 : nullptr;
      const bool and_mask = bit(x, y);
      const bool xor_mask = bgra ? (bgra[0] || bgra[1] || bgra[2]) : bit(x, y + height);
      if (and_mask && !xor_mask) continue;
      out[3] = 255;
      if (and_mask) {
        invert.push_back(index);
      } else if (bgra) {
        out[0] = bgra[2];
        out[1] = bgra[1];
        out[2] = bgra[0];
      } else if (xor_mask) {
        out[0] = out[1] = out[2] = 255;
      } else {
        has_fixed_black = true;
      }
    }
  }
  if (invert.empty()) return image;
  if (!icon.hbmColor) {
    // Preserve the original planes before adding an outline to the PNG.
    // Drop the DIB row padding, including any unused bits in the last byte.
    const size_t stride = image->MaskStride();
    image->and_xor_mask.resize(image->MaskSize());
    for (int y = 0; y < mask_height; ++y) {
      auto* row = image->and_xor_mask.data() + y * stride;
      std::copy_n(mask.data() + y * mask_stride, stride, row);
      if (width % 8) row[stride - 1] &= 0xff << (8 - width % 8);
    }
  }

  // Static RGBA cannot invert the background. Use white inside the fixed
  // black border of Windows Inverted cursors. Keep pure XOR strokes black
  // with a white outline.
  const uint8_t fill = has_fixed_black ? 255 : 0;
  const auto outline = [&](size_t index) {
    auto* pixel = image->rgba.data() + index * 4;
    if (pixel[3] != 0) return;
    std::fill_n(pixel, 3, static_cast<uint8_t>(255 - fill));
    pixel[3] = 255;
  };
  for (size_t index : invert) {
    std::fill_n(image->rgba.data() + index * 4, 3, fill);
    if (index % width > 0) outline(index - 1);
    if (index % width + 1 < size_t(width)) outline(index + 1);
    if (index >= size_t(width)) outline(index - width);
    if (index + width < count) outline(index + width);
  }
  return image;
}

}  // namespace crossdesk

#endif
