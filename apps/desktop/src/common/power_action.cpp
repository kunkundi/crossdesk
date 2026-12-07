/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-06
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "power_action.h"

namespace crossdesk {

PowerRequestDecision EvaluatePowerRequest(bool hosted, bool allowed,
                                          bool platform_supported,
                                          bool authorized) {
  // 顺序固定：托管和关闭设置优先于平台与授权判断，回执原因才准确。
  if (hosted) return PowerRequestDecision::unattended;
  if (!allowed) return PowerRequestDecision::disabled;
  if (!platform_supported) return PowerRequestDecision::unsupported;
  if (!authorized) return PowerRequestDecision::unauthorized;
  return PowerRequestDecision::accept;
}

const char* PowerRequestReason(PowerRequestDecision decision) {
  switch (decision) {
    case PowerRequestDecision::accept:
      return "";
    case PowerRequestDecision::unattended:
      return "unattended";
    case PowerRequestDecision::disabled:
      return "disabled";
    case PowerRequestDecision::unsupported:
      return "unsupported";
    case PowerRequestDecision::unauthorized:
      return "unauthorized";
  }
  return "disabled";
}

bool PowerControlAdvertised(bool hosted, bool allowed, bool platform_supported) {
  // 服务托管模式（后台服务或托管前端）不执行电源操作，能力声明必须与拒绝路径一致。
  return !hosted && allowed && platform_supported;
}

bool ShutdownPrivilegeGranted(bool adjusted, unsigned long error) {
  // ERROR_SUCCESS 为 0；AdjustTokenPrivileges 未授予全部特权时错误码非零。
  return adjusted && error == 0;
}

}  // namespace crossdesk
