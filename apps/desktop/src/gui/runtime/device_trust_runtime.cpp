#include "runtime/gui_runtime.h"

#include <string_view>

#ifdef _WIN32
#include "platform/windows/unlock/windows_unlock.h"
#elif defined(__linux__) && !defined(__OHOS__)
#include "platform/linux/linux_unlock.h"
#elif defined(__APPLE__)
#include "platform/macos/unlock/macos_unlock.h"
#endif
#include "platform.h"
#include "rd_log.h"

namespace crossdesk {
void GuiRuntime::InitializeTrustedDevices(const std::filesystem::path& directory) {
  try {
    trusted_devices_ = std::make_unique<TrustedDevices>(
        directory, cache_path_, config_center_ && config_center_->IsTrustedDevicesOnly());
  } catch (const std::exception& error) {
    LOG_ERROR("Cannot load trusted devices: {}", error.what());
    // The independent persisted switch stays enabled on identity/store failure.
  }
}

bool GuiRuntime::TrustedControllerAllowed(const std::string& id) {
#ifdef _WIN32
  if (UsesHostMirror(id)) {
    std::lock_guard lock(local_host_state_mutex_);
    return mirrored_controllers_.contains(id);
  }
#endif
  if (!config_center_ || !config_center_->IsTrustedDevicesOnly()) return true;
  std::lock_guard lock(controller_trust_mutex_);
  const auto it = controller_trust_.find(id);
  return it != controller_trust_.end() && it->second.IsTrusted(trusted_devices_.get());
}

bool GuiRuntime::BeginControllerTrust(const std::string& id, PeerEventHandler* events) {
  if (UsesHostMirror(id)) return TrustedControllerAllowed(id);
  const bool required = config_center_->IsTrustedDevicesOnly();
  std::lock_guard lock(controller_trust_mutex_);
  const auto previous = controller_trust_.find(id);
  // Non-connected statuses clear this state. Duplicate Connected notifications
  // in the same application session must not restart the challenge or timeout.
  if (previous != controller_trust_.end() && previous->second.events == events) {
    auto& state = previous->second;
    const bool allowed = !required || state.IsTrusted(trusted_devices_.get());
    state.pending = !allowed;
    return allowed;
  }
  ControllerTrust state;
  state.events = events;
#ifdef _WIN32
  state.locked_on_connect = windows_unlock::ConsoleLocked();
#elif defined(__linux__) && !defined(__OHOS__)
  state.locked_session = linux_unlock::CurrentLock().session;
  state.locked_on_connect = !state.locked_session.empty();
#elif defined(__APPLE__)
  const auto console = macos_unlock::CurrentLock();
  state.locked_session = console.account;
  state.locked_on_connect = !state.locked_session.empty();
#endif
  state.pending = required;
  state.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  try {
    if (!trusted_devices_) {
      state.invalid = true;
      state.failure_reason = "identity_unavailable";
    } else {
      state.nonce = TrustedDevices::Nonce();
    }
  } catch (...) {
    state.invalid = true;
    state.failure_reason = "challenge_generation_failed";
  }
  controller_trust_[id] = std::move(state);
  return !required;
}

void GuiRuntime::ForgetControllerTrust(const std::string& id, PeerEventHandler* events) {
  std::lock_guard lock(controller_trust_mutex_);
  const auto it = controller_trust_.find(id);
  if (it != controller_trust_.end() && it->second.events == events)
    controller_trust_.erase(it);
}

int GuiRuntime::SendTrustMessage(const std::string& id, const nlohmann::json& message) {
  const auto text = message.dump();
  return WithController(id, [&](MiniRtcPeerPtr* peer, const std::string& wire) {
    return PeerSendReliableDataFrameToPeer(peer, text.data(), text.size(),
        control_data_label_.c_str(), wire.data(), wire.size());
  }, false);
}

nlohmann::json GuiRuntime::ParseLargeHostInfo(const char* data, size_t size) {
  // HostInfo carries trust and unlock capabilities alongside up to 32 displays
  // with 256 modes each. Keep unrelated control frames out of the larger budget.
  constexpr size_t kMaxHostInfoBytes = 512 * 1024;
  if (!data || size > kMaxHostInfoBytes ||
      std::string_view(data, size).find("\"host_info\"") == std::string_view::npos)
    return {};
  auto message = nlohmann::json::parse(data, data + size, nullptr, false);
  if (!message.is_object() ||
      message.value("type", nlohmann::json{}) != static_cast<int>(ControlType::host_infomation) ||
      !message.contains("host_info") || !message["host_info"].is_object())
    return {};
  return message;
}

bool GuiRuntime::HandleDeviceTrustMessage(const std::string& id, PeerEventHandler* events,
                                         const char* data, size_t size) {
  if (!data) return false;
  constexpr size_t kMaxTrustMessageBytes = 4096;
  const auto message = size > kMaxTrustMessageBytes
      ? ParseLargeHostInfo(data, size)
      : nlohmann::json::parse(data, data + size, nullptr, false);
  if (!message.is_object()) return false;
  const auto type_it = message.find("type");
  if (type_it == message.end()) return false;
  if (*type_it == static_cast<int>(ControlType::host_infomation)) {
    const bool linux_probe = message.value("linux_unlock_probe", nlohmann::json{}) == true;
    const bool macos_probe = message.value("macos_unlock_probe", nlohmann::json{}) == true;
    if (linux_probe || macos_probe ||
        message.value("windows_unlock_probe", nlohmann::json{}) == true) {
      const auto session = FindRemoteSession(id);
      if (session && session->peer_events_.get() == events && session->CanPromptForSessionUnlock()) {
        // The first controller HostInfo may have arrived before the host's Connected callback.
        const auto type = linux_probe ? unlock::kLinuxType
                                      : macos_probe ? unlock::kMacType : unlock::kWindowsType;
        const auto hello = nlohmann::json{{"type", type},
                                          {"op", "hello"}}.dump();
        const auto wire = events->WireId(id);
        PeerSendReliableDataFrameToPeer(session->peer_, hello.data(), hello.size(),
            control_data_label_.c_str(), wire.data(), wire.size());
      }
    }
    // Advertise through an existing message so disabled restrictions send no
    // unfamiliar protocol messages to legacy clients. Retain only bounded,
    // inert metadata until the connection's proof has been accepted.
    std::lock_guard lock(controller_trust_mutex_);
    const auto it = controller_trust_.find(id);
    if (it != controller_trust_.end() && it->second.events == events) {
      const auto capability = message.find("device_trust_version");
      if (capability != message.end() && *capability == 1) it->second.capable = true;
      if (it->second.pending) {
        it->second.early_host_info.assign(data, size);
        return true;
      }
    }
    return false;
  }
  if (!type_it->is_string()) return false;
  const auto type = type_it->get<std::string>();
  if (type.rfind("device_trust_", 0) != 0) return false;
  if (type == unlock::kWindowsType || type == unlock::kLinuxType || type == unlock::kMacType) {
    try { HandleSessionUnlockMessage(id, events, message); }
    catch (const std::exception&) { /* Malformed or obsolete exchange. */ }
    return true;
  }
  if (type == "device_trust_rejected") {
    const auto props = FindRemoteSession(id);
    if (props && !props->closing_ && props->peer_events_.get() == events &&
        message.contains("reason") && message["reason"] == "public_key_not_trusted") {
      props->remote_trust_rejected_ = true;
      props->remote_close_pending_ = true;
    }
    return true;
  }
  if (!trusted_devices_) return true;
  try {
    if (type == "device_trust_challenge") {
      const auto props = FindRemoteSession(id);
      if (!props || props->closing_ || props->peer_events_.get() != events ||
          message.at("version") != 1) return true;
      const auto wire = events->WireId(id);
      auto response = trusted_devices_->Prove(message.at("nonce"),
          props->local_id_, GetHostName());
      response["supports_rejection_notice"] = true;
      if (props->CanPromptForSessionUnlock()) {
        std::lock_guard lock(props->unlock_.mutex);
        if (props->unlock_.step == unlock::Step::idle) {
          props->unlock_.expected_nonce = message.at("nonce").get<std::string>();
          response["windows_unlock_version"] = 2;
          response["windows_blank_password"] = true;
          response["linux_unlock_version"] = 1;
          response["macos_unlock_version"] = 1;
        }
      }
      const auto proof = response.dump();
      PeerSendReliableDataFrameToPeer(props->peer_, proof.data(), proof.size(),
          control_data_label_.c_str(), wire.data(), wire.size());
    } else if (type == "device_trust_proof") {
      std::lock_guard lock(controller_trust_mutex_);
      const auto it = controller_trust_.find(id);
      if (it == controller_trust_.end() || it->second.events != events) return true;
      auto& state = it->second;
      if (state.invalid || state.verified || std::chrono::steady_clock::now() >= state.deadline)
        return true;
      // Accept once per fresh challenge; malformed/replayed proofs grant nothing.
      TrustedDevices::ProofFailure failure;
      state.verified = TrustedDevices::Verify(message, state.nonce, &failure);
      state.supports_rejection_notice = state.verified &&
          message.contains("supports_rejection_notice") && message["supports_rejection_notice"] == true;
#ifdef _WIN32
      state.unlock_requested = state.locked_on_connect && state.verified && message.value("windows_unlock_version", 0) == 2;
      state.supports_blank_password = state.unlock_requested &&
          message.value("windows_blank_password", nlohmann::json{}) == true;
#elif defined(__linux__) && !defined(__OHOS__)
      state.unlock_requested = state.locked_on_connect && state.verified && message.value("linux_unlock_version", 0) == 1;
#elif defined(__APPLE__)
      state.unlock_requested = state.locked_on_connect && state.verified &&
                               message.value("macos_unlock_version", 0) == 1;
#endif
      if (!state.verified) {
        state.invalid = true;
        state.failure_reason = TrustedDevices::ProofFailureReason(failure);
      }
    }
  } catch (const std::exception&) {
    // Untrusted protocol input never escapes the transport callback.
  }
  return true;
}

void GuiRuntime::TickControllerTrust() {
  enum class Kind { Challenge, Admit, Reject, NotifyRejection, Close };
  struct Action {
    std::string id;
    PeerEventHandler* events;
    std::string nonce;
    Kind kind;
    std::string host_info;
    const char* rejection_reason = nullptr;
  };
  std::vector<Action> actions;
  const auto now = std::chrono::steady_clock::now();
  const bool required = config_center_->IsTrustedDevicesOnly();
  {
    std::lock_guard lock(controller_trust_mutex_);
    for (auto& [id, state] : controller_trust_) {
      if (UsesHostMirror(id) && state.events == peer_events_.get()) continue;
      if (state.closing) {
        if (state.rejection_close_at && now >= *state.rejection_close_at) {
          state.rejection_close_at.reset();
          actions.push_back({id, state.events, {}, Kind::Close, {}});
        }
        continue;
      }
      const bool trusted = state.IsTrusted(trusted_devices_.get());
      if (required && (state.invalid || (state.verified && !trusted) ||
                       (!state.verified && now >= state.deadline))) {
        const char* reason = state.invalid
            ? (state.failure_reason ? state.failure_reason : "invalid_proof")
            : (state.verified ? "public_key_not_trusted" : "proof_timeout");
        state.invalid = true;
        state.closing = true;
        // An unadmitted viewer that understands the notice will leave on receipt.
        // Bound the wait if the reliable frame or the viewer's close is lost.
        const bool notify = state.pending && state.verified && state.supports_rejection_notice;
        if (notify) state.rejection_close_at = now + std::chrono::seconds(2);
        actions.push_back({id, state.events, {}, notify ? Kind::NotifyRejection : Kind::Reject,
                           {}, reason});
      } else if (state.pending && (!required || trusted)) {
        state.pending = false;
        actions.push_back({id, state.events, {}, Kind::Admit, std::exchange(state.early_host_info, {})});
      }
      if ((required || state.capable) && !state.invalid && !state.verified &&
          now < state.deadline && now >= state.next_challenge) {
        state.next_challenge = now + std::chrono::seconds(1);
        actions.push_back({id, state.events, state.nonce, Kind::Challenge});
      }
    }
  }
  for (const auto& action : actions) {
    const auto events = ControllerEvents(action.id);
    if (!events || events.get() != action.events) continue;
    auto callback = events->EnterCallback();
    if (!callback) continue;
    if (action.kind == Kind::Close) {
      CloseServerController(action.id);
    } else if (action.kind == Kind::NotifyRejection || action.kind == Kind::Reject) {
      LOG_WARN("Reject controller: trusted device verification required; reason={}",
               action.rejection_reason);
      transfers_.Cancel(events.get(), action.id);
      remote_input_.Disconnect(action.id);
      if (action.kind == Kind::NotifyRejection) {
        SendTrustMessage(action.id, {{"type", "device_trust_rejected"},
                                     {"reason", action.rejection_reason}});
      } else {
        CloseServerController(action.id);
      }
    } else if (action.kind == Kind::Admit) {
      events->ApplyConnectionStatus(MiniRtcConnectionConnected, action.id);
      if (!action.host_info.empty()) {
        const auto wire = events->WireId(action.id);
        PeerEventHandler::OnReceiveDataBuffer(action.host_info.data(), action.host_info.size(),
            wire.data(), wire.size(), control_data_label_.data(), control_data_label_.size(), events.get());
      }
    } else {
      SendTrustMessage(action.id, {{"type", "device_trust_challenge"},
          {"version", 1}, {"nonce", action.nonce}});
    }
  }
#if defined(_WIN32) || (defined(__linux__) && !defined(__OHOS__)) || defined(__APPLE__)
  TickSessionUnlock();
#endif
}

std::optional<TrustedDevices::Device> GuiRuntime::VerifiedController(const std::string& id) {
  std::lock_guard lock(controller_trust_mutex_);
  const auto it = controller_trust_.find(id);
  return it == controller_trust_.end() || it->second.invalid
      ? std::nullopt : it->second.verified;
}
bool GuiRuntime::TrustController(const std::string& id, const std::string& expected_key) {
  if (!trusted_devices_ || !IsAuthorizedController(id)) return false;
  const auto device = VerifiedController(id);
  if (!device || device->public_key != expected_key) return false;
  return AddTrustedDevice(*device);
}
bool GuiRuntime::AddTrustedDevice(const TrustedDevices::Device& device) {
#ifdef _WIN32
  if (managed_host_frontend_) return SendLocalHostCommand({{"op", "trust_add"},
      {"key", device.public_key}, {"name", device.name}, {"device", device.device_id}});
#endif
  if (!trusted_devices_) return false;
  try { trusted_devices_->Add(device); }
  catch (const std::exception& error) { LOG_ERROR("Cannot trust device: {}", error.what()); return false; }
  // Local persistence completes before publishing. A shared-store failure
  // must not leave the in-memory trust list behind its own on-disk state.
  return PublishSharedIdentity();
}
bool GuiRuntime::RemoveTrustedDevice(const std::string& public_key) {
#ifdef _WIN32
  if (managed_host_frontend_) return SendLocalHostCommand({{"op", "trust_remove"}, {"key", public_key}});
#endif
  if (!trusted_devices_) return false;
  try { trusted_devices_->Remove(public_key); }
  catch (const std::exception& error) { LOG_ERROR("Cannot remove trusted device: {}", error.what()); return false; }
  TickControllerTrust();
  return PublishSharedIdentity();
}
}  // namespace crossdesk
