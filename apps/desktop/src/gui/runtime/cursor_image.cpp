#include "runtime/cursor_image.h"

#include <cmath>
#include <cstring>

#include <openssl/evp.h>

#include "thumbnail/stb_image_write.h"

namespace crossdesk {
namespace {

std::string EncodeBase64(const std::vector<uint8_t>& bytes) {
  const size_t size = 4 * ((bytes.size() + 2) / 3);
  if (size == 0 || size > kMaxCursorImageBase64) return {};
  std::string data(size + 1, '\0');  // EVP_EncodeBlock appends a terminator.
  if (EVP_EncodeBlock(reinterpret_cast<unsigned char*>(data.data()), bytes.data(),
                      static_cast<int>(bytes.size())) != static_cast<int>(size))
    return {};
  data.resize(size);
  return data;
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
  for (const auto byte : image.and_xor_mask) add(byte);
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
  RemoteAction action{};
  action.type = ControlType::cursor_image;
  action.cursor_bitmap = {id, image.width, image.height, image.hotspot_x,
                          image.hotspot_y, image.scale_factor, EncodeBase64(png)};
  if (image.and_xor_mask.size() == image.MaskSize())
    action.cursor_bitmap.and_xor_mask = EncodeBase64(image.and_xor_mask);
  return action.to_json();
}

}  // namespace crossdesk
