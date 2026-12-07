/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-06
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _REMOTE_POWER_REQUEST_H_
#define _REMOTE_POWER_REQUEST_H_

#include <chrono>
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <power_action.h>
#include <remote_action.h>

namespace crossdesk {

// 控制端发起电源请求时的决策（纯逻辑，便于模拟执行器验收）。
enum class PowerStartDecision {
  // 已有连接且对端声明支持电源，可直接发送。
  send_now,
  // 已有连接但尚未收到对端能力声明，等 capability 到达再决定。
  wait_capability,
  // 已有连接且对端明确不支持（旧端缺字段、未开启或非 Windows），立即拒绝。
  unsupported,
  // 没有连接，需要建立只带控制数据流的后台连接。
  connect,
  duplicate,
  offline,
  no_credentials,
};

// capability_known 区分“能力尚未收到”和“已知不支持”：前者可以等待，
// 后者必须立即反馈，不能让用户空等 15 秒超时。
inline PowerStartDecision DecidePowerStart(bool pending, bool connected,
                                           bool capability_known,
                                           bool supports_power,
                                           bool known_offline,
                                           bool has_credentials) {
  if (pending) return PowerStartDecision::duplicate;
  if (connected) {
    if (!capability_known) return PowerStartDecision::wait_capability;
    return supports_power ? PowerStartDecision::send_now
                          : PowerStartDecision::unsupported;
  }
  if (known_offline) return PowerStartDecision::offline;
  if (!has_credentials) return PowerStartDecision::no_credentials;
  return PowerStartDecision::connect;
}

// 能力到达后是否允许发送；能力未知时继续等待，不把缺省值当成拒绝。
enum class PowerSendDecision { wait_capability, unsupported, send };

inline PowerSendDecision DecidePowerSend(bool capability_known,
                                         bool supports_power) {
  if (!capability_known) return PowerSendDecision::wait_capability;
  return supports_power ? PowerSendDecision::send
                        : PowerSendDecision::unsupported;
}

enum class PowerNoticeKind {
  none,
  // 已受理点击，但尚未真正发出指令（可能在等待能力声明或用途确认）。
  preparing,
  sending,
  // 被控端已接收，正在处理；不代表已经执行完成。
  accepted,
  failed,
  timed_out,
  duplicate,
  no_credentials,
  offline,
  unsupported,
  // 指令已发出后连接中断：无法确认是否执行，也不能回报完成。
  unconfirmed,
};

struct PowerNotice {
  PowerNoticeKind kind = PowerNoticeKind::none;
  std::string remote_id;
  std::string reason;
  uint64_t serial = 0;
};

// 控制端电源请求的完整状态机。请求从点击开始保持 pending，
// 直到收到拒绝、断线或超时；accepted 不是终态，既不能解除防重复，
// 也不能阻止被控端在执行前复核后发回同 request_id 的拒绝。
class RemotePowerRequestTracker {
 public:
  using Clock = std::chrono::steady_clock;
  // 覆盖建连、能力协商与主机 1 秒执行延迟；仍无结果按超时处理。
  static constexpr auto kRequestTimeout = std::chrono::seconds(15);
  // 新建专用连接发出用途声明后等待被控端确认的上限。超时说明对端
  // 不能识别专用连接，必须安全退出，不能当作普通远控继续。
  static constexpr auto kIntentAckTimeout = std::chrono::seconds(3);
  // accepted 后至少保留连接 2 秒，让被控端完成执行前复核。
  static constexpr auto kAcceptedHold = std::chrono::seconds(2);

  struct Request {
    PowerAction action = PowerAction::shutdown;
    uint64_t request_id = 0;
    Clock::time_point deadline{};
    bool created_connection = false;
    // 新建连接必须由对端确认专用用途后才能发送指令；
    // 复用已有普通会话时不要求握手。
    bool requires_ack = false;
    bool acked = false;
    bool accepted = false;
    bool terminal = false;
    Clock::time_point ack_deadline{};
    std::string reason;
  };

