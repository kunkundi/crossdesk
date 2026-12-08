/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-08
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _LAN_INTERFACE_POLICY_H_
#define _LAN_INTERFACE_POLICY_H_

#include <array>
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>

namespace crossdesk::lan {

namespace detail {

inline std::string ToLowerAscii(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (unsigned char ch : input) {
    out.push_back(static_cast<char>(std::tolower(ch)));
  }
  return out;
}

inline bool IsTokenSeparator(char ch) {
  return !std::isalnum(static_cast<unsigned char>(ch));
}

inline bool ContainsToken(std::string_view haystack, std::string_view token) {
  if (token.empty() || haystack.size() < token.size()) return false;
  size_t pos = 0;
  while ((pos = haystack.find(token, pos)) != std::string_view::npos) {
    const bool left_ok = pos == 0 || IsTokenSeparator(haystack[pos - 1]);
    const size_t end = pos + token.size();
    const bool right_ok =
        end == haystack.size() || IsTokenSeparator(haystack[end]);
    if (left_ok && right_ok) return true;
    ++pos;
  }
  return false;
}

inline bool StartsWithIgnoreCase(std::string_view value,
                                 std::string_view prefix) {
  if (value.size() < prefix.size()) return false;
  for (size_t i = 0; i < prefix.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(value[i])) !=
        std::tolower(static_cast<unsigned char>(prefix[i]))) {
      return false;
    }
  }
  return true;
}

inline bool ParseIpv4Octets(std::string_view ip, std::array<uint8_t, 4>& out) {
  if (ip.empty()) return false;
  size_t pos = 0;
  for (size_t part = 0; part < 4; ++part) {
    if (pos >= ip.size()) return false;
    size_t dot = (part < 3) ? ip.find('.', pos) : ip.size();
    if (part < 3 && dot == std::string_view::npos) return false;
    const size_t len = dot - pos;
    if (len == 0 || len > 3) return false;
    uint32_t val = 0;
    for (size_t i = pos; i < dot; ++i) {
      const char ch = ip[i];
      if (ch < '0' || ch > '9') return false;
      val = val * 10u + static_cast<uint32_t>(ch - '0');
    }
    if (val > 255u) return false;
    out[part] = static_cast<uint8_t>(val);
    pos = dot + 1;
  }
  return pos == ip.size() + 1;
}

}  // namespace detail

// RFC 2544 benchmarking block 198.18.0.0/15, used by Clash/Mihomo/sing-box TUN
// adapters as their Fake-IP address pool.
inline bool IsFakeIpOrBenchmarkIpv4(std::string_view address) {
  std::array<uint8_t, 4> octets{};
  if (!detail::ParseIpv4Octets(address, octets)) return false;
  return octets[0] == 198 && (octets[1] == 18 || octets[1] == 19);
}

inline bool IsKnownTunOrProxyAdapterName(std::string_view name,
                                         std::string_view description = {}) {
  const std::string lower_name = detail::ToLowerAscii(name);
  const std::string lower_desc = detail::ToLowerAscii(description);

  static constexpr std::array<std::string_view, 18> kSubstrings = {
      "wintun",     "clash",      "mihomo",    "flclash",   "sing-tun",
      "sing-box",   "singbox",    "v2rayn",    "v2ray",     "nekoray",
      "hiddify",    "shadowrocket", "surge",   "wireguard", "tailscale",
      "zerotier",   "openvpn",    "mullvad",
  };
  for (std::string_view needle : kSubstrings) {
    if (lower_name.find(needle) != std::string_view::npos ||
        lower_desc.find(needle) != std::string_view::npos) {
      return true;
    }
  }

  static constexpr std::array<std::string_view, 4> kTokens = {
      "meta", "anyconnect", "nordlynx", "tun",
  };
  for (std::string_view token : kTokens) {
    if (detail::ContainsToken(lower_name, token) ||
        detail::ContainsToken(lower_desc, token)) {
      return true;
    }
  }

  static constexpr std::array<std::string_view, 6> kPrefixes = {
      "utun", "tun", "tap", "wg", "feth", "ppp",
  };
  for (std::string_view prefix : kPrefixes) {
    if (detail::StartsWithIgnoreCase(lower_name, prefix)) {
      return true;
    }
  }

  return false;
}

inline uint8_t LanInterfacePriorityRank(bool is_wired, bool is_wireless,
                                        bool is_hardware,
                                        bool is_tun_or_virtual,
                                        std::string_view address) {
  if (IsFakeIpOrBenchmarkIpv4(address)) return 5;
  if (is_tun_or_virtual) return 4;
  if (is_hardware) {
    if (is_wired) return 0;
    if (is_wireless) return 1;
    return 2;
  }
  return 3;
}

}  // namespace crossdesk::lan

#endif  // _LAN_INTERFACE_POLICY_H_
