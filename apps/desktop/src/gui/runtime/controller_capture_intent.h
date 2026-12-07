/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-06
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CONTROLLER_CAPTURE_INTENT_H_
#define _CONTROLLER_CAPTURE_INTENT_H_

#include <chrono>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace crossdesk {

// 被控端对每个控制端连接的采集意向判定。
// 新控制端在连接建立后立即发送明确的 controller_intent：
// 电源专用连接声明 power_only，普通控制端发送 host_infomation。
// 明确声明为 power_only 的连接永远不采集，与电源命令是否到达、
// 能力声明是否迟到或请求是否发出无关。
// 未声明用途的连接一律不采集：明确声明是采集的唯一前提，
// 不靠时间窗口猜测对端用途。旧版控制端连接后总会发送
// host_infomation，因此普通远控兼容不受影响。
class ControllerCaptureIntent {
 public:
  using Clock = std::chrono::steady_clock;

  void Connected(const std::string& id) {
    std::lock_guard lock(mutex_);
    // 意图消息可能先于 Connected 到达，已记录的意图必须保留。
    entries_[id];
  }

  void Disconnected(const std::string& id) {
    std::lock_guard lock(mutex_);
    entries_.erase(id);
  }

  // 控制端声明了普通远控能力，允许开始采集。
  void HostInfo(const std::string& id) {
    std::lock_guard lock(mutex_);
    auto& entry = entries_[id];
    if (entry.kind == Kind::power_only) return;
    entry.kind = Kind::normal;
  }

  // 明确的连接用途声明。power_only 后不再受后续消息影响；
  // 普通声明只把未知状态升级为 normal，不能把电源专用连接改回采集。
  void Intent(const std::string& id, bool power_only) {
    std::lock_guard lock(mutex_);
    auto& entry = entries_[id];
    if (power_only) {
      entry.kind = Kind::power_only;
    } else if (entry.kind != Kind::power_only) {
      entry.kind = Kind::normal;
    }
  }

  bool WantsCapture(const std::string& id) {
    std::lock_guard lock(mutex_);
    // 没有明确声明普通远控的连接一律不采集：登记与连接建立同批完成，
    // 未知 id 宁可少采一次，也不能把电源专用连接当普通远控。
    const auto found = entries_.find(id);
    return found != entries_.end() && found->second.kind == Kind::normal;
  }

  void Clear() {
    std::lock_guard lock(mutex_);
    entries_.clear();
  }

 private:
  enum class Kind { unknown, normal, power_only };
  struct Entry {
    Kind kind = Kind::unknown;
  };
  std::mutex mutex_;
  std::unordered_map<std::string, Entry> entries_;
};

// 采集只对明确声明普通远控的控制端启动；屏幕和声音共用这一判定。
inline std::vector<std::string> FilterCapturingControllers(
    ControllerCaptureIntent& intent, const std::vector<std::string>& ids) {
  std::vector<std::string> capturing;
  for (const auto& id : ids)
    if (intent.WantsCapture(id)) capturing.push_back(id);
  return capturing;
}

}  // namespace crossdesk

#endif