  // 开始一次请求；同一设备已有未回收的请求时返回 false 并给出 duplicate 通知。
  bool Begin(const std::string& remote_id, PowerAction action,
             bool created_connection, Clock::time_point now = Clock::now()) {
    std::lock_guard lock(mutex_);
    // 终态请求要等 Tick 回收自建连接，期间不允许覆盖，否则连接会泄漏。
    if (FindLocked(remote_id)) {
      SetNoticeLocked(PowerNoticeKind::duplicate, remote_id, {});
      return false;
    }
    Request request;
    request.action = action;
    request.deadline = now + kRequestTimeout;
    request.created_connection = created_connection;
    request.requires_ack = created_connection;
    requests_[remote_id] = std::move(request);
    // 点击后还没有发出任何消息，不能提前提示“已发送”。
    SetNoticeLocked(PowerNoticeKind::preparing, remote_id, {});
    return true;
  }

  bool Pending(const std::string& remote_id) const {
    std::lock_guard lock(mutex_);
    return PendingLocked(remote_id);
  }

  // 能力声明到达且尚未发号时返回 true。新建连接还必须等到用途确认。
  bool AcceptsCapability(const std::string& remote_id) const {
    std::lock_guard lock(mutex_);
    const auto* request = FindLocked(remote_id);
    return request && !request->terminal && !request->accepted &&
           request->request_id == 0 &&
           (!request->requires_ack || request->acked);
  }

  // 请求仍在等待发送（未发号、未接收、未终态）。用来避免已发出的请求
  // 被后来到达的能力声明改写成拒绝。
  bool AwaitingSend(const std::string& remote_id) const {
    std::lock_guard lock(mutex_);
    const auto* request = FindLocked(remote_id);
    return request && !request->terminal && !request->accepted &&
           request->request_id == 0;
  }

  // 发出指令前分配 request_id；0 表示当前没有可发送的请求。
  uint64_t AssignRequestId(const std::string& remote_id,
                           Clock::time_point now = Clock::now()) {
    std::lock_guard lock(mutex_);
    auto* request = FindLocked(remote_id);
    if (!request || request->terminal || request->accepted ||
        (request->requires_ack && !request->acked) ||
        request->request_id != 0)
      return 0;
    request->request_id = ++next_request_id_;
    request->deadline = now + kRequestTimeout;
    return request->request_id;
  }

  // 指令已交给传输层后才提示“已发送”；重复或过期请求不改变提示。
  bool Sent(const std::string& remote_id, uint64_t request_id) {
    std::lock_guard lock(mutex_);
    auto* request = FindLocked(remote_id);
    if (!MatchesLocked(request, request_id)) return false;
    SetNoticeLocked(PowerNoticeKind::sending, remote_id, {});
    return true;
  }

  // 请求在发送前/发送时失败，进入终态。
  void Fail(const std::string& remote_id, PowerNoticeKind kind,
            const std::string& reason, Clock::time_point now = Clock::now()) {
    std::lock_guard lock(mutex_);
    auto* request = FindLocked(remote_id);
    if (!request || request->terminal) return;
    request->terminal = true;
    request->reason = reason;
    request->deadline = now;
    SetNoticeLocked(kind, remote_id, reason);
  }

  // 没有对应请求的提前拒绝（离线、无凭据、重复点击）只产生界面通知。
  void Notify(PowerNoticeKind kind, const std::string& remote_id,
              const std::string& reason) {
    std::lock_guard lock(mutex_);
    SetNoticeLocked(kind, remote_id, reason);
  }

  // 新建专用连接发出用途声明后进入等待确认：确认前不得发送电源指令，
  // 也无法确认对端不会把连接当作普通远控。
  void AwaitIntentAck(const std::string& remote_id,
                      Clock::time_point now = Clock::now()) {
    std::lock_guard lock(mutex_);
    auto* request = FindLocked(remote_id);
    if (!request || request->terminal || request->accepted ||
        request->acked || !request->requires_ack || request->request_id != 0)
      return;
    request->ack_deadline = now + kIntentAckTimeout;
  }

  bool AwaitingIntentAck(const std::string& remote_id) const {
    std::lock_guard lock(mutex_);
    const auto* request = FindLocked(remote_id);
    return request && !request->terminal && request->requires_ack &&
           !request->acked;
  }

  // 被控端确认已按声明用途处理；返回 true 表示这是当前请求的有效确认。
  bool AcknowledgeIntent(const std::string& remote_id) {
    std::lock_guard lock(mutex_);
    auto* request = FindLocked(remote_id);
    if (!request || request->terminal || request->acked ||
        !request->requires_ack)
      return false;
    request->acked = true;
    request->ack_deadline = {};
    return true;
  }

