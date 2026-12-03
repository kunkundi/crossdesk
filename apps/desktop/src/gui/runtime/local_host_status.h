/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-09
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _LOCAL_HOST_STATUS_H_
#define _LOCAL_HOST_STATUS_H_

#include <nlohmann/json.hpp>

namespace crossdesk {

// IPC snapshots and reliable host_info packets can be enqueued by different
// threads. Revisions are scoped to the existing controller admission epoch.
inline bool AcceptLocalHostInfo(nlohmann::json& controller, uint64_t revision) {
  if (!revision) return !controller.contains("host_info_revision");
  const auto previous = controller.find("host_info_revision");
  if (previous != controller.end() && revision <= previous->get<uint64_t>()) return false;
  controller["host_info_revision"] = revision;
  return true;
}

// Pending sections survive deferred settings and failed local persistence.
// Clear each flag only after its section has been applied successfully.
struct LocalHostStatus {
  nlohmann::json values = nlohmann::json::object();
  bool config_dirty = true;
  bool identity_dirty = true;
  bool controllers_dirty = true;
  bool trusted_dirty = true;

  void Reset() {
    values.clear();
    config_dirty = identity_dirty = controllers_dirty = trusted_dirty = true;
  }

  void Merge(const nlohmann::json& update) {
    const auto changed = [&](const char* field) {
      return update.contains(field) &&
          (!values.contains(field) || update.at(field) != values.at(field));
    };
    config_dirty |= changed("config");
    identity_dirty |= changed("identity") || changed("self_hosted");
    controllers_dirty |= changed("controllers");
    trusted_dirty |= changed("trusted");
    values.update(update);
  }
};

}  // namespace crossdesk

#endif