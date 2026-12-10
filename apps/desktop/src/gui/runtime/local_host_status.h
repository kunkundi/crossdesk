/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-09
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _LOCAL_HOST_STATUS_H_
#define _LOCAL_HOST_STATUS_H_

#include <nlohmann/json.hpp>
#include <string>

namespace crossdesk {

// Pending sections survive deferred settings and failed local persistence.
// Clear each flag only after its section has been applied successfully.
struct LocalHostStatus {
  nlohmann::json values = nlohmann::json::object();
  // Retain the last advertised paths across detach so a host crash can be diagnosed.
  std::string diagnostic_log_directory, diagnostic_component_directory;
  bool config_dirty = true;
  bool identity_dirty = true;
  bool server_identities_dirty = false;
  bool controllers_dirty = true;
  bool trusted_dirty = true;

  void Reset() {
    values.clear();
    config_dirty = identity_dirty = controllers_dirty = trusted_dirty = true;
    server_identities_dirty = false;
  }

  void Merge(const nlohmann::json& update) {
    if (update.contains("diagnostic_log_directory")) {
      diagnostic_log_directory = update.value("diagnostic_log_directory", "");
      diagnostic_component_directory = update.value("diagnostic_component_log_directory", "");
    }
    const auto changed = [&](const char* field) {
      return update.contains(field) &&
          (!values.contains(field) || update.at(field) != values.at(field));
    };
    config_dirty |= changed("config");
    identity_dirty |= changed("identity") || changed("self_hosted");
    server_identities_dirty |= changed("server_identities");
    controllers_dirty |= changed("controllers");
    trusted_dirty |= changed("trusted");
    values.update(update);
  }
};

}  // namespace crossdesk

#endif
