/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-06
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include <algorithm>
#include <cassert>
#include <chrono>
#include <string>
#include <vector>

#include <remote_action.h>
#include <nlohmann/json.hpp>

#include "runtime/controller_capture_intent.h"
#include "runtime/remote_power_request.h"

namespace {

using Clock = crossdesk::RemotePowerRequestTracker::Clock;
using crossdesk::ControllerCaptureIntent;
using crossdesk::DecidePowerSend;
using crossdesk::PowerAction;
using crossdesk::PowerCommand;
using crossdesk::PowerHostContext;
using crossdesk::PowerNoticeKind;
using crossdesk::PowerSendDecision;
using crossdesk::PowerStartDecision;
using crossdesk::RemotePowerCommandQueue;
using crossdesk::RemotePowerRequestTracker;

using ControllerIntentClock = ControllerCaptureIntent::Clock;

// 模拟执行器：把控制端状态机、被控端授权队列和替身执行器接在
// 生产调用路径上，统计每个设备真实执行的电源动作。
class SimulatedPowerLink {
 public:
  explicit SimulatedPowerLink(Clock::time_point base = Clock::now())
      : base_(base) {}

  Clock::time_point At(uint64_t now_ms) const {
    return base_ + std::chrono::milliseconds(now_ms);
  }

  // 复用已有连接（普通远控会话中点击电源）：不需要用途握手。
  bool Click(const std::string& id, PowerAction action, uint64_t now_ms) {
    const auto now = At(now_ms);
    if (!controller_.Begin(id, action, false, now)) return false;
    return Send(id, action, now);
  }

  // 新建电源专用连接：建连后声明用途并等待对端确认，确认前不发指令。
  bool ClickNew(const std::string& id, PowerAction action, uint64_t now_ms,
                bool host_acknowledges) {
    const auto now = At(now_ms);
    if (!controller_.Begin(id, action, true, now)) return false;
    controller_.AwaitIntentAck(id, now);
    if (!host_acknowledges) return true;
    if (!controller_.AcknowledgeIntent(id)) return false;
    return Send(id, action, now);
  }

  // 推进到执行时间；被控端复核后交给替身执行器。
  void Advance(uint64_t now_ms) {
    const auto now = At(now_ms);
    auto results = host_.Tick(
        now_ms, [this](const std::string&) { return host_context; },
        [this](PowerAction action, std::string*) {
          executed_.push_back(action);
          return true;
        });
    for (const auto& result : results) {
      if (!result.executed) {
        controller_.Reject(result.remote_id, result.command.request_id,
                           result.reason, now);
      }
    }
  }

  int Count(PowerAction action) const {
    int count = 0;
    for (const auto action_value : executed_)
      if (action_value == action) ++count;
    return count;
  }

  uint64_t ToMs(Clock::time_point now) const {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now - base_)
            .count());
  }

  RemotePowerRequestTracker controller_;
  RemotePowerCommandQueue host_;
  PowerHostContext host_context{false, true, true, true};
  std::vector<PowerAction> executed_;

 private:
  bool Send(const std::string& id, PowerAction action, Clock::time_point now) {
    const uint64_t request_id = controller_.AssignRequestId(id, now);
    assert(request_id != 0);
    PowerCommand command{action, static_cast<uint32_t>(request_id)};
    const char* reject = host_.Enqueue(id, command, ToMs(now), host_context);
    if (reject == nullptr) return false;
    if (reject[0] == '\0') {
      controller_.Accept(id, request_id, now);
    } else {
      controller_.Reject(id, request_id, reject, now);
    }
    return true;
  }

  Clock::time_point base_;
};

// 被控端替身：只模拟连接事件与消息分发，消息走生产 wire 编解码。
// 采集启动与 SessionDeviceManager / PeerEventHandler 使用同一套生产判定：
// 先过滤控制器列表，再据此启动屏幕和声音。
class SimulatedHostSide {
 public:
  void Connected(const std::string& id) {
    intent_.Connected(id);
    controllers_.push_back(id);
    StartAudioIfCapturing(id);
  }

  void Disconnected(const std::string& id) {
    intent_.Disconnected(id);
    controllers_.erase(
        std::remove(controllers_.begin(), controllers_.end(), id),
        controllers_.end());
  }

