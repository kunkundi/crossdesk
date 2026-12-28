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

#include <remote_action.h>

namespace crossdesk {

// Persisted values also define the order of the control bar menu.
enum class StreamCursorMode { Local = 0, Remote = 1, Hidden = 2 };

struct ToolbarPreferences {
  bool privacy_screen = false;
  bool audio = true;
  bool microphone = false;
  bool fullscreen = false;
  bool lock_remote = false;
  std::optional<StreamCursorMode> cursor_mode;
};

class RemoteDisplaySettingsStore {
public:
  bool Load(const std::filesystem::path &path);
  std::vector<DisplayResolutionPreference> GetResolutions(const std::string &device) const;
  bool FollowsController(const std::string &device, const std::string &display_key) const;
  bool RememberResolution(const std::string &device,
                          const DisplayResolutionPreference &preference,
                          bool follow_controller = false);
  int GetScale(const std::string &device, const DisplayResolutionInfo &display) const;
  bool RememberScale(const std::string &device, const DisplayResolutionInfo &display);

  std::optional<VideoSettings> GetVideoSettings(const std::string &device) const;
  bool RememberVideoSettings(const std::string &device, const VideoSettings &settings);

  ToolbarPreferences GetToolbarPreferences(const std::string &device) const;
  bool RememberToolbarSetting(const std::string &device,
                              bool ToolbarPreferences::*setting, bool enabled);
  bool RememberCursorMode(const std::string &device, StreamCursorMode mode);

private:
  bool SaveToolbarLocked(const std::string &device, const ToolbarPreferences &saved);
  mutable std::mutex mutex_;
  std::filesystem::path path_;
  std::map<std::string, std::vector<DisplayResolutionPreference>> fixed_resolutions_;
  std::map<std::string, std::vector<std::string>> followed_displays_;
  std::map<std::string, std::map<std::string, int>> scales_;
  std::map<std::string, VideoSettings> video_;
  std::map<std::string, ToolbarPreferences> toolbars_;
};

} // namespace crossdesk

#endif
