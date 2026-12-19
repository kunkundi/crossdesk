/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-20
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _PRIVACY_PICTURE_H_
#define _PRIVACY_PICTURE_H_

#include <filesystem>
#include <string>

namespace crossdesk {

// Bundled privacy pictures are materialised below the user's config directory.
// The selection stored in config.ini is either "preset:<id>" or "custom".
inline constexpr const char* kPrivacyPicturePresetIds[] = {
    "aurora", "dunes", "tide", "forest"};
inline constexpr const char* kDefaultPrivacyPicturePreset =
    kPrivacyPicturePresetIds[0];

inline bool IsPrivacyPicturePreset(const std::string& id) {
  for (const auto* preset : kPrivacyPicturePresetIds)
    if (id == preset) return true;
  return false;
}

inline std::string DefaultPrivacyPictureSelection() {
  return std::string("preset:") + kDefaultPrivacyPicturePreset;
}

inline bool IsValidPrivacyPictureSelection(const std::string& selection) {
  if (selection == "custom") return true;
  const std::string prefix = "preset:";
  return selection.rfind(prefix, 0) == 0 &&
         IsPrivacyPicturePreset(selection.substr(prefix.size()));
}

inline std::string NormalizePrivacyPictureSelection(const std::string& value) {
  return IsValidPrivacyPictureSelection(value) ? value
                                               : DefaultPrivacyPictureSelection();
}

inline std::filesystem::path PrivacyPictureDirectory(
    const std::filesystem::path& config_dir) {
  return config_dir / "privacy";
}

inline std::filesystem::path PrivacyPicturePresetPath(
    const std::filesystem::path& config_dir, const std::string& id) {
  return PrivacyPictureDirectory(config_dir) / "presets" / (id + ".jpg");
}

inline std::filesystem::path PrivacyPictureCustomPath(
    const std::filesystem::path& config_dir) {
  return PrivacyPictureDirectory(config_dir) / "custom.jpg";
}

inline std::filesystem::path ResolvePrivacyPicturePath(
    const std::filesystem::path& config_dir, const std::string& selection) {
  const std::string normalized = NormalizePrivacyPictureSelection(selection);
  if (normalized == "custom") return PrivacyPictureCustomPath(config_dir);
  return PrivacyPicturePresetPath(config_dir,
                                  normalized.substr(std::string("preset:").size()));
}

}  // namespace crossdesk

#endif
