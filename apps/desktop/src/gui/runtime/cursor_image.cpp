#include "runtime/cursor_image.h"

#include <cmath>
#include <cstring>

#include <openssl/evp.h>

#include "thumbnail/stb_image.h"
#include "thumbnail/stb_image_write.h"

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
      return size == 0 && !compressed.empty() &&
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

}  // namespace

uint64_t CursorImageId(const CapturedCursorImage& image) {
  uint64_t hash = 14695981039346656037ull;
  const auto add = [&](uint8_t byte) { hash = (hash ^ byte) * 1099511628211ull; };
  // Use a fixed byte order and include scale so cached metadata stays current
  // when the same artwork is shown at a different DPI.
  uint32_t scale_bits;
  static_assert(sizeof(scale_bits) == sizeof(image.scale_factor));
  std::memcpy(&scale_bits, &image.scale_factor, sizeof(scale_bits));
  for (uint32_t field : {image.width, image.height, uint32_t(image.hotspot_x),
                         uint32_t(image.hotspot_y), scale_bits}) {
    for (int shift = 0; shift < 32; shift += 8) add(field >> shift);
  }
  for (const auto byte : image.rgba) add(byte);
  return hash != 0 ? hash : 1;
}

std::string EncodeCursorImage(const CapturedCursorImage& image, uint64_t id) {
  if (!image.width || !image.height || image.width > kMaxCursorImageEdge ||
      image.height > kMaxCursorImageEdge ||
      image.rgba.size() != size_t(image.width) * image.height * 4)
    return {};

  std::vector<uint8_t> png;
  const auto write = [](void* context, void* data, int size) {
    auto& bytes = *static_cast<std::vector<uint8_t>*>(context);
    const auto* start = static_cast<const uint8_t*>(data);
    bytes.insert(bytes.end(), start, start + size);
  };
  if (!stbi_write_png_to_func(write, &png, image.width, image.height, 4,
                            image.rgba.data(), image.width * 4))
    return {};
  const size_t size = 4 * ((png.size() + 2) / 3);
  if (size == 0 || size > kMaxCursorImageBase64) return {};
  std::string data(size + 1, '\0');  // EVP_EncodeBlock appends a terminator.
  if (EVP_EncodeBlock(reinterpret_cast<unsigned char*>(data.data()), png.data(),
                      static_cast<int>(png.size())) != static_cast<int>(size))
    return {};
  data.resize(size);

  RemoteAction action{};
  action.type = ControlType::cursor_image;
  action.cursor_bitmap = {id, image.width, image.height, image.hotspot_x,
                          image.hotspot_y, image.scale_factor, std::move(data)};
  return action.to_json();
}

std::shared_ptr<const CapturedCursorImage> DecodeCursorImage(const CursorImage& image) {
  const auto& data = image.data;
  if (data.empty() || data.size() > kMaxCursorImageBase64 || data.size() % 4 != 0 ||
      image.width == 0 || image.height == 0 ||
      image.width > kMaxCursorImageEdge || image.height > kMaxCursorImageEdge ||
      !std::isfinite(image.scale_factor) || image.scale_factor <= 0)
    return {};
  const size_t padding = data.ends_with("==") ? 2 : data.ends_with("=") ? 1 : 0;
  const auto alphabet = [](unsigned char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '+' || c == '/';
  };
  if (!std::all_of(data.begin(), data.end() - padding, alphabet)) return {};
  std::vector<uint8_t> png(data.size() / 4 * 3);
  const int decoded = EVP_DecodeBlock(png.data(),
      reinterpret_cast<const unsigned char*>(data.data()), static_cast<int>(data.size()));
  if (decoded < 0 || size_t(decoded) < padding) return {};
  png.resize(size_t(decoded) - padding);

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
  return result;
}

}  // namespace crossdesk
