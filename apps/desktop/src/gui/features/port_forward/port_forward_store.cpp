#include "features/port_forward/port_forward_store.h"

#include <fstream>
#include <set>
#include <sstream>

#include "common/private_file.h"

namespace crossdesk {
namespace {
constexpr std::uintmax_t kMaxStoreBytes = 1024 * 1024;
constexpr int kStoreVersion = 1;
}  // namespace

bool PortForwardStore::Load(const std::filesystem::path& path) {
  std::lock_guard lock(mutex_);
  path_ = path;
  loaded_ = true;
  devices_.clear();
  std::error_code error;
  if (!std::filesystem::exists(path_, error)) return true;
  try {
    if (!std::filesystem::is_regular_file(path_, error) ||
        std::filesystem::file_size(path_, error) > kMaxStoreBytes)
      return false;
    std::ifstream input(path_, std::ios::binary);
    if (!input) return false;
    const auto json = nlohmann::json::parse(input, nullptr, false);
    if (json.is_discarded() || !json.is_object() ||
        json.value("version", 0) != kStoreVersion)
      return false;
    const auto devices = json.find("devices");
    if (devices == json.end() || !devices->is_object()) return false;
    std::map<std::string, std::vector<PortForwardRule>> parsed_devices;
    for (const auto& [device_key, entries] : devices->items()) {
      if (device_key.empty() || device_key.size() > 1024 ||
          !entries.is_array() ||
          entries.size() > kMaxPortForwardRulesPerDevice)
        continue;
      std::vector<PortForwardRule> rules;
      std::set<std::string> ids;
      std::set<std::uint16_t> local_ports;
      for (const auto& entry : entries) {
        PortForwardRule rule;
        if (!PortForwardRuleFromJson(entry, &rule)) continue;
        if (!ids.insert(rule.id).second ||
            !local_ports.insert(rule.local_port).second)
          continue;
        rules.push_back(std::move(rule));
      }
      if (!rules.empty()) parsed_devices.emplace(device_key, std::move(rules));
    }
    devices_ = std::move(parsed_devices);
    return true;
  } catch (const std::exception&) {
    devices_.clear();
    return false;
  }
}

bool PortForwardStore::Loaded() const {
  std::lock_guard lock(mutex_);
  return loaded_;
}

std::vector<PortForwardRule> PortForwardStore::Rules(
    const std::string& device_key) const {
  std::lock_guard lock(mutex_);
  const auto found = devices_.find(device_key);
  return found == devices_.end() ? std::vector<PortForwardRule>{}
                                 : found->second;
}

bool PortForwardStore::SaveRules(
    const std::string& device_key,
    const std::vector<PortForwardRule>& rules) {
  if (device_key.empty() || device_key.size() > 1024 ||
      rules.size() > kMaxPortForwardRulesPerDevice)
    return false;
  std::set<std::string> ids;
  std::set<std::uint16_t> local_ports;
  for (const auto& rule : rules) {
    if (!ValidatePortForwardRule(rule).empty() || !ids.insert(rule.id).second ||
        !local_ports.insert(rule.local_port).second)
      return false;
  }
  std::lock_guard lock(mutex_);
  if (!loaded_ || path_.empty()) return false;
  auto updated = devices_;
  if (rules.empty())
    updated.erase(device_key);
  else
    updated[device_key] = rules;
  if (!SaveAll(updated)) return false;
  devices_ = std::move(updated);
  return true;
}

bool PortForwardStore::SaveAll(
    const std::map<std::string, std::vector<PortForwardRule>>& devices) const {
  try {
    nlohmann::json json{{"version", kStoreVersion},
                        {"devices", nlohmann::json::object()}};
    for (const auto& [device_key, rules] : devices) {
      auto entries = nlohmann::json::array();
      for (const auto& rule : rules)
        entries.push_back(PortForwardRuleToJson(rule));
      json["devices"][device_key] = std::move(entries);
    }
    const auto text = json.dump(2);
    if (text.size() > kMaxStoreBytes) return false;
    private_file::EnsureDirectory(path_.parent_path());
    private_file::Write(path_, text);
    return true;
  } catch (const std::exception&) {
    return false;
  }
}

}  // namespace crossdesk