  // 读取进行中请求的动作；没有可发送的请求时返回 false。
  bool CurrentAction(const std::string& remote_id, PowerAction* action) const {
    std::lock_guard lock(mutex_);
    const auto* request = FindLocked(remote_id);
    if (!request || request->terminal) return false;
    *action = request->action;
    return true;
  }

  // 收到 accepted：保持 pending（防重复、允许后续拒绝覆盖），
  // 只把连接保留期延长到主机执行之后。
  bool Accept(const std::string& remote_id, uint64_t request_id,
              Clock::time_point now = Clock::now()) {
    std::lock_guard lock(mutex_);
    auto* request = FindLocked(remote_id);
    if (!MatchesLocked(request, request_id)) return false;
    request->accepted = true;
    request->deadline = now + kAcceptedHold;
    SetNoticeLocked(PowerNoticeKind::accepted, remote_id, {});
    return true;
  }

  // 收到明确拒绝：即使之前 accepted 过也以拒绝为准。
  bool Reject(const std::string& remote_id, uint64_t request_id,
              const std::string& reason, Clock::time_point now = Clock::now()) {
    std::lock_guard lock(mutex_);
    auto* request = FindLocked(remote_id);
    if (!MatchesLocked(request, request_id)) return false;
    request->terminal = true;
    request->reason = reason;
    request->deadline = now;
    SetNoticeLocked(PowerNoticeKind::failed, remote_id, reason);
    return true;
  }

  // 连接关闭：已发出但未确认的请求只能标记为“未确认”，不得报完成。
  void SessionClosed(const std::string& remote_id,
                     Clock::time_point now = Clock::now()) {
    std::lock_guard lock(mutex_);
    const auto found = requests_.find(remote_id);
    if (found == requests_.end()) return;
    auto& request = found->second;
    if (request.terminal) {
      requests_.erase(found);
      return;
    }
    request.terminal = true;
    request.deadline = now;
    if (request.request_id != 0) {
      request.reason = "connection_closed_unconfirmed";
      SetNoticeLocked(PowerNoticeKind::unconfirmed, remote_id, request.reason);
    } else {
      request.reason = "connection_closed";
      SetNoticeLocked(PowerNoticeKind::failed, remote_id, request.reason);
    }
    requests_.erase(found);
  }

  // 超时与保留期结束：返回需要关闭的电源专用连接。
  std::vector<std::string> Tick(Clock::time_point now = Clock::now()) {
    std::vector<std::string> close_ids;
    std::lock_guard lock(mutex_);
    for (auto it = requests_.begin(); it != requests_.end();) {
      auto& request = it->second;
      // 对端未确认专用连接：不能继续等待成普通远控，立即失败并回收会话。
      if (!request.terminal && request.requires_ack && !request.acked &&
          request.ack_deadline != Clock::time_point{} &&
          now >= request.ack_deadline) {
        request.terminal = true;
        request.reason = "intent_unacknowledged";
        request.deadline = now;
        SetNoticeLocked(PowerNoticeKind::unsupported, it->first,
                        request.reason);
      }
      // 未到截止时间的请求（含 accepted 保留期）继续等待。
      if (now < request.deadline) {
        ++it;
        continue;
      }
      if (!request.terminal) {
        if (request.accepted) {
          // accepted 保留期结束：主机已进入执行窗口，静默回收连接，
          // 不再改写“已接收”的提示。
        } else {
          request.terminal = true;
          request.reason = "timeout";
          SetNoticeLocked(PowerNoticeKind::timed_out, it->first, {});
        }
      }
      // 请求结束（拒绝/超时/保留期到期）后回收自己建立的电源专用连接。
      if (request.created_connection) close_ids.push_back(it->first);
      it = requests_.erase(it);
    }
    return close_ids;
  }

  PowerNotice ConsumeNotice() {
    std::lock_guard lock(mutex_);
    const PowerNotice notice = notice_;
    notice_.kind = PowerNoticeKind::none;
    return notice;
  }

  void Clear() {
    std::lock_guard lock(mutex_);
    requests_.clear();
    notice_ = {};
  }

