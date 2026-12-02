/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-02
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _HDR_TONE_MAP_MATH_H_
#define _HDR_TONE_MAP_MATH_H_

#include <DirectXPackedVector.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace crossdesk {

// Mirror the FP16 input policy of the capture shader. Positive infinity
// represents a bright highlight. NaNs and negative infinity contribute zero.
inline float DecodeScRgbChannel(uint16_t bits) noexcept {
  if ((bits & 0x7c00u) == 0x7c00u)
    return bits == 0x7c00u ? 1000.0f : 0.0f;
  return DirectX::PackedVector::XMConvertHalfToFloat(bits);
}

inline uint8_t EncodeSrgbByte(float linear) noexcept {
  const float srgb = linear < 0.0031308f
                         ? 12.92f * linear
                         : 1.055f * std::pow(linear, 1.0f / 2.4f) - 0.055f;
  return static_cast<uint8_t>((std::clamp)(srgb, 0.0f, 1.0f) * 255.0f + 0.5f);
}

// The pixel shader in hdr_capture.cpp applies the same gamut and tone mapping.
inline void ToneMapScRgbRow(const uint16_t* rgba16f, uint8_t* bgra8,
                            unsigned width, float inverse_white) noexcept {
  for (unsigned x = 0; x < width; ++x, rgba16f += 4, bgra8 += 4) {
    float rgb[] = {DecodeScRgbChannel(rgba16f[0]), DecodeScRgbChannel(rgba16f[1]),
                   DecodeScRgbChannel(rgba16f[2])};
    const float lowest = (std::min)({rgb[0], rgb[1], rgb[2]});
    if (lowest < 0.0f) {
      const float luminance = 0.2126f * rgb[0] + 0.7152f * rgb[1] + 0.0722f * rgb[2];
      if (luminance > 0.0f) {
        const float chroma_scale = luminance / (luminance - lowest);
        for (float& channel : rgb) channel = (channel - lowest) * chroma_scale;
      } else {
        rgb[0] = rgb[1] = rgb[2] = 0.0f;
      }
    }
    for (float& channel : rgb) channel *= inverse_white;
    constexpr float knee = 0.8f;
    const float peak = (std::max)({rgb[0], rgb[1], rgb[2]});
    if (peak > knee) {
      const float excess = peak - knee;
      constexpr float room = 1.0f - knee;
      const float scale = (knee + room * (excess / (room + excess))) / peak;
      for (float& channel : rgb) channel *= scale;
    }
    bgra8[0] = EncodeSrgbByte(rgb[2]);
    bgra8[1] = EncodeSrgbByte(rgb[1]);
    bgra8[2] = EncodeSrgbByte(rgb[0]);
    bgra8[3] = 255;
  }
}

}  // namespace crossdesk

#endif
