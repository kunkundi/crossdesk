#include "features/port_forward/port_forward_rule.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <random>

#include <asio/ip/address.hpp>

namespace crossdesk {
namespace {
bool IsAllowedHostCharacter(unsigned char value) {
  return std::isalnum(value) != 0 || value == '.' || value == '-' ||
         value == ':' || value == '_' || value == '%';
}

std::string StripBrackets(std::string host) {
  if (host.size() >= 2 && host.front() == '[' && host.back() == ']')
    return host.substr(1, host.size() - 2);
  return host;
}
}  // namespace

std::string TrimPortForwardText(const std::string& value) {
  std::size_t begin = 0;
  while (begin < value.size() &&
         std::isspace(static_cast<unsigned char>(value[begin])) != 0)
    ++begin;
  std::size_t end = value.size();
  while (end > begin &&
         std::isspace(static_cast<unsigned char>(value[end - 1])) != 0)
    --end;
  return value.substr(begin, end - begin);
}

std::string NewPortForwardRuleId() {
  static std::atomic<std::uint64_t> counter{0};
  std::random_device random;
  const std::uint64_t high =
      (static_cast<std::uint64_t>(random()) << 32) ^ random();
  const std::uint64_t low =
      (static_cast<std::uint64_t>(
           std::chrono::steady_clock::now().time_since_epoch().count()) <<
       16) ^
      ++counter;
  std::uint64_t values[2] = {high, low};
  static constexpr char hex[] = "0123456789abcdef";
  std::string id;
  id.reserve(16);
  for (auto value : values) {
    for (int shift = 60; shift >= 0; shift -= 4)
      id.push_back(hex[(value >> shift) & 0xF]);
  }
  return id;
}

std::string NormalizePortForwardRemoteHost(const std::string& value) {
  return StripBrackets(TrimPortForwardText(value));
}

bool ValidPortForwardRemoteHost(const std::string& host) {
  if (host.empty() || host.size() > kMaxPortForwardHostBytes) return false;
  for (unsigned char value : host) {
    if (IsAllowedHostCharacter(value)) continue;
    return false;
  }
  // Reject an unbracketed value that still carries bracket artifacts.
  return host.find('[') == std::string::npos &&
         host.find(']') == std::string::npos;
}

bool IsPortForwardLoopbackHost(const std::string& host) {
  if (!ValidPortForwardRemoteHost(host)) return false;
  std::string lower = host;
  std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  if (lower == "localhost") return true;
  asio::error_code error;
  const auto address = asio::ip::make_address(host, error);
  return !error && address.is_loopback();
}

bool ValidPortForwardName(const std::string& name) {
  if (name.size() > kMaxPortForwardNameBytes) return false;
  for (unsigned char value : name) {
    if (value < 0x20 || value == 0x7f) return false;
  }
  return true;
}

std::string ValidatePortForwardRule(const PortForwardRule& rule) {
  if (rule.id.empty() || rule.id.size() > 64) return "invalid_rule";
  if (rule.local_port == 0) return "invalid_local_port";
  if (rule.remote_port == 0) return "invalid_remote_port";
  if (!ValidPortForwardName(rule.name)) return "invalid_name";
  if (!ValidPortForwardRemoteHost(rule.remote_host))
    return "invalid_remote_host";
  return {};
}

nlohmann::json PortForwardRuleToJson(const PortForwardRule& rule) {
  return nlohmann::json{{"id", rule.id},
                        {"name", rule.name},
                        {"local_port", rule.local_port},
                        {"remote_host", rule.remote_host},
                        {"remote_port", rule.remote_port},
                        {"enabled", rule.enabled}};
}

bool PortForwardRuleFromJson(const nlohmann::json& value,
                             PortForwardRule* rule) {
  if (!rule || !value.is_object()) return false;
  try {
    const auto id = value.at("id");
    const auto local_port = value.at("local_port");
    const auto remote_host = value.at("remote_host");
    const auto remote_port = value.at("remote_port");
    if (!id.is_string() || !local_port.is_number_unsigned() ||
        !remote_host.is_string() || !remote_port.is_number_unsigned())
      return false;
    if (local_port.get<std::uint64_t>() > 65535 ||
        remote_port.get<std::uint64_t>() > 65535)
      return false;
    PortForwardRule parsed;
    parsed.id = id.get<std::string>();
    parsed.local_port = static_cast<std::uint16_t>(local_port.get<std::uint64_t>());
    parsed.remote_host = NormalizePortForwardRemoteHost(remote_host.get<std::string>());
    parsed.remote_port =
        static_cast<std::uint16_t>(remote_port.get<std::uint64_t>());
    if (value.contains("name")) {
      if (!value.at("name").is_string()) return false;
      parsed.name = TrimPortForwardText(value.at("name").get<std::string>());
    }
    if (value.contains("enabled")) {
      if (!value.at("enabled").is_boolean()) return false;
      parsed.enabled = value.at("enabled").get<bool>();
    }
    if (!ValidatePortForwardRule(parsed).empty()) return false;
    *rule = std::move(parsed);
    return true;
  } catch (const std::exception&) {
    return false;
  }
}

}  // namespace crossdesk
