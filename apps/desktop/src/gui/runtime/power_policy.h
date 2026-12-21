/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-22
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _POWER_POLICY_H_
#define _POWER_POLICY_H_

#include <filesystem>

#include "power_protocol.h"

namespace crossdesk::power {
struct Endpoint {
  std::string id, scope, address, pin;
  unsigned port = 0;
  bool Lan() const { return !address.empty(); }
  std::string Index() const;
};
class Policy {
 public:
  void Load(const std::filesystem::path& directory, const std::string& owner);
  bool Ready() const { return !path_.empty(); }
  bool Enabled() const { return Ready() && data_.at("enabled") == true; }
  uint64_t Revision() const {
    return Ready() ? data_.at("revision").get<uint64_t>() : 0;
  }
  bool SetEnabled(bool enabled, bool local);
  bool RememberPin(const Endpoint& endpoint);
  std::string Pin(const Endpoint& endpoint) const;
  std::string Binding(const Endpoint& endpoint) const;
  bool Bind(const Endpoint& endpoint, const std::string& key);
  bool Forget(const std::string& id, const std::string& scope);

 private:
  bool Store(const Endpoint& endpoint, const std::string& key);
  bool Save(Json next);
  std::filesystem::path path_;
  Json data_;
};
}  // namespace crossdesk::power

#endif
