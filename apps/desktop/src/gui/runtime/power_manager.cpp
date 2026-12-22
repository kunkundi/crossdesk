#include "runtime/power_manager.h"

#include "network/lan/lan_session_manager.h"
#include "runtime/device_presence_request.h"

namespace crossdesk::power {
using namespace std::chrono_literals;
namespace {
// During Windows shutdown the host can log in again before the OS exits.
// Require separate, consecutive observations in both directions. An ID
// observation is consumed by older servers on the first same-key login,
// so reserve that check until the target has stayed online.
constexpr auto kProbeInterval = 3s;
constexpr int kStableSamples = 3;

bool SampleReboot(Task& t, bool online) {
  if (!online) {
    t.hits = 0;
    if (++t.misses >= kStableSamples) t.offline = true;
    return false;
  }
  t.misses = 0;
  return t.offline && ++t.hits >= kStableSamples;
}

void Lost(Task& t, const std::string& reason) {
  auto& x = t.exchange;
  if (x.Pending()) {
    x.state = x.Committed() ? "unknown" : "rejected";
    x.code = reason;
  }
  t.automatic = t.watching = false;
}
}  // namespace

bool ToSignalServer(const Json& j, const std::string& channel,
                    const std::string& self, const std::string& public_key) {
  const auto op = Field(j, "op");
  if (op == "open" || op == "resolve")
    return Initial(j, false) && j.at("channel") == channel &&
           j.at("source") == self && j.at("source_key") == public_key;
  if (op == "cancel" && Exact(j, {})) return true;
  if (!Hex(Field(j, "route_id"))) return false;
  if (op == "observe" || op == "cancel") return Exact(j, {"route_id"});
  if (op == "authorize")
    return Exact(j, {"route_id", "intent_sig"}) && Hex(Field(j, "intent_sig"), 128);
  if (op == "commit")
    return Exact(j, {"route_id", "commit_sig"}) && Hex(Field(j, "commit_sig"), 128);
  if (op == "challenge")
    return Exact(j, {"route_id", "nonce", "host_sig"}) &&
           Hex(Field(j, "nonce")) && Hex(Field(j, "host_sig"), 128);
  return ValidStatus(j);
}

void Manager::Registered(std::string channel) {
  std::lock_guard lock(mutex_);
  pending_channel_ = std::move(channel);
  ++generation_;
}
std::pair<uint64_t, std::string> Manager::Registration() {
  std::lock_guard lock(mutex_);
  return {generation_.load(), pending_channel_};
}
void Manager::Receive(Json message, Socket socket) {
  std::lock_guard lock(mutex_);
  if (queue_.size() < 128 && message.is_object())
    queue_.push_back(
        {generation_.load(), std::move(socket), std::move(message)});
}
void Manager::Closed(const Socket& s) {
  for (auto& [_, t] : tasks_)
    if (s == t.socket && t.watching) {
      const bool reboot = t.exchange.intent.at("action") == "reboot";
      if (reboot) t.next = Clock::now() + kProbeInterval;
      if (s->error.empty()) {
        if (reboot) t.returned = SampleReboot(t, true);
        else t.misses = 0;
      } else if (s->error.starts_with("HostKeyChanged") ||
                 s->error == "InvalidCertificate" ||
                 s->error == "FingerprintMissing") {
        Lost(t, "identity_changed");
      } else if (s->error == "DirectPortUnreachable" ||
                 s->error == "ConnectionTimeout" || s->error == "Timeout" ||
                 s->error == "ConnectionFailed" ||
                 s->error.starts_with("ConnectionFailed:")) {
        if (reboot) SampleReboot(t, false);
        else if (++t.misses >= 2) t.offline = true;
      } else {
        // DNS, interface and protocol failures are not evidence of a reboot.
        t.misses = t.hits = 0;
        t.automatic = false;
      }
      t.socket.reset();
    }
}
bool Manager::Current(const Envelope& e) const {
  return e.socket ? !e.socket->closing
                  : e.epoch == generation_.load() && Hex(channel_);
}
bool Manager::Send(const Context& c, const Envelope& to, const Json& j) const {
  if (!Current(to)) return false;
  return to.socket ? c.network && c.network->SendPower(to.socket, j)
                   : c.send(j);
}
bool Manager::Reply(const Context& c, const Request& r,
                    const Result& status) const {
  const auto& m = r.origin.message;
  auto j = Frame("status", Field(m, "request_id"), r.route);
  j["state"] = status.state;
  j["code"] = status.code;
  j["result_sig"] = c.identity->Sign(
      Transcript(m, "result", r.route, r.nonce, status.state, status.code));
  return Send(c, r.origin, j);
}
std::string Manager::Check(const Context& c, const Request& r) const {
  const auto& m = r.origin.message;
  const auto key = Field(m, "source_key");
  const bool lan = !!r.origin.socket;
  if (!Current(r.origin) || Clock::now() >= r.expires) return "expired";
  if (!c.host || !c.identity || (!lan && m.at("target") != c.self))
    return "mode_unavailable";
  if (m.at("target_key") != c.identity->PublicKey() ||
      (lan ? (!c.network ||
              c.network->identity().fingerprint() != Field(m, "channel"))
           : m.at("channel") != channel_))
    return "identity_changed";
  if (c.machine_grant) {
    if (r.machine_grant.empty()) return "power_disabled";
    if (c.machine_grant() != r.machine_grant) return "denied";
  } else {
    if (!policy.Enabled()) return "power_disabled";
    if (!r.machine_grant.empty() || policy.Revision() != r.revision) return "denied";
  }
  if (c.trusted_only && !c.identity->Contains(key)) return "trust_required";
  if (executing_ || Clock::now() < cooldown_ || c.busy(key)) return "busy";
  return {};
}
void Manager::Host(const Context& c, Envelope e) {
  if (!c.identity || !Current(e) || (e.socket && !e.socket->incoming)) return;
  // Only a LAN session authenticated with the permanent password can
  // deliver a resolution here. ID resolution is handled by the signal server.
  if (e.socket && Field(e.message, "op") == "resolving") {
    auto& m = e.message;
    if (!Opening(m, true, true, true) || !c.network ||
        c.network->identity().fingerprint() != Field(m, "channel") ||
        !TrustedDevices::VerifySignature(Field(m, "source_key"),
                                         Transcript(m, "resolve"),
                                         Field(m, "intent_sig")))
      return;
    m["target_key"] = c.identity->PublicKey();
    if (Send(c, e, Resolved(m))) e.socket->power_request = std::move(m);
    return;
  }
  if (e.socket && Field(e.message, "op") == "authorize") {
    auto prepared = std::exchange(e.socket->power_request, nullptr);
    if (!Authorize(prepared, e.message, true)) return;
    e.message = std::move(prepared);
  }
  const auto& j = e.message;
  const auto op = Field(j, "op"), route = Field(j, "route_id"),
             req = Field(j, "request_id");
  const auto now = Clock::now();
  if (op == "prepare") {
    if (!Opening(j, !!e.socket, true) || challenges_.contains(route) ||
        !TrustedDevices::VerifySignature(Field(j, "source_key"),
                                         Transcript(j, "intent"),
                                         Field(j, "intent_sig")))
      return;
    auto key = Field(j, "source_key") + req;
    Request r{std::move(e), route, {}, policy.Revision(),
              c.machine_grant ? c.machine_grant() : std::string{}, now + 10s};
    auto code = Check(c, r);
    if (challenges_.size() >= 2 || consumed_.size() >= 256 ||
        consumed_.contains(key))
      code = "busy";
    if (!code.empty()) {
      Reply(c, r, {"rejected", code});
      return;
    }
    r.nonce = TrustedDevices::Nonce();
    auto challenge = Frame("challenge", req, route);
    challenge["nonce"] = r.nonce;
    challenge["host_sig"] = c.identity->Sign(
        Transcript(r.origin.message, "challenge", route, r.nonce));
    if (Send(c, r.origin, challenge)) {
      consumed_[key] = now + 120s;
      challenges_.emplace(route, std::move(r));
    }
    return;
  }
  if (op != "commit" || !Exact(j, {"route_id", "commit_sig"})) return;
  auto it = challenges_.find(route);
  if (it == challenges_.end()) return;
  const auto& pending = it->second;
  const auto& intent = pending.origin.message;
  if (e.socket != pending.origin.socket || req != Field(intent, "request_id") ||
      !TrustedDevices::VerifySignature(
          Field(intent, "source_key"),
          Transcript(intent, "commit", route, pending.nonce),
          Field(j, "commit_sig")))
    return;
  auto r = std::move(it->second);
  challenges_.erase(it);
  auto code = Check(c, r);
  if (!code.empty()) {
    Reply(c, r, {"rejected", code});
    return;
  }
  if (!Reply(c, r, {"accepted", {}})) return;
  code = Check(c, r);
  if (!code.empty()) {
    Reply(c, r, {"failed", code});
    return;
  }
  try {
    result_ = std::async(std::launch::async, submit_,
                         r.origin.message.at("action") == "reboot");
    executing_ = std::move(r);
  } catch (...) {
    Reply(c, r, {"failed", "busy"});
  }
}

const Task* Manager::Find(const std::string& id) const {
  auto it = tasks_.find(id);
  return it == tasks_.end() ? nullptr : &it->second;
}
bool Manager::Available(const Context& c, const Endpoint& e) const {
  if (!c.controller || !c.identity || !policy.Ready()) return false;
  if (e.Lan()) {
    const auto pin = policy.Pin(e);
    return c.network && Hex(e.pin) && (pin.empty() || pin == e.pin);
  }
  return Device(c.self) && Device(e.id) && c.self != e.id &&
         e.scope == c.server && Hex(channel_) && epoch_ == generation_.load();
}
bool Manager::Start(const Context& c, const Endpoint& e,
                    const std::string& action, std::string password,
                    bool automatic, BatchKeys batch) {
  const auto key = policy.Binding(e);
  if (!Available(c, e) || !Action(action)) return false;
  size_t active = 0;
  for (auto& [id, t] : tasks_)
    if (t.Active()) {
      if (id == e.id ||
          (!key.empty() && Field(t.exchange.intent, "target_key") == key))
        return false;
      if (t.exchange.Pending() && ++active >= 4) return false;
    }
  if (tasks_.size() >= 64 && !tasks_.contains(e.id)) {
    auto it = std::find_if(tasks_.begin(), tasks_.end(),
                           [](auto& i) { return !i.second.Active(); });
    if (it == tasks_.end()) return false;
    tasks_.erase(it);
  }
  try {
    Task t;
    t.endpoint = e;
    t.binding = key;
    t.batch = std::move(batch);
    t.epoch = epoch_;
    t.deadline = Clock::now() + 15s;
    t.automatic = automatic && action == "reboot";
    t.exchange.intent =
        Intent(TrustedDevices::Nonce(), e.Lan(), e.Lan() ? e.pin : channel_,
               c.self, e.id, c.identity->PublicKey(), key, action);
    auto open = t.exchange.Open(*c.identity, std::move(password));
    if (!Initial(open, e.Lan())) return false;
    if (e.Lan())
      t.socket =
          c.network->ConnectPower(e.address, e.port, e.pin, std::move(open));
    else if (!c.send(open))
      return false;
    tasks_[e.id] = std::move(t);
    return true;
  } catch (...) {
    return false;
  }
}
void Manager::Cancel(const std::string& id, bool resume_connections) {
  auto it = tasks_.find(id);
  if (it == tasks_.end()) return;
  auto& t = it->second;
  t.stopped = true;
  if (resume_connections) t.resumed = true;
  if (!t.exchange.Committed()) Lost(t, "cancelled");
  t.automatic = t.watching = false;
}

std::vector<Endpoint> Manager::Tick(const Context& c) {
  std::vector<Endpoint> connect;
  std::deque<Envelope> incoming;
  {
    std::lock_guard lock(mutex_);
    incoming.swap(queue_);
    epoch_ = generation_;
    channel_ = pending_channel_;
  }
  const auto now = Clock::now();
  std::erase_if(challenges_, [&](auto& i) {
    return now >= i.second.expires || !Current(i.second.origin);
  });
  std::erase_if(consumed_, [&](auto& i) { return now >= i.second; });
  if (executing_ && result_.wait_for(0s) == std::future_status::ready) {
    Result status{"unknown", "os_failed"};
    try {
      status = result_.get();
    } catch (...) {
    }
    if (status.state != "failed") cooldown_ = now + 60s;
    try {
      if (c.identity) Reply(c, *executing_, status);
    } catch (...) {
    }
    executing_.reset();
  }
  for (auto& e : incoming) {
    const auto& j = e.message;
    const auto op = Field(j, "op");
    if (!e.socket && e.epoch != epoch_) continue;
    if (!e.socket && Field(j, "type") == "presence") {
      const auto devices = j.find("devices");
      if (!Version(j, "power_v") || Field(j, "power_instance") != channel_ ||
          devices == j.end() || !devices->is_array() || devices->size() != 1)
        continue;
      const auto& device = devices->front();
      auto it = tasks_.find(Field(device, "id"));
      if (it == tasks_.end() || !device.contains("online") ||
          !device.at("online").is_boolean()) continue;
      auto& t = it->second;
      if (!t.watching || t.epoch != e.epoch || now >= t.deadline || now >= t.next ||
          t.probe.empty() || Field(j, "probe_id") != t.probe)
        continue;
      t.probe.clear();
      const bool stable = SampleReboot(t, device.at("online").get<bool>());
      t.next = stable ? now : now + kProbeInterval;
      continue;
    }
    if (!e.socket && op == "cancel" && Exact(j, {"route_id"})) {
      auto found = challenges_.find(Field(j, "route_id"));
      if (found != challenges_.end() && !found->second.origin.socket &&
          found->second.origin.message.at("request_id") == j.at("request_id"))
        challenges_.erase(found);
      continue;
    }
    if (op == "prepare" || op == "commit" ||
        (e.socket && (op == "resolving" || op == "authorize"))) {
      try {
        Host(c, std::move(e));
      } catch (...) {
      }
      continue;
    }
    if (e.socket && e.socket->incoming) continue;
    for (auto& entry : tasks_) {
      auto& t = entry.second;
      auto& x = t.exchange;
      if (!t.Active() || e.socket != t.socket ||
          t.endpoint.Lan() != !!e.socket || (!e.socket && t.epoch != e.epoch) ||
          now >= t.deadline ||
          Field(j, "request_id") != Field(x.intent, "request_id"))
        continue;
      if (t.watching) {
        if (!e.socket && op == "observed" && Exact(j, {"route_id", "state"}) &&
            Field(j, "route_id") == x.route) {
          if (x.intent.at("action") == "reboot" && (!t.confirming || now >= t.next))
            continue;
          if (Field(j, "state") == "offline") {
            t.offline = true;
            t.confirming = false;
            t.hits = 0;
          } else if (Field(j, "state") == "online_same_key" &&
                     x.intent.at("action") == "reboot") {
            t.returned = true;
          }
        }
        continue;
      }
      if (!x.Committed() && c.current_target && !c.current_target(t.endpoint)) {
        Cancel(t.endpoint.id);
        continue;
      }
      if (!Available(c, t.endpoint) ||
          policy.Binding(t.endpoint) != t.binding) {
        Lost(t, "unavailable");
        continue;
      }
      try {
        x.Receive(
            *c.identity, j,
            [&](const Json& frame) { return Send(c, e, frame); },
            [&](const std::string& key) -> std::string {
              // Different history entries can resolve to the same host.
              for (auto& [id, other] : tasks_)
                if (&other != &t && other.Active() && other.binding == key)
                  return "duplicate";
              if (t.batch && t.batch->contains(key)) return "duplicate";
              if (t.binding.empty()) {
                if (!policy.Bind(t.endpoint, key)) return "save_failed";
                t.binding = key;
              }
              if (t.batch) t.batch->insert(key);
              return t.binding == key ? "" : "identity_changed";
            });
      } catch (...) {
        Lost(t, "unavailable");
      }
      if (!x.Pending() && !x.Committed() && !t.socket && op == "challenge")
        Send(c, e, Frame("cancel", Field(x.intent, "request_id")));
      if (!x.Pending() && t.socket) {
        auto socket = std::exchange(t.socket, {});
        if (c.network && !socket->closing) c.network->Close(socket);
      }
      if (x.state == "submitted" && !t.stopped) {
        t.watching = true;
        t.deadline = now + (x.intent.at("action") == "reboot" ? 180s : 60s);
        t.next = now + kProbeInterval;
      }
    }
  }
  for (auto& [_, t] : tasks_) {
    if (t.Active() && (!Available(c, t.endpoint) ||
                       (!t.endpoint.Lan() && t.epoch != epoch_) ||
                       policy.Binding(t.endpoint) != t.binding))
      Lost(t, "unavailable");
    if (t.Active() && now >= t.deadline) {
      t.timed_out = t.watching;
      Lost(t, "expired");
    }
    if (t.stopped && t.exchange.code == "cancelled" && !t.endpoint.Lan() &&
        t.epoch == epoch_) {
      c.send(Frame("cancel", Field(t.exchange.intent, "request_id")));
      t.stopped = false;
    }
    if (t.watching) {
      if (t.returned ||
          (t.offline && t.exchange.intent.at("action") == "shutdown")) {
        t.watching = false;
        if (t.automatic && t.returned) connect.push_back(t.endpoint);
        t.automatic = false;
      } else if (now >= t.next && !t.socket) {
        t.next = now + (t.endpoint.Lan() ? kProbeInterval : 5s);
        try {
          if (t.endpoint.Lan())
            t.socket = c.network->ConnectPower(
                t.endpoint.address, t.endpoint.port, t.endpoint.pin, nullptr);
          else if (t.exchange.intent.at("action") == "reboot" &&
                   t.hits < kStableSamples) {
            // A missing or late response cannot count as a sample.
            if (!t.probe.empty()) t.misses = t.hits = 0;
            t.confirming = false;
            t.probe = TrustedDevices::Nonce();
            auto probe = BuildDevicePresenceRequest(c.self, {t.endpoint.id}, false);
            probe["power_v"] = 1;
            probe["probe_id"] = t.probe;
            c.send(probe);
          } else {
            t.hits = 0;
            t.confirming = c.send(Frame("observe", Field(t.exchange.intent, "request_id"),
                                        t.exchange.route));
          }
        } catch (...) {
          Lost(t, "unavailable");
        }
      }
    } else if (t.socket && t.socket->closing)
      Lost(t, t.socket->error.starts_with("HostKeyChanged") ? "identity_changed"
                                                            : "unavailable");
    if (!t.Active() && t.socket) {
      auto socket = std::exchange(t.socket, {});
      if (c.network && !socket->closing) c.network->Close(socket);
    }
  }
  return connect;
}
}  // namespace crossdesk::power
