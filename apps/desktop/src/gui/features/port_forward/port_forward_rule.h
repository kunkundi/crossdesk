/*
 * CrossDesk port mapping: rule model and validation.
 */

#ifndef CROSSDESK_GUI_FEATURES_PORT_FORWARD_PORT_FORWARD_RULE_H_
#define CROSSDESK_GUI_FEATURES_PORT_FORWARD_PORT_FORWARD_RULE_H_

#include <cstddef>
#include <cstdint>
#include <string>

#include <nlohmann/json.hpp>

namespace crossdesk {

struct PortForwardRule {
  std::string id;
  std::string name;
  std::uint16_t local_port = 0;
  std::string remote_host = "127.0.0.1";
  std::uint16_t remote_port = 0;
  bool enabled = true;
};

inline constexpr std::size_t kMaxPortForwardRulesPerDevice = 32;
inline constexpr std::size_t kMaxPortForwardNameBytes = 64;
inline constexpr std::size_t kMaxPortForwardHostBytes = 253;

std::string NewPortForwardRuleId();
std::string TrimPortForwardText(const std::string& value);
// Accepts host names, IPv4 and IPv6 literals (with or without brackets).
std::string NormalizePortForwardRemoteHost(const std::string& value);
bool ValidPortForwardRemoteHost(const std::string& host);
// The host relay only dials loopback targets on the controlled computer:
// 127.0.0.0/8, ::1, or the literal name localhost.
bool IsPortForwardLoopbackHost(const std::string& host);
bool ValidPortForwardName(const std::string& name);
// Returns an empty string when the rule is valid, otherwise a stable
// machine-readable error code that the UI translates.
std::string ValidatePortForwardRule(const PortForwardRule& rule);
nlohmann::json PortForwardRuleToJson(const PortForwardRule& rule);
bool PortForwardRuleFromJson(const nlohmann::json& value, PortForwardRule* rule);

}  // namespace crossdesk

#endif  // CROSSDESK_GUI_FEATURES_PORT_FORWARD_PORT_FORWARD_RULE_H_
