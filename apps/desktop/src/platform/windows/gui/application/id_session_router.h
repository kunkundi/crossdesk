/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-11
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _ID_SESSION_ROUTER_H_
#define _ID_SESSION_ROUTER_H_

#include <chrono>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <variant>
#include <vector>

#include <nlohmann/json.hpp>
#include "minirtc.h"

namespace crossdesk {
inline constexpr int kRtcEndpointVersion = 2;
class GuiRuntime;

struct EndpointInput {
  std::string id;
  uint64_t epoch;
  MiniRtcSessionSignalType type;
  std::string device;
  std::string data;
};

// The registration owner is the sole writer of admission decisions. GUI
// prepares a peer first; only the rtc_input frame authorizes it to negotiate.
class IdSessionRouter {
 public:
  explicit IdSessionRouter(GuiRuntime& runtime) : runtime_(runtime) {}
  bool Route(const MiniRtcSessionSignal& signal);
  void ObserveHost(const std::string& id, uint64_t epoch, MiniRtcSessionEvent event);
  void Announce();
  void DetachGui(bool notify_gui);
  void Reset();
  void RegistrationClosed();
  void HandleGui(const nlohmann::json& message);
  void CloseHost(const std::string& id, uint64_t epoch, bool aborted);
  bool OwnsHost(const std::string& id, uint64_t epoch) const;
  int SendHost(const std::string& id, uint64_t epoch, const char* data, size_t size);
  bool HasSessions() const;
  bool HasGuiSessions() const;
  // Ordered with admissions so a terminal registration cannot retire peers
  // created by a subsequent login.
  using Event = std::variant<EndpointInput, std::monostate>;
  std::vector<Event> TakeEvents();

 private:
  using Clock = std::chrono::steady_clock;
  enum class State { Host, Preparing, Gui };
  struct RouteEntry {
    uint64_t epoch;
    State state;
    std::string device;
    Clock::time_point deadline{};
    std::vector<EndpointInput> pending;
    size_t pending_bytes = 0;
  };
  void Report(uint64_t epoch, MiniRtcSessionEvent event);
  bool SendGuiLocked(const EndpointInput& input, uint64_t previous = 0);
  void AbortPrepareLocked(const std::string& id, uint64_t epoch);
  void FallBackLocked(const std::string& id, RouteEntry& route, const char* reason);
  void PreparedLocked(const std::string& id, RouteEntry& route);
  void DropGuiRoutesLocked();
  GuiRuntime& runtime_;
  mutable std::mutex mutex_;
  std::map<std::string, RouteEntry> routes_;
  std::vector<Event> events_;
  Clock::time_point next_deadline_ = Clock::time_point::max();
  uint64_t next_attachment_ = 0, attachment_ = 0, pipe_ = 0;
  std::string ready_device_;
  bool resetting_ = false;
};
}  // namespace crossdesk

#endif
