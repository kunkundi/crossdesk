#include "remote_display_settings_store.h"

#include <algorithm>
#include <fstream>
#include <optional>
#include <stdexcept>

#include <display_resolution_preferences.h>

#include "common/private_file.h"

namespace crossdesk {
namespace {
using Json = nlohmann::json;
constexpr std::uintmax_t kMaxStoreBytes = 8 * 1024 * 1024;

// Older clients treat every entry in "devices" as a fixed startup mode and
// discard unknown fields on save. Keep follow keys outside their file.
std::filesystem::path FollowPath(std::filesystem::path path) {
  return path.replace_extension(".follow.json");
}

Json ReadStore(const std::filesystem::path &path) {
  if (!std::filesystem::exists(path))
    return Json{{"version", 1}, {"devices", Json::object()}};
  if (std::filesystem::file_size(path) > kMaxStoreBytes)
    throw std::runtime_error("Display settings too large");
  std::ifstream input(path, std::ios::binary);
  auto json = Json::parse(input);
  if (json.at("version") != 1 || !json.at("devices").is_object())
    throw std::runtime_error("Invalid display settings");
  return json;
}

// Fixed startup modes are authoritative even if the optional file cannot
// be read. Never replace an unreadable file with an empty set of keys.
std::optional<Json> ReadFollowStore(const std::filesystem::path &path) {
  try {
    return ReadStore(FollowPath(path));
  } catch (const std::exception &) {
    return std::nullopt;
  }
}

void WriteStore(const std::filesystem::path &path, const Json &json) {
  const auto text = json.dump(2);
  if (text.size() > kMaxStoreBytes)
    throw std::runtime_error("Display settings too large");
  private_file::EnsureDirectory(path.parent_path());
  private_file::Write(path, text);
}

bool ReplaceDevice(Json &store, const std::string &device, Json values) {
  auto &devices = store.at("devices");
  if (values.empty()) return devices.erase(device) != 0;
  if (devices.contains(device) && devices.at(device) == values) return false;
  devices[device] = std::move(values);
  return true;
}

bool SaveSetting(const std::filesystem::path &path, const char *section,
                 const std::string &device, const Json &value) {
  if (path.empty()) return false;
  try {
    auto shared = ReadStore(path);
    shared[section][device] = value;
    WriteStore(path, shared);
    return true;
  } catch (const std::exception &) {
    return false;
  }
}
} // namespace

void RemoteDisplaySettingsStore::DevicePreferences::ReadModes(const Json &values) {
  std::vector<DisplayResolutionPreference> modes;
  if (!ReadDisplayResolutionPreferences(values, modes)) return;
  for (size_t i = 0; i < modes.size(); ++i) {
    if (values[i].contains("follow_controller") && values[i]["follow_controller"] == true)
      following.push_back(std::move(modes[i].display_key));
    else
      fixed.push_back(std::move(modes[i]));
  }
}

bool RemoteDisplaySettingsStore::DevicePreferences::Follows(const std::string &key) const {
  return std::find(following.begin(), following.end(), key) != following.end();
}

void RemoteDisplaySettingsStore::DevicePreferences::ReadFollowKeys(const Json &keys) {
  if (!keys.is_array() || keys.size() > kMaxResolutionDisplays) return;
  for (const auto &value : keys) {
    if (fixed.size() + following.size() >= kMaxResolutionDisplays) break;
    if (!value.is_string()) continue;
    const auto &key = value.get_ref<const std::string &>();
    if (key.empty() || key.size() > 1024 || key.find('\0') != std::string::npos || Follows(key))
      continue;
    // An explicit choice made in a client without follow support takes precedence.
    if (std::none_of(fixed.begin(), fixed.end(),
                     [&](const auto &mode) { return mode.display_key == key; }))
      following.push_back(key);
  }
}

bool RemoteDisplaySettingsStore::Load(const std::filesystem::path &path) {
  std::lock_guard lock(mutex_);
  path_ = path;
  resolutions_.clear();
  video_.clear();
  toolbars_.clear();
  try {
    auto shared = ReadStore(path_);
    std::vector<std::string> migrate;
    for (const auto &[device, values] : shared.at("devices").items()) {
      if (device.empty()) continue;
      auto &preferences = resolutions_[device];
      preferences.ReadModes(values);
      if (!preferences.following.empty()) migrate.push_back(device);
    }
    const auto video = shared.find("video_settings");
    if (video != shared.end() && video->is_object()) {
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
    const auto toolbars = shared.find("toolbar");
    if (toolbars != shared.end() && toolbars->is_object()) {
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
      }
    }
    auto follow = ReadFollowStore(path_);
    if (!follow) return true;
    for (const auto &[device, keys] : follow->at("devices").items()) {
      if (!device.empty()) resolutions_[device].ReadFollowKeys(keys);
    }
    // Move legacy inline flags out of the startup modes. Install the keys
    // first so an interrupted migration can safely run again on next launch.
    if (!migrate.empty()) {
      for (const auto &device : migrate) {
        const auto &preferences = resolutions_.at(device);
        ReplaceDevice(*follow, device, preferences.following);
        ReplaceDevice(shared, device, DisplayResolutionPreferencesJson(preferences.fixed));
      }
      WriteStore(FollowPath(path_), *follow);
      WriteStore(path_, shared);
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
  return found->second.fixed;
}

bool RemoteDisplaySettingsStore::FollowsController(
    const std::string &device, const std::string &display_key) const {
  std::lock_guard lock(mutex_);
  const auto found = resolutions_.find(device);
  return found != resolutions_.end() && found->second.Follows(display_key);
}

bool RemoteDisplaySettingsStore::RememberResolution(
    const std::string &device, const DisplayResolutionPreference &preference,
    bool follow_controller) {
  if (device.empty() || !ValidDisplayResolutionPreference(preference))
    return false;
  std::lock_guard lock(mutex_);
  if (path_.empty()) return false;
  try {
    // Start with the latest on-disk settings, including changes made to
    // other displays, video settings and toolbar preferences by older clients.
    auto shared = ReadStore(path_);
    auto follow = ReadFollowStore(path_);
    if (!follow && follow_controller) return false;
    DevicePreferences updated;
    if (shared.at("devices").contains(device))
      updated.ReadModes(shared.at("devices").at(device));
    if (follow && follow->at("devices").contains(device))
      updated.ReadFollowKeys(follow->at("devices").at(device));
    auto &[fixed, following] = updated;
    std::erase(following, preference.display_key);
    std::erase_if(fixed, [&](const auto &mode) { return mode.display_key == preference.display_key; });
    if (fixed.size() + following.size() >= kMaxResolutionDisplays) {
      if (!fixed.empty()) fixed.erase(fixed.begin());
      else following.erase(following.begin());
    }
    if (follow_controller) following.push_back(preference.display_key);
    else fixed.push_back(preference);

    auto modes = DisplayResolutionPreferencesJson(fixed);
    if (!follow && !following.empty()) {
      // Preserve other legacy inline flags until migration is possible.
      for (const auto &entry : shared.at("devices").at(device))
        if (updated.Follows(entry.at("display_key").get_ref<const std::string &>()))
          modes.push_back(entry);
    }
    const bool write_fixed = ReplaceDevice(shared, device, std::move(modes));
    const bool write_follow = follow && ReplaceDevice(*follow, device, following);
    // Install the new choice before removing the previous one. A fixed
    // entry wins if replacement is interrupted between the two writes.
    if (write_follow && follow_controller) WriteStore(FollowPath(path_), *follow);
    if (write_fixed) WriteStore(path_, shared);
    if (write_follow && !follow_controller) WriteStore(FollowPath(path_), *follow);
    resolutions_[device] = std::move(updated);
    return true;
  } catch (const std::exception &) {
    return false;
  }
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
  if (!SaveSetting(path_, "video_settings", device,
                   {settings.quality, settings.frame_rate, settings.preference})) return false;
  video_[device] = {settings.quality, settings.frame_rate, settings.preference};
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
  auto saved = it == toolbars_.end() ? ToolbarPreferences{} : it->second;
  saved.*setting = enabled;
  if (!SaveSetting(path_, "toolbar", device,
                   {{"privacy_screen", saved.privacy_screen}, {"audio", saved.audio},
                    {"microphone", saved.microphone}, {"fullscreen", saved.fullscreen},
                    {"lock_remote", saved.lock_remote}})) return false;
  toolbars_[device] = saved;
  return true;
}

} // namespace crossdesk
