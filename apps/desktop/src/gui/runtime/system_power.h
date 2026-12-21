/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-22
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SYSTEM_POWER_H_
#define _SYSTEM_POWER_H_

#include <string>

namespace crossdesk::power {
struct Result {
  std::string state, code;
};
bool Supported();
Result Submit(bool reboot);
}  // namespace crossdesk::power

#endif
