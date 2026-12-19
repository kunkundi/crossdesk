// Port mapping runtime integration: controller listeners, host dialer and
// per-device rule persistence. See features/port_forward for the tunnel.

#include "runtime/gui_runtime.h"

#include <algorithm>
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <utility>
#include <vector>

#include "features/port_forward/port_forward_engine.h"
#include "features/port_forward/port_forward_protocol.h"
#include "features/port_forward/port_forward_rule.h"
#include "features/port_forward/port_forward_store.h"
#include "rd_log.h"

namespace crossdesk {

void GuiRuntime::EnsurePortForwardStoreLoaded() {
  std::call_once(port_forward_store_once_, [this] {
    const auto path = path_manager_->GetConfigPath() / "port_forward.json";
    if (!port_forward_store_.Load(path))
      LOG_WARN("Port mapping rules could not be loaded; starting empty");
  });
}

std::string GuiRuntime::PortForwardDeviceKey(const std::string& remote_id) {
  std::shared_lock lock(remote_sessions_mutex_);
  const auto found = remote_sessions_.find(remote_id);
  if (found != remote_sessions_.end() && found->second &&
      !found->second->device_preference_key_.empty())
    return found->second->device_preference_key_;
  return remote_id;
}

std::vector<PortForwardRule> GuiRuntime::PortForwardRules(
    const std::string& remote_id) {
  EnsurePortForwardStoreLoaded();
  return port_forward_store_.Rules(PortForwardDeviceKey(remote_id));
}

GuiRuntime::PortForwardRuleUpdate GuiRuntime::SavePortForwardRule(
    const std::string& remote_id, const PortForwardRule& draft) {
  PortForwardRuleUpdate update;
  EnsurePortForwardStoreLoaded();
  const auto device = PortForwardDeviceKey(remote_id);
  auto rules = port_forward_store_.Rules(device);
  PortForwardRule rule = draft;
  rule.name = TrimPortForwardText(rule.name);
  rule.remote_host = NormalizePortForwardRemoteHost(rule.remote_host);

  auto existing = rules.end();
  if (rule.id.empty()) {
    if (rules.size() >= kMaxPortForwardRulesPerDevice) {
      update.error = "too_many_rules";
      return update;
    }
    rule.id = NewPortForwardRuleId();
  } else {
    existing = std::find_if(rules.begin(), rules.end(),
                            [&rule](const PortForwardRule& saved) {
                              return saved.id == rule.id;
                            });
    if (existing == rules.end()) {
      update.error = "not_found";
      return update;
    }
  }
  const auto invalid = ValidatePortForwardRule(rule);
  if (!invalid.empty()) {
    update.error = invalid;
    return update;
  }
  if (!IsPortForwardLoopbackHost(rule.remote_host)) {
    update.error = "remote_host_not_loopback";
    return update;
  }
  for (const auto& other : rules) {
    if (other.id != rule.id && other.local_port == rule.local_port) {
      update.error = "local_port_conflict";
      return update;
    }
  }
  if (existing != rules.end())
    *existing = rule;
  else
    rules.push_back(rule);
  if (!port_forward_store_.SaveRules(device, rules)) {
    update.error = "save_failed";
    return update;
  }
  update.ok = true;
  update.rule_id = rule.id;
  update.rules = rules;

  std::shared_ptr<PortForwardEngine> engine;
  {
    std::lock_guard lock(port_forward_mutex_);
    const auto found = port_forward_clients_.find(remote_id);
    if (found != port_forward_clients_.end()) engine = found->second;
  }
  if (engine) engine->SetRules(rules);
  return update;
}

bool GuiRuntime::RemovePortForwardRule(const std::string& remote_id,
                                       const std::string& rule_id) {
  EnsurePortForwardStoreLoaded();
  const auto device = PortForwardDeviceKey(remote_id);
  auto rules = port_forward_store_.Rules(device);
  const auto removed = std::remove_if(
      rules.begin(), rules.end(),
      [&rule_id](const PortForwardRule& rule) { return rule.id == rule_id; });
  if (removed == rules.end()) return false;
  rules.erase(removed, rules.end());
  if (!port_forward_store_.SaveRules(device, rules)) return false;
  std::shared_ptr<PortForwardEngine> engine;
  {
    std::lock_guard lock(port_forward_mutex_);
    const auto found = port_forward_clients_.find(remote_id);
    if (found != port_forward_clients_.end()) engine = found->second;
  }
  if (engine) engine->SetRules(rules);
  return true;
}

bool GuiRuntime::SetPortForwardRuleEnabled(const std::string& remote_id,
                                           const std::string& rule_id,
                                           bool enabled) {
  EnsurePortForwardStoreLoaded();
  const auto device = PortForwardDeviceKey(remote_id);
  auto rules = port_forward_store_.Rules(device);
  const auto found = std::find_if(
      rules.begin(), rules.end(),
      [&rule_id](const PortForwardRule& rule) { return rule.id == rule_id; });
  if (found == rules.end()) return false;
  if (found->enabled != enabled) {
    found->enabled = enabled;
    if (!port_forward_store_.SaveRules(device, rules)) return false;
  }
  std::shared_ptr<PortForwardEngine> engine;
  {
    std::lock_guard lock(port_forward_mutex_);
    const auto client = port_forward_clients_.find(remote_id);
    if (client != port_forward_clients_.end()) engine = client->second;
  }
  if (engine) engine->SetRules(rules);
  return true;
}

bool GuiRuntime::PortForwardSessionConnected(const std::string& remote_id) {
  const auto session = FindRemoteSession(remote_id);
  return session && !session->closing_ &&
         session->connection_status_.load() ==
             MiniRtcConnectionStatus::MiniRtcConnectionConnected;
}

bool GuiRuntime::PortForwardRemoteSupported(const std::string& remote_id) {
  const auto session = FindRemoteSession(remote_id);
  return session && !session->closing_ &&
         session->remote_port_forward_supported_.load();
}

bool GuiRuntime::PortForwardSessionReady(const std::string& remote_id) {
  const auto session = FindRemoteSession(remote_id);
  return session && !session->closing_ &&
         session->connection_status_.load() ==
             MiniRtcConnectionStatus::MiniRtcConnectionConnected &&
         session->remote_port_forward_supported_.load();
}

std::vector<PortForwardRuleStatus> GuiRuntime::PortForwardStatuses(
    const std::string& remote_id) {
  std::shared_ptr<PortForwardEngine> engine;
  {
    std::lock_guard lock(port_forward_mutex_);
    const auto found = port_forward_clients_.find(remote_id);
    if (found != port_forward_clients_.end()) engine = found->second;
  }
  if (engine) return engine->Statuses();
  EnsurePortForwardStoreLoaded();
  std::vector<PortForwardRuleStatus> statuses;
  for (const auto& rule :
       port_forward_store_.Rules(PortForwardDeviceKey(remote_id))) {
    PortForwardRuleStatus status;
    status.rule_id = rule.id;
    status.state = rule.enabled ? PortForwardRuleStatus::State::Starting
                                : PortForwardRuleStatus::State::Disabled;
    statuses.push_back(std::move(status));
  }
  return statuses;
}

void GuiRuntime::RefreshPortForwardClient(const std::string& remote_id,
                                          PeerEventHandler* handler) {
  auto session = FindRemoteSession(remote_id);
  if (!session || session->closing_ || !session->peer_events_) {
    if (!handler) StopPortForwardClient(remote_id);
    return;
  }
  // A late callback from a replaced handler must not tear down the current
  // session's listeners.
  if (handler && session->peer_events_.get() != handler) return;
  if (session->connection_status_.load() !=
          MiniRtcConnectionStatus::MiniRtcConnectionConnected ||
      !session->remote_port_forward_supported_.load()) {
    StopPortForwardClient(remote_id);
    return;
  }
  EnsurePortForwardStoreLoaded();
  const auto device = session->device_preference_key_.empty()
                          ? remote_id
                          : session->device_preference_key_;
  const auto rules = port_forward_store_.Rules(device);
  const std::shared_ptr<PeerEventHandler> live_events = session->peer_events_;
  auto still_ready = [&]() {
    return live_events && !session->closing_.load() &&
           session->connection_status_.load() ==
               MiniRtcConnectionStatus::MiniRtcConnectionConnected &&
           session->remote_port_forward_supported_.load() &&
           session->peer_events_.get() == live_events.get();
  };

  std::shared_ptr<PortForwardEngine> engine;
  {
    std::lock_guard lock(port_forward_mutex_);
    const auto found = port_forward_clients_.find(remote_id);
    if (found != port_forward_clients_.end()) engine = found->second;
  }
  if (!engine) {
    const std::string key = remote_id;
    const std::string wire_id = live_events->WireId(remote_id);
    std::weak_ptr<PeerEventHandler> weak_handler = live_events;
    PortForwardEngine::SendFn send =
        [this, key, wire_id,
         weak_handler](const std::uint8_t* data, std::size_t size) -> bool {
          if (auto locked = weak_handler.lock())
            return SendPortForwardClientFrame(
                       key, wire_id, locked.get(),
                       reinterpret_cast<const char*>(data), size) == 0;
          return false;
        };
    auto created = std::make_shared<PortForwardEngine>(
        PortForwardEngine::Role::Controller, std::move(send));
    std::shared_ptr<PortForwardEngine> discard;
    bool valid = false;
    {
      std::lock_guard lock(port_forward_mutex_);
      auto& slot = port_forward_clients_[remote_id];
      if (!slot)
        slot = created;
      else
        discard = created;
      engine = slot;
      // Close the window between the readiness check above and insertion: a
      // concurrent disconnect may have cleared the map before this engine was
      // published. Re-check atomically with the insertion.
      valid = still_ready();
      if (!valid) {
        const auto found = port_forward_clients_.find(remote_id);
        if (found != port_forward_clients_.end() && found->second == slot)
          port_forward_clients_.erase(found);
      }
    }
    // Destroy an unused raced instance outside the lock.
    discard.reset();
    if (!valid) {
      if (engine) engine->Shutdown();
      return;
    }
  } else {
    bool valid = false;
    {
      std::lock_guard lock(port_forward_mutex_);
      const auto found = port_forward_clients_.find(remote_id);
      valid = found != port_forward_clients_.end() &&
              found->second == engine && still_ready();
      if (!valid && found != port_forward_clients_.end() &&
          found->second == engine)
        port_forward_clients_.erase(found);
    }
    if (!valid) {
      // Another thread may have already shut this engine down when removing
      // it; Shutdown is idempotent.
      engine->Shutdown();
      return;
    }
  }
  if (engine) engine->SetRules(rules);
}

void GuiRuntime::StopPortForwardClient(const std::string& remote_id) {
  std::shared_ptr<PortForwardEngine> engine;
  {
    std::lock_guard lock(port_forward_mutex_);
    const auto found = port_forward_clients_.find(remote_id);
    if (found != port_forward_clients_.end()) {
      engine = std::move(found->second);
      port_forward_clients_.erase(found);
    }
  }
  if (engine) engine->Shutdown();
}

void GuiRuntime::StopAllPortForwardClients() {
  std::map<std::string, std::shared_ptr<PortForwardEngine>> engines;
  {
    std::lock_guard lock(port_forward_mutex_);
    engines.swap(port_forward_clients_);
  }
  for (auto& [id, engine] : engines)
    if (engine) engine->Shutdown();
}

void GuiRuntime::StopPortForwardHost(const std::string& remote_id) {
  std::shared_ptr<PortForwardEngine> engine;
  {
    std::lock_guard lock(port_forward_mutex_);
    const auto found = port_forward_hosts_.find(remote_id);
    if (found != port_forward_hosts_.end()) {
      engine = std::move(found->second);
      port_forward_hosts_.erase(found);
    }
  }
  if (engine) engine->Shutdown();
}

void GuiRuntime::StopAllPortForwardHosts() {
  std::map<std::string, std::shared_ptr<PortForwardEngine>> engines;
  {
    std::lock_guard lock(port_forward_mutex_);
    engines.swap(port_forward_hosts_);
  }
  for (auto& [id, engine] : engines)
    if (engine) engine->Shutdown();
}

int GuiRuntime::SendPortForwardClientFrame(const std::string& remote_id,
                                           const std::string& wire_id,
                                           PeerEventHandler* handler,
                                           const char* data,
                                           std::size_t size) {
  if (!handler || !data || size == 0) return -1;
  std::shared_lock lock(remote_sessions_mutex_);
  const auto found = remote_sessions_.find(remote_id);
  if (found == remote_sessions_.end() || !found->second) return -1;
  const auto& session = found->second;
  if (session->closing_ || session->peer_events_.get() != handler ||
      session->connection_status_.load() !=
          MiniRtcConnectionStatus::MiniRtcConnectionConnected)
    return -1;
  if (session->lan_session_ && session->lan_session_->closing) return -1;
  MiniRtcPeerPtr* peer = handler->BoundPeer(session->peer_);
  if (!peer) return -1;
  return PeerSendReliableDataFrameToPeer(
      peer, data, size, kPortForwardStream, wire_id.data(), wire_id.size());
}

int GuiRuntime::SendPortForwardHostFrame(const std::string& remote_id,
                                         const char* data,
                                         std::size_t size) {
  return SendControllerData(remote_id, data, size, kPortForwardStream);
}

bool GuiRuntime::HandlePortForwardFrame(const std::string& remote_id,
                                        PeerEventHandler* handler,
                                        const char* data,
                                        std::size_t size) {
  if (!handler || !data || size == 0 ||
      size > port_forward::kMaxFrameSize)
    return true;
  auto payload = reinterpret_cast<const std::uint8_t*>(data);

  auto session = FindRemoteSession(remote_id);
  if (session && session->peer_events_.get() == handler) {
    if (session->closing_ ||
        session->connection_status_.load() !=
            MiniRtcConnectionStatus::MiniRtcConnectionConnected)
      return true;
    std::shared_ptr<PortForwardEngine> engine;
    {
      std::lock_guard lock(port_forward_mutex_);
      const auto found = port_forward_clients_.find(remote_id);
      if (found != port_forward_clients_.end()) engine = found->second;
    }
    if (engine) engine->Receive(payload, size);
    return true;
  }

  // Incoming controller on an ID host or an IP-direct listener. Only fully
  // authenticated controllers may ask the host to open TCP connections, and
  // never from a SYSTEM-only unattended service without a user session.
  if (!UserSessionFeaturesAvailable() || !IsAuthorizedController(remote_id))
    return true;
  std::shared_ptr<PortForwardEngine> engine;
  {
    std::lock_guard lock(port_forward_mutex_);
    auto& slot = port_forward_hosts_[remote_id];
    if (!slot) {
      const std::string key = remote_id;
      PortForwardEngine::SendFn send =
          [this, key](const std::uint8_t* bytes,
                      std::size_t bytes_size) -> bool {
            return SendPortForwardHostFrame(
                       key, reinterpret_cast<const char*>(bytes), bytes_size) ==
                   0;
          };
      slot = std::make_shared<PortForwardEngine>(
          PortForwardEngine::Role::Host, std::move(send));
    }
    engine = slot;
  }
  // Disconnect revokes authorization before stopping the host engine. If this
  // frame created an engine after that stop already ran, remove it again.
  if (!UserSessionFeaturesAvailable() || !IsAuthorizedController(remote_id)) {
    std::shared_ptr<PortForwardEngine> removed;
    {
      std::lock_guard lock(port_forward_mutex_);
      const auto found = port_forward_hosts_.find(remote_id);
      if (found != port_forward_hosts_.end() && found->second == engine) {
        removed = std::move(found->second);
        port_forward_hosts_.erase(found);
      }
    }
    // Shut down an engine retired from the map (or an orphan that another
    // frame already replaced) outside the mutex.
    (removed ? removed : engine)->Shutdown();
    return true;
  }
  if (engine) engine->Receive(payload, size);
  return true;
}

}  // namespace crossdesk