 private:
  Request* FindLocked(const std::string& remote_id) {
    const auto found = requests_.find(remote_id);
    return found == requests_.end() ? nullptr : &found->second;
  }
  const Request* FindLocked(const std::string& remote_id) const {
    const auto found = requests_.find(remote_id);
    return found == requests_.end() ? nullptr : &found->second;
  }
  bool PendingLocked(const std::string& remote_id) const {
    const auto* request = FindLocked(remote_id);
    return request && !request->terminal;
  }
  static bool MatchesLocked(const Request* request, uint64_t request_id) {
    // 迟到或旧回执的 request_id 不匹配，不能被当成当前结果。
    return request && !request->terminal && request_id != 0 &&
           request->request_id == request_id;
  }
  void SetNoticeLocked(PowerNoticeKind kind, const std::string& remote_id,
                       const std::string& reason) {
    notice_ = {kind, remote_id, reason, ++notice_serial_};
  }

  mutable std::mutex mutex_;
  std::unordered_map<std::string, Request> requests_;
  PowerNotice notice_;
  uint64_t next_request_id_ = 0;
  uint64_t notice_serial_ = 0;
};

// 被控端电源执行的集中判断与排队。控制器只入队并立即回执 accepted，
// 到期后必须用当前状态复核；执行器由调用方注入，便于用替身验证。
struct PowerHostContext {
  bool hosted = false;
  bool allowed = false;
  bool platform_supported = false;
  bool authorized = false;
};

class RemotePowerCommandQueue {
 public:
  static constexpr uint64_t kExecuteDelayMs = 1000;
  static constexpr std::size_t kMaxQueued = 8;

  using Executor = std::function<bool(PowerAction, std::string*)>;
  // 每个到期命令都用自己的当前状态复核，授权可能已在延迟窗口内变化。
  using ContextProvider =
      std::function<PowerHostContext(const std::string& remote_id)>;

  struct ExecutionResult {
    std::string remote_id;
    PowerCommand command;
    bool executed = false;
    std::string reason;
  };

  // 入队；返回非空表示拒绝原因，调用方应回执 accepted=false。
  const char* Enqueue(const std::string& remote_id,
                      const PowerCommand& command, uint64_t now_ms,
                      const PowerHostContext& context) {
    // request_id 为 0 时无法对应回执，直接丢弃而不是让控制端误以为已处理。
    if (command.request_id == 0 ||
        (command.action != PowerAction::shutdown &&
         command.action != PowerAction::reboot)) {
      return nullptr;
    }
    const PowerRequestDecision decision = EvaluatePowerRequest(
        context.hosted, context.allowed, context.platform_supported,
        context.authorized);
    if (decision != PowerRequestDecision::accept)
      return PowerRequestReason(decision);
    std::lock_guard lock(mutex_);
    if (pending_.size() >= kMaxQueued) return "busy";
    pending_.push_back({remote_id, command, now_ms + kExecuteDelayMs});
    return "";
  }

  // 执行到期的命令；执行前用当前上下文复核，拒绝时返回原因。
  std::vector<ExecutionResult> Tick(uint64_t now_ms,
                                    const ContextProvider& context_provider,
                                    const Executor& executor) {
    std::deque<Pending> due;
    {
      std::lock_guard lock(mutex_);
      while (!pending_.empty() && pending_.front().execute_at <= now_ms) {
        due.push_back(std::move(pending_.front()));
        pending_.pop_front();
      }
    }
    std::vector<ExecutionResult> results;
    for (const auto& pending : due) {
      ExecutionResult result;
      result.remote_id = pending.remote_id;
      result.command = pending.command;
      const PowerHostContext context = context_provider(pending.remote_id);
      const PowerRequestDecision decision = EvaluatePowerRequest(
          context.hosted, context.allowed, context.platform_supported,
          context.authorized);
      if (decision != PowerRequestDecision::accept) {
        result.reason = PowerRequestReason(decision);
        results.push_back(std::move(result));
        continue;
      }
      std::string reason;
      result.executed = executor ? executor(pending.command.action, &reason)
                                 : false;
      if (!result.executed) result.reason = reason;
      results.push_back(std::move(result));
    }
    return results;
  }

  std::size_t size() const {
    std::lock_guard lock(mutex_);
    return pending_.size();
  }

 private:
  struct Pending {
    std::string remote_id;
    PowerCommand command;
    uint64_t execute_at = 0;
  };
  mutable std::mutex mutex_;
  std::deque<Pending> pending_;
};

}  // namespace crossdesk

#endif
