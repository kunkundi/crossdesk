#ifndef CROSSDESK_CAPTURED_CURSOR_IMAGE_H_
#define CROSSDESK_CAPTURED_CURSOR_IMAGE_H_

#include <algorithm>
#include <cstdint>
#include <vector>

namespace crossdesk {

struct CapturedCursorImage {
  uint32_t width = 0;
  uint32_t height = 0;
  int32_t hotspot_x = 0;
  int32_t hotspot_y = 0;
  float scale_factor = 1.0f;
  std::vector<uint8_t> rgba;  // Top-down, straight RGBA8888.
};

inline uint8_t StraightCursorChannel(uint8_t channel, uint8_t alpha) {
  return alpha == 0 ? 0
                    : static_cast<uint8_t>(std::min(255, (channel * 255 + alpha / 2) / alpha));
}

inline void WriteStraightCursorPixel(uint8_t* rgba, uint32_t argb) {
  const uint8_t alpha = argb >> 24;
  rgba[0] = StraightCursorChannel(argb >> 16, alpha);
  rgba[1] = StraightCursorChannel(argb >> 8, alpha);
  rgba[2] = StraightCursorChannel(argb, alpha);
  rgba[3] = alpha;
}

}  // namespace crossdesk

#endif