  // 控制端连接建立后发送 controller_intent（与 peer_event_handler 相同）。
  bool ReceiveControllerIntent(const std::string& id, bool power_only) {
    crossdesk::RemoteAction action{};
    action.type = crossdesk::ControlType::controller_intent;
    action.ci.power_only = power_only;
    const auto encoded = action.to_json();
    crossdesk::RemoteAction parsed{};
    if (encoded.empty() || !parsed.from_json(encoded)) return false;
    intent_.Intent(id, parsed.ci.power_only);
    StartAudioIfCapturing(id);
    return true;
  }

  // 普通控制端发送 host_infomation，应与改动前一样允许采集。
  bool ReceiveHostInformation(const std::string& id) {
    auto host = crossdesk::MakeHostInformation("Host", {}, true, "1.5.3");
    const auto encoded = host.to_json();
    crossdesk::RemoteAction parsed{};
    const bool ok = !encoded.empty() && parsed.from_json(encoded);
    crossdesk::FreeRemoteAction(host);
    if (!ok) return false;
    intent_.HostInfo(id);
    StartAudioIfCapturing(id);
    return true;
  }

  // 被控端每帧的采集决策：只有明确声明普通远控的控制端才启动屏幕。
  void Tick() {
    const auto capturing = crossdesk::FilterCapturingControllers(
        intent_, controllers_);
    const bool capture_needed = !capturing.empty();
    if (capture_needed && !screen_started_) {
      screen_started_ = true;
      ++screen_starts_;
    } else if (!capture_needed) {
      screen_started_ = false;
    }
  }

  int screen_starts() const { return screen_starts_; }
  int audio_starts() const { return audio_starts_; }

 private:
  void StartAudioIfCapturing(const std::string& id) {
    if (!intent_.WantsCapture(id)) return;
    ++audio_starts_;
  }

  ControllerCaptureIntent intent_;
  std::vector<std::string> controllers_;
  bool screen_started_ = false;
  int screen_starts_ = 0;
  int audio_starts_ = 0;
};

void TestTerminalRequestReapsBeforeReuse() {
  RemotePowerRequestTracker tracker;
  const auto t0 = Clock::now();
  assert(tracker.Begin("A", PowerAction::reboot, true, t0));
  assert(tracker.AcknowledgeIntent("A"));
  const uint64_t id = tracker.AssignRequestId("A", t0);
  assert(tracker.Reject("A", id, "disabled", t0));
  tracker.ConsumeNotice();
  // 终态尚未回收到自建连接时不允许覆盖，否则连接会泄漏。
  assert(!tracker.Begin("A", PowerAction::shutdown, true, t0));
  assert(tracker.ConsumeNotice().kind == PowerNoticeKind::duplicate);
  // Tick 回收连接后可以重新发起。
  assert(tracker.Tick(t0) == std::vector<std::string>{"A"});
  assert(tracker.Begin("A", PowerAction::shutdown, true, t0));
}

void TestNewPowerConnectionWaitsForIntentAck() {
  // 对端不确认（旧版被控端）：确认前不能发号，超时后安全退出。
  {
    SimulatedPowerLink link;
    assert(link.ClickNew("A", PowerAction::reboot, 0, false));
    assert(link.controller_.AwaitingIntentAck("A"));
    // 能力声明先到也不能越过确认去发指令。
    assert(link.controller_.AcceptsCapability("A") == false);
    assert(link.controller_.AssignRequestId("A", link.At(10)) == 0);

    link.Advance(2000);
    const auto close = link.controller_.Tick(
        link.At(static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                RemotePowerRequestTracker::kIntentAckTimeout)
                .count())));
    assert(close == std::vector<std::string>{"A"});
    const auto notice = link.controller_.ConsumeNotice();
    assert(notice.kind == PowerNoticeKind::unsupported);
    assert(!link.controller_.Pending("A"));
    // 未确认的连接绝不执行任何电源动作。
    link.Advance(10000);
    assert(link.Count(PowerAction::reboot) == 0);
  }

  // 对端确认后正常发送，且只执行一次。
  {
    SimulatedPowerLink link;
    assert(link.ClickNew("A", PowerAction::reboot, 0, true));
    assert(!link.controller_.AwaitingIntentAck("A"));
    assert(link.controller_.ConsumeNotice().kind == PowerNoticeKind::accepted);
    link.Advance(RemotePowerCommandQueue::kExecuteDelayMs);
    assert(link.Count(PowerAction::reboot) == 1);
  }
}

