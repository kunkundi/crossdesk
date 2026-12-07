/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-06
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "power_action.h"

namespace crossdesk {

// Linux 关机需要 polkit/systemd 授权，桌面进程无法在无人确认时安全执行。
bool HostPowerActionAvailable() { return false; }

bool RequestHostPowerAction(PowerAction, std::string* reason) {
  if (reason) *reason = "unsupported";
  return false;
}

}  // namespace crossdesk
