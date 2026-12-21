/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-22
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _POWER_MANAGER_H_
#define _POWER_MANAGER_H_

#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <set>

#include "power_exchange.h"
#include "runtime/power_policy.h"
#include "runtime/system_power.h"
#include "runtime/trusted_devices.h"

namespace crossdesk::lan {
struct Session;
class SessionManager;
}  // namespace crossdesk::lan
namespace crossdesk::power {
using Socket = std::shared_ptr<lan::Session>;
using Clock = std::chrono::steady_clock;
// Allowlist for the GUI-to-service relay. Only messages destined for
// the ID signaling server may leave the authenticated local pipe.
bool ToSignalServer(const Json& frame, const std::string& channel,
                    const std::string& self, const std::string& public_key);

struct Context {
  TrustedDevices* identity;
  lan::SessionManager* network;
  std::string server, self;
  std::function<bool(const Json&)> send;
  std::function<bool(const std::string&)> busy;
  bool controller, host;
  // Optional controller-side veto during a pending exchange.
  std::function<bool(const Endpoint&)> current_target{};
  bool trusted_only = false;
  // A service installation shares one grant across its desktop and host.
  // It must remain nonempty and unchanged through the final check.
  std::function<std::string()> machine_grant{};
};
using BatchKeys = std::shared_ptr<std::set<std::string>>;
struct Task {
  std::string binding;
  BatchKeys batch;
  Endpoint endpoint;
  Exchange exchange;
  Socket socket;
  uint64_t epoch = 0;
  Clock::time_point deadline, next;
  bool stopped = false, watching = false, automatic = false, offline = false,
       returned = false, timed_out = false, resumed = false;
  std::string probe;
  int misses = 0, hits = 0;
  bool confirming = false;
  bool Active() const { return exchange.Pending() || watching; }
};

// Registration callbacks only enqueue input. All policy changes, final checks
// and task transitions run on the owning GUI thread.
class Manager {
 public:
  explicit Manager(Result (*submit)(bool) = Submit) : submit_(submit) {}
  Policy policy;
  void Registered(std::string channel);
  std::pair<uint64_t, std::string> Registration();
  void Receive(Json message, Socket socket = {});
  void Closed(const Socket& socket);
  bool Available(const Context& c, const Endpoint& e) const;
  bool Start(const Context& c, const Endpoint& e, const std::string& action,
             std::string password, bool automatic, BatchKeys batch = {});
  void Cancel(const std::string& id, bool resume_connections = false);
  const Task* Find(const std::string& id) const;
  std::vector<Endpoint> Tick(const Context& c);

 private:
  struct Envelope {
    uint64_t epoch;
    Socket socket;
    Json message;
  };
  struct Request {
    Envelope origin;
    std::string route, nonce;
    uint64_t revision;
    std::string machine_grant;
    Clock::time_point expires;
  };
  void Host(const Context& c, Envelope incoming);
  std::string Check(const Context& c, const Request& r) const;
  bool Send(const Context& c, const Envelope& to, const Json& j) const;
  bool Reply(const Context& c, const Request& r, const Result& result) const;
  bool Current(const Envelope& e) const;
  Result (*submit_)(bool);
  std::mutex mutex_;
  std::atomic<uint64_t> generation_{0};
  std::string pending_channel_, channel_;
  uint64_t epoch_ = 0;
  std::deque<Envelope> queue_;
  std::map<std::string, Task> tasks_;
  std::map<std::string, Request> challenges_;
  std::map<std::string, Clock::time_point> consumed_;
  Clock::time_point cooldown_{};
  std::optional<Request> executing_;
  std::future<Result> result_;
};
}  // namespace crossdesk::power

#endif
