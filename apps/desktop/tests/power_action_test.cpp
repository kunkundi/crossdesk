/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-06
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include <cassert>
#include <cstring>

#include "power_action.h"

int main() {
  using namespace crossdesk;
  // 只有所有条件都满足才接受；任一拒绝都必须回执稳定原因。
  assert(EvaluatePowerRequest(false, true, true, true) ==
         PowerRequestDecision::accept);
  assert(EvaluatePowerRequest(true, true, true, true) ==
         PowerRequestDecision::unattended);
  assert(EvaluatePowerRequest(false, false, true, true) ==
         PowerRequestDecision::disabled);
  assert(EvaluatePowerRequest(false, true, false, true) ==
         PowerRequestDecision::unsupported);
  assert(EvaluatePowerRequest(false, true, true, false) ==
         PowerRequestDecision::unauthorized);
  // 多个拒绝原因同时成立时优先说明更根本的限制。
  assert(EvaluatePowerRequest(true, false, false, false) ==
         PowerRequestDecision::unattended);
  assert(EvaluatePowerRequest(false, false, false, false) ==
         PowerRequestDecision::disabled);
  assert(EvaluatePowerRequest(false, true, false, false) ==
         PowerRequestDecision::unsupported);

  assert(std::strcmp(PowerRequestReason(PowerRequestDecision::accept), "") == 0);
  assert(std::strcmp(PowerRequestReason(PowerRequestDecision::unattended),
                     "unattended") == 0);
  assert(std::strcmp(PowerRequestReason(PowerRequestDecision::disabled),
                     "disabled") == 0);
  assert(std::strcmp(PowerRequestReason(PowerRequestDecision::unsupported),
                     "unsupported") == 0);
  assert(std::strcmp(PowerRequestReason(PowerRequestDecision::unauthorized),
                     "unauthorized") == 0);

  // 服务托管（后台服务或托管前端）一律不声明能力；独立运行且允许、平台支持时才声明。
  assert(PowerControlAdvertised(false, true, true));
  assert(!PowerControlAdvertised(false, false, true));
  assert(!PowerControlAdvertised(false, true, false));
  assert(!PowerControlAdvertised(true, true, true));

  // 执行前复核：GuiRuntime::HandlePower 在队列到点时用当前状态再次调用
  // EvaluatePowerRequest，只有 accept 才交给真实执行器。下面的替身执行器
  // 覆盖同一准入函数在“排队后切换到托管”时的结果；GUI 队列、回执发送和
  // 真实关机调用不在本单测范围内。
  {
    int executor_calls = 0;
    // 替身执行器：真实执行会关机/重启，测试中只统计调用次数。
    auto execute_if_allowed = [&](bool hosted) {
      const PowerRequestDecision decision =
          EvaluatePowerRequest(hosted, true, true, true);
      if (decision == PowerRequestDecision::accept) ++executor_calls;
      return decision;
    };

    // 入队时是普通模式；到点执行前已切换到服务托管，必须拒绝且不执行。
    assert(EvaluatePowerRequest(false, true, true, true) ==
           PowerRequestDecision::accept);
    const PowerRequestDecision switched = execute_if_allowed(true);
    assert(switched == PowerRequestDecision::unattended);
    // 拒绝回执使用运行时同一个稳定原因，控制端才能显示正确提示。
    assert(std::strcmp(PowerRequestReason(switched), "unattended") == 0);
    assert(executor_calls == 0);

    // 没有切换到托管时，到点仍可交给执行器。
    assert(execute_if_allowed(false) == PowerRequestDecision::accept);
    assert(executor_calls == 1);
  }

  // AdjustTokenPrivileges 成功也可能未授予全部特权，必须结合错误码判断。
  assert(ShutdownPrivilegeGranted(true, 0));
  assert(!ShutdownPrivilegeGranted(false, 0));
  assert(!ShutdownPrivilegeGranted(true, 1300));  // ERROR_NOT_ALL_ASSIGNED

#ifdef _WIN32
  // 非法动作必须在调用系统关机 API 前被拒绝。
  std::string reason;
  assert(!RequestHostPowerAction(static_cast<PowerAction>(7), &reason));
  assert(reason == "invalid_action");
#endif
  return 0;
}
