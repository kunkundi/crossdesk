#include "wake_manager.h"

#include <algorithm>
#include <ctime>

#include "private_file.h"
#include "rd_log.h"

namespace crossdesk::wol {
namespace {
using namespace std::chrono_literals;
using Json = nlohmann::json;
bool Device(const std::string& s) {
  return s.size() == 9 && s.find_first_not_of("0123456789") == s.npos;
}
std::string Key(const std::string& server, const std::string& id) {
  return id.starts_with("lan-") ? "lan" : server;
}
Json Encode(const Endpoint& ep) {
  return {{"mac", ep.mac}, {"ip", ep.ipv4}};
}
std::optional<Endpoint> Decode(const Json& obj) {
  if (!obj.is_object() || !obj.contains("mac") || !obj.at("mac").is_string() || !obj.contains("ip") ||
      !obj.at("ip").is_string())
    return {};
  return Parse(obj.at("mac"), obj.at("ip"));
}
std::string Transcript(const std::string& controller, const std::string& proxy,
                       const std::string& target, const std::string& request, int64_t expires) {
  return Json::array({"crossdesk.wake.v1", controller, proxy, target, request, expires}).dump();
}
bool Permitted(const Profile& p, const TrustedDevices* trusted) {
  return trusted && Device(p.controller) && !p.public_key.empty() && trusted->Contains(p.public_key);
}
bool Ready(std::future<bool>& job) {
  return job.valid() && job.wait_for(0ms) == std::future_status::ready;
}
bool Result(std::future<bool>& job) {
  try {
    return job.get();
  } catch (const std::exception&) {
    return false;
  }
}
}  // namespace

void WakeManager::Load(const std::filesystem::path& directory) {
  try {
    private_file::EnsureDirectory(directory);
    auto file = directory / "wake.json";
    if (std::filesystem::exists(file)) {
      auto root = Json::parse(private_file::Read(file));
      if (root.at("version") != 1 || !root.at("devices").is_object()) return;
      local_mac_ = root.at("adapter").get<std::string>();
      records_ = std::move(root["devices"]);
    }
    path_ = std::move(file);
    if (!local_mac_.empty()) {
      for (const auto& adapter : Inspect().adapters)
        if (adapter.endpoint.mac == local_mac_) offer_ = adapter.endpoint;
    }
  } catch (const std::exception&) {
    LOG_WARN("Wake settings unavailable");
  }
}

bool WakeManager::Commit(Json records, const std::string& mac) {
  if (path_.empty()) return false;
  try {
    const auto data = Json{{"version", 1}, {"devices", records}, {"adapter", mac}}.dump();
    if (data.size() > 64 * 1024) return false;  // private_file::Read limit
    private_file::Write(path_, data);
    records_ = std::move(records);
    local_mac_ = mac;
    refresh_ = Clock::now() + 1100ms;
    return true;
  } catch (const std::exception&) {
    LOG_WARN("Failed to save wake settings");
    return false;
  }
}

bool WakeManager::Select(const Endpoint& endpoint) {
  if (!Commit(records_, endpoint.mac)) return false;
  std::lock_guard lock(mutex_);
  offer_ = endpoint;
  return true;
}

void WakeManager::Offer(Json& host) {
  std::lock_guard lock(mutex_);
  host.erase("wake_on_lan");
  if (!offer_.mac.empty() && !offer_.ipv4.empty()) host["wake_on_lan"] = Encode(offer_);
}

void WakeManager::UseFrontendOffer(const Json& message) {
  const auto field = message.find("wake_on_lan");
  std::lock_guard lock(mutex_);
  offer_ = field == message.end() ? Endpoint{} : Decode(*field).value_or(Endpoint{});
}

// The GUI may start before DHCP finishes. Never silently switch adapters
// when the selected card goes down or another interface gets the route.
bool WakeManager::RefreshAdapter() {
  if (local_mac_.empty()) return false;
  try {
    if (inspection_.valid()) {
      if (inspection_.wait_for(0ms) != std::future_status::ready) return false;
      Endpoint next;
      for (const auto& nic : inspection_.get().adapters)
        if (nic.endpoint.mac == local_mac_) next = nic.endpoint;
      std::lock_guard lock(mutex_);
      if (next == offer_) return false;
      offer_ = next;
      return true;
    }
    if (Clock::now() >= inspect_at_) {
      inspect_at_ = Clock::now() + 30s;
      inspection_ = std::async(std::launch::async, Inspect);
    }
  } catch (const std::exception&) {
    LOG_WARN("Cannot refresh wake adapter");
  }
  return false;
}

Profile WakeManager::Get(const std::string& server, const std::string& id) const {
  const auto group = records_.find(Key(server, id));
  if (group == records_.end() || !group->contains(id)) return {};
  const auto& item = group->at(id);
  const auto ep = Decode(item);
  if (!item.is_object()) return {};
  const auto field = [&](const char* name) {
    const auto it = item.find(name);
    return it != item.end() && it->is_string() ? it->get<std::string>() : std::string{};
  };
  if (!ep) return {{}, field("proxy"), {}, {}};
  return {*ep, field("proxy"), field("controller"), field("key")};
}

bool WakeManager::Remove(const std::string& server, const std::string& id) {
  auto records = records_;
  if (auto it = records.find(Key(server, id)); it != records.end()) it->erase(id);
  if (id == id_) Cancel();
  return records == records_ || Commit(std::move(records), local_mac_);
}

bool WakeManager::Save(const std::string& server, const std::string& id, const Profile& p) {
  auto records = records_;
  auto& group = records[Key(server, id)];
  if ((!group.is_null() && !group.is_object()) || (!group.contains(id) && group.size() >= 1024))
    return false;
  auto& value = group[id];
  value = Encode(p.endpoint);
  value["proxy"] = p.proxy;
  value["controller"] = p.controller;
  value["key"] = p.public_key;
  return records == records_ || Commit(std::move(records), local_mac_);
}

WakeManager::State WakeManager::Configure(const std::string& server, const std::string& id,
                                          const std::string& self, Profile p,
                                          const TrustedDevices* trusted) {
  if (!p.proxy.empty() && (!Device(p.proxy) || p.proxy == id || p.proxy == self || !Device(id)))
    return State::Invalid;
  const auto endpoint = Parse(p.endpoint.mac, p.endpoint.ipv4);
  if (!endpoint && (p.proxy.empty() || !p.endpoint.mac.empty() || !p.endpoint.ipv4.empty()))
    return State::Invalid;
  if (endpoint) p.endpoint = *endpoint;
  p.public_key.clear();
  if (!p.controller.empty()) {
    if (!trusted || !Device(p.controller) || p.controller == id || p.controller == self ||
        !Device(id) || !endpoint || !p.proxy.empty())
      return State::Invalid;
    for (const auto& device : trusted->List()) {
      if (device.device_id != p.controller) continue;
      if (!p.public_key.empty()) return State::Untrusted;
      p.public_key = device.public_key;
    }
    if (p.public_key.empty()) return State::Untrusted;
    size_t routes = 0;
    if (records_.contains(server) && records_.at(server).is_object())
      for (auto& [other, value] : records_.at(server).items())
        if (other != id && !Get(server, other).controller.empty()) ++routes;
    if (routes >= 64) return State::Invalid;
  }
  return Save(server, id, p) ? State::Idle : State::Failed;
}

void WakeManager::Receive(std::string server, Json j) {
  std::lock_guard lock(mutex_);
  if (inbox_.size() < 64) inbox_.push_back({std::move(server), std::move(j)});
}

void WakeManager::Learn(const std::string& server, const std::string& id, const Json& offer) {
  if (const auto ep = Decode(offer))
    Receive(server, {{"type", "profile"}, {"id", id}, {"endpoint", Encode(*ep)}});
}

void WakeManager::Cancel() {
  state_ = State::Idle;
  request_.clear();
  id_.clear();
}

void WakeManager::Start(const std::string& server, const std::string& id, const std::string& self,
                        const std::string& host, unsigned port, const TrustedDevices* trusted,
                        const SendSignal& send) {
  if (Busy()) return;
  Cancel();
  if (Ready(local_)) Result(local_);
  if (Ready(probe_)) Result(probe_);
  if (local_.valid() || probe_.valid()) {
    state_ = State::Failed;
    return;
  }
  const auto p = Get(server, id);
  id_ = id;
  server_ = server;
  self_ = self;
  host_ = host;
  port_ = port;
  start_ = next_probe_ = Clock::now();
  state_ = State::Sending;
  try {
    if (p.proxy.empty()) {
      local_ = std::async(std::launch::async, Send, p.endpoint);
    } else {
      if (!trusted || !Device(self) || !Device(id)) {
        state_ = State::Unavailable;
        return;
      }
      request_ = TrustedDevices::Nonce();
      const int64_t expires = std::time(nullptr) + 30;
      const auto signature = trusted->Sign(Transcript(self, p.proxy, id, request_, expires));
      if (!send({{"type", "wake_device"},
                 {"proxy", p.proxy},
                 {"target", id},
                 {"request_id", request_},
                 {"expires_at", expires},
                 {"signature", signature}}))
        state_ = State::Unavailable;
    }
  } catch (const std::exception&) {
    state_ = State::Failed;
  }
}

void WakeManager::Dispatch(const Json& j, const std::string& server, const std::string& self,
                           const TrustedDevices* trusted, const SendSignal& send) {
  const auto target = j.at("target").get<std::string>();
  const auto controller = j.at("controller").get<std::string>();
  const auto request = j.at("request_id").get<std::string>();
  const auto expires = j.at("expires_at").get<int64_t>();
  const auto wall = std::time(nullptr);
  if (!Device(target) || !Device(self) || j.at("proxy") != self || request.size() != 64 ||
      expires < wall || expires > wall + 60 || seen_.contains(request))
    return;
  const auto p = Get(server, target);
  if (p.controller != controller || !Permitted(p, trusted) ||
      !TrustedDevices::VerifySignature(
          p.public_key, Transcript(controller, self, target, request, expires), j.at("signature")))
    return;
  const auto now = Clock::now();
  Json result{{"type", "wake_device_result"},
              {"controller", controller},
              {"request_id", request},
              {"status", "failed"}};
  if (relay_.valid() || now < cooldown_[target] || seen_.size() >= 128) {
    send(result);
    return;
  }
  seen_[request] = now + 65s;
  cooldown_[target] = now + 10s;
  relay_server_ = server;
  relay_device_ = self;
  receipt_ = std::move(result);
  LOG_INFO("Authorized wake relay for device [{}] by [{}]", target, controller);
  relay_ = std::async(std::launch::async, Send, p.endpoint);
}

void WakeManager::Tick(const std::string& server, const std::string& self, bool connected,
                       const TrustedDevices* trusted, const SendSignal& send,
                       const std::function<bool(const std::string&)>& online) {
  const auto now = Clock::now();
  std::deque<Incoming> messages;
  {
    std::lock_guard lock(mutex_);
    messages.swap(inbox_);
  }
  if (Ready(relay_)) {
    if (Result(relay_)) receipt_["status"] = "packet_sent";
    if (connected && relay_server_ == server && relay_device_ == self) send(receipt_);
  }
  if (!messages.empty()) {
    std::erase_if(seen_, [&](const auto& e) { return now >= e.second; });
    std::erase_if(cooldown_, [&](const auto& e) { return now >= e.second; });
  }
  for (const auto& [origin, j] : messages) {
    if (origin != server) continue;
    try {
      if (j.at("type") == "profile") {
        const auto id = j.at("id").get<std::string>();
        // Never retarget a saved proxy grant from remote metadata.
        auto profile = Get(server, id);
        const auto endpoint = Decode(j.at("endpoint"));
        if (endpoint && profile.endpoint.mac.empty()) {
          profile.endpoint = *endpoint;
          Save(server, id, profile);
        }
      } else if (connected && j.at("type") == "wake_device_dispatch") {
        Dispatch(j, server, self, trusted, send);
      } else if (state_ == State::Sending && !request_.empty() &&
                 j.at("type") == "wake_device_result" && j.at("request_id") == request_) {
        state_ = j.at("status") == "packet_sent"   ? State::Waiting
                 : j.at("status") == "unavailable" ? State::Unavailable
                                                   : State::Failed;
      }
    } catch (const std::exception&) {
      LOG_WARN("Invalid wake message");
    }
  }
  if (!connected || !Device(self)) {
    refresh_ = {};
    advertised_ = false;
  } else if (now >= refresh_ || server != leased_server_ || self != leased_device_) {
    Json routes = Json::array();
    if (records_.contains(server) && records_.at(server).is_object())
      for (const auto& [id, value] : records_.at(server).items()) {
        const auto p = Get(server, id);
        if (Device(id) && Permitted(p, trusted))
          routes.push_back(
              {{"target", id}, {"controller", p.controller}, {"public_key", p.public_key}});
      }
    const bool publish = advertised_ || !routes.empty();
    leased_server_ = server;
    leased_device_ = self;
    if (publish && !send({{"type", "wake_routes"}, {"routes", routes}})) {
      refresh_ = now + 3s;
    } else {
      advertised_ = !routes.empty();
      refresh_ = now + 30s;
    }
  }
  if (!Busy()) return;
  if (host_.empty() && (server_ != server || self_ != self)) {
    state_ = State::Failed;
    return;
  }
  if (now - start_ >= 120s) {
    state_ = State::Timeout;
    return;
  }
  if (state_ == State::Sending) {
    if (Ready(local_))
      state_ = Result(local_) ? State::Waiting : State::Failed;
    else if (now - start_ >= 15s)
      state_ = State::Unavailable;
  }
  if (state_ != State::Waiting) return;
  if (host_.empty()) {
    if (online(id_)) state_ = State::Ready;
  } else if (Ready(probe_)) {
    if (Result(probe_)) state_ = State::Ready;
  } else if (!probe_.valid() && now >= next_probe_) {
    next_probe_ = now + 3s;
    try {
      probe_ = std::async(std::launch::async, Reachable, host_, port_);
    } catch (const std::exception&) {
      state_ = State::Failed;
    }
  }
}
}  // namespace crossdesk::wol
