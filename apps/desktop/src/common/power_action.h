/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-06
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _POWER_ACTION_H_
#define _POWER_ACTION_H_

#include <string>

#include <remote_action.h>

namespace crossdesk {

// 请求是否可执行的集中判断，便于在没有真实关机能力的环境下测试拒绝路径。
// hosted 表示后台服务托管（服务进程或托管前端），此时一律拒绝。
enum class PowerRequestDecision {
  accept,
  unattended,
  disabled,
  unsupported,
  unauthorized,
};

PowerRequestDecision EvaluatePowerRequest(bool hosted, bool allowed,
                                          bool platform_supported,
                                          bool authorized);

// 返回给控制端的稳定原因代码；accept 时返回空字符串。
const char* PowerRequestReason(PowerRequestDecision decision);

// 电源能力的对外声明条件：仅独立运行的 GUI 允许声明。
// 服务托管（无人值守服务或其用户会话前端）不执行电源操作，一律不声明能力。
bool PowerControlAdvertised(bool hosted, bool allowed, bool platform_supported);

// AdjustTokenPrivileges 返回成功也可能未授予全部特权，必须结合错误码判断。
bool ShutdownPrivilegeGranted(bool adjusted, unsigned long error);

// 当前平台能否执行远程电源操作。与用户设置无关，仅表示实现存在。
bool HostPowerActionAvailable();

// 请求本机重启或关机。返回 true 只表示系统已接受请求，关机是异步的；
// 失败时 reason 给出可展示给控制端的原因。必须在 GUI 线程调用。
bool RequestHostPowerAction(PowerAction action, std::string* reason);

}  // namespace crossdesk

#endif
