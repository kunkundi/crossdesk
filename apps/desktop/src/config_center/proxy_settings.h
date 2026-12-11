/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-09
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _PROXY_SETTINGS_H_
#define _PROXY_SETTINGS_H_

#include <filesystem>
#include <optional>
#include <string>
#include <tuple>

namespace crossdesk {
enum class ProxyMode { Off, System, Manual, SignalingOnly };

struct ProxySettings {
  ProxyMode mode = ProxyMode::Off;
  std::string url, username, credential;
  bool Full() const { return mode == ProxyMode::Manual || mode == ProxyMode::System; }
  bool operator==(const ProxySettings& other) const {
    return std::tie(mode, url, username, credential) ==
           std::tie(other.mode, other.url, other.username, other.credential);
  }
  bool operator!=(const ProxySettings& other) const { return !(*this == other); }
};

std::optional<std::string> FixedSystemProxy();
bool ValidProxySettings(const ProxySettings& proxy);
bool LoadProxyPassword(const ProxySettings& proxy, const std::filesystem::path& directory,
                       std::string& password);
bool SaveProxyPassword(ProxySettings& proxy, const std::filesystem::path& directory,
                       const std::string& password);
void RemoveProxyPassword(const ProxySettings& proxy, const std::filesystem::path& directory);
#ifdef _WIN32
std::string ExportProxyCredential(const ProxySettings& proxy, const std::filesystem::path& directory);
bool ImportProxyCredential(const ProxySettings& proxy, const std::filesystem::path& directory,
                           const std::string& encrypted);
#endif
}  // namespace crossdesk
#endif