void TestHostCaptureStaysOffUntilNormalDeclared() {
  // 新建电源专用连接：声明到达后，屏幕和声音启动次数都为零。
  {
    SimulatedHostSide host;
    host.Connected("power");
    assert(host.ReceiveControllerIntent("power", true));
    host.Tick();
    host.Tick();
    assert(host.screen_starts() == 0);
    assert(host.audio_starts() == 0);
  }

  // 声明迟到：声明之前和之后都不启动采集。
  {
    SimulatedHostSide host;
    host.Connected("late");
    host.Tick();
    host.Tick();
    assert(host.ReceiveControllerIntent("late", true));
    host.Tick();
    assert(host.screen_starts() == 0);
    assert(host.audio_starts() == 0);
  }

  // 声明始终未到：用途未知的连接永不启动采集，不靠时间窗口猜测。
  {
    SimulatedHostSide host;
    host.Connected("lost");
    for (int i = 0; i < 100; ++i) host.Tick();
    assert(host.screen_starts() == 0);
    assert(host.audio_starts() == 0);
  }

  // 断线重连：重建连接后仍是专用，采集仍为零。
  {
    SimulatedHostSide host;
    host.Connected("power");
    assert(host.ReceiveControllerIntent("power", true));
    host.Tick();
    host.Disconnected("power");
    host.Connected("power");
    host.Tick();
    assert(host.screen_starts() == 0);
    assert(host.audio_starts() == 0);
    assert(host.ReceiveControllerIntent("power", true));
    host.Tick();
    assert(host.screen_starts() == 0);
    assert(host.audio_starts() == 0);
  }

  // 专用连接即使又发了 host_infomation 也不得改回采集。
  {
    SimulatedHostSide host;
    host.Connected("power");
    assert(host.ReceiveControllerIntent("power", true));
    assert(host.ReceiveHostInformation("power"));
    host.Tick();
    assert(host.screen_starts() == 0);
    assert(host.audio_starts() == 0);
  }

  // 普通远控保持原行为：host_infomation 到达后启动一次屏幕和声音。
  {
    SimulatedHostSide host;
    host.Connected("normal");
    assert(host.ReceiveHostInformation("normal"));
    host.Tick();
    assert(host.screen_starts() == 1);
    assert(host.audio_starts() == 1);
  }

  // 旧版控制端不发任何声明：在收到 host_infomation 前不采集，
  // 收到后按普通远控启动，兼容路径与新版一致。
  {
    SimulatedHostSide host;
    host.Connected("legacy");
    host.Tick();
    assert(host.screen_starts() == 0);
    assert(host.ReceiveHostInformation("legacy"));
    host.Tick();
    assert(host.screen_starts() == 1);
    assert(host.audio_starts() == 1);
  }
}

void TestStartDecision() {
  // 点击即防重复：pending 期间任何状态都拒绝第二次提交。
  assert(crossdesk::DecidePowerStart(true, false, false, false, false, true) ==
         PowerStartDecision::duplicate);
  assert(crossdesk::DecidePowerStart(true, true, true, true, false, true) ==
         PowerStartDecision::duplicate);

  // 已有连接：能力已知且支持才发送；能力未知等待；已知不支持立即拒绝。
  assert(crossdesk::DecidePowerStart(false, true, true, true, false, true) ==
         PowerStartDecision::send_now);
  assert(crossdesk::DecidePowerStart(false, true, false, false, false, true) ==
         PowerStartDecision::wait_capability);
  assert(crossdesk::DecidePowerStart(false, true, true, false, false, true) ==
         PowerStartDecision::unsupported);

  // 无连接：明确离线或没有已保存凭据都安全失败。
  assert(crossdesk::DecidePowerStart(false, false, false, false, true, true) ==
         PowerStartDecision::offline);
  assert(crossdesk::DecidePowerStart(false, false, false, false, false, false) ==
         PowerStartDecision::no_credentials);
  assert(crossdesk::DecidePowerStart(false, false, false, false, false, true) ==
         PowerStartDecision::connect);
}

