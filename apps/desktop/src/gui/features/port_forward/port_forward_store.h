/*
 * CrossDesk port mapping: persisted per-device rules.
 */

#ifndef CROSSDESK_GUI_FEATURES_PORT_FORWARD_PORT_FORWARD_STORE_H_
#define CROSSDESK_GUI_FEATURES_PORT_FORWARD_PORT_FORWARD_STORE_H_

#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "features/port_forward/port_forward_rule.h"

namespace crossdesk {

class PortForwardStore {
 public:
  // Loads "port_forward.json". Missing files are an empty store; malformed
  // files fail the load and leave the in-memory store empty.
  bool Load(const std::filesystem::path& path);
  bool Loaded() const;
  std::vector<PortForwardRule> Rules(const std::string& device_key) const;
  // Validates and atomically persists the full list for one device. Rejects
  // duplicate local ports, invalid rules, oversized lists, or write failures
  // without changing the in-memory state.
  bool SaveRules(const std::string& device_key,
                 const std::vector<PortForwardRule>& rules);

 private:
  bool SaveAll(
      const std::map<std::string, std::vector<PortForwardRule>>& devices) const;
  mutable std::mutex mutex_;
  std::filesystem::path path_;
  bool loaded_ = false;
  std::map<std::string, std::vector<PortForwardRule>> devices_;
};

}  // namespace crossdesk

#endif  // CROSSDESK_GUI_FEATURES_PORT_FORWARD_PORT_FORWARD_STORE_H_
