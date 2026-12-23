/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-09
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _REMOTE_DISPLAY_SETTINGS_STORE_H_
#define _REMOTE_DISPLAY_SETTINGS_STORE_H_

#include <filesystem>
#include <map>
#include <mutex>
#include <optional>

#include <nlohmann/json_fwd.hpp>
#include <remote_action.h>

namespace crossdesk {

struct ToolbarPreferences {
  bool privacy_screen = false;
  bool audio = true;
  bool microphone = false;
  bool fullscreen = false;
  bool lock_remote = false;
};

class RemoteDisplaySettingsStore {
public:
  bool Load(const std::filesystem::path &path);
  std::vector<DisplayResolutionPreference> GetResolutions(const std::string &device) const;
  bool FollowsController(const std::string &device, const std::string &display_key) const;
  bool RememberResolution(const std::string &device,
                          const DisplayResolutionPreference &preference,
                          bool follow_controller = false);

  std::optional<VideoSettings> GetVideoSettings(const std::string &device) const;
  bool RememberVideoSettings(const std::string &device, const VideoSettings &settings);

  ToolbarPreferences GetToolbarPreferences(const std::string &device) const;
  bool RememberToolbarSetting(const std::string &device,
                              bool ToolbarPreferences::*setting, bool enabled);

private:
  struct DevicePreferences {
    std::vector<DisplayResolutionPreference> fixed;
    std::vector<std::string> following;

    void ReadModes(const nlohmann::json &values);
    void ReadFollowKeys(const nlohmann::json &keys);
    bool Follows(const std::string &key) const;
  };

  mutable std::mutex mutex_;
  std::filesystem::path path_;
  std::map<std::string, DevicePreferences> resolutions_;
  std::map<std::string, VideoSettings> video_;
  std::map<std::string, ToolbarPreferences> toolbars_;
};

} // namespace crossdesk

#endif
