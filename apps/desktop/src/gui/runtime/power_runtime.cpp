/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-06
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include <SDL3/SDL_timer.h>

#include <cstring>
#include <string>

#include "power_action.h"
#include "rd_log.h"
#include "runtime/gui_runtime.h"

namespace crossdesk {

namespace {

void CopyPowerReason(PowerStatus& status, const char* reason) {
  std::memset(status.reason, 0, sizeof(status.reason));
  if (reason == nullptr) return;
  std::strncpy(status.reason, reason, sizeof(status.reason) - 1);
}

PowerHostContext CurrentPowerHostContext(
    bool hosted, bool allowed, bool platform_supported, bool authorized) {
  return {hosted, allowed, platform_supported, authorized};
}

}  // namespace

// 由控制端数据回调调用。所有准入检查都在这里完成，拒绝也返回回执。
void GuiRuntime::QueuePowerCommand(const std::string& remote_id,
                                   const PowerCommand& command) {
  // 服务托管（后台服务或托管前端）一律拒绝，与能力声明保持一致。
  const PowerHostContext context = CurrentPowerHostContext(
      unattended_host_ || managed_host_frontend_,
      config_center_->IsRemotePowerAllowed(), HostPowerActionAvailable(),
      IsAuthorizedController(remote_id));
  const char* reject =
      power_commands_.Enqueue(remote_id, command, SDL_GetTicks(), context);
  if (reject == nullptr) return;
  if (reject[0] != '\0') {
    SendPowerStatus(remote_id, command, false, reject);
    return;
  }
  // 先回执“已接受”，真正的执行在 HandlePower 中到点进行。
  SendPowerStatus(remote_id, command, true, nullptr);
  LOG_INFO("Remote power accepted: id={} action={} request={}", remote_id,
           static_cast<int>(command.action), command.request_id);
}

void GuiRuntime::SendPowerStatus(const std::string& remote_id,
                                 const PowerCommand& command, bool accepted,
                                 const char* reason) {
  RemoteAction reply{};
  reply.type = ControlType::power_status;
  reply.pws.request_id = command.request_id;
  reply.pws.accepted = accepted;
  CopyPowerReason(reply.pws, reason);
  const auto message = reply.to_json();
  if (message.empty()) return;
  const int result = SendControllerData(remote_id, message.data(),
                                        message.size(),
                                        control_data_label_.c_str());
  if (result != 0) LOG_WARN("Power status send failed, ret={}", result);
}

void GuiRuntime::HandlePower() {
  // 延迟窗口内设置可能被关闭、控制端被撤销，或进程切换到服务托管模式；
  // 执行前必须按当前状态再检查一次，托管后不得执行已排队的请求。
  auto results = power_commands_.Tick(
      SDL_GetTicks(),
      [this](const std::string& remote_id) {
        return CurrentPowerHostContext(
            unattended_host_ || managed_host_frontend_,
            config_center_->IsRemotePowerAllowed(), HostPowerActionAvailable(),
            IsAuthorizedController(remote_id));
      },
      [](PowerAction action, std::string* reason) {
        return RequestHostPowerAction(action, reason);
      });
  for (const auto& result : results) {
    if (!result.executed) {
      LOG_WARN("Remote power request failed: {}", result.reason);
      SendPowerStatus(result.remote_id, result.command, false,
                      result.reason.c_str());
      continue;
    }
    LOG_INFO("Remote power request handed to the OS: id={} action={}",
             result.remote_id, static_cast<int>(result.command.action));
  }
}

}  // namespace crossdesk
