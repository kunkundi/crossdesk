/* Copyright (c) 2026 by DI JUNKUN, All Rights Reserved. */
#include "privacy_picture.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <climits>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <system_error>

#include "privacy_picture_assets.h"
#include "thumbnail/stb_image.h"
#include "thumbnail/stb_image_write.h"

namespace crossdesk {
namespace {

constexpr size_t kMaxPictureBytes = 20u * 1024u * 1024u;
constexpr int kMaxDimension = 16384;
constexpr int kMaxPixels = 40'000'000;
constexpr int kMaxOutputEdge = 4096;
constexpr int kPreviewMaxBytes = 25 * 1024 * 1024;

constexpr const char* kPresetNameKeys[] = {
    "极光夜空", "沙丘落日", "月夜静海", "晨雾森林"};
static_assert(std::size(kPresetNameKeys) ==
              std::size(kPrivacyPicturePresetIds));

struct AssetGuard {
  unsigned char* pixels = nullptr;
  ~AssetGuard() {
    if (pixels) stbi_image_free(pixels);
  }
};

bool ReadFile(const std::filesystem::path& path, size_t limit,
              std::vector<unsigned char>* bytes, bool* too_large = nullptr) {
  if (too_large) *too_large = false;
  std::ifstream file(path, std::ios::binary);
  if (!file) return false;
  file.seekg(0, std::ios::end);
  const std::streamoff size = file.tellg();
  if (size < 0) return false;
  if (static_cast<unsigned long long>(size) > limit) {
    if (too_large) *too_large = true;
    return false;
  }
  file.seekg(0, std::ios::beg);
  bytes->resize(static_cast<size_t>(size));
  if (!bytes->empty()) file.read(reinterpret_cast<char*>(bytes->data()), size);
  return static_cast<bool>(file) || file.gcount() == size;
}

std::string LowerExtension(const std::filesystem::path& path) {
  std::string extension = path.extension().string();
  std::transform(extension.begin(), extension.end(), extension.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return extension;
}

bool PngDimensions(const std::vector<unsigned char>& bytes, int* width,
                   int* height) {
  static constexpr unsigned char kSignature[] = {0x89, 0x50, 0x4E, 0x47,
                                                 0x0D, 0x0A, 0x1A, 0x0A};
  if (bytes.size() < 24 ||
      std::memcmp(bytes.data(), kSignature, sizeof(kSignature)) != 0 ||
      std::memcmp(bytes.data() + 12, "IHDR", 4) != 0)
    return false;
  const auto read32 = [&](size_t offset) {
    return (static_cast<uint32_t>(bytes[offset]) << 24) |
           (static_cast<uint32_t>(bytes[offset + 1]) << 16) |
           (static_cast<uint32_t>(bytes[offset + 2]) << 8) |
           static_cast<uint32_t>(bytes[offset + 3]);
  };
  const uint32_t w = read32(16), h = read32(20);
  if (!w || !h) return false;
  // Preserve oversized dimensions so callers can report a size error instead
  // of a generic decode failure.
  *width = w > INT_MAX ? INT_MAX : static_cast<int>(w);
  *height = h > INT_MAX ? INT_MAX : static_cast<int>(h);
  return true;
}

bool JpegFrames(const std::vector<unsigned char>& bytes, int* width, int* height,
                size_t* exif_offset = nullptr) {
  if (bytes.size() < 4 || bytes[0] != 0xFF || bytes[1] != 0xD8) return false;
  size_t pos = 2;
  bool found = false;
  while (pos + 4 <= bytes.size()) {
    if (bytes[pos] != 0xFF) {
      ++pos;
      continue;
    }
    while (pos < bytes.size() && bytes[pos] == 0xFF) ++pos;
    if (pos >= bytes.size()) break;
    const unsigned char marker = bytes[pos++];
    if (marker == 0xD8 || marker == 0xD9 || marker == 0x01 ||
        (marker >= 0xD0 && marker <= 0xD7))
      continue;
    if (pos + 2 > bytes.size()) break;
    const uint16_t length = static_cast<uint16_t>(
        (static_cast<uint16_t>(bytes[pos]) << 8) | bytes[pos + 1]);
    if (length < 2 || pos + length > bytes.size()) break;
    if (marker == 0xE1 && exif_offset && !*exif_offset && length >= 8 &&
        std::memcmp(bytes.data() + pos + 2, "Exif\0\0", 6) == 0) {
      *exif_offset = pos + 8;
    }
    const bool sof = marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 &&
                     marker != 0xC8 && marker != 0xCC;
    if (sof && !found) {
      if (length < 7) return false;
      const uint16_t h = static_cast<uint16_t>(
          (static_cast<uint16_t>(bytes[pos + 3]) << 8) | bytes[pos + 4]);
      const uint16_t w = static_cast<uint16_t>(
          (static_cast<uint16_t>(bytes[pos + 5]) << 8) | bytes[pos + 6]);
      if (!w || !h) return false;
      *width = w;
      *height = h;
      found = true;
    }
    pos += length;
  }
  return found;
}

uint16_t Read16(const unsigned char* data, size_t offset, size_t size, bool little) {
  if (offset + 2 > size) return 0;
  return little ? static_cast<uint16_t>(data[offset] | (data[offset + 1] << 8))
                : static_cast<uint16_t>((data[offset] << 8) | data[offset + 1]);
}

int JpegExifOrientation(const std::vector<unsigned char>& bytes) {
  size_t offset = 0;
  int width = 0, height = 0;
  if (!JpegFrames(bytes, &width, &height, &offset) || !offset) return 1;
  if (offset + 8 > bytes.size()) return 1;
  const unsigned char* data = bytes.data();
  const bool little = data[offset] == 'I' && data[offset + 1] == 'I';
  const bool big = data[offset] == 'M' && data[offset + 1] == 'M';
  if (!little && !big) return 1;
  if (Read16(data, offset + 2, bytes.size(), little) != 42) return 1;
  const uint32_t ifd = little
      ? (data[offset + 4] | (data[offset + 5] << 8) |
         (data[offset + 6] << 16) | (data[offset + 7] << 24))
      : ((data[offset + 4] << 24) | (data[offset + 5] << 16) |
         (data[offset + 6] << 8) | data[offset + 7]);
  const size_t directory = offset + ifd;
  if (directory + 2 > bytes.size()) return 1;
  const uint16_t count = Read16(data, directory, bytes.size(), little);
  for (uint16_t i = 0; i < count; ++i) {
    const size_t entry = directory + 2 + i * 12;
    if (entry + 12 > bytes.size()) break;
    if (Read16(data, entry, bytes.size(), little) != 0x0112) continue;
    const uint16_t type = Read16(data, entry + 2, bytes.size(), little);
    if (type != 3) return 1;
    const int value = Read16(data, entry + 8, bytes.size(), little);
    return value >= 1 && value <= 8 ? value : 1;
  }
  return 1;
}

bool DownscaleRgba(const unsigned char* source, int source_width,
                   int source_height, int target_width, int target_height,
                   std::vector<unsigned char>* output) {
  if (source_width <= 0 || source_height <= 0 || target_width <= 0 ||
      target_height <= 0 || target_width > source_width ||
      target_height > source_height)
    return false;
  output->resize(static_cast<size_t>(target_width) * target_height * 4);
  for (int y = 0; y < target_height; ++y) {
    const int y0 = static_cast<int>(int64_t(y) * source_height / target_height);
    const int y1 = std::max(y0 + 1, static_cast<int>(
        int64_t(y + 1) * source_height / target_height));
    for (int x = 0; x < target_width; ++x) {
      const int x0 = static_cast<int>(int64_t(x) * source_width / target_width);
      const int x1 = std::max(x0 + 1, static_cast<int>(
          int64_t(x + 1) * source_width / target_width));
      uint64_t sum[4] = {0, 0, 0, 0};
      uint64_t count = 0;
      for (int sy = y0; sy < y1; ++sy) {
        const unsigned char* row =
            source + (static_cast<size_t>(sy) * source_width + x0) * 4;
        for (int sx = x0; sx < x1; ++sx, row += 4) {
          sum[0] += row[0];
          sum[1] += row[1];
          sum[2] += row[2];
          sum[3] += row[3];
          ++count;
        }
      }
      unsigned char* out =
          output->data() + (static_cast<size_t>(y) * target_width + x) * 4;
      for (int c = 0; c < 4; ++c)
        out[c] = static_cast<unsigned char>((sum[c] + count / 2) / count);
    }
  }
  return true;
}

bool FitPreview(const unsigned char* source, int source_width, int source_height,
                int target_width, int target_height,
                std::vector<unsigned char>* rgba, int* width, int* height) {
  const double scale = std::min(
      1.0, std::min(double(target_width) / source_width,
                    double(target_height) / source_height));
  *width = std::max(1, static_cast<int>(std::lround(source_width * scale)));
  *height = std::max(1, static_cast<int>(std::lround(source_height * scale)));
  if (*width == source_width && *height == source_height) {
    rgba->assign(source, source + static_cast<size_t>(source_width) *
                                   source_height * 4);
    return true;
  }
  return DownscaleRgba(source, source_width, source_height, *width, *height,
                       rgba);
}

bool DecodeBytes(const unsigned char* bytes, size_t size, int target_width,
                 int target_height, std::vector<unsigned char>* rgba,
                 int* width, int* height) {
  if (!bytes || !size || size > static_cast<size_t>(std::numeric_limits<int>::max()))
    return false;
  int source_width = 0, source_height = 0, channels = 0;
  AssetGuard pixels;
  pixels.pixels = stbi_load_from_memory(
      bytes, static_cast<int>(size), &source_width, &source_height, &channels, 4);
  if (!pixels.pixels || source_width <= 0 || source_height <= 0) return false;
  return FitPreview(pixels.pixels, source_width, source_height, target_width,
                    target_height, rgba, width, height);
}

void ApplyOrientation(std::vector<unsigned char>* pixels, int* width, int* height,
                      int orientation) {
  if (orientation <= 1 || orientation > 8) return;
  const int w = *width, h = *height;
  const bool swap = orientation >= 5;
  const int dw = swap ? h : w, dh = swap ? w : h;
  std::vector<unsigned char> rotated(static_cast<size_t>(dw) * dh * 4);
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      int dx = x, dy = y;
      switch (orientation) {
        case 2: dx = w - 1 - x; dy = y; break;
        case 3: dx = w - 1 - x; dy = h - 1 - y; break;
        case 4: dx = x; dy = h - 1 - y; break;
        case 5: dx = y; dy = x; break;
        case 6: dx = h - 1 - y; dy = x; break;
        case 7: dx = h - 1 - y; dy = w - 1 - x; break;
        case 8: dx = y; dy = w - 1 - x; break;
        default: break;
      }
      std::memcpy(rotated.data() + (static_cast<size_t>(dy) * dw + dx) * 4,
                  pixels->data() + (static_cast<size_t>(y) * w + x) * 4, 4);
    }
  }
  pixels->swap(rotated);
  *width = dw;
  *height = dh;
}

struct JpegWriterContext {
  std::ofstream* file;
  bool ok;
};

void JpegWriteCallback(void* context, void* data, int size) {
  auto* writer = static_cast<JpegWriterContext*>(context);
  if (!writer->ok || size <= 0) return;
  writer->file->write(static_cast<const char*>(data), size);
  if (!*writer->file) writer->ok = false;
}

void WriteBytes(const std::filesystem::path& path, const unsigned char* data,
                size_t size, bool* ok) {
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  if (!file) {
    *ok = false;
    return;
  }
  file.write(reinterpret_cast<const char*>(data), size);
  *ok = static_cast<bool>(file);
}

bool ReplaceFile(const std::filesystem::path& temporary,
                 const std::filesystem::path& destination) {
  std::error_code error;
  std::filesystem::remove(destination, error);
  std::filesystem::rename(temporary, destination, error);
  if (!error) return true;
  std::filesystem::remove(temporary, error);
  return false;
}

const PrivacyPicturePresetAsset* FindAsset(const std::string& id) {
  for (const auto& asset : kPrivacyPicturePresetAssets) {
    if (id == asset.id) return &asset;
  }
  return nullptr;
}

}  // namespace