// 复刻 GuiRuntime::MaybeSendPowerCommand 的判定顺序：能力声明和用途确认
// 谁先到都走同一入口；可用时只发一次，已知不支持立即拒绝。
uint64_t TrySendPower(RemotePowerRequestTracker& tracker,
                      const std::string& id, bool capability_known,
                      bool supports_power, Clock::time_point now) {
  if (!tracker.AwaitingSend(id)) return 0;
  const auto decision = DecidePowerSend(capability_known, supports_power);
  if (decision == PowerSendDecision::unsupported) {
    tracker.Fail(id, PowerNoticeKind::unsupported, "unsupported", now);
    return 0;
  }
  if (decision == PowerSendDecision::wait_capability) return 0;
  if (tracker.AwaitingIntentAck(id)) return 0;
  if (!tracker.AcceptsCapability(id)) return 0;
  const uint64_t request_id = tracker.AssignRequestId(id, now);
  if (request_id != 0) tracker.Sent(id, request_id);
  return request_id;
}

void TestCapabilityKnownVersusUnknown() {
  const auto t0 = Clock::now();

  // 能力尚未收到：可以等待，但不得发号，也不得提前提示“已发送”。
  {
    RemotePowerRequestTracker tracker;
    assert(tracker.Begin("A", PowerAction::reboot, false, t0));
    assert(tracker.ConsumeNotice().kind == PowerNoticeKind::preparing);
    assert(TrySendPower(tracker, "A", false, false, t0) == 0);
    assert(tracker.Pending("A"));
    assert(tracker.ConsumeNotice().kind == PowerNoticeKind::none);
    // 等待到超时仍没有结果，只报超时，不伪造发送。
    tracker.Tick(t0 + RemotePowerRequestTracker::kRequestTimeout);
    assert(tracker.ConsumeNotice().kind == PowerNoticeKind::timed_out);
  }

  // 已知不支持（含旧端缺字段、被控端未开启）：立即拒绝，不进入超时等待。
  {
    RemotePowerRequestTracker tracker;
    assert(tracker.Begin("A", PowerAction::reboot, true, t0));
    tracker.ConsumeNotice();
    assert(TrySendPower(tracker, "A", true, false, t0) == 0);
    const auto notice = tracker.ConsumeNotice();
    assert(notice.kind == PowerNoticeKind::unsupported);
    assert(!tracker.Pending("A"));
    // 自建专用连接随终态回收。
    assert(tracker.Tick(t0) == std::vector<std::string>{"A"});
  }

  // 已知支持：立即发号，且发出后才提示“已发送”。
  {
    RemotePowerRequestTracker tracker;
    assert(tracker.Begin("A", PowerAction::shutdown, false, t0));
    tracker.ConsumeNotice();
    const uint64_t id = TrySendPower(tracker, "A", true, true, t0);
    assert(id != 0);
    assert(tracker.ConsumeNotice().kind == PowerNoticeKind::sending);
    // 重复的能力声明不会再发第二条指令。
    assert(TrySendPower(tracker, "A", true, true, t0) == 0);
    assert(tracker.ConsumeNotice().kind == PowerNoticeKind::none);
  }
}

