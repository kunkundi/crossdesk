/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-08
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _PROXY_SETTINGS_H_
#define _PROXY_SETTINGS_H_

#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>

namespace crossdesk {

enum class ProxyType : int {
  NONE = 0,
  HTTP = 1,
  SOCKS5 = 2,
};

inline bool IsValidProxyTypeValue(long value) {
  return value >= static_cast<long>(ProxyType::NONE) &&
         value <= static_cast<long>(ProxyType::SOCKS5);
}

inline std::string NormalizeProxyHost(std::string_view raw) {
  size_t begin = 0;
  while (begin < raw.size() &&
         std::isspace(static_cast<unsigned char>(raw[begin]))) {
    ++begin;
  }
  size_t end = raw.size();
  while (end > begin &&
         std::isspace(static_cast<unsigned char>(raw[end - 1]))) {
    --end;
  }
  std::string trimmed(raw.substr(begin, end - begin));
  if (trimmed.size() >= 2 && trimmed.front() == '[' &&
      trimmed.back() == ']') {
    return trimmed.substr(1, trimmed.size() - 2);
  }
  return trimmed;
}

inline bool IsValidProxyHost(std::string_view host) {
  if (host.empty() || host.size() > 253) return false;
  for (unsigned char ch : host) {
    if (std::isspace(ch) || ch < 0x20 || ch == 0x7f || ch == '/' ||
        ch == '\\' || ch == '@' || ch == '?' || ch == '#') {
      return false;
    }
  }
  return true;
}

inline bool IsValidProxyPort(int port) { return port >= 1 && port <= 65535; }

inline bool IsValidProxyCredential(std::string_view value) {
  if (value.size() > 127) return false;
  for (unsigned char ch : value) {
    if (ch == '\r' || ch == '\n' || ch == '\0') return false;
  }
  return true;
}

inline bool ValidateProxySettings(ProxyType type, std::string_view raw_host,
                                  int port, std::string_view username,
                                  std::string_view password,
                                  std::string* normalized_host = nullptr) {
  if (type == ProxyType::NONE) {
    if (normalized_host) normalized_host->clear();
    return IsValidProxyCredential(username) && IsValidProxyCredential(password);
  }
  if (!IsValidProxyTypeValue(static_cast<long>(type))) return false;
  const std::string host = NormalizeProxyHost(raw_host);
  if (!IsValidProxyHost(host) || !IsValidProxyPort(port) ||
      !IsValidProxyCredential(username) || !IsValidProxyCredential(password)) {
    return false;
  }
  if (normalized_host) *normalized_host = host;
  return true;
}

}  // namespace crossdesk

#endif  // _PROXY_SETTINGS_H_
