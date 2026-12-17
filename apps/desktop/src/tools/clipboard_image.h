/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-14
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CLIPBOARD_IMAGE_H_
#define _CLIPBOARD_IMAGE_H_

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace crossdesk {

// Native images are snapshots, never references back to the live clipboard.
// Share the immutable pixels across sessions and keep disk IO off the UI thread.
struct ClipboardImage {
  using Bytes = std::vector<uint8_t>;
  static constexpr uint64_t kMaxBytes = 128u * 1024 * 1024;
  static bool ValidSize(uint32_t width, uint32_t height) {
    return width && height && width <= 16384 && height <= 16384 &&
           uint64_t(width) * height * 4 <= kMaxBytes;
  }
  // Screenshot tools can attach a file to the native pixels. Never open
  // that path to obtain the image or replace a multi-file selection.
  static bool CanPreferImage(const std::vector<std::string>& files) {
    if (files.empty()) return true;
    if (files.size() != 1) return false;
    const auto dot = files.front().rfind('.');
    if (dot == std::string::npos) return false;
    auto ext = files.front().substr(dot);
    for (auto& c : ext) {
      if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    }
    return ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".bmp" ||
           ext == ".tif" || ext == ".tiff" || ext == ".webp" || ext == ".avif";
  }
  // GlobalSize on Windows can include allocation padding after IEND.
  // Keep only the PNG stream and check its dimensions before decoding.
  static size_t PngSize(const void* data, size_t size) {
    constexpr uint8_t header[] = {137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 'I', 'H', 'D', 'R'};
    if (!data || size < 33 || size > kMaxBytes || std::memcmp(data, header, sizeof(header))) return 0;
    const auto* bytes = static_cast<const uint8_t*>(data);
    const auto read32 = [bytes](size_t i) {
      return uint32_t(bytes[i]) << 24 | uint32_t(bytes[i + 1]) << 16 |
             uint32_t(bytes[i + 2]) << 8 | bytes[i + 3];
    };
    if (!ValidSize(read32(16), read32(20))) return 0;
    bool pixels = false;
    for (size_t offset = 33; size - offset >= 12;) {
      const auto length = read32(offset);
      if (length > size - offset - 12) return 0;
      const auto* type = bytes + offset + 4;
      if (length && !std::memcmp(type, "IDAT", 4)) pixels = true;
      if (!std::memcmp(type, "IEND", 4)) return pixels && !length ? offset + 12 : 0;
      offset += length + 12;
    }
    return 0;
  }
#ifdef __APPLE__
  static Bytes Convert(const Bytes& input, bool to_png);
#endif
  static ClipboardImage FromPng(const void* data, size_t size) {
    size = PngSize(data, size);
    if (!size) return {};
    const auto* start = static_cast<const uint8_t*>(data);
    return {std::make_shared<Bytes>(start, start + size), {}};
  }
  explicit operator bool() const { return png || encode; }
  bool Write(const std::filesystem::path& path) const {
    return png ? WritePng(path, *png) : encode && encode(path);
  }
  static bool WritePng(const std::filesystem::path& path, const Bytes& bytes) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    output.close();
    return !output.fail();
  }

  std::shared_ptr<const Bytes> png;
  std::function<bool(const std::filesystem::path&)> encode;
};

}  // namespace crossdesk

#endif