void TestCapabilityAndIntentAckArrivalOrders() {
  const auto t0 = Clock::now();

  // 顺序一：能力先到、用途确认后到。确认前不能发送。
  {
    RemotePowerRequestTracker tracker;
    assert(tracker.Begin("A", PowerAction::reboot, true, t0));
    tracker.AwaitIntentAck("A", t0);
    tracker.ConsumeNotice();
    assert(TrySendPower(tracker, "A", true, true, t0) == 0);
    assert(tracker.Pending("A"));
    assert(tracker.AcknowledgeIntent("A"));
    const uint64_t id = TrySendPower(tracker, "A", true, true, t0);
    assert(id != 0);
    assert(TrySendPower(tracker, "A", true, true, t0) == 0);
    assert(tracker.ConsumeNotice().kind == PowerNoticeKind::sending);
  }

  // 顺序二：用途确认先到、能力后到。能力未知期间仍不能发送。
  {
    RemotePowerRequestTracker tracker;
    assert(tracker.Begin("A", PowerAction::shutdown, true, t0));
    tracker.AwaitIntentAck("A", t0);
    assert(tracker.AcknowledgeIntent("A"));
    tracker.ConsumeNotice();
    assert(TrySendPower(tracker, "A", false, false, t0) == 0);
    assert(tracker.Pending("A"));
    const uint64_t id = TrySendPower(tracker, "A", true, true, t0);
    assert(id != 0);
    assert(TrySendPower(tracker, "A", true, true, t0) == 0);
  }

  // 两种顺序下，已知不支持都必须立即失败，即使用途确认还没到。
  {
    RemotePowerRequestTracker tracker;
    assert(tracker.Begin("A", PowerAction::reboot, true, t0));
    tracker.AwaitIntentAck("A", t0);
    tracker.ConsumeNotice();
    assert(TrySendPower(tracker, "A", true, false, t0) == 0);
    assert(tracker.ConsumeNotice().kind == PowerNoticeKind::unsupported);
    assert(tracker.Tick(t0) == std::vector<std::string>{"A"});
  }
  {
    RemotePowerRequestTracker tracker;
    assert(tracker.Begin("A", PowerAction::reboot, true, t0));
    tracker.AwaitIntentAck("A", t0);
    assert(tracker.AcknowledgeIntent("A"));
    tracker.ConsumeNotice();
    assert(TrySendPower(tracker, "A", true, false, t0) == 0);
    assert(tracker.ConsumeNotice().kind == PowerNoticeKind::unsupported);
  }
}

void TestLegacyHostMissingCapabilityField() {
  // 旧版被控端不带 supports_power_control：解析默认 false，按已知不支持处理。
  auto host = crossdesk::MakeHostInformation("Host", {}, true, "1.5.3");
  auto encoded = nlohmann::json::parse(host.to_json());
  encoded["host_info"].erase("supports_power_control");
  crossdesk::RemoteAction parsed{};
  assert(parsed.from_json(encoded.dump()));
  crossdesk::FreeRemoteAction(host);
  assert(!parsed.i.supports_power_control);
  assert(DecidePowerSend(true, parsed.i.supports_power_control) ==
         PowerSendDecision::unsupported);
}

void TestSendFailureNeverReportsSent() {
  RemotePowerRequestTracker tracker;
  const auto t0 = Clock::now();
  assert(tracker.Begin("A", PowerAction::reboot, false, t0));
  tracker.ConsumeNotice();
  const uint64_t id = tracker.AssignRequestId("A", t0);
  assert(id != 0);
  // 发送失败时请求进入终态，迟到的“已发送”不能覆盖失败提示。
  tracker.Fail("A", PowerNoticeKind::failed, "send_failed", t0);
  assert(!tracker.Sent("A", id));
  assert(tracker.ConsumeNotice().kind == PowerNoticeKind::failed);
  assert(!tracker.Pending("A"));
}

void TestAcceptedKeepsPendingAndAllowsLateRejection() {
  RemotePowerRequestTracker tracker;
  const auto t0 = Clock::now();
  assert(tracker.Begin("A", PowerAction::reboot, false, t0));
  assert(tracker.Pending("A"));
  assert(tracker.ConsumeNotice().kind == PowerNoticeKind::preparing);

  // 重复点击被拒绝，且不会产生第二个请求。
  assert(!tracker.Begin("A", PowerAction::shutdown, false, t0));
  assert(tracker.ConsumeNotice().kind == PowerNoticeKind::duplicate);
  assert(tracker.AcceptsCapability("A"));

  const uint64_t request_id = tracker.AssignRequestId("A", t0);
  assert(request_id != 0);
  assert(!tracker.Sent("A", request_id - 1));
  assert(tracker.ConsumeNotice().kind == PowerNoticeKind::none);
  // 只有真正交给传输层后才提示“已发送”。
  assert(tracker.Sent("A", request_id));
  assert(tracker.ConsumeNotice().kind == PowerNoticeKind::sending);
  assert(!tracker.AcceptsCapability("A"));

  // accepted 不是终态：同一 request_id 的执行前拒绝必须能覆盖提示。
  assert(tracker.Accept("A", request_id, t0));
  assert(tracker.ConsumeNotice().kind == PowerNoticeKind::accepted);
  assert(tracker.Pending("A"));
  assert(!tracker.Begin("A", PowerAction::shutdown, false, t0));
  assert(tracker.ConsumeNotice().kind == PowerNoticeKind::duplicate);

  assert(tracker.Reject("A", request_id, "unauthorized", t0));
  const auto rejected = tracker.ConsumeNotice();
  assert(rejected.kind == PowerNoticeKind::failed);
  assert(rejected.reason == "unauthorized");
  assert(!tracker.Pending("A"));
}

