/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-15
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _MOBILE_SESSION_H_
#define _MOBILE_SESSION_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>
#include <string>

namespace crossdesk::harmony {
// Commands execute on one worker. MiniRTC callbacks copy their borrowed data
// before queuing it. Poll is the only bridge to the ArkTS thread.
// Mobile uses an identity-only signaling peer and can never accept a guest.
__attribute__((visibility("default"))) void MobileCommand(const std::string& json);
__attribute__((visibility("default"))) std::string MobilePoll();
__attribute__((visibility("default"))) std::shared_ptr<const std::vector<uint8_t>> MobileCursorPixels();
__attribute__((visibility("default"))) std::string MobileGameLayout(const std::string& request);
__attribute__((visibility("default"))) std::string MobileMatchDisplayResolution(const std::string& request);
__attribute__((visibility("default"))) std::string MobileKeyboardMapping(const std::string& request);
__attribute__((visibility("default"))) std::optional<std::string> MobileNormalizeProxy(const std::string& input, bool full = false);
__attribute__((visibility("default"))) std::string MobileDirectEndpoint(
    const std::string& input, bool domain_only = false);
__attribute__((visibility("default"))) void MobileShutdown();
__attribute__((visibility("default"))) std::string MobileGenerateTrustKey();
__attribute__((visibility("default"))) std::string MobileDiagnosticReport(const std::string& request);
__attribute__((visibility("default"))) std::string MobileTrustInfo(const std::string& seed, const std::string& device_id);
}

#endif
