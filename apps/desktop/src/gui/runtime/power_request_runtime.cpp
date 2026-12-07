/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-06
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include <chrono>
#include <memory>
#include <string>

#include "rd_log.h"
#include "runtime/gui_runtime.h"
#include "runtime/remote_power_request.h"

namespace crossdesk {

namespace {
using Clock = std::chrono::steady_clock;
}  // namespace

int GuiRuntime::RequestRemotePower(const std::string& remote_id,
                                   PowerAction action) {
  if (remote_id.empty() || !IdConnectionsAllowed()) return -1;

  const auto existing = FindRemoteSession(remote_id);
  const bool connected =
      existing && !existing->closing_ && existing->connection_established_;
  // 能力标志必须区分“未收到声明”和“已声明不支持”；旧端缺字段也算已声明。
  const bool capability_known =
      connected && existing->remote_power_capability_known_.load();
  const bool supports_power =
      capability_known && existing->remote_supports_power_control_.load();
  const bool pending = power_requests_.Pending(remote_id);
  bool known_offline = false;
  if (!connected) {
    const auto online = device_presence_cache_.GetOnline(remote_id);
    known_offline = online.has_value() && !*online;
  }

  // 电源专用连接同样需要认证：只使用已保存的凭据，不弹任何窗口。
  std::string password;
  for (const auto& [_, recent] : recent_connections_) {
    if (recent.remote_id == remote_id && !recent.password.empty()) {
      password = recent.password;
      break;
    }
  }

  const auto decision = DecidePowerStart(
      pending, connected, capability_known, supports_power, known_offline,
      !password.empty());
  if (decision == PowerStartDecision::duplicate) {
    SetPowerNotice(PowerNoticeKind::duplicate, remote_id, {});
    return -1;
  }
  if (decision == PowerStartDecision::unsupported) {
    // 已知不支持或不在此开启：立即给准确反馈，不建立请求、不进入等待。
    SetPowerNotice(PowerNoticeKind::unsupported, remote_id, "unsupported");
    return -1;
  }
  if (decision == PowerStartDecision::offline) {
    SetPowerNotice(PowerNoticeKind::offline, remote_id, {});
    return -1;
  }
  if (decision == PowerStartDecision::no_credentials) {
    SetPowerNotice(PowerNoticeKind::no_credentials, remote_id, {});
    return -1;
  }

  // 从点击那一刻就进入 pending；后续重复点击在上面的决策里被拒绝。
  power_requests_.Begin(remote_id, action,
                        decision == PowerStartDecision::connect);

  if (decision == PowerStartDecision::wait_capability) return 0;
  if (decision == PowerStartDecision::send_now) {
    SendPowerCommand(existing);
    return 0;
  }

  const int ret = ConnectTo(remote_id, password.c_str(), false, false, true,
                            true);
  if (ret != 0) {
    power_requests_.Fail(remote_id, PowerNoticeKind::failed, "connect_failed");
    return -1;
  }
  return 0;
}

void GuiRuntime::SetPowerNotice(PowerNoticeKind kind,
                                const std::string& remote_id,
                                const std::string& reason) {
  // 提前拒绝（离线、无凭据、重复点击）没有对应请求，只产生界面通知。
  power_requests_.Notify(kind, remote_id, reason);
}

bool GuiRuntime::PowerRequestPending(const std::string& remote_id) {
  return power_requests_.Pending(remote_id);
}

PowerNotice GuiRuntime::ConsumePowerNotice() {
  return power_requests_.ConsumeNotice();
}

void GuiRuntime::SendPowerCommand(
    const std::shared_ptr<RemoteSession>& props) {
  if (!props || props->closing_.load()) return;
  // 对端还没确认专用连接时不得发送指令：它可能仍按普通远控处理。
  if (power_requests_.AwaitingIntentAck(props->remote_id_)) return;
  const uint64_t request_id = power_requests_.AssignRequestId(props->remote_id_);
  if (request_id == 0) return;
  PowerAction action = PowerAction::shutdown;
  power_requests_.CurrentAction(props->remote_id_, &action);

  RemoteAction message{};
  message.type = ControlType::power_command;
  message.pw.action = action;
  message.pw.request_id = request_id;
  const auto encoded = message.to_json();
  int ret = -1;
  if (!encoded.empty() && props->peer_) {
    ret = MiniRtcSendReliableDataFrame(props->peer_, encoded.data(),
                                       encoded.size(),
                                       props->control_data_label_.c_str());
  }
  if (ret != 0) {
    power_requests_.Fail(props->remote_id_, PowerNoticeKind::failed,
                         "send_failed");
    return;
  }
  // 只有真正交给传输层后才提示“已发送”，此前只能显示准备中。
  power_requests_.Sent(props->remote_id_, request_id);
}

void GuiRuntime::MaybeSendPowerCommand(const std::string& remote_id) {
  auto props = FindRemoteSession(remote_id);
  if (!props || props->closing_) return;
  // 只有尚未发号的请求才受能力声明影响；已发出的请求不能被迟到的
  // 能力更新改写成“不支持”。
  if (!power_requests_.AwaitingSend(remote_id)) return;
  const auto decision = DecidePowerSend(
      props->remote_power_capability_known_.load(),
      props->remote_supports_power_control_.load());
  if (decision == PowerSendDecision::unsupported) {
    power_requests_.Fail(remote_id, PowerNoticeKind::unsupported, "unsupported");
    return;
  }
  if (decision == PowerSendDecision::wait_capability) return;
  // 新建专用连接在用途确认前不得发送，等 OnPowerIntentAcknowledged 再来。
  if (power_requests_.AwaitingIntentAck(remote_id)) return;
  // 发号本身在锁内完成，重复调用最多只有一个能得到非零 id。
  if (!power_requests_.AcceptsCapability(remote_id)) return;
  SendPowerCommand(props);
}

void GuiRuntime::OnRemotePowerCapability(const std::string& remote_id) {
  // 能力先到或后到都走同一入口；未确认用途时只记录能力，不发送。
  MaybeSendPowerCommand(remote_id);
}

void GuiRuntime::OnPowerIntentDeclared(const std::string& remote_id) {
  power_requests_.AwaitIntentAck(remote_id);
}

void GuiRuntime::OnPowerIntentAcknowledged(const std::string& remote_id) {
  if (!power_requests_.AcknowledgeIntent(remote_id)) return;
  // 用途确认后由统一入口判断能力：可用则只发一次，已知不支持则立即拒绝。
  MaybeSendPowerCommand(remote_id);
}

void GuiRuntime::OnRemotePowerStatus(const std::string& remote_id,
                                     const PowerStatus& status) {
  if (status.accepted) {
    // accepted 不代表执行完成：保持 pending，允许被控端执行前复核后
    // 用同一 request_id 发回拒绝，也阻止同一设备重复提交。
    power_requests_.Accept(remote_id, status.request_id);
  } else {
    power_requests_.Reject(remote_id, status.request_id, status.reason);
  }
}

void GuiRuntime::OnPowerSessionClosed(const std::string& remote_id) {
  power_requests_.SessionClosed(remote_id);
}

void GuiRuntime::OnPowerIntentSendFailed(const std::string& remote_id) {
  // 声明发不出去时被控端会在宽限期后按普通连接采集画面/声音；
  // 这里把请求置为失败终态，由 UI 线程的 Tick 回收专用会话，不降级。
  power_requests_.Fail(remote_id, PowerNoticeKind::failed, "send_failed");
}

void GuiRuntime::TickPowerRequests() {
  // 关闭只在 UI 线程进行；普通已连接会话保持不动。
  for (const auto& id : power_requests_.Tick()) {
    auto props = FindRemoteSession(id);
    if (props && props->power_only_) CloseRemoteSession(props);
  }
}

}  // namespace crossdesk