void TestStaleReplyDoesNotOverrideNewRequest() {
  RemotePowerRequestTracker tracker;
  const auto t0 = Clock::now();
  assert(tracker.Begin("A", PowerAction::reboot, false, t0));
  const uint64_t first = tracker.AssignRequestId("A", t0);
  assert(tracker.Reject("A", first, "disabled", t0));
  tracker.ConsumeNotice();
  tracker.Tick(t0 + std::chrono::seconds(1));

  // 新请求分配新的 request_id；旧回执必须被忽略。
  assert(tracker.Begin("A", PowerAction::shutdown, false, t0));
  tracker.ConsumeNotice();
  const uint64_t second = tracker.AssignRequestId("A", t0);
  assert(second != first);
  assert(!tracker.Reject("A", first, "disabled", t0));
  assert(tracker.Pending("A"));
  assert(tracker.ConsumeNotice().kind == PowerNoticeKind::none);
  assert(tracker.Reject("A", second, "unauthorized", t0));
}

void TestCloseAndTimeoutNeverReportCompletion() {
  RemotePowerRequestTracker tracker;
  const auto t0 = Clock::now();
  // 已发出但未收到回执时断线：未确认，不是完成。
  assert(tracker.Begin("A", PowerAction::reboot, true, t0));
  tracker.AwaitIntentAck("A", t0);
  assert(tracker.AcknowledgeIntent("A"));
  const uint64_t id = tracker.AssignRequestId("A", t0);
  assert(id != 0);
  tracker.SessionClosed("A", t0);
  assert(tracker.ConsumeNotice().kind == PowerNoticeKind::unconfirmed);
  assert(!tracker.Pending("A"));

  // 未发出指令时断线：普通失败，同样不报完成。
  assert(tracker.Begin("B", PowerAction::shutdown, true, t0));
  tracker.SessionClosed("B", t0);
  assert(tracker.ConsumeNotice().kind == PowerNoticeKind::failed);

  // 超时：提示超时，不报完成；自建连接在结束后回收。
  assert(tracker.Begin("C", PowerAction::reboot, true, t0));
  auto close = tracker.Tick(t0 + RemotePowerRequestTracker::kRequestTimeout);
  assert(close == std::vector<std::string>{"C"});
  assert(tracker.ConsumeNotice().kind == PowerNoticeKind::timed_out);
  assert(!tracker.Pending("C"));
}

void TestSimulatedExecutorExecutesOncePerAllowedRequest() {
  SimulatedPowerLink link;
  // 允许的重启：到点执行且只执行一次。
  assert(link.Click("A", PowerAction::reboot, 0));
  assert(link.Count(PowerAction::reboot) == 0);
  // 重复点击不会产生第二条命令。
  assert(!link.Click("A", PowerAction::reboot, 100));
  link.Advance(RemotePowerCommandQueue::kExecuteDelayMs);
  assert(link.Count(PowerAction::reboot) == 1);

  // 允许的关机：同样只执行一次。
  assert(link.Click("B", PowerAction::shutdown, 1000));
  assert(!link.Click("B", PowerAction::shutdown, 1100));
  link.Advance(1000 + RemotePowerCommandQueue::kExecuteDelayMs);
  assert(link.Count(PowerAction::shutdown) == 1);
  assert(link.Count(PowerAction::reboot) == 1);
}

