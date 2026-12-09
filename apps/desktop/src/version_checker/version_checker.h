/*
 * @Author: DI JUNKUN
 * @Date: 2025-11-11
 * Copyright (c) 2025 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _VERSION_CHECKER_H_
#define _VERSION_CHECKER_H_

#include <nlohmann/json_fwd.hpp>
#include <app_version.h>
#include <variant>
#include "network/https_proxy.h"

namespace crossdesk {

inline constexpr char kUpdateServerHost[] = "version.crossdesk.cn";
enum class UpdateCheckError { Failed, CertificateVerification };
using UpdateCheckResult = std::variant<UpdateCheckError, VersionInfo>;

std::optional<VersionInfo> ParseVersionInfo(const nlohmann::json& json);
UpdateCheckResult CheckUpdate();
UpdateCheckResult CheckUpdateViaProxy(const HttpProxyRoute& proxy);

}  // namespace crossdesk

#endif
