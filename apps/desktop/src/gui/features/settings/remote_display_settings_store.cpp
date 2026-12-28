#include "remote_display_settings_store.h"

#include <algorithm>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string_view>

#include <display_resolution_preferences.h>

#include "common/private_file.h"

namespace crossdesk {
namespace {
using Json = nlohmann::json;
constexpr std::uintmax_t kMaxStoreBytes = 8 * 1024 * 1024;
constexpr size_t kMaxDisplayKeyBytes = 1024;

// Keep explicit follow choices alongside fixed modes, separate from the
// legacy settings and .follow.json files that older clients may rewrite.
std::filesystem::path FixedResolutionPath(std::filesystem::path path) {
  return path.replace_extension(".fixed.json");
}

std::vector<std::string> ReadFollowKeys(const Json &values) {
  std::vector<std::string> keys;
  if (!values.is_array() || values.size() > kMaxResolutionDisplays) return keys;
  for (const auto &value : values) {
    if (!value.is_string()) continue;
    const auto &key = value.get_ref<const std::string &>();
    if (key.empty() || key.size() > kMaxDisplayKeyBytes || key.find('\0') != std::string::npos ||
        std::find(keys.begin(), keys.end(), key) != keys.end()) continue;
    keys.push_back(key);
  }
  return keys;
}

// A temporary viewport borrows the physical monitor's wire identity. Never
// replay its zoom on the physical desktop. PipeWire node IDs are session-only.
std::string ScaleKey(std::string key, bool virtual_follow) {
  constexpr std::string_view mutter = "mutter|";
  if (key.starts_with(mutter)) {
    const auto stream = key.find('|', mutter.size());
    if (stream != std::string::npos) key.resize(stream);
  }
  return (virtual_follow ? "viewport/" : "display/") + key;
}

bool MatchesScale(std::string_view saved, std::string_view current) {
  const auto prefix = current.substr(0, current.find('/') + 1);
  return saved.starts_with(prefix) &&
         MatchesDisplayPreference(saved.substr(prefix.size()), current.substr(prefix.size()));
}

constexpr size_t kMaxScales = 2 * kMaxResolutionDisplays;
constexpr size_t kMaxScaleKeyBytes = kMaxDisplayKeyBytes + std::string_view("viewport/").size();

std::map<std::string, int> ReadScales(const Json &values) {
  std::map<std::string, int> scales;
  if (!values.is_object()) return scales;
  for (const auto &[key, value] : values.items()) {
    if (key.empty() || key.size() > kMaxScaleKeyBytes || key.find('\0') != std::string::npos ||
        !value.is_number_integer() || value < 100 || value > 500) continue;
    scales.emplace(key, value.get<int>());
    if (scales.size() == kMaxScales) break;
  }
  return scales;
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

bool ReplaceDevice(Json &devices, const std::string &device, Json values) {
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
  followed_displays_.clear();
  scales_.clear();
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
    const auto follow = fixed.find("follow_controller");
    if (follow != fixed.end() && follow->is_object()) {
      for (const auto &[device, values] : follow->items()) {
        auto keys = ReadFollowKeys(values);
        if (!device.empty() && !keys.empty()) followed_displays_.emplace(device, std::move(keys));
      }
    }
    const auto scales = fixed.find("scales");
    if (scales != fixed.end() && scales->is_object()) {
      for (const auto &[device, values] : scales->items()) {
        auto steps = ReadScales(values);
        if (!device.empty() && !steps.empty()) scales_.emplace(device, std::move(steps));
      }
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
        const auto mode = value.find("cursor_mode");
        if (mode != value.end() && mode->is_number_integer() &&
            *mode >= static_cast<int>(StreamCursorMode::Local) &&
            *mode <= static_cast<int>(StreamCursorMode::Hidden))
          saved.cursor_mode = static_cast<StreamCursorMode>(mode->get<int>());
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
  const auto follow = followed_displays_.find(device);
  if (follow == followed_displays_.end() ||
      std::none_of(follow->second.begin(), follow->second.end(),
                   [&](const auto &key) { return MatchesDisplayPreference(key, display_key); }))
    return false;
  // A fixed mode saved by an older client overrides a stale follow choice.
  const auto found = fixed_resolutions_.find(device);
  return found == fixed_resolutions_.end() ||
         std::none_of(found->second.begin(), found->second.end(),
                      [&](const auto &mode) { return MatchesDisplayPreference(mode.display_key, display_key); });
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
    auto &devices = store.at("devices");
    std::vector<DisplayResolutionPreference> fixed;
    if (const auto it = devices.find(device);
        it != devices.end() && !ReadDisplayResolutionPreferences(*it, fixed))
      return false;
    auto &follow = store["follow_controller"];
    if (!follow.is_object()) follow = Json::object();
    std::vector<std::string> following;
    if (const auto it = follow.find(device); it != follow.end())
      following = ReadFollowKeys(*it);
    const auto matches = [&](const auto &key) { return MatchesDisplayPreference(key, preference.display_key); };
    std::erase_if(fixed, [&](const auto &mode) { return matches(mode.display_key); });
    std::erase_if(following, matches);
    if (follow_controller) {
      if (following.size() >= kMaxResolutionDisplays) following.erase(following.begin());
      following.push_back(preference.display_key);
    } else {
      if (fixed.size() >= kMaxResolutionDisplays) fixed.erase(fixed.begin());
      fixed.push_back(preference);
    }
    bool changed = ReplaceDevice(devices, device, DisplayResolutionPreferencesJson(fixed));
    if (ReplaceDevice(follow, device, following)) changed = true;
    // macOS implements DPI and resolution with the same display mode. A
    // later explicit fixed mode already captures its exact Retina backing.
    std::optional<std::map<std::string, int>> remaining_scales;
    if (!follow_controller && preference.pixel_size) {
      const auto superseded = ScaleKey(preference.display_key, false);
      auto scales = store.find("scales");
      if (scales != store.end() && scales->contains(device) && scales->at(device).is_object()) {
        auto &values = scales->at(device);
        remaining_scales = ReadScales(values);
        if (std::erase_if(*remaining_scales, [&](const auto &item) { return MatchesScale(item.first, superseded); })) {
          values = *remaining_scales;
          changed = true;
        }
      }
    }
    if (changed) WriteStore(path, store);
    if (remaining_scales) scales_[device] = std::move(*remaining_scales);
    if (fixed.empty()) fixed_resolutions_.erase(device);
    else fixed_resolutions_[device] = std::move(fixed);
    if (following.empty()) followed_displays_.erase(device);
    else followed_displays_[device] = std::move(following);
    return true;
  } catch (const std::exception &) {
    return false;
  }
}

int RemoteDisplaySettingsStore::GetScale(
    const std::string &device, const DisplayResolutionInfo &display) const {
  std::lock_guard lock(mutex_);
  const auto found = scales_.find(device);
  if (found == scales_.end()) return 0;
  const auto key = ScaleKey(display.PreferenceKey(), display.virtual_follow);
  const auto it = found->second.find(key);
  if (it != found->second.end()) return it->second;
  if (display.preference_key.empty()) return 0;
  const auto instance = found->second.find(ScaleKey(display.display_key, display.virtual_follow));
  if (instance != found->second.end()) return instance->second;
  // Legacy DPI entries have no timestamps. Avoid picking an arbitrary
  // monitor's scale if several previous IDs disagree.
  int legacy = 0;
  for (const auto &[saved, percent] : found->second) {
    if (!MatchesScale(saved, key)) continue;
    if (legacy && legacy != percent) return 0;
    legacy = percent;
  }
  return legacy;
}

bool RemoteDisplaySettingsStore::RememberScale(
    const std::string &device, const DisplayResolutionInfo &display) {
  const int percent = display.ScalePercent();
  if (device.empty() || !ValidDisplayResolutionPreference(display.CurrentPreference()) ||
      percent < 100 || percent > 500 || !display.SupportsScale(percent)) return false;
  std::lock_guard lock(mutex_);
  if (path_.empty()) return false;
  try {
    const auto path = FixedResolutionPath(path_);
    auto store = ReadStore(path);
    auto &values = store["scales"][device];
    auto scales = ReadScales(values);
    const auto key = ScaleKey(display.PreferenceKey(), display.virtual_follow);
    std::erase_if(scales, [&](const auto &item) { return MatchesScale(item.first, key); });
    if (scales.size() >= kMaxScales) scales.erase(scales.begin());
    scales[key] = percent;
    if (values != scales) {
      values = scales;
      WriteStore(path, store);
    }
    scales_[device] = std::move(scales);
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
  return SaveToolbarLocked(device, saved);
}

bool RemoteDisplaySettingsStore::RememberCursorMode(const std::string &device, StreamCursorMode mode) {
  if (device.empty() || mode < StreamCursorMode::Local || mode > StreamCursorMode::Hidden) return false;
  std::lock_guard lock(mutex_);
  const auto it = toolbars_.find(device);
  auto saved = it == toolbars_.end() ? ToolbarPreferences{} : it->second;
  if (saved.cursor_mode == mode) return true;
  saved.cursor_mode = mode;
  return SaveToolbarLocked(device, saved);
}

bool RemoteDisplaySettingsStore::SaveToolbarLocked(
    const std::string &device, const ToolbarPreferences &saved) {
  Json value{{"privacy_screen", saved.privacy_screen}, {"audio", saved.audio},
             {"microphone", saved.microphone}, {"fullscreen", saved.fullscreen},
             {"lock_remote", saved.lock_remote}};
  if (saved.cursor_mode) value["cursor_mode"] = static_cast<int>(*saved.cursor_mode);
  if (!SaveSetting(path_, "toolbar", device, value)) return false;
  toolbars_[device] = saved;
  return true;
}

} // namespace crossdesk