void TestSimulatedExecutorRejectsBeforeExecution() {
  SimulatedPowerLink link;
  // 被控端设置关闭：入队即拒绝，替身执行器零次。
  link.host_context.allowed = false;
  assert(link.Click("A", PowerAction::shutdown, 0));
  const auto notice = link.controller_.ConsumeNotice();
  assert(notice.kind == PowerNoticeKind::failed);
  assert(notice.reason == "disabled");
  assert(!link.controller_.Pending("A"));
  link.Advance(RemotePowerCommandQueue::kExecuteDelayMs);
  assert(link.Count(PowerAction::shutdown) == 0);
  assert(link.Count(PowerAction::reboot) == 0);
}

void TestSimulatedExecutorPresentsRejectionAfterAccepted() {
  SimulatedPowerLink link;
  // 先被接收，执行前授权被撤销：复核拒绝必须呈现，且不执行。
  assert(link.Click("A", PowerAction::reboot, 0));
  assert(link.controller_.ConsumeNotice().kind == PowerNoticeKind::accepted);
  link.host_context.authorized = false;
  link.Advance(RemotePowerCommandQueue::kExecuteDelayMs);
  const auto notice = link.controller_.ConsumeNotice();
  assert(notice.kind == PowerNoticeKind::failed);
  assert(notice.reason == "unauthorized");
  assert(!link.controller_.Pending("A"));
  assert(link.Count(PowerAction::reboot) == 0);
}

void TestSimulatedExecutorDisconnectAfterAccepted() {
  SimulatedPowerLink link;
  assert(link.Click("A", PowerAction::shutdown, 0));
  assert(link.controller_.ConsumeNotice().kind == PowerNoticeKind::accepted);
  link.controller_.SessionClosed("A", Clock::now());
  // 断线后只能呈现“未确认”，不能呈现完成或失败。
  assert(link.controller_.ConsumeNotice().kind ==
         PowerNoticeKind::unconfirmed);
  assert(!link.controller_.Pending("A"));
}

void TestCaptureIntentRequiresExplicitDeclaration() {
  ControllerCaptureIntent intent;

  // 明确的电源专用连接：命令始终未到达也不采集。
  intent.Connected("power");
  intent.Intent("power", true);
  assert(!intent.WantsCapture("power"));
  // 普通声明不能把电源专用连接改回采集。
  intent.HostInfo("power");
  assert(!intent.WantsCapture("power"));

  // 普通控制端发送 host_infomation 后立即采集。
  intent.Connected("normal");
  intent.HostInfo("normal");
  assert(intent.WantsCapture("normal"));
  // 普通会话中的电源操作不改变采集状态。
  intent.Intent("normal", false);
  assert(intent.WantsCapture("normal"));

  // 未声明用途的连接一律不采集，不存在按时间归为普通的窗口。
  intent.Connected("unknown");
  assert(!intent.WantsCapture("unknown"));

  // 断线清理后不再采集，避免状态泄漏到下一次连接。
  intent.Disconnected("power");
  assert(!intent.WantsCapture("power"));
  // 未登记的连接同样不采集。
  assert(!intent.WantsCapture("never-connected"));
}

}  // namespace

int main() {
  TestStartDecision();
  TestCapabilityKnownVersusUnknown();
  TestCapabilityAndIntentAckArrivalOrders();
  TestLegacyHostMissingCapabilityField();
  TestSendFailureNeverReportsSent();
  TestTerminalRequestReapsBeforeReuse();
  TestNewPowerConnectionWaitsForIntentAck();
  TestHostCaptureStaysOffUntilNormalDeclared();
  TestAcceptedKeepsPendingAndAllowsLateRejection();
  TestStaleReplyDoesNotOverrideNewRequest();
  TestCloseAndTimeoutNeverReportCompletion();
  TestSimulatedExecutorExecutesOncePerAllowedRequest();
  TestSimulatedExecutorRejectsBeforeExecution();
  TestSimulatedExecutorPresentsRejectionAfterAccepted();
  TestSimulatedExecutorDisconnectAfterAccepted();
  TestCaptureIntentRequiresExplicitDeclaration();
  return 0;
}
