#ifndef CROSSDESK_NATIVE_CURSOR_H_
#define CROSSDESK_NATIVE_CURSOR_H_

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace crossdesk {

struct CapturedCursorImage;

struct NativeCursorBounds {
  float x = 0;
  float y = 0;
  float width = 0;
  float height = 0;

  bool Contains(float px, float py) const {
    return px >= x && py >= y && px < x + width && py < y + height;
  }
  bool operator==(const NativeCursorBounds&) const = default;
};

enum class NativeCursorMode { System, Transparent, Bitmap };

struct NativeCursorSpec {
  NativeCursorMode mode = NativeCursorMode::System;
  NativeCursorBounds bounds;
  uint64_t image_id = 0;
  const CapturedCursorImage* bitmap = nullptr;
  float scale = 1.0f;
};

struct NativeCursorKey {
  uint64_t id;
  int width;
  int height;

  bool operator==(const NativeCursorKey&) const = default;
};

template <typename Entries>
void TrimNativeCursorCache(Entries& entries) {
  constexpr int kVariantsPerImage = 4;
  constexpr int kMaxEntries = 64;
  const auto id = entries.front().first.id;
  int variants = 0;
  // Resizing one cursor must leave room for other cursor images.
  for (auto it = entries.begin(); it != entries.end();) {
    if (it->first.id == id && ++variants > kVariantsPerImage) {
      it = entries.erase(it);
    } else {
      ++it;
    }
  }
  if (entries.size() > kMaxEntries) entries.pop_back();
}

inline constexpr float kMaxNativeCursorExtent = 256.f;

inline int NativeCursorExtent(uint32_t pixels, float scale) {
  return static_cast<int>(std::lround(std::clamp(pixels * scale, 1.0f, kMaxNativeCursorExtent)));
}

#if defined(__APPLE__) || defined(_WIN32)
inline constexpr bool kHasNativeStreamCursor = true;
NativeCursorMode ApplyNativeStreamCursor(void* window, const NativeCursorSpec& spec);
void ClearNativeStreamCursor(void* window);
#else
inline constexpr bool kHasNativeStreamCursor = false;
inline NativeCursorMode ApplyNativeStreamCursor(void*, const NativeCursorSpec&) {
  return NativeCursorMode::System;
}
inline void ClearNativeStreamCursor(void*) {}
#endif

}  // namespace crossdesk

#endif
