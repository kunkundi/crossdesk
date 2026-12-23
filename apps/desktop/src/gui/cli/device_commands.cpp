#include "application/gui_application.h"

#include <chrono>
#include <thread>

#include "common/filesystem_utf8.h"
#include "rd_log.h"
#if CROSSDESK_HAS_UPDATER
#include "updater/update_platform.h"
#endif
#ifdef _WIN32
#include "SimpleIni.h"
#include "shared_identity.h"
#include "unattended_config.h"
#else
#include "platform/linux/headless/headless_console.h"
#include "platform/linux/x11_session.h"
#endif

namespace crossdesk {
namespace {
using device_cli::Code;
using device_cli::Command;
using device_cli::Operation;
using device_cli::Result;

std::string ServerLabel(const SignalServer& server) {
  if (server.Public()) return "public";
  const auto key = server.Key();
  // Existing WebSocket endpoints may contain private query parameters.
  return key.substr(0, key.find('?'));
}

std::optional<SignalServer> Target(const std::string& value) {
  if (value == "public") return SignalServer{};
  return SignalServer::Parse(value, 0);
}

Result DeviceStatus(const std::string& id, const SignalServer& server, int turn, bool ip_only,
                    bool online, bool pending, const char* mode, bool machine) {
  if (!MiniRtcIsValidTurnMode(turn)) return {Code::Storage};
  return {Code::Ok,
          {{"device_id", id},
           {"online", online},
           {"mode", mode},
           {"shared", machine},
           {"ip_only", ip_only},
           {"password_pending", pending},
           {"server", ServerLabel(server)},
           {"self_hosted", !server.Public()},
           {"turn", ConfigCenter::kTurnModeNames.at(turn)}}};
}

#ifdef _WIN32
// A stopped machine host may have newer settings than the last interactive
// user. Inspect its authoritative snapshot without importing it into that user.
Result StoredMachineStatus() {
  auto stored = SharedHostIdentity::ReadStoredStatus();
  CSimpleIniA config;
  config.SetUnicode(true);
  if (config.LoadData(stored.config.data(), stored.config.size()) < 0 ||
      config.GetLongValue("Settings", "shared_identity_config_version", 0) != 1)
    return {Code::Storage};
  SignalServer server;
  if (config.GetBoolValue("Settings", "enable_self_hosted", false)) {
    const auto parsed =
        SignalServer::Parse(config.GetValue("Settings", "signal_server_host", ""),
                            config.GetLongValue("Settings", "signal_server_port", 0));
    if (!parsed) return {Code::Storage};
    server = *parsed;
  }
  const auto presence = nlohmann::json::parse(ReadUnattendedHostPresence(), nullptr, false);
  const bool live = presence.is_object() && presence.value("ok", false);
  return DeviceStatus(stored.device_ids[server.Key()], server,
                      config.GetLongValue("Settings", "turn_mode", MiniRtcTurnAutoUdpTcp),
                      config.GetBoolValue("Settings", "ip_direct_only", false),
                      live && presence.value("online", false), stored.password_pending,
                      live ? "service" : "stopped", true);
}
#endif
}  // namespace

bool GuiRuntime::UpdateMaintenanceActive() const {
#if CROSSDESK_HAS_UPDATER
  try {
    return updater::MaintenanceActive(updater::ExecutablePath());
  } catch (const std::exception&) {
    return true;
  }
#else
  return false;
#endif
}

bool GuiApplication::SharedDevice() const {
#ifdef _WIN32
  return shared_identity_ != nullptr;
#else
  return false;
#endif
}

bool device_cli::ValidArgument(const Command& command) {
  if (command.operation == Operation::Server) return Target(command.value).has_value();
  if (command.operation == Operation::Turn)
    return ConfigCenter::ParseTurnMode(command.value).has_value();
  return true;
}

void GuiApplication::FinishDeviceCommand(Code code) {
  if (!device_operation_) return;
  Result result{code};
  if (code == Code::Ok) {
    if (*device_operation_ == Operation::Password) result.data = {{"password_changed", true}};
    if (*device_operation_ == Operation::Server)
      result.data = {{"server", ServerLabel(config_center_->ActiveServer())}};
    if (*device_operation_ == Operation::Turn)
      result.data = {{"turn", ConfigCenter::kTurnModeNames.at(
                                  static_cast<size_t>(config_center_->GetTurnMode()))}};
  }
  device_result_ = std::move(result);
  device_operation_.reset();
}

void GuiApplication::FinishDeviceServerSwitch() {
  switch (server_switch_.state) {
    case SwitchState::Idle:
      return FinishDeviceCommand(config_center_->ActiveServer().Key() == server_switch_.target.Key()
                                     ? Code::Ok
                                     : Code::Rejected);
    case SwitchState::Confirm: return FinishDeviceCommand(Code::Confirmation);
    case SwitchState::Rejected: return FinishDeviceCommand(Code::Rejected);
    case SwitchState::Tls: return FinishDeviceCommand(Code::Tls);
    case SwitchState::Busy: return FinishDeviceCommand(Code::Busy);
    case SwitchState::Storage: return FinishDeviceCommand(Code::Storage);
    case SwitchState::Recovery: return FinishDeviceCommand(Code::Recovery);
    default:
      return FinishDeviceCommand(std::chrono::steady_clock::now() >= server_switch_.deadline
                                     ? Code::Timeout
                                     : Code::Offline);
  }
}

void GuiApplication::StartDeviceCommand(const Command& command) {
  if (command.operation == Operation::Status) {
    const auto identity = settings_.ActiveIdentity();
    const auto id = ServerIdentities::Valid(identity) ? identity.substr(0, 9) : std::string{};
    const char* mode = device_cli_only_ ? "stopped" : unattended_host_ ? "service" : "desktop";
#ifndef _WIN32
    if (!device_cli_only_ && HeadlessConsole::Instance().active()) mode = "headless";
#endif
    bool online = signal_connected_.load();
#if defined(__linux__) && !defined(__OHOS__)
    if (x11_desktop_) online = x11_desktop_->Online();
#endif
    device_result_ = DeviceStatus(id, config_center_->ActiveServer(),
                                  static_cast<int>(config_center_->GetTurnMode()),
                                  !IdConnectionsAllowed(), online,
                                  settings_.HasPendingPasswordChange(), mode, SharedDevice());
    return;
  }

#if defined(__linux__) && !defined(__OHOS__)
  // Do not change the registration while the login host owns it.
  if (greeter_ || x11_desktop_) {
    device_result_ = Result{Code::Busy};
    return;
  }
#endif
  device_operation_ = command.operation;
  device_deadline_ = std::chrono::steady_clock::now() + device_cli::kOperationTimeout;
  if (UpdateMaintenanceActive() || server_switching_ || SessionWorkPending())
    return FinishDeviceCommand(Code::Busy);
  if (!IdConnectionsAllowed()) return FinishDeviceCommand(Code::IpOnly);
  if (settings_.HasPendingPasswordChange()) return FinishDeviceCommand(Code::Recovery);

  if (command.operation == Operation::Server) {
    SwitchServer(*Target(command.value));
    return;
  }
  if (command.operation == Operation::Password) {
    if (!HasRegistration() || !signal_connected_) {
      if (signal_status_ == MiniRtcSignalTlsCertError) return FinishDeviceCommand(Code::Tls);
      return FinishDeviceCommand(CanRegisterDevice() ? Code::Rejected : Code::Offline);
    }
    if (!RequestPasswordChange(command.value)) return FinishDeviceCommand(Code::Invalid);
    // Completion is delivered by HandlePasswordChangeResult after the
    // matching server response and promotion of the staged credential.
    return;
  }

  const auto previous = config_center_->GetTurnMode();
  const auto mode = *ConfigCenter::ParseTurnMode(command.value);
  if (mode != previous) {
    if (config_center_->SetTurnMode(mode) != 0) return FinishDeviceCommand(Code::Storage);
    if (!PublishSharedIdentity(true)) {
      config_center_->SetTurnMode(previous);
      return FinishDeviceCommand(Code::Storage);
    }
    if (!device_cli_only_) {
      ApplySettingsFromConfig(false);
      if (HasRegistration() && params_.turn_mode != static_cast<MiniRtcTurnMode>(mode)) {
        if (config_center_->SetTurnMode(previous) != 0 || !PublishSharedIdentity(true))
          return FinishDeviceCommand(Code::Storage);
        ApplySettingsFromConfig(false);
        return FinishDeviceCommand(Code::Internal);
      }
    }
  }
  FinishDeviceCommand(Code::Ok);
}

void GuiApplication::TickDeviceCli() {
  if (managed_host_frontend_) {
    device_listener_.reset();
    device_operation_.reset();
    device_result_.reset();
    return;
  }
  try {
    if (!device_listener_)
      device_listener_ = std::make_unique<device_cli::Listener>(SharedDevice());
    if (device_operation_ && std::chrono::steady_clock::now() >= device_deadline_)
      FinishDeviceCommand(Code::Timeout);
    if (!device_operation_ && !device_result_) {
      if (auto command = device_listener_->Poll()) StartDeviceCommand(*command);
    }
    if (device_result_) {
      device_listener_->Reply(*device_result_);
      device_result_.reset();
    }
  } catch (...) {
    device_operation_.reset();
    device_result_.reset();
    if (device_listener_) device_listener_->Reply({Code::Internal});
  }
}

Result device_cli::RunStandalone(const Command& command, bool machine) {
  try {
#ifdef _WIN32
    if (machine && command.operation == Operation::Status) return StoredMachineStatus();
#endif
    PathManager paths("CrossDesk");
    InitLogger(paths.GetLogPath(), "crossdesk-device-cli");
    auto app = std::make_unique<GuiApplication>();
    return app->RunDeviceCommand(command, machine);
  } catch (...) {
    return {Code::Storage};
  }
}

// Called with the per-user client and service command leases held. No GUI,
// daemon, media devices, or unattended host are started by this process.
Result GuiApplication::RunDeviceCommand(const Command& command, bool machine) {
  device_cli_only_ = true;
  path_manager_ = std::make_unique<PathManager>("CrossDesk");
  const auto cache = path_manager_->GetCachePath();
  const auto trusted = path_manager_->GetConfigPath() / "trusted-devices";
  cache_path_ = PathToUtf8(cache);
  dll_log_path_ = PathToUtf8(path_manager_->GetLogPath());
  const bool query = command.operation == Operation::Status;
  if (!query && UpdateMaintenanceActive()) return {Code::Busy};
  if (!query && !path_manager_->CreateDirectories(cache)) return {Code::Storage};
  config_center_ = std::make_unique<ConfigCenter>(
      cache / "config.ini",
      query ? ConfigCenter::LoadMode::ReadOnly : ConfigCenter::LoadMode::RepairFile);
  // Offline TURN changes need to respect pending credential recovery, but
  // should not initialize a device identity, trusted devices or history.
  if (query || (!machine && command.operation == Operation::Turn)) {
    if (!settings_.LoadDeviceStatus()) return {Code::Storage};
    StartDeviceCommand(command);
    return *device_result_;
  }
#ifdef _WIN32
  if (machine) {
    std::string error;
    bool retryable = false;
    shared_identity_ = SharedHostIdentity::AttachGui(cache, trusted, true, error, retryable);
    if (!shared_identity_ || !shared_identity_->OwnsRegistration())
      return {retryable ? Code::Busy : Code::Unavailable};
    if (config_center_->ApplySharedHostConfig(shared_identity_->HostConfig(), nullptr, true) != 0)
      return {Code::Storage};
  }
#endif
  if (!IdConnectionsAllowed()) return {Code::IpOnly};
  InitializeTrustedDevices(trusted);
  if (!trusted_devices_) return {Code::Storage};
  settings_.Load();
  if (settings_.HasPendingPasswordChange()) return {Code::Recovery};
  if (command.operation == Operation::Server) settings_.UpgradeHistory();

  try {
    if (command.operation == Operation::Password) {
      const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
      if (config_center_->IsSelfHosted() && settings_.ActiveIdentity().empty() &&
          !settings_.UnassignedIdentity().empty())
        return {Code::Confirmation};
      while (!signal_connected_ && std::chrono::steady_clock::now() < until) {
        if (!HasRegistration() && CreateConnectionPeer() != 0) break;
        if (signal_status_ == MiniRtcSignalTlsCertError || signal_status_ == MiniRtcSignalFailed)
          break;
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
      }
      if (!signal_connected_ && std::chrono::steady_clock::now() >= until)
        device_result_ = Result{Code::Timeout};
    }
    if (!device_result_) StartDeviceCommand(command);
    while (!device_result_ && std::chrono::steady_clock::now() < device_deadline_) {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      HandleSessionCleanup();
      if (command.operation == Operation::Password)
        HandlePasswordChangeResult();
      else
        TickServerSwitch();
    }
  } catch (...) {
    device_result_ = Result{Code::Internal};
  }
  CloseConnectionPeer();
  WaitForSessionCleanup();
  return device_result_.value_or(Result{Code::Timeout});
}

}  // namespace crossdesk
