/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-20
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _GUI_RUNTIME_PRIVACY_PICTURE_H_
#define _GUI_RUNTIME_PRIVACY_PICTURE_H_

#include <filesystem>
#include <string>
#include <vector>

#include "privacy/privacy_picture.h"

namespace crossdesk {

struct PrivacyPictureOption {
  std::string selection;  // Persisted value: "preset:<id>" or "custom".
  std::string name_key;   // Catalog key, translated for the current language.
  std::filesystem::path path;
  bool custom = false;
};

enum class PrivacyPictureImportResult {
  ok,
  unsupported_format,
  too_large,
  unreadable,
  write_failed,
};

// Writes the embedded presets when missing or outdated. Safe to call often.
bool EnsurePrivacyPicturePresets(const std::filesystem::path& config_dir,
                                 std::string& error);

// Presets followed by the imported custom picture when one exists.
std::vector<PrivacyPictureOption> BuildPrivacyPictureOptions(
    const std::filesystem::path& config_dir);

// Validates, applies EXIF orientation and re-encodes a selected PNG/JPG as a
// bounded JPEG in the config directory. Metadata such as GPS is not preserved.
PrivacyPictureImportResult ImportPrivacyPicture(
    const std::filesystem::path& source,
    const std::filesystem::path& config_dir);

// Decode and area-downscale for Slint thumbnails without trusting the input.
bool DecodePrivacyPicturePreview(const std::filesystem::path& path,
                                 int target_width, int target_height,
                                 std::vector<unsigned char>* rgba, int* width,
                                 int* height);
bool DecodePrivacyPresetPreview(const std::string& preset_id,
                                int target_width, int target_height,
                                std::vector<unsigned char>* rgba, int* width,
                                int* height);

}  // namespace crossdesk

#endif
