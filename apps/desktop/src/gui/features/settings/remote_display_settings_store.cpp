#include "remote_display_settings_store.h"

#include <algorithm>
#include <fstream>

#include <display_resolution_preferences.h>

#include "common/private_file.h"

namespace crossdesk {
namespace {
constexpr std::uintmax_t kMaxStoreBytes = 8 * 1024 * 1024;
}

bool RemoteDisplaySettingsStore::Load(const std::filesystem::path &path) {
  std::lock_guard lock(mutex_);
  path_ = path;
  resolutions_.clear();
  video_.clear();
  toolbars_.clear();
  super_screens_.clear();
  try {
    if (!std::filesystem::exists(path_)) return true;
    if (std::filesystem::file_size(path_) > kMaxStoreBytes) return false;
    std::ifstream input(path_, std::ios::binary);
    const auto json = nlohmann::json::parse(input);
    if (json.at("version") != 1 || !json.at("devices").is_object())
      return false;
    for (const auto &[device, values] : json.at("devices").items()) {
      std::vector<DisplayResolutionPreference> preferences;
      if (!device.empty() && ReadDisplayResolutionPreferences(values, preferences))
        resolutions_.emplace(device, std::move(preferences));
    }
    const auto video = json.find("video_settings");
    if (video != json.end() && video->is_object()) {
      for (const auto &[device, value] : video->items()) {
        if (device.empty() || !value.is_array() || value.size() != 3 ||
            !std::all_of(value.begin(), value.end(), [](const auto &v) {
              return v.is_number_integer() && v >= 0 && v <= kVideoFrameRates.back();
            })) continue;
        const VideoSettings settings{value[0].get<int>(), value[1].get<int>(),
                                     value[2].get<int>()};
        if (ValidVideoSettings(settings)) video_.emplace(device, settings);
      }
    }
    const auto toolbars = json.find("toolbar");
    if (toolbars != json.end() && toolbars->is_object()) {
      for (const auto &[device, value] : toolbars->items()) {
        if (device.empty() || !value.is_object()) continue;
        auto &saved = toolbars_[device];
        const auto read = [&toolbar = value](const char *name, bool &setting) {
          const auto it = toolbar.find(name);
          if (it != toolbar.end() && it->is_boolean()) setting = it->get<bool>();
        };
        read("privacy_screen", saved.privacy_screen);
        read("audio", saved.audio);
        read("microphone", saved.microphone);
        read("fullscreen", saved.fullscreen);
        read("lock_remote", saved.lock_remote);
        read("follow_controller_resolution", saved.follow_controller_resolution);
      }
    }
    const auto ss = json.find("super_screen");
    if (ss != json.end() && ss->is_object()) {
      for (const auto &[device, value] : ss->items()) {
        if (device.empty() || !value.is_object()) continue;
        SuperScreenPreference pref;
        pref.turn_off_physical_displays =
            value.value("turn_off_physical_displays", true);
        pref.width = value.value("width", 2560);
        pref.height = value.value("height", 1440);
        pref.refresh_rate = value.value("refresh_rate", 144);
        pref.sync_capture_fps = value.value("sync_capture_fps", true);
        if (ValidSuperScreenResolution(pref.width, pref.height) &&
            ValidSuperScreenRefreshRate(pref.refresh_rate)) {
          super_screens_.emplace(device, pref);
        }
      }
    }
    return true;
  } catch (const std::exception &) {
    return false;
  }
}

std::vector<DisplayResolutionPreference>
RemoteDisplaySettingsStore::GetResolutions(const std::string &device) const {
  std::lock_guard lock(mutex_);
  const auto found = resolutions_.find(device);
  if (found == resolutions_.end()) return {};
  return found->second;
}

bool RemoteDisplaySettingsStore::RememberResolution(
    const std::string &device, const DisplayResolutionPreference &preference) {
  if (device.empty() || !ValidDisplayResolutionPreference(preference))
    return false;
  std::lock_guard lock(mutex_);
  auto updated = resolutions_;
  auto &preferences = updated[device];
  const auto found = std::find_if(preferences.begin(), preferences.end(),
      [&](const auto &saved) { return saved.display_key == preference.display_key; });
  if (found != preferences.end()) {
    if (found->resolution == preference.resolution &&
        found->pixel_size == preference.pixel_size) return true;
    *found = preference;
  } else {
    if (preferences.size() >= kMaxResolutionDisplays)
      preferences.erase(preferences.begin());
    preferences.push_back(preference);
  }
  if (!Save(updated, video_, toolbars_, super_screens_)) return false;
  resolutions_ = std::move(updated);
  return true;
}

std::optional<VideoSettings> RemoteDisplaySettingsStore::GetVideoSettings(
    const std::string &device) const {
  std::lock_guard lock(mutex_);
  const auto it = video_.find(device);
  if (it == video_.end()) return {};
  return it->second;
}

bool RemoteDisplaySettingsStore::RememberVideoSettings(
    const std::string &device, const VideoSettings &settings) {
  if (device.empty() || !ValidVideoSettings(settings)) return false;
  std::lock_guard lock(mutex_);
  const auto it = video_.find(device);
  if (it != video_.end() && it->second.quality == settings.quality &&
      it->second.frame_rate == settings.frame_rate &&
      it->second.preference == settings.preference) return true;
  auto updated = video_;
  updated[device] = {settings.quality, settings.frame_rate, settings.preference};
  if (!Save(resolutions_, updated, toolbars_, super_screens_)) return false;
  video_ = std::move(updated);
  return true;
}

ToolbarPreferences RemoteDisplaySettingsStore::GetToolbarPreferences(
    const std::string &device) const {
  std::lock_guard lock(mutex_);
  const auto it = toolbars_.find(device);
  return it == toolbars_.end() ? ToolbarPreferences{} : it->second;
}

bool RemoteDisplaySettingsStore::RememberToolbarSetting(
    const std::string &device, bool ToolbarPreferences::*setting, bool enabled) {
  if (device.empty() || !setting) return false;
  // Privacy confirmations can arrive while the UI changes audio or fullscreen.
  std::lock_guard lock(mutex_);
  const auto it = toolbars_.find(device);
  if (it != toolbars_.end() && it->second.*setting == enabled) return true;
  auto updated = toolbars_;
  updated[device].*setting = enabled;
  if (!Save(resolutions_, video_, updated, super_screens_)) return false;
  toolbars_ = std::move(updated);
  return true;
}

std::optional<RemoteDisplaySettingsStore::SuperScreenPreference>
RemoteDisplaySettingsStore::GetSuperScreenPreference(
    const std::string &device) const {
  std::lock_guard lock(mutex_);
  const auto it = super_screens_.find(device);
  if (it == super_screens_.end()) return {};
  return it->second;
}

bool RemoteDisplaySettingsStore::RememberSuperScreenPreference(
    const std::string &device, const SuperScreenPreference &preference) {
  if (device.empty() ||
      !ValidSuperScreenResolution(preference.width, preference.height) ||
      !ValidSuperScreenRefreshRate(preference.refresh_rate)) {
    return false;
  }
  std::lock_guard lock(mutex_);
  const auto it = super_screens_.find(device);
  if (it != super_screens_.end() && it->second == preference) return true;
  auto updated = super_screens_;
  updated[device] = preference;
  if (!Save(resolutions_, video_, toolbars_, updated)) return false;
  super_screens_ = std::move(updated);
  return true;
}

bool RemoteDisplaySettingsStore::Save(
    const Resolutions &resolutions, const VideoPreferences &video,
    const Toolbars &toolbars,
    const SuperScreenPreferences &super_screens) const {
  if (path_.empty()) return false;
  try {
    nlohmann::json json{{"version", 1}, {"devices", nlohmann::json::object()}};
    for (const auto &[id, saved] : resolutions)
      json["devices"][id] = DisplayResolutionPreferencesJson(saved);
    for (const auto &[id, settings] : video)
      json["video_settings"][id] = {settings.quality, settings.frame_rate, settings.preference};
    for (const auto &[id, saved] : toolbars)
      json["toolbar"][id] = {{"privacy_screen", saved.privacy_screen},
                             {"audio", saved.audio}, {"microphone", saved.microphone},
                             {"fullscreen", saved.fullscreen},
                             {"lock_remote", saved.lock_remote},
                             {"follow_controller_resolution",
                              saved.follow_controller_resolution}};
    for (const auto &[id, pref] : super_screens)
      json["super_screen"][id] = {
          {"turn_off_physical_displays", pref.turn_off_physical_displays},
          {"width", pref.width},
          {"height", pref.height},
          {"refresh_rate", pref.refresh_rate},
          {"sync_capture_fps", pref.sync_capture_fps}};
    const auto text = json.dump(2);
    if (text.size() > kMaxStoreBytes) return false;
    private_file::EnsureDirectory(path_.parent_path());
    private_file::Write(path_, text);
    return true;
  } catch (const std::exception &) {
    return false;
  }
}

} // namespace crossdesk
