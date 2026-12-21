/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-21
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _WAKE_ON_LAN_H_
#define _WAKE_ON_LAN_H_

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace crossdesk::wol {

struct Endpoint {
  std::string mac, ipv4;
  bool operator==(const Endpoint& other) const {
    return mac == other.mac && ipv4 == other.ipv4;
  }
};
struct Adapter {
  Endpoint endpoint;
  std::string name;
  bool wired;
  std::optional<bool> magic_packet;
};
struct Diagnostics {
  std::vector<Adapter> adapters;
  std::optional<bool> fast_startup;
};

Diagnostics Inspect();
std::optional<Endpoint> Parse(std::string mac, const std::string& ipv4);
std::array<uint8_t, 102> MagicPacket(const std::array<uint8_t, 6>& address);
bool Send(const Endpoint& endpoint);
bool Reachable(const std::string& host, unsigned port);

}  // namespace crossdesk::wol

#endif
