/*
 * @Author: DI JUNKUN
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CLIPBOARD_IMAGE_UTILS_H_
#define _CLIPBOARD_IMAGE_UTILS_H_

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

namespace crossdesk::clipboard_image {

struct Fingerprint {
  uint64_t hash = 0;
  uint64_t size = 0;

  bool empty() const { return size == 0; }
  bool operator==(const Fingerprint& other) const {
    return hash == other.hash && size == other.size;
  }
  bool operator!=(const Fingerprint& other) const { return !(*this == other); }
};

// Verify the 8-byte PNG signature and leading IHDR chunk header.
inline bool IsPngBytes(const void* data, size_t size) {
  static constexpr uint8_t kSignature[8] = {0x89, 0x50, 0x4E, 0x47,
                                            0x0D, 0x0A, 0x1A, 0x0A};
  static constexpr uint8_t kIhdrTag[4] = {'I', 'H', 'D', 'R'};
  // Minimal PNG requires signature (8) + IHDR length (4) + type (4) + data (13) + CRC (4).
  if (!data || size < 33) return false;
  const auto* bytes = static_cast<const uint8_t*>(data);
  return std::memcmp(bytes, kSignature, sizeof(kSignature)) == 0 &&
         std::memcmp(bytes + 12, kIhdrTag, sizeof(kIhdrTag)) == 0;
}

inline bool IsValidDimensions(uint32_t width, uint32_t height, uint64_t max_rgba_bytes) {
  return width > 0 && height > 0 && width <= 16384 && height <= 16384 &&
         static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * 4u <= max_rgba_bytes;
}

// Fast deterministic content fingerprint used to detect changes on backends
// without a clipboard sequence counter (such as Linux X11/Wayland).
inline Fingerprint ComputeFingerprint(const void* data, size_t size) {
  if (!data || size == 0) return {};
  const auto* bytes = static_cast<const uint8_t*>(data);
  uint64_t hash = 14695981039346656037ull;
  auto mix = [&hash](uint8_t value) {
    hash ^= value;
    hash *= 1099511628211ull;
  };

  constexpr size_t kFullHashLimit = 256u * 1024u;
  if (size <= kFullHashLimit) {
    for (size_t i = 0; i < size; ++i) mix(bytes[i]);
  } else {
    // Sample 64 evenly distributed 1 KiB windows plus head and tail so even
    // multi-megabyte 4K bitmaps fingerprint in sub-millisecond time.
    constexpr size_t kWindow = 1024u;
    constexpr size_t kSamples = 64u;
    for (size_t i = 0; i < kWindow; ++i) mix(bytes[i]);
    const size_t span = size - kWindow;
    for (size_t s = 1; s < kSamples; ++s) {
      const size_t offset = (span * s) / kSamples;
      for (size_t i = 0; i < kWindow; ++i) mix(bytes[offset + i]);
    }
    for (size_t i = size - kWindow; i < size; ++i) mix(bytes[i]);
  }

  for (int shift = 0; shift < 64; shift += 8) {
    mix(static_cast<uint8_t>((static_cast<uint64_t>(size) >> shift) & 0xFFu));
  }
  return Fingerprint{hash, static_cast<uint64_t>(size)};
}

inline bool WritePngFile(const std::filesystem::path& path, const uint8_t* data,
                         size_t size, uint64_t max_bytes) {
  if (!data || size == 0 || static_cast<uint64_t>(size) > max_bytes ||
      !IsPngBytes(data, size)) {
    return false;
  }
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) return false;
  output.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
  output.close();
  return !output.fail();
}

inline bool ReadPngFile(const std::filesystem::path& path, uint64_t max_bytes,
                        std::vector<uint8_t>* out) {
  if (!out) return false;
  out->clear();
  std::error_code ec;
  const auto file_size = std::filesystem::file_size(path, ec);
  if (ec || file_size == 0 || file_size > max_bytes) return false;
  std::ifstream input(path, std::ios::binary);
  if (!input) return false;
  std::vector<uint8_t> buffer(static_cast<size_t>(file_size));
  input.read(reinterpret_cast<char*>(buffer.data()),
             static_cast<std::streamsize>(buffer.size()));
  if (!input || static_cast<size_t>(input.gcount()) != buffer.size()) return false;
  if (!IsPngBytes(buffer.data(), buffer.size())) return false;
  *out = std::move(buffer);
  return true;
}

}  // namespace crossdesk::clipboard_image

#endif  // _CLIPBOARD_IMAGE_UTILS_H_
