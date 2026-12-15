/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-13
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SERVER_IDENTITIES_H_
#define _SERVER_IDENTITIES_H_

#include <cstring>
#include <map>
#include <stdexcept>
#include <string>

#include <nlohmann/json.hpp>

namespace crossdesk {

// Only authenticated bindings belong in this table. An unassigned credential
// from a pre-migration cache has no implicit relationship to the current host.
struct ServerIdentities {
  static constexpr const char* kFile = "server_identities.json";
  // The obsolete cache field stays an empty C string for older readers.
  // Distinguish a missing private file after migration from a first upgrade.
  static constexpr char kMigrated[17] = "\0server-table-v1";
  static bool Migrated(const char (&slot)[17]) { return std::memcmp(slot, kMigrated, sizeof(slot)) == 0; }

  std::map<std::string, std::string> entries;
  std::string unassigned;

  static bool Valid(const std::string& value) {
    return value.size() == 16 && value[9] == '@' && value.find_first_not_of("0123456789") == 9 &&
           value.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ", 10) ==
               std::string::npos;
  }

  std::string Find(const std::string& endpoint) const {
    const auto it = entries.find(endpoint);
    return it == entries.end() ? std::string{} : it->second;
  }

  nlohmann::json Encode() const {
    auto rows = nlohmann::json::array();
    for (const auto& [endpoint, identity] : entries)
      rows.push_back({{"endpoint", endpoint}, {"identity", identity}});
    nlohmann::json value{{"version", 1}, {"servers", std::move(rows)}, {"unassigned", unassigned}};
    if (value.dump().size() > 65536) throw std::runtime_error("Server identity storage full");
    return value;
  }

  static ServerIdentities Decode(const nlohmann::json& value) {
    if (!value.is_object() || value.size() != 3 || value.at("version") != 1 ||
        !value.at("servers").is_array() || !value.at("unassigned").is_string())
      throw std::runtime_error("Invalid server identity table");
    ServerIdentities result;
    result.unassigned = value.at("unassigned").get<std::string>();
    if (!result.unassigned.empty() && !Valid(result.unassigned))
      throw std::runtime_error("Invalid unassigned device identity");
    for (const auto& row : value.at("servers")) {
      if (!row.is_object() || row.size() != 2 || !row.at("endpoint").is_string() ||
          !row.at("identity").is_string())
        throw std::runtime_error("Invalid server record");
      const auto& endpoint = row.at("endpoint").get_ref<const std::string&>();
      const auto& identity = row.at("identity").get_ref<const std::string&>();
      if (endpoint.empty() || !Valid(identity) || !result.entries.emplace(endpoint, identity).second)
        throw std::runtime_error("Invalid server identity");
    }
    return result;
  }
};

}  // namespace crossdesk

#endif
