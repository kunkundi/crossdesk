#ifndef CROSSDESK_DXGI_CURSOR_PROBE_H_
#define CROSSDESK_DXGI_CURSOR_PROBE_H_

#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <optional>

#include "capture_dib.h"
#include "cursor_draw.h"

namespace crossdesk {

// Some drivers report a separate pointer even when duplicating a desktop
// that already contains it. Compare a small region of a presented texture
// with the desktop DC and the same DC pixels with the cursor drawn over them.
// Only the original DXGI texture is ever delivered to callers.
class DxgiCursorProbe {
 public:
  void Reset() {
    staging_.Reset();
    observed_.reset();
    plane_visible_.reset();
    next_check_ = 0;
    initial_checks_until_ = 0;
    previous_ = {};
  }

  std::optional<bool> Observe(ID3D11DeviceContext* context, ID3D11Texture2D* texture,
                              DXGI_MODE_ROTATION rotation, const RECT& desktop,
                              const CURSORINFO& cursor, std::optional<bool> plane_visible) {
    const auto now = GetTickCount64();
    if (plane_visible_ != plane_visible) {
      plane_visible_ = plane_visible;
      observed_.reset();
      next_check_ = 0;
      initial_checks_until_ = 0;
    }
    if (CursorImageChanged(previous_, cursor)) {
      previous_ = cursor;
      moved_at_ = now;
    }
    if (!(cursor.flags & CURSOR_SHOWING) || now < next_check_) return observed_;
    if (!initial_checks_until_) initial_checks_until_ = now + 500;
    // Allow a new present to catch up with GetCursorInfo during motion. A
    // positive match is meaningful immediately; a missing shape at a newer
    // hotspot is not evidence that the captured desktop has no pointer.
    const auto result = Compare(context, texture, rotation, desktop, cursor);
    if (result && (*result || now - moved_at_ >= 50)) observed_ = result;
    // During initial calibration an acquired surface may precede the mouse
    // move. Inspect the next present promptly instead of replaying that guess.
    if (observed_) next_check_ = now + 500;
    else if (now >= initial_checks_until_) next_check_ = now + 100;
    return observed_;
  }

 private:
  static POINT TexturePoint(LONG x, LONG y, DXGI_MODE_ROTATION rotation,
                            LONG width, LONG height) {
    switch (rotation) {
      case DXGI_MODE_ROTATION_ROTATE90: return {y, height - 1 - x};
      case DXGI_MODE_ROTATION_ROTATE180: return {width - 1 - x, height - 1 - y};
      case DXGI_MODE_ROTATION_ROTATE270: return {width - 1 - y, x};
      default: return {x, y};
    }
  }

  static int ColorDistance(const uint8_t* a, const uint8_t* b) {
    return (std::max)({std::abs(a[0] - b[0]), std::abs(a[1] - b[1]), std::abs(a[2] - b[2])});
  }

