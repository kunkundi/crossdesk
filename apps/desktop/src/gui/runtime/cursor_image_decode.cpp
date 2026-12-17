#include <remote_cursor_bitmap.h>
#include <remote_action.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <openssl/evp.h>

// Desktop links stb from its thumbnail library. Mobile builds only the PNG
// reader and keeps its symbols private to this translation unit.
#ifdef CROSSDESK_MOBILE_CURSOR_DECODER
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_MAX_DIMENSIONS 256
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#endif
#include "../../thumbnail/stb_image.h"

namespace crossdesk {
namespace {

bool CursorPngInflatesWithinBounds(const std::vector<uint8_t>& png,
                                   uint32_t width, uint32_t height) {
  std::vector<uint8_t> compressed;
  for (size_t offset = 8; png.size() - offset >= 12;) {
    const auto* chunk = png.data() + offset;
    const size_t size = (uint32_t(chunk[0]) << 24) | (uint32_t(chunk[1]) << 16) |
                        (uint32_t(chunk[2]) << 8) | uint32_t(chunk[3]);
    if (size > png.size() - offset - 12) return false;
    if (std::memcmp(chunk + 4, "IEND", 4) == 0) {
      // PNG supports up to 16 bits per channel and one filter byte per
      // scanline in each of the seven interlacing passes.
      std::vector<char> bounded(size_t(width) * height * 8 + height * 7);
      return size == 0 && offset + 12 == png.size() && !compressed.empty() &&
             stbi_zlib_decode_buffer(bounded.data(), static_cast<int>(bounded.size()),
                 reinterpret_cast<const char*>(compressed.data()),
                 static_cast<int>(compressed.size())) > 0;
    }
    if (std::memcmp(chunk + 4, "IDAT", 4) == 0)
      compressed.insert(compressed.end(), chunk + 8, chunk + 8 + size);
    offset += size + 12;
  }
  return false;
}

std::vector<uint8_t> DecodeBase64(const std::string& data) {
  if (data.empty() || data.size() > kMaxCursorImageBase64 || data.size() % 4 != 0) return {};
  const size_t padding = data.back() != '=' ? 0 : data[data.size() - 2] == '=' ? 2 : 1;
  const auto alphabet = [](unsigned char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '+' || c == '/';
  };
  if (!std::all_of(data.begin(), data.end() - padding, alphabet)) return {};
  std::vector<uint8_t> bytes(data.size() / 4 * 3);
  const int decoded = EVP_DecodeBlock(bytes.data(),
      reinterpret_cast<const unsigned char*>(data.data()), static_cast<int>(data.size()));
  if (decoded < 0 || size_t(decoded) < padding) return {};
  bytes.resize(size_t(decoded) - padding);
  return bytes;
}

}  // namespace

std::shared_ptr<const CapturedCursorImage> DecodeCursorImage(const CursorImage& image) {
  if (image.width == 0 || image.height == 0 ||
      image.width > kMaxCursorImageEdge || image.height > kMaxCursorImageEdge ||
      !std::isfinite(image.scale_factor) || image.scale_factor <= 0)
    return {};

  const auto png = DecodeBase64(image.data);
  constexpr uint8_t signature[] = {137, 'P', 'N', 'G', 13, 10, 26, 10};
  if (png.size() < 33 || !std::equal(std::begin(signature), std::end(signature), png.begin()))
    return {};
  // Reject oversized PNGs before stb allocates an output buffer.
  int width = 0, height = 0, channels = 0;
  const int size = static_cast<int>(png.size());
  if (!stbi_info_from_memory(png.data(), size, &width, &height, &channels) ||
      width != int(image.width) || height != int(image.height) ||
      !CursorPngInflatesWithinBounds(png, image.width, image.height))
    return {};
  std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> pixels(
      stbi_load_from_memory(png.data(), size, &width, &height, &channels, STBI_rgb_alpha),
      &stbi_image_free);
  if (!pixels || width != int(image.width) || height != int(image.height)) return {};

  auto result = std::make_shared<CapturedCursorImage>();
  result->width = image.width;
  result->height = image.height;
  result->hotspot_x = std::clamp(image.hotspot_x, 0, width);
  result->hotspot_y = std::clamp(image.hotspot_y, 0, height);
  result->scale_factor = image.scale_factor;
  result->rgba.assign(pixels.get(), pixels.get() + size_t(width) * height * 4);
  // An absent or malformed optional mask must not discard the PNG.
  if (image.and_xor_mask.size() == 4 * ((result->MaskSize() + 2) / 3)) {
    auto mask = DecodeBase64(image.and_xor_mask);
    if (mask.size() == result->MaskSize()) result->and_xor_mask = std::move(mask);
  }
  return result;
}

}  // namespace crossdesk
