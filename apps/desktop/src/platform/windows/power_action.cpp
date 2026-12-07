/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-06
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "power_action.h"

#include <windows.h>

namespace crossdesk {

namespace {

// 普通用户进程默认未启用关机特权；只调整自身令牌，不做 UAC 提权。
bool EnableShutdownPrivilege() {
  HANDLE token = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(),
                        TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) {
    return false;
  }
  TOKEN_PRIVILEGES privileges{};
  privileges.PrivilegeCount = 1;
  if (!LookupPrivilegeValueW(nullptr, L"SeShutdownPrivilege",
                             &privileges.Privileges[0].Luid)) {
    CloseHandle(token);
    return false;
  }
  privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
  // AdjustTokenPrivileges 可以返回 TRUE 却未实际授予全部特权，且不会自动
  // 清理 last error；必须先重置再读取，避免把上一次调用的错误当成本次失败。
  SetLastError(ERROR_SUCCESS);
  const BOOL adjusted =
      AdjustTokenPrivileges(token, FALSE, &privileges, sizeof(privileges),
                            nullptr, nullptr);
  const DWORD error = GetLastError();
  CloseHandle(token);
  return ShutdownPrivilegeGranted(adjusted != FALSE, error);
}

}  // namespace

bool HostPowerActionAvailable() { return true; }

bool RequestHostPowerAction(PowerAction action, std::string* reason) {
  if (action != PowerAction::shutdown && action != PowerAction::reboot) {
    if (reason) *reason = "invalid_action";
    return false;
  }
  if (!EnableShutdownPrivilege()) {
    if (reason) *reason = "permission_denied";
    return false;
  }
  // 不强制关闭应用，避免未保存的数据丢失；应用阻止关机时请求会失败。
  const DWORD shutdown_reason = SHTDN_REASON_MAJOR_OTHER |
                                SHTDN_REASON_MINOR_OTHER |
                                SHTDN_REASON_FLAG_PLANNED;
  if (!InitiateSystemShutdownExW(
          nullptr, const_cast<LPWSTR>(L""), 0, FALSE,
          action == PowerAction::reboot, shutdown_reason)) {
    if (reason) *reason = "system_rejected";
    return false;
  }
  return true;
}

}  // namespace crossdesk
