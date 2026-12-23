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

// Follow is the default. Only explicit fixed modes chosen since this change
// override it. Older clients may rewrite both "devices" and .follow.json.
std::filesystem::path FixedResolutionPath(std::filesystem::path path) {
  return path.replace_extension(".fixed.json");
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

bool RemoteDisplaySettingsStore::Load(const std::filesystem::path &path) {
  std::lock_guard lock(mutex_);
  path_ = path;
  fixed_resolutions_.clear();
  video_.clear();
  toolbars_.clear();
  bool loaded = true;
  try {
    const auto fixed = ReadStore(FixedResolutionPath(path_));
    for (const auto &[device, values] : fixed.at("devices").items()) {
      std::vector<DisplayResolutionPreference> modes;
      if (!device.empty() && ReadDisplayResolutionPreferences(values, modes) && !modes.empty())
        fixed_resolutions_.emplace(device, std::move(modes));
    }
  } catch (const std::exception &) {
    // A damaged resolution file must not discard video or toolbar settings.
    loaded = false;
  }
  try {
    const auto shared = ReadStore(path_);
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
    return loaded;
  } catch (const std::exception &) {
    return false;
  }
}

std::vector<DisplayResolutionPreference>
RemoteDisplaySettingsStore::GetResolutions(const std::string &device) const {
  std::lock_guard lock(mutex_);
  const auto found = fixed_resolutions_.find(device);
  if (found == fixed_resolutions_.end()) return {};
  return found->second;
}

bool RemoteDisplaySettingsStore::FollowsController(
    const std::string &device, const std::string &display_key) const {
  std::lock_guard lock(mutex_);
  const auto found = fixed_resolutions_.find(device);
  return found == fixed_resolutions_.end() ||
         std::none_of(found->second.begin(), found->second.end(),
                      [&](const auto &mode) { return mode.display_key == display_key; });
}

bool RemoteDisplaySettingsStore::RememberResolution(
    const std::string &device, const DisplayResolutionPreference &preference,
    bool follow_controller) {
  if (device.empty() || !ValidDisplayResolutionPreference(preference))
    return false;
  std::lock_guard lock(mutex_);
  if (path_.empty()) return false;
  try {
    const auto path = FixedResolutionPath(path_);
    auto store = ReadStore(path);
    const auto &devices = store.at("devices");
    std::vector<DisplayResolutionPreference> fixed;
    if (const auto it = devices.find(device);
        it != devices.end() && !ReadDisplayResolutionPreferences(*it, fixed))
      return false;
    std::erase_if(fixed, [&](const auto &mode) { return mode.display_key == preference.display_key; });
    if (!follow_controller) {
      if (fixed.size() >= kMaxResolutionDisplays) fixed.erase(fixed.begin());
      fixed.push_back(preference);
    }
    if (ReplaceDevice(store, device, DisplayResolutionPreferencesJson(fixed)))
      WriteStore(path, store);
    if (fixed.empty()) fixed_resolutions_.erase(device);
    else fixed_resolutions_[device] = std::move(fixed);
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