  std::optional<bool> Compare(ID3D11DeviceContext* context, ID3D11Texture2D* texture,
                              DXGI_MODE_ROTATION rotation, const RECT& desktop,
                              const CURSORINFO& cursor) {
    POINT origin;
    SIZE size;
    const LONG width = desktop.right - desktop.left, height = desktop.bottom - desktop.top;
    if (!CursorIntersectsCapture(cursor, desktop.left, desktop.top, width, height,
                                 &origin, &size) || size.cx > 256 || size.cy > 256) return {};
    RECT icon{origin.x, origin.y, origin.x + size.cx, origin.y + size.cy};
    RECT bounds{0, 0, width, height}, clip{};
    if (!IntersectRect(&clip, &icon, &bounds)) return {};
    const LONG w = clip.right - clip.left, h = clip.bottom - clip.top;
    if (!clean_.EnsureSize(w, h) || !drawn_.EnsureSize(w, h)) return {};
    auto dc = GetDC(nullptr);
    if (!dc) return {};
    const bool copied = BitBlt(clean_.dc(), 0, 0, w, h, dc, desktop.left + clip.left,
                               desktop.top + clip.top, SRCCOPY | CAPTUREBLT);
    ReleaseDC(nullptr, dc);
    if (!copied || !GdiFlush()) return {};
    std::memcpy(drawn_.bits(), clean_.bits(), static_cast<size_t>(w) * h * 4);
    if (!DrawIconEx(drawn_.dc(), origin.x - clip.left, origin.y - clip.top,
                    cursor.hCursor, size.cx, size.cy, 0, nullptr, DI_NORMAL) || !GdiFlush())
      return {};

    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    const auto point = [&](LONG x, LONG y) {
      return TexturePoint(x, y, rotation, desc.Width, desc.Height);
    };
    const auto first = point(clip.left, clip.top);
    const auto last = point(clip.right - 1, clip.bottom - 1);
    const LONG x0 = (std::min)(first.x, last.x), y0 = (std::min)(first.y, last.y);
    const LONG x1 = (std::max)(first.x, last.x) + 1, y1 = (std::max)(first.y, last.y) + 1;
    if (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM || x0 < 0 || y0 < 0 ||
        x1 > static_cast<LONG>(desc.Width) || y1 > static_cast<LONG>(desc.Height)) return {};
    const D3D11_BOX box{UINT(x0), UINT(y0), 0, UINT(x1), UINT(y1), 1};
    D3D11_TEXTURE2D_DESC region{};
    if (staging_) staging_->GetDesc(&region);
    if (!staging_ || region.Width != box.right - box.left || region.Height != box.bottom - box.top) {
      region.Width = box.right - box.left;
      region.Height = box.bottom - box.top;
      region.MipLevels = region.ArraySize = region.SampleDesc.Count = 1;
      region.Format = desc.Format;
      region.Usage = D3D11_USAGE_STAGING;
      region.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      Microsoft::WRL::ComPtr<ID3D11Device> device;
      texture->GetDevice(device.GetAddressOf());
      if (FAILED(device->CreateTexture2D(&region, nullptr, staging_.ReleaseAndGetAddressOf()))) return {};
    }
    context->CopySubresourceRegion(staging_.Get(), 0, 0, 0, 0, texture, 0, &box);
    D3D11_MAPPED_SUBRESOURCE pixels{};
    if (FAILED(context->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &pixels))) return {};
    int distinct = 0, background_differences = 0, drawn = 0;
    for (LONG y = 0; y < h; ++y) {
      for (LONG x = 0; x < w; ++x) {
        const auto index = (static_cast<size_t>(y) * w + x) * 4;
        const auto* background = clean_.bits() + index;
        const auto* foreground = drawn_.bits() + index;
        const auto p = point(clip.left + x, clip.top + y);
        const auto* sample = static_cast<const uint8_t*>(pixels.pData) +
            (p.y - y0) * pixels.RowPitch + (p.x - x0) * 4;
        if (ColorDistance(sample, background) > 6) ++background_differences;
        const int contrast = ColorDistance(background, foreground);
        if (contrast < 12) continue;
        const int tolerance = (std::min)(20, contrast / 3);
        ++distinct;
        if (ColorDistance(sample, foreground) <= tolerance) ++drawn;
      }
    }
    context->Unmap(staging_.Get(), 0);
    // Changing desktop content, a clipped hotspot, or a low-contrast cursor
    // can make both references inconclusive. Retain the previous observation.
    if (distinct >= 8) {
      if (drawn * 10 >= distinct * 9) return true;
      // A mixed-DPI monitor can display a smaller cursor than GetIconInfo
      // returns. Require the whole region to be clean before declaring it so.
      if (!background_differences) return false;
    }
    return {};
  }

  CaptureDib clean_, drawn_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> staging_;
  std::optional<bool> observed_, plane_visible_;
  CURSORINFO previous_{};
  ULONGLONG moved_at_ = 0, next_check_ = 0, initial_checks_until_ = 0;
};

}  // namespace crossdesk
#endif  // CROSSDESK_DXGI_CURSOR_PROBE_H_
