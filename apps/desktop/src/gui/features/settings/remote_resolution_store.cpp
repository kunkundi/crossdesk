#include "remote_resolution_store.h"

#include <fstream>

#include <display_resolution_preferences.h>

#include "common/private_file.h"

namespace crossdesk {
namespace {
constexpr std::uintmax_t kMaxStoreBytes = 8 * 1024 * 1024;
}

bool RemoteResolutionStore::Load(const std::filesystem::path &path) {
  std::lock_guard lock(mutex_);
  path_ = path;
  devices_.clear();
  try {
    if (!std::filesystem::exists(path_)) return true;
    if (std::filesystem::file_size(path_) > kMaxStoreBytes) return false;
    std::ifstream input(path_, std::ios::binary);
    const auto json = nlohmann::json::parse(input);
    if (json.at("version") != 1 || !json.at("devices").is_object())
      return false;
    for (const auto &[device, values] : json.at("devices").items()) {
      std::vector<DisplayResolutionPreference> preferences;
      if (device.empty() || !ReadDisplayResolutionPreferences(values, preferences)) continue;
      auto &entries = devices_[device];
      for (size_t i = 0; i < preferences.size(); ++i)
        entries.push_back({std::move(preferences[i]), values[i].contains("follow_controller") &&
                           values[i]["follow_controller"] == true});
    }
    return true;
  } catch (const std::exception &) {
    return false;
  }
}

std::vector<DisplayResolutionPreference>
RemoteResolutionStore::Get(const std::string &device) const {
  std::lock_guard lock(mutex_);
  const auto found = devices_.find(device);
  std::vector<DisplayResolutionPreference> fixed;
  if (found != devices_.end()) {
    for (const auto &entry : found->second)
      if (!entry.follow_controller) fixed.push_back(entry.mode);
  }
  return fixed;
}

bool RemoteResolutionStore::FollowsController(const std::string &device,
                                             const std::string &display_key) const {
  std::lock_guard lock(mutex_);
  const auto found = devices_.find(device);
  return found != devices_.end() && std::any_of(found->second.begin(), found->second.end(),
      [&](const Entry &entry) { return entry.mode.display_key == display_key && entry.follow_controller; });
}

bool RemoteResolutionStore::Remember(
    const std::string &device, const DisplayResolutionPreference &preference,
    bool follow_controller) {
  if (device.empty() || !ValidDisplayResolutionPreference(preference))
    return false;
  std::lock_guard lock(mutex_);
  if (path_.empty()) return false;
  auto updated = devices_;
  auto &preferences = updated[device];
  const auto found = std::find_if(preferences.begin(), preferences.end(),
      [&](const auto &saved) { return saved.mode.display_key == preference.display_key; });
  if (found != preferences.end()) {
    if (found->follow_controller == follow_controller &&
        found->mode.resolution == preference.resolution &&
        found->mode.pixel_size == preference.pixel_size) return true;
    *found = {preference, follow_controller};
  } else {
    if (preferences.size() >= kMaxResolutionDisplays)
      preferences.erase(preferences.begin());
    preferences.push_back({preference, follow_controller});
  }
  try {
    nlohmann::json json{{"version", 1}, {"devices", nlohmann::json::object()}};
    for (const auto &[id, saved] : updated) {
      auto &values = json["devices"][id] = nlohmann::json::array();
      for (const auto &entry : saved) {
        auto value = DisplayResolutionPreferenceJson(entry.mode);
        if (entry.follow_controller) value["follow_controller"] = true;
        values.push_back(std::move(value));
      }
    }
    const auto text = json.dump(2);
    if (text.size() > kMaxStoreBytes) return false;
    private_file::EnsureDirectory(path_.parent_path());
    private_file::Write(path_, text);
    devices_ = std::move(updated);
    return true;
  } catch (const std::exception &) {
    return false;
  }
}

} // namespace crossdesk
