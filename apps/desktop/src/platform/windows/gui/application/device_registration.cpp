#include "device_registration.h"

#include "rd_log.h"
#include "runtime/gui_runtime.h"

namespace crossdesk {
DeviceRegistration::DeviceRegistration(GuiRuntime& owner, std::shared_ptr<PeerEventHandler> events)
    : owner_(owner), events_(std::move(events)) {}

int DeviceRegistration::Start(const std::string& diagnostics, const std::string& announcements) {
  minirtc::SignalingClient::Options options;
  options.server = owner_.params_.signal_server_ip;
  options.port = owner_.params_.signal_server_port;
  options.identity = owner_.params_.user_id;
  options.log_directory = owner_.dll_log_path_;
  options.diagnostic_directory = diagnostics;
  if (!announcements.empty())
    options.announcements =
        std::make_shared<minirtc::AnnouncementSync>(std::filesystem::u8path(announcements));
  const auto& config = *owner_.config_center_;
  const auto proxy = config.GetProxySettings();
  if (!ValidProxySettings(proxy)) return -1;
  if (proxy.Full()) {
    std::string password;
    if (!config.GetProxyPassword(proxy, password) ||
        !options.SetNetworkProxy(proxy.url, proxy.username, password))
      return -1;
    if (!config.IsSelfHosted()) options.port = ConfigCenter::PublicProxySignalPort();
  } else {
    options.signaling_proxy = proxy.url;
  }
  minirtc::SignalingClient::Callbacks callbacks;
  callbacks.sessions.negotiate = [this](const minirtc::SessionNegotiation& setup,
                                        const minirtc::SessionSignaling::Binding& binding) {
    auto lease = events_->EnterCallback();
    return lease && owner_.IdConnectionsAllowed() && !setup.offer && setup.ice.is_object() &&
           owner_.id_router_.Admit(setup, binding);
  };
  callbacks.sessions.leave = [this](const std::string& remote, const std::string& device) {
    auto lease = events_->EnterCallback();
    if (lease)
      owner_.id_router_.Route(
          remote, {{"type", "end"}, {"transmission_id", device}, {"remote_user_id", remote}});
  };
  callbacks.context = events_.get();
  callbacks.exchange = PeerEventHandler::OnSignalExchange;
  callbacks.logged_in = [this](const Json& login) {
    auto lease = events_->EnterCallback();
    if (lease) LoggedIn(login);
  };
  callbacks.status = [this](MiniRtcSignalStatus status, const std::string& id, bool) {
    PeerEventHandler::OnSignalStatus(status, id.data(), id.size(), events_.get());
  };
  callbacks.incoming = [this](const std::string& wire, Json message) {
    auto lease = events_->EnterCallback();
    if (!lease || !client_.Authenticated() || !owner_.IdConnectionsAllowed()) return;
    try {
      Receive(wire, std::move(message));
    } catch (const Json::exception&) {
      LOG_WARN("Ignored malformed session signaling");
    }
  };
  callbacks.notification = [this](const std::string& wire) {
    PeerEventHandler::OnSignalMessage(wire.data(), wire.size(), events_.get());
  };
  return client_.Start(std::move(options), std::move(callbacks));
}

void DeviceRegistration::LoggedIn(const Json& message) {
  const auto identity = message.at("user_id").get<std::string>();
  const auto device = identity.substr(0, identity.find('@'));
  MiniRtcNetTrafficStats stats{};
  stats.rtt_ms = -1;
  PeerEventHandler::OnNetStatusReport(identity.data(), identity.size(), MiniRtcTraversalUnknown, &stats,
                                      device.data(), device.size(), events_.get());
}

void DeviceRegistration::Receive(const std::string& wire, Json signal) {
  const auto type = signal.at("type").get<std::string>();
  if (type == "answer" || type == "new_candidate" || type == "new_candidate_mid") {
    const auto remote = signal.value("remote_user_id", "");
    owner_.id_router_.Route(remote, std::move(signal));
  } else {
    PeerEventHandler::OnSignalMessage(wire.data(), wire.size(), events_.get());
  }
}

void DeviceRegistration::Close(const std::string& device) {
  if (client_.Authenticated() && !device.empty()) client_.Sessions()->Leave(device);
  client_.Close();
}
}  // namespace crossdesk
