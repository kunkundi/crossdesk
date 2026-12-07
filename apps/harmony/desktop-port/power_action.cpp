/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-06
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "power_action.h"

namespace crossdesk {

// Harmony 桌面端暂不提供远程电源执行能力，控制端不会看到电源入口。
bool HostPowerActionAvailable() { return false; }

bool RequestHostPowerAction(PowerAction, std::string* reason) {
  if (reason) *reason = "unsupported";
  return false;
}

}  // namespace crossdesk
