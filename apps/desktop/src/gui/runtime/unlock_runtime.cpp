#include "runtime/gui_runtime.h"

#include "signal_server_settings.h"
#ifdef _WIN32
#include "platform/windows/unlock/windows_unlock.h"
#elif defined(__linux__) && !defined(__OHOS__)
#include "platform/linux/linux_unlock.h"
#elif defined(__APPLE__)
#include "platform/macos/unlock/macos_unlock.h"
#endif

namespace crossdesk {
namespace {
using json = nlohmann::json;
using unlock::Clock;
using unlock::Step;
#ifdef _WIN32
namespace host_unlock = windows_unlock;
constexpr auto kHostType = unlock::kWindowsType;
#elif defined(__linux__) && !defined(__OHOS__)
namespace host_unlock = linux_unlock;
constexpr auto kHostType = unlock::kLinuxType;
#elif defined(__APPLE__)
namespace host_unlock = macos_unlock;
constexpr auto kHostType = unlock::kMacType;
#endif
std::string Route(const PeerEventHandler& events, const ConfigCenter& config,
                  const std::string& host_id) {
  if (events.IsDirect()) {
    const auto binding = events.UnlockChannelBinding();
    if (binding.empty()) throw std::runtime_error("Missing LAN channel binding");
    return json::array({"lan", binding}).dump();
  }
  const auto [self_hosted, host, port] = GetSignalServerSettings(config);
  return json::array({"signal", self_hosted, host, port, host_id}).dump();
}
}  // namespace

#if defined(_WIN32) || (defined(__linux__) && !defined(__OHOS__)) || defined(__APPLE__)
struct unlock::HostExchange {
  host_unlock::LockedConsole console;
  unlock::Offer offer;
  unlock::Recipient recipient;
  std::string route;
  Clock::time_point deadline, next_check{};
  std::shared_ptr<host_unlock::HostRequest> request;
};

void GuiRuntime::TickSessionUnlock() {
  struct Action {
    std::string id, nonce;
    PeerEventHandler* events;
    std::shared_ptr<unlock::HostExchange> exchange;
  };
  std::vector<Action> work;
  auto now = Clock::now();
  {
    std::lock_guard lock(controller_trust_mutex_);
    for (auto& [id, state] : controller_trust_) {
      if (state.closing || state.pending) {
        state.unlock.reset();
        continue;
      }
      if (state.unlock) {
        if (now < state.unlock->next_check) continue;
        state.unlock->next_check = now + std::chrono::milliseconds(250);
      } else {
        if (now >= state.deadline) state.unlock_requested = false;
        if (!state.unlock_requested) continue;
      }
      work.push_back({id, state.nonce, state.events, state.unlock});
    }
  }
  for (auto& action : work) {
    auto events = ControllerEvents(action.id);
    if (!events || events.get() != action.events || !IsAuthorizedController(action.id)) continue;
    auto guard = events->EnterCallback();
    if (!guard) continue;
    try {
      auto current = action.exchange;
      json message{{"type", kHostType}, {"nonce", action.nonce}};
      std::unique_lock lock(controller_trust_mutex_);
      auto it = controller_trust_.find(action.id);
      if (it == controller_trust_.end() || it->second.nonce != action.nonce ||
          it->second.events != action.events || it->second.pending || it->second.closing ||
          (config_center_->IsTrustedDevicesOnly() && !it->second.IsTrusted(trusted_devices_.get())))
        continue;
      if (!current) {
        if (!std::exchange(it->second.unlock_requested, false)) continue;
        auto console = host_unlock::CurrentLock();
        if (!trusted_devices_) continue;
#ifdef _WIN32
        if (!console.pid || console.sid.empty()) continue;
        std::string account;
        for (wchar_t c : console.sid) account.push_back(static_cast<char>(c));
#elif defined(__APPLE__)
        if (console.account.empty() || console.account != it->second.locked_session) continue;
        std::string account = console.account;
#else
        if (console.session.empty() || console.session != it->second.locked_session) continue;
        auto account = console.account;
#endif
        current = std::make_shared<unlock::HostExchange>();
        current->console = std::move(console);
        current->recipient = unlock::Generate();
        current->route = Route(*events, *config_center_, client_id_);
        current->offer = {action.nonce, trusted_devices_->PublicKey(), current->recipient.encoded,
                          std::move(account)};
#ifdef _WIN32
        current->offer.allow_blank = it->second.supports_blank_password && current->console.local_account;
        if (current->offer.allow_blank) message["blank_password"] = true;
#endif
        const auto& offer = current->offer;
        message.update(
            json{{"op", "offer"},
                 {"host", offer.host_key},
                 {"recipient", offer.recipient},
                 {"account", offer.account},
                 {"signature", trusted_devices_->Sign(offer.Transcript(current->route))}});
        current->deadline = now + std::chrono::minutes(2);
        it->second.unlock = current;
      } else {
        if (it->second.unlock != current) continue;
        using host_unlock::Outcome;
        auto result = current->request ? host_unlock::Poll(current->request) : Outcome::pending;
        if (result == Outcome::pending) {
          if (current->request) continue;
          if (now < current->deadline) {
#ifdef _WIN32
            if (windows_unlock::ConsoleLocked()) continue;
#elif defined(__APPLE__)
            current->next_check = now + std::chrono::seconds(1);
            if (macos_unlock::StillLocked(current->console)) continue;
#else
            current->next_check = now + std::chrono::seconds(1);
            if (linux_unlock::StillLocked(current->console)) continue;
#endif
          }
          result = Outcome::expired;
        }
        const std::string status = result == Outcome::accepted   ? "accepted"
                                   : result == Outcome::rejected ? "rejected"
                                                                 : "expired";
        message.update(json{{"op", "result"},
                            {"status", status},
                            {"signature", trusted_devices_->Sign(current->offer.Receipt(status))}});
        it->second.unlock.reset();
      }
      lock.unlock();
      // SendTrustMessage uses the unchecked transport path after admission above.
      SendTrustMessage(action.id, message);
    } catch (const std::exception&) { /* An unavailable signing or encryption key disables this
                                         attempt. */
    }
  }
}
#endif

void GuiRuntime::HandleSessionUnlockMessage(const std::string& id, PeerEventHandler* events,
                                            const json& message) {
  const auto op = message.at("op").get<std::string>();
  if (op == "hello") {
#if defined(_WIN32) || (defined(__linux__) && !defined(__OHOS__)) || defined(__APPLE__)
    if (message.at("type") != kHostType) return;
    std::lock_guard lock(controller_trust_mutex_);
    const auto it = controller_trust_.find(id);
    if (it != controller_trust_.end() && it->second.events == events &&
        it->second.locked_on_connect)
      it->second.capable = true;
#endif
    return;
  }
  const auto nonce = message.at("nonce").get<std::string>();
  if (nonce.size() != 64) return;
  if (op == "submit") {
#if defined(_WIN32) || (defined(__linux__) && !defined(__OHOS__)) || defined(__APPLE__)
    if (message.at("type") != kHostType) return;
    if (ControllerEvents(id).get() != events || !IsAuthorizedController(id)) return;
    std::lock_guard lock(controller_trust_mutex_);
    auto it = controller_trust_.find(id);
    if (it == controller_trust_.end() || it->second.events != events || it->second.nonce != nonce ||
        it->second.pending || it->second.closing || !it->second.unlock ||
        (config_center_->IsTrustedDevicesOnly() && !it->second.IsTrusted(trusted_devices_.get())))
      return;
    auto& exchange = *it->second.unlock;
    if (Clock::now() >= exchange.deadline || !exchange.recipient.key) return;
    auto recipient =
        std::move(exchange.recipient);  // A submission consumes the ephemeral private key.
    exchange.deadline = Clock::now();
    unlock::Password password;
    if (!unlock::Open(recipient, exchange.offer, exchange.route, message, password)) return;
#ifdef _WIN32
    exchange.request = host_unlock::Request(exchange.console, nonce, password.text, password.blank);
#else
    exchange.request = host_unlock::Request(exchange.console, password.text);
#endif
#endif
    return;
  }
  auto session = FindRemoteSession(id);
  if (!session || session->peer_events_.get() != events || !session->CanPromptForSessionUnlock())
    return;
  auto& state = session->unlock_;
  std::lock_guard lock(state.mutex);
  if (state.expected_nonce != nonce) return;
  if (op == "offer" && state.step == Step::idle) {
    unlock::Offer offer{nonce, message.at("host"), message.at("recipient"), message.at("account")};
    offer.allow_blank = message.value("blank_password", json{}) == true;
    if (message.at("type") != offer.MessageType() || offer.recipient.size() != 64 ||
        !offer.ValidAccount())
      return;
    auto route = Route(*events, *config_center_, session->remote_id_);
    if (!TrustedDevices::VerifySignature(offer.host_key, offer.Transcript(route),
                                         message.at("signature")))
      return;
    state.target = unlock::VaultTarget(offer, session->device_preference_key_);
    state.route = std::move(route);
    state.offer = std::move(offer);
    state.deadline = Clock::now() + std::chrono::minutes(2);
    state.step = Step::offered;
  } else if (op == "result" && state.offer.nonce == nonce && message.at("type") == state.offer.MessageType()) {
    auto status = message.at("status").get<std::string>();
    if (!TrustedDevices::VerifySignature(state.offer.host_key, state.offer.Receipt(status),
                                         message.at("signature")))
      return;
    if (status == "accepted" && state.step == Step::submitted)
      state.step = Step::accepted;
    else if (status == "rejected" && state.step == Step::submitted)
      state.step = Step::rejected;
    else if (status == "expired") {
      if (state.step == Step::submitted && (!state.offer.IsWindows() || state.submitted_blank))
        state.notice = "请在远端登录界面完成解锁。";
      state.to_save.reset();
      state.step = Step::done;
    }
  }
}

void GuiRuntime::SubmitSessionUnlock(const std::shared_ptr<RemoteSession>& session,
                                     std::shared_ptr<unlock::Password> password, bool remember) {
  auto& state = session->unlock_;
  const auto failure_notice = [&state] {
    return state.offer.IsLinux() ? "无法提交 Linux 密码。"
         : state.offer.IsMac() ? "无法提交 macOS 密码。" : "无法提交 Windows 密码。";
  };
  std::string message;
  {
    std::lock_guard lock(state.mutex);
    if (state.step != Step::prompt || !session->CanPromptForSessionUnlock() ||
        Clock::now() >= state.deadline || session->connection_status_ != MiniRtcConnectionConnected)
      return;
    if (state.saved && !unlock::IsCurrent(*state.saved)) {
      state.saved.reset();
      state.step = Step::offered;
      return;
    }
    if (!password->HasValue() && state.saved && state.saved->confirm && !state.saved->password.blank)
      password->text = state.saved->password.text;
    try {
      auto packet = unlock::Seal(state.offer, state.route, *password);
      packet.update(json{{"type", state.offer.MessageType()}, {"op", "submit"}, {"nonce", state.offer.nonce}});
      message = packet.dump();
    } catch (const std::exception&) {
      state.notice = failure_notice();
      return;
    }
    state.step = Step::submitted;
    state.submitted_blank = password->blank;
    state.deadline = Clock::now() + std::chrono::seconds(35);
    if (remember) state.to_save = std::move(password);
  }
  auto wire = session->peer_events_->WireId(session->remote_id_);
  if (PeerSendReliableDataFrameToPeer(session->peer_, message.data(), message.size(),
                                      control_data_label_.c_str(), wire.data(), wire.size()) != 0) {
    std::lock_guard lock(state.mutex);
    state.to_save.reset();
    state.step = Step::done;
    state.notice = failure_notice();
  }
}
}  // namespace crossdesk