bool EnsurePrivacyPicturePresets(const std::filesystem::path& config_dir,
                                 std::string& error) {
  const auto directory = PrivacyPictureDirectory(config_dir) / "presets";
  std::error_code ec;
  std::filesystem::create_directories(directory, ec);
  if (ec) {
    error = "Cannot create privacy picture directory: " + ec.message();
    return false;
  }
  for (const auto& asset : kPrivacyPicturePresetAssets) {
    const auto destination = PrivacyPicturePresetPath(config_dir, asset.id);
    std::error_code stat_error;
    if (std::filesystem::is_regular_file(destination, stat_error) &&
        std::filesystem::file_size(destination, stat_error) == asset.size &&
        !stat_error)
      continue;
    auto temporary = destination;
    temporary += ".tmp";
    bool written = true;
    WriteBytes(temporary, asset.data, asset.size, &written);
    if (!written || !ReplaceFile(temporary, destination)) {
      error = "Cannot write privacy picture preset: " + std::string(asset.id);
      return false;
    }
  }
  return true;
}

std::vector<PrivacyPictureOption> BuildPrivacyPictureOptions(
    const std::filesystem::path& config_dir) {
  std::vector<PrivacyPictureOption> options;
  for (size_t i = 0; i < std::size(kPrivacyPicturePresetIds); ++i) {
    PrivacyPictureOption option;
    option.selection = std::string("preset:") + kPrivacyPicturePresetIds[i];
    option.name_key = kPresetNameKeys[i];
    option.path = PrivacyPicturePresetPath(config_dir, kPrivacyPicturePresetIds[i]);
    options.push_back(std::move(option));
  }
  std::error_code error;
  const auto custom = PrivacyPictureCustomPath(config_dir);
  if (std::filesystem::is_regular_file(custom, error) && !error) {
    PrivacyPictureOption option;
    option.selection = "custom";
    option.name_key = "自定义图片";
    option.path = custom;
    option.custom = true;
    options.push_back(std::move(option));
  }
  return options;
}

