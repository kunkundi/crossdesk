#include "application/gui_application.h"

#include <algorithm>
#include <cstring>
#include <sstream>

#include "common/filesystem_utf8.h"
#include "common/private_file.h"
#include "rd_log.h"
#if defined(__linux__) && !defined(__OHOS__)
#include "platform/linux/headless/headless_console.h"
#endif

namespace crossdesk {

// The candidate has its own login exchange and callback lifetime. It cannot
// accept sessions, publish presence, or access the active peer's credentials.
struct GuiApplication::ServerTrial {
  MiniRtcPeerPtr* peer = nullptr;
  DeviceLogin login;
  TrustedDevices* trust = nullptr;
  std::string credential;
  std::mutex mutex;
  std::string authenticated;
  SwitchState result = SwitchState::Connecting;
  bool started = false;

  ~ServerTrial() {
    if (peer) MiniRtcDestroyPeer(&peer);
  }

  bool Start(GuiApplication& app, const SignalServer& target) {
    trust = app.trusted_devices_.get();
    MiniRtcParams params{};
    const auto host = target.Public() ? app.config_center_->GetDefaultServerHost() : target.host;
    if (!trust || host.size() >= sizeof(params.signal_server_ip)) return false;
    std::memcpy(params.signal_server_ip, host.c_str(), host.size() + 1);
    params.signal_server_port =
        target.Public() ? app.config_center_->GetDefaultSignalServerPort() : target.port;
    params.user_id = credential.data();
    params.user_data = this;
    params.on_signal_exchange = [](MiniRtcSignalExchangeStage stage, const char* message, size_t size,
                                   char* response, size_t capacity, void* context) {
      auto& trial = *static_cast<ServerTrial*>(context);
      if (stage == MiniRtcSignalExchangeStagePrepareLogin) {
        if (trial.started) return -1;
        trial.started = true;
      } else if (!trial.login.Pending())
        return 0;
      try {
        const auto data = nlohmann::json::parse(message, message + size, nullptr, false);
        if (data.is_object()) return trial.login.Exchange(stage, data, trial.trust, response, capacity);
      } catch (...) {
      }
      return -1;
    };
    params.on_net_status_report = [](const char* value, size_t size, MiniRtcTraversalMode,
                                     const MiniRtcNetTrafficStats*, const char*, size_t, void* context) {
      auto& trial = *static_cast<ServerTrial*>(context);
      std::lock_guard lock(trial.mutex);
      if (trial.result != SwitchState::Connecting || !value) return;
      std::string identity(value, size);
      if (size == 9 && identity == trial.credential.substr(0, 9)) identity = trial.credential;
      if (ServerIdentities::Valid(identity)) trial.authenticated = identity;
    };
    params.on_signal_status = [](MiniRtcSignalStatus status, const char*, size_t, void* context) {
      auto& trial = *static_cast<ServerTrial*>(context);
      std::lock_guard lock(trial.mutex);
      if (trial.result != SwitchState::Connecting) return;
      if (status == MiniRtcSignalConnected)
        trial.result = trial.authenticated.empty() ? SwitchState::Failed : SwitchState::Idle;
      else if (status == MiniRtcSignalTlsCertError)
        trial.result = SwitchState::Tls;
      else if (status == MiniRtcSignalFailed || status == MiniRtcSignalClosed ||
               status == MiniRtcSignalServerClosed || status == MiniRtcSignalReconnecting)
        trial.result = trial.login.IdentityRejected() ? SwitchState::Rejected : SwitchState::Failed;
    };
    peer = app.config_center_->CreateIdPeer(&params, app.dll_log_path_.c_str(),
                                            app.config_center_->GetPreferredVideoCodec(), !target.Public());
    return peer &&
           MiniRtcInitRegistration(peer, [](const MiniRtcSessionSignal*, void*) { return -1; }) == 0;
  }
};

bool GuiApplication::ServerBusy() {
  return !IdConnectionsAllowed() || SessionWorkPending();
}

bool GuiApplication::SessionWorkPending() {
  if (HasActiveSession() || !pending_reconnects_.empty() || IdPeerCleanupFailed())
    return true;
  {
    std::shared_lock lock(remote_sessions_mutex_);
    if (!remote_sessions_.empty()) return true;
  }
  {
    std::lock_guard lock(pending_presence_probe_mutex_);
    if (pending_presence_probe_ || pending_presence_result_ready_) return true;
  }
  std::lock_guard lock(password_change_mutex_);
  return password_change_pending_ || credential_recovery_in_progress_;
}

void GuiApplication::SwitchServer(SignalServer target, SwitchAction action, std::string expected_id,
                                  uint64_t request) {
  if (server_switching_) return;
  auto& change = server_switch_;
  const bool rejected = change.state == SwitchState::Rejected && change.target.Key() == target.Key() &&
                        change.expected_id == expected_id &&
                        change.from == config_center_->ActiveServer().Key();
  change = {};
  change.from = config_center_->ActiveServer().Key();
  change.target = std::move(target);
  change.action = action;
  change.request = request ? request : ++next_switch_request_;
  change.expected_id = std::move(expected_id);
  const auto key = change.target.Key();
  if ((!change.target.Public() && !SignalServer::Parse(change.target.host, change.target.port)) ||
      ServerBusy())
    return FinishServerSwitch(SwitchState::Busy);
  change.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(25);
#ifdef _WIN32
  if (managed_host_frontend_) {
    change.state = SwitchState::Connecting;
    change.deadline += std::chrono::seconds(10);
    server_switching_ = true;
    return;  // Only the registration owner may decide whether a binding exists.
  }
#endif
  if (settings_.HasPendingPasswordChange()) return FinishServerSwitch(SwitchState::Recovery);
  if (!settings_.CheckServerStorage()) return FinishServerSwitch(SwitchState::Storage);
  auto login = settings_.ServerIdentity(key);
  const auto legacy = settings_.UnassignedIdentity();
  const bool unbound = !key.empty() && login.empty() && !legacy.empty();
  if (action == SwitchAction::Select && unbound) {
    change.expected_id = legacy.substr(0, 9);
    return FinishServerSwitch(SwitchState::Confirm);
  }
  if (action != SwitchAction::Select) {
    const auto previous = (unbound ? legacy : login).substr(0, 9);
    if (key.empty() || previous.empty() || previous != change.expected_id ||
        (!unbound && (action == SwitchAction::Reuse || !rejected)))
      return FinishServerSwitch(SwitchState::Failed);
    login = action == SwitchAction::Reuse ? legacy : std::string{};
  } else if (!change.expected_id.empty() && change.expected_id != login.substr(0, 9)) {
    return FinishServerSwitch(SwitchState::Failed);
  } else if (key == change.from) {
    return FinishServerSwitch(SwitchState::Idle);
  }
  change.expected_id = login.substr(0, 9);
  change.state = SwitchState::Connecting;
  change.trial = std::make_shared<ServerTrial>();
  change.trial->credential = std::move(login);
  server_switching_ = true;
  CloseConnectionPeer();
  HideDeviceIdentity();
}

void GuiApplication::FinishServerSwitch(SwitchState state) {
  auto& change = server_switch_;
  if (auto trial = std::move(change.trial); trial && trial->peer) {
    connection_peer_cleanup_ = QueueIdClose([trial] { MiniRtcDestroyPeer(&trial->peer); }, {});
  }
  change.state = state;
  server_switching_ = false;
#if defined(__linux__) && !defined(__OHOS__)
  if (HeadlessConsole::Instance().active()) HeadlessConsole::Instance().Notify(ServerCommand("status"));
#endif
#if CROSSDESK_HAS_DEVICE_CLI
  if (device_operation_ == device_cli::Operation::Server) {
    FinishDeviceServerSwitch();
#ifdef _WIN32
    if (unattended_host_) PublishLocalHostStatus();
#endif
    return;
  }
#endif
#ifdef _WIN32
  if (unattended_host_ && change.request) {
    local_host_profile_dirty_ = true;
    PublishLocalHostStatus();
    SendLocalHostCommand({{"op", "switch_result"},
                          {"request", change.request},
                          {"key", config_center_->ActiveServer().Key()},
                          {"state", static_cast<int>(state)},
                          {"expected", change.expected_id}});
  }
#endif
}

void GuiApplication::CancelServerSwitch() {
#ifdef _WIN32
  if (managed_host_frontend_ && server_switching_ && server_switch_.sent) {
    SendLocalHostCommand({{"op", "cancel_switch"}, {"request", server_switch_.request}});
    return;
  }
#endif
  FinishServerSwitch(SwitchState::Idle);
}

void GuiApplication::TickServerSwitch() {
  const auto current = config_center_->ActiveServer();
  auto& change = server_switch_;
  if (!server_switching_) {
    if (legacy_check_done_ || !IdConnectionsAllowed() || current.Public()) return;
    auto legacy = settings_.UnassignedIdentity().substr(0, 9);
    bool missing = settings_.ActiveIdentity().empty();
#ifdef _WIN32
    if (managed_host_frontend_) {
      const auto& status = local_host_status_.values;
      if (!status.contains("server_key") || current.Key() != status.value("server_key", "")) return;
      legacy = status.value("legacy_id", "");
      missing = status.value("identity", "").empty();
    }
#endif
    legacy_check_done_ = true;
    if (!missing) return;
    if (settings_.HasPendingPasswordChange()) {
      change.target = current;
      change.state = SwitchState::Recovery;
      return;
    }
    if (legacy.empty()) return;
    if (!managed_host_frontend_) {
      // A local administrator can pre-authorize an unattended upgrade. The
      // private file contains only the exact previous ID and canonical key.
      try {
        const auto path = PathFromUtf8(cache_path_) / "server-approval";
        if (std::filesystem::exists(path)) {
          auto approval = private_file::Read(path);
          while (!approval.empty() && (approval.back() == '\n' || approval.back() == '\r'))
            approval.pop_back();
          if (approval == legacy + " " + current.Key() && std::filesystem::remove(path))
            return SwitchServer(current, SwitchAction::Reuse, legacy);
        }
      } catch (...) {
        LOG_WARN("Cannot read private server approval");
      }
    }
    change.target = current;
    change.expected_id = legacy;
    change.state = SwitchState::Confirm;
#if defined(__linux__) && !defined(__OHOS__)
    HeadlessConsole::Instance().Notify(ServerCommand("status"));
#endif
    return;
  }
  const bool timeout = std::chrono::steady_clock::now() >= change.deadline;
#ifdef _WIN32
  if (managed_host_frontend_) {
    // First-time autostart queues the settings before the host channel exists.
    // Wait for the host to acknowledge them within the original switch deadline.
    if (!timeout && !change.sent && !pending_local_config_.is_null()) return;
    if (timeout || !local_host_ || !local_host_->Connected()) {
      if (change.sent) SendLocalHostCommand({{"op", "cancel_switch"}, {"request", change.request}});
      return FinishServerSwitch(SwitchState::Failed);
    }
    if (!change.sent) {
      if (current.Key() != change.from || ServerBusy()) return FinishServerSwitch(SwitchState::Busy);
      change.sent = SendLocalHostCommand({{"op", "switch_server"},
                                          {"request", change.request},
                                          {"from", change.from},
                                          {"host", change.target.host},
                                          {"port", change.target.port},
                                          {"action", static_cast<int>(change.action)},
                                          {"expected", change.expected_id}});
      if (!change.sent) return FinishServerSwitch(SwitchState::Failed);
    }
    return;
  }
#endif
  if (timeout || current.Key() != change.from) return FinishServerSwitch(SwitchState::Failed);
  if (connection_peer_cleanup_.valid()) return;
  if (ServerBusy() || settings_.HasPendingPasswordChange()) return FinishServerSwitch(SwitchState::Busy);
  const auto& trial = change.trial;
  if (!trial->peer && !trial->Start(*this, change.target)) return FinishServerSwitch(SwitchState::Failed);
  SwitchState result;
  std::string identity;
  {
    std::lock_guard lock(trial->mutex);
    result = trial->result;
    identity = trial->authenticated;
  }
  if (result == SwitchState::Connecting) return;
  if (result != SwitchState::Idle) return FinishServerSwitch(result);

  // Commit only the authenticated credential. Leave the previous destination
  // intact on failure, including when a shared host cannot publish its snapshot.
  const bool saved = settings_.StoreAuthenticated(change.target.Key(), identity,
                                                  change.action == SwitchAction::Reuse, false);
  if (!saved ||
      !config_center_->SelectServer(change.target, [this] { return PublishSharedIdentity(true); })) {
    HideDeviceIdentity();
    return FinishServerSwitch(SwitchState::Storage);
  }
  FinishServerSwitch(SwitchState::Idle);
#if CROSSDESK_HAS_DEVICE_CLI
  if (device_cli_only_) return;
#endif
  ApplySettingsFromConfig(true);
}

#if defined(__linux__) && !defined(__OHOS__)
std::string GuiApplication::ServerCommand(const std::string& command) {
  constexpr auto help =
      "server list | server status | server use public|host:port[/path] | "
      "server reuse|new host:port[/path] old-id | server cancel";
  const auto active = config_center_->ActiveServer().Key();
  if (command == "list") {
    std::string list = active.empty() ? "* public" : "  public";
    for (const auto& item : config_center_->SavedServers())
      list += (item.Key() == active ? "\n* " : "\n  ") + item.Key() + " " + item.name;
    return list;
  }
  if (command == "cancel") {
    CancelServerSwitch();
    return {};
  }
  const auto& change = server_switch_;
  if (command == "status") {
    if (!server_switching_ && CanRegisterDevice())
      return "rejected " + std::string(client_id_) + " @ " + active + "\n" + help;
    const auto key = change.target.Public() ? "public" : change.target.Key();
    switch (change.state) {
      case SwitchState::Idle:
        return "server " + (active.empty() ? "public" : active);
      case SwitchState::Connecting:
        return "connecting " + key;
      case SwitchState::Confirm:
        return "confirm previous ID " + change.expected_id + " @ " + key + "\n" + help;
      case SwitchState::Rejected:
        return "rejected " + change.expected_id + " @ " + key + "\n" + help;
      case SwitchState::Tls:
        return "TLS error " + key;
      case SwitchState::Storage:
        return "cannot save " + key;
      case SwitchState::Recovery:
        return "finish the pending password change on the original server";
      case SwitchState::Busy:
        return "server switch unavailable while busy or in IP-only mode";
      case SwitchState::Failed:
        return "failed " + key;
    }
  }
  if (server_switching_) return ServerCommand("status");
  std::istringstream in(command);
  std::string verb, address, id, extra;
  if (!(in >> verb >> address)) return help;
  const bool select = verb == "use";
  if ((!select && ((verb != "reuse" && verb != "new") || !(in >> id))) || in >> extra) return help;
  const auto server = address == "public" && select ? std::optional<SignalServer>(SignalServer{})
                                                    : SignalServer::Parse(address, 0);
  if (!server) return help;
  // A rejection at startup belongs to the live registration, without a
  // candidate switch. Use the existing one-shot recovery on that peer.
  if (server->Key() == active && CanRegisterDevice()) {
    if (!select && id != client_id_) return help;
    if (ServerBusy() || ForceSignalReconnect(verb == "new") != 0) return "reconnect unavailable";
    return "connecting " + active;
  }
  if (!select && (change.target.Key() != server->Key() || change.expected_id != id ||
                  (change.state != SwitchState::Confirm && change.state != SwitchState::Rejected)))
    return help;
  if (select && !server->Public()) {
    auto list = config_center_->SavedServers();
    if (std::none_of(list.begin(), list.end(),
                     [&](const auto& row) { return row.Key() == server->Key(); })) {
      list.push_back(*server);
      if (!config_center_->SaveServers(list)) return "cannot save server list";
    }
  }
  auto action = SwitchAction::Select;
  if (verb == "new") action = SwitchAction::Register;
  if (verb == "reuse" && (change.state == SwitchState::Confirm || change.action == SwitchAction::Reuse))
    action = SwitchAction::Reuse;
  SwitchServer(*server, action, id);
  return server_switching_ ? ServerCommand("status") : std::string{};
}
#endif

}  // namespace crossdesk
