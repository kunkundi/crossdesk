/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-09
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SIGNAL_SERVER_SETTINGS_H_
#define _SIGNAL_SERVER_SETTINGS_H_

#include <string>
#include <tuple>

#include "config_center.h"

namespace crossdesk {

// Include the identity namespace as well as the effective endpoint. Editing
// an inactive self-hosted endpoint or disabled proxy must not disconnect the
// active server.
inline auto GetSignalServerSettings(const ConfigCenter& config) {
  const bool self_hosted = config.IsSelfHosted();
  const bool proxy_enabled = config.IsProxyEnabled();
  return std::make_tuple(
      self_hosted,
      self_hosted ? config.GetSignalServerHost() : config.GetDefaultServerHost(),
      self_hosted ? config.GetSignalServerPort()
                  : config.GetDefaultSignalServerPort(),
      proxy_enabled ? config.GetProxyType() : ConfigCenter::PROXY_TYPE::NONE,
      proxy_enabled ? config.GetProxyHost() : std::string{},
      proxy_enabled ? config.GetProxyPort() : 0,
      proxy_enabled ? config.GetProxyUsername() : std::string{},
      proxy_enabled ? config.GetProxyPassword() : std::string{});
}

}  // namespace crossdesk

#endif