PrivacyPictureImportResult ImportPrivacyPicture(
    const std::filesystem::path& source,
    const std::filesystem::path& config_dir) {
  const std::string extension = LowerExtension(source);
  if (extension != ".png" && extension != ".jpg" && extension != ".jpeg")
    return PrivacyPictureImportResult::unsupported_format;
  std::vector<unsigned char> bytes;
  bool too_large = false;
  if (!ReadFile(source, kMaxPictureBytes, &bytes, &too_large))
    return too_large ? PrivacyPictureImportResult::too_large
                     : PrivacyPictureImportResult::unreadable;
  if (bytes.empty()) return PrivacyPictureImportResult::unreadable;

  int width = 0, height = 0;
  const bool jpeg = JpegFrames(bytes, &width, &height);
  if (extension == ".png") {
    if (!PngDimensions(bytes, &width, &height))
      return PrivacyPictureImportResult::unreadable;
  } else if (!jpeg) {
    return PrivacyPictureImportResult::unreadable;
  }
  if (width > kMaxDimension || height > kMaxDimension ||
      int64_t(width) * height > kMaxPixels)
    return PrivacyPictureImportResult::too_large;

  AssetGuard pixels;
  int decoded_width = 0, decoded_height = 0, channels = 0;
  pixels.pixels = stbi_load_from_memory(
      bytes.data(), static_cast<int>(bytes.size()), &decoded_width,
      &decoded_height, &channels, 4);
  if (!pixels.pixels || decoded_width <= 0 || decoded_height <= 0)
    return PrivacyPictureImportResult::unreadable;
  if (decoded_width > kMaxDimension || decoded_height > kMaxDimension ||
      int64_t(decoded_width) * decoded_height > kMaxPixels)
    return PrivacyPictureImportResult::too_large;

  std::vector<unsigned char> oriented(
      pixels.pixels,
      pixels.pixels + static_cast<size_t>(decoded_width) * decoded_height * 4);
  width = decoded_width;
  height = decoded_height;
  ApplyOrientation(&oriented, &width, &height, JpegExifOrientation(bytes));
  std::vector<unsigned char> resized;
  const unsigned char* final_pixels = oriented.data();
  if (std::max(width, height) > kMaxOutputEdge) {
    const double scale = double(kMaxOutputEdge) / std::max(width, height);
    const int target_width = std::max(1, static_cast<int>(std::lround(width * scale)));
    const int target_height = std::max(1, static_cast<int>(std::lround(height * scale)));
    if (!DownscaleRgba(oriented.data(), width, height, target_width, target_height,
                       &resized))
      return PrivacyPictureImportResult::unreadable;
    final_pixels = resized.data();
    width = target_width;
    height = target_height;
  }

  std::error_code ec;
  std::filesystem::create_directories(PrivacyPictureDirectory(config_dir), ec);
  if (ec) return PrivacyPictureImportResult::write_failed;
  const auto destination = PrivacyPictureCustomPath(config_dir);
  auto temporary = destination;
  temporary += ".tmp";
  std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
  if (!file) return PrivacyPictureImportResult::write_failed;
  JpegWriterContext writer{&file, true};
  const int written = stbi_write_jpg_to_func(&JpegWriteCallback, &writer, width,
                                             height, 4, final_pixels, 92);
  file.close();
  if (!written || !writer.ok || !file) {
    std::filesystem::remove(temporary, ec);
    return PrivacyPictureImportResult::write_failed;
  }
  if (!ReplaceFile(temporary, destination))
    return PrivacyPictureImportResult::write_failed;
  return PrivacyPictureImportResult::ok;
}

bool DecodePrivacyPicturePreview(const std::filesystem::path& path,
                                 int target_width, int target_height,
                                 std::vector<unsigned char>* rgba, int* width,
                                 int* height) {
  if (!rgba || !width || !height) return false;
  std::vector<unsigned char> bytes;
  if (!ReadFile(path, kPreviewMaxBytes, &bytes) || bytes.empty()) return false;
  return DecodeBytes(bytes.data(), bytes.size(), target_width, target_height,
                     rgba, width, height);
}

bool DecodePrivacyPresetPreview(const std::string& preset_id, int target_width,
                                int target_height,
                                std::vector<unsigned char>* rgba, int* width,
                                int* height) {
  if (!rgba || !width || !height) return false;
  const auto* asset = FindAsset(preset_id);
  if (!asset) return false;
  return DecodeBytes(asset->data, asset->size, target_width, target_height, rgba,
                     width, height);
}

}  // namespace crossdesk
