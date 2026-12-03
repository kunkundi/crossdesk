#include "remote_resolution_store.h"

#include <fstream>
#include <set>

#include <display_resolution_preferences.h>

#include "common/private_file.h"

namespace crossdesk {
namespace {
constexpr std::uintmax_t kMaxStoreBytes = 8 * 1024 * 1024;
}

bool RemoteResolutionStore::Load(const std::filesystem::path &path) {
  std::lock_guard lock(mutex_);
  path_ = path;
  dirty_ = false;
  devices_.clear();
  manual_privacy_devices_.clear();
  try {
    if (!std::filesystem::exists(path_)) return true;
    if (std::filesystem::file_size(path_) > kMaxStoreBytes) return false;
    std::ifstream input(path_, std::ios::binary);
    const auto json = nlohmann::json::parse(input);
    if (json.at("version") != 1 || !json.at("devices").is_object())
      return false;
    if (const auto manual = json.find("privacy_manual"); manual != json.end()) {
      if (manual->is_object()) manual->get_to(manual_privacy_devices_);
      else for (const auto &id : manual->get<std::set<std::string>>())
        manual_privacy_devices_.emplace(id, "");
    }
    for (const auto &[device, values] : json.at("devices").items()) {
      std::vector<DisplayResolutionPreference> preferences;
      if (!device.empty() && ReadDisplayResolutionPreferences(values, preferences))
        devices_.emplace(device, std::move(preferences));
    }
    if (!json.contains("privacy_manual")) {
      const auto following = json.value("privacy_auto_fit", std::set<std::string>{});
      for (const auto &entry : devices_)
        if (!following.count(entry.first)) manual_privacy_devices_.emplace(entry.first, "");
    }
    return true;
  } catch (const std::exception &) {
    devices_.clear();
    manual_privacy_devices_.clear();
    return false;
  }
}

std::vector<DisplayResolutionPreference>
RemoteResolutionStore::Get(const std::string &device) const {
  std::lock_guard lock(mutex_);
  const auto found = devices_.find(device);
  return found == devices_.end() ? std::vector<DisplayResolutionPreference>{}
                                : found->second;
}

bool RemoteResolutionStore::AutoFitPrivacyDisplay(const std::string &device) const {
  std::lock_guard lock(mutex_);
  return !device.empty() && !manual_privacy_devices_.count(device);
}

DisplayResolution RemoteResolutionStore::PrivacyDisplayTarget(const std::string &device,
    DisplayResolution monitor) const {
  std::lock_guard lock(mutex_);
  if (device.empty()) return {};
  const auto manual = manual_privacy_devices_.find(device);
  if (manual == manual_privacy_devices_.end()) return monitor;
  // Only a fixed choice explicitly associated with the privacy output can
  // become its creation target. A saved physical monitor mode cannot.
  const auto modes = devices_.find(device);
  if (modes != devices_.end()) {
    for (const auto &entry : modes->second)
      if (entry.display_key == manual->second) return entry.resolution;
  }
  return {};
}

bool RemoteResolutionStore::FollowPrivacyDisplay(const std::string &device, const std::string &display_key) {
  if (device.empty() || display_key.empty()) return false;
  std::lock_guard lock(mutex_);
  const auto previous = manual_privacy_devices_.extract(device);
  if (!previous.empty()) dirty_ = true;
  if (auto found = devices_.find(device); found != devices_.end()) {
    const auto removed = std::erase_if(found->second, [&](const auto &p) {
      return p.display_key == display_key || (!previous.empty() && p.display_key == previous.mapped());
    });
    if (removed) dirty_ = true;
    if (found->second.empty()) devices_.erase(found);
  }
  return !dirty_ || SaveLocked();
}

bool RemoteResolutionStore::Remember(
    const std::string &device, const DisplayResolutionPreference &preference, bool fixed_privacy_mode) {
  if (device.empty() || !ValidDisplayResolutionPreference(preference)) return false;
  std::lock_guard lock(mutex_);
  auto &preferences = devices_[device];
  // Commit the preference and its privacy binding together after host confirmation.
  if (fixed_privacy_mode) {
    auto &key = manual_privacy_devices_[device];
    if (key != preference.display_key) {
      std::erase_if(preferences, [&](const auto &p) { return p.display_key == key; });
      key = preference.display_key;
      dirty_ = true;
    }
  }
  const auto found = std::find_if(preferences.begin(), preferences.end(),
      [&](const auto &saved) { return saved.display_key == preference.display_key; });
  if (found != preferences.end()) {
    if (found->resolution == preference.resolution && found->pixel_size == preference.pixel_size)
      return !dirty_ || SaveLocked();
    *found = preference;
  } else {
    if (preferences.size() >= kMaxResolutionDisplays) preferences.erase(preferences.begin());
    preferences.push_back(preference);
  }
  dirty_ = true;
  return SaveLocked();
}

bool RemoteResolutionStore::SaveLocked() {
  if (path_.empty()) return false;
  try {
    nlohmann::json json{{"version", 1}, {"devices", nlohmann::json::object()}};
    for (const auto &[id, saved] : devices_)
      json["devices"][id] = DisplayResolutionPreferencesJson(saved);
    json["privacy_manual"] = manual_privacy_devices_;
    const auto text = json.dump(2);
    if (text.size() > kMaxStoreBytes) return false;
    private_file::EnsureDirectory(path_.parent_path());
    private_file::Write(path_, text);
    dirty_ = false;
    return true;
  } catch (const std::exception &) {
    return false;
  }
}

} // namespace crossdesk
