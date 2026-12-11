/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-11
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _ID_SESSION_ROUTER_H_
#define _ID_SESSION_ROUTER_H_

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <variant>

#include <nlohmann/json.hpp>
#include "signaling.h"

namespace minirtc {
class SignalingSession;
struct SessionNegotiation;
}  // namespace minirtc

namespace crossdesk {
inline constexpr int kRtcEndpointVersion = 2;
class GuiRuntime;

struct EndpointInput {
  std::string id;
  uint64_t epoch;
  nlohmann::json signal;
};

// The registration owner is the sole writer of admission decisions. GUI
// prepares a peer first; only the rtc_input frame authorizes it to negotiate.
class IdSessionRouter {
 public:
  explicit IdSessionRouter(GuiRuntime& runtime) : runtime_(runtime) {}
  bool Admit(const minirtc::SessionNegotiation& setup,
             const std::shared_ptr<minirtc::SignalingSession>& binding);
  bool Route(const std::string& id, nlohmann::json signal);
  void ObserveHost(const std::string& id, uint64_t epoch, MiniRtcSessionEvent event);
  void Announce();
  void DetachGui(bool notify_gui);
  void Reset();
  void RegistrationClosed();
  void HandleGui(const nlohmann::json& message);
  void CloseHost(const std::string& id, uint64_t epoch);
  bool OwnsHost(const std::string& id, uint64_t epoch) const;
  int SendHost(const std::string& id, uint64_t epoch, const char* data, size_t size);
  bool HasSessions() const;
  bool HasGuiSessions() const;
  // Ordered with admissions so a terminal registration cannot retire peers
  // created by a subsequent login.
  using Event = std::variant<EndpointInput, std::monostate>;
  std::deque<Event> TakeEvents();

 private:
  enum class State { Host, Preparing, Prepared, Gui };
  struct RouteEntry {
    uint64_t epoch;
    uint64_t attachment;
    State state;
    std::string device;
    std::shared_ptr<minirtc::SignalingSession> binding;
  };
  bool Dispatch(const std::string& id, nlohmann::json signal,
                const std::shared_ptr<minirtc::SignalingSession>& admission);
  void DropGuiRoutesLocked();
  GuiRuntime& runtime_;
  mutable std::mutex mutex_;
  std::condition_variable changed_;
  std::map<std::string, RouteEntry> routes_;
  std::deque<Event> events_;
  uint64_t next_epoch_ = 0, attachment_ = 0, pipe_ = 0, registration_generation_ = 0;
  std::string ready_device_;
  bool resetting_ = false;
};
}  // namespace crossdesk

#endif
