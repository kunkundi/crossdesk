#include "application/gui_application.h"

#include <SDL3/SDL.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sysexits.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <thread>

#include "filesystem_utf8.h"
#include "platform/autostart_backend.h"
#include "platform/single_instance.h"
#include "platform/linux/x11_greeter.h"
#include "rd_log.h"

namespace crossdesk {
namespace {
constexpr size_t kMaxProfile = 128 * 1024;

// The socket is owned by systemd. A fresh request is made only after an
// authorized greeter appears, so no user credentials are needed while idle.
nlohmann::json RequestProfile() {
  struct Socket {
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    ~Socket() { if (fd >= 0) close(fd); }
  } channel;
  sockaddr_un address{AF_UNIX, "/run/crossdesk-x11-profile.sock"};
  timeval timeout{5, 0};
  ucred peer{};
  socklen_t size = sizeof(peer);
  if (channel.fd < 0 ||
      setsockopt(channel.fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) ||
      connect(channel.fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) ||
      getsockopt(channel.fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) ||
      size != sizeof(peer) || peer.uid != 0 || peer.pid != 1)
    return {};
  std::string packet(kMaxProfile, '\0');
  const auto n = recv(channel.fd, packet.data(), packet.size(), MSG_TRUNC);
  if (n <= 0 || static_cast<size_t>(n) > packet.size()) return {};
  packet.resize(n);
  return nlohmann::json::parse(packet, nullptr, false);
}
}  // namespace

// Socket-activated as the enrolled desktop account, never as root. Transfer
// only the current host settings, active ID and public trust list. No desktop
// cache, history, user signing keys or Linux passwords are shared.
int GuiApplication::ServeX11LoginProfile() {
  try {
    platform::SingleInstanceGuard lease;
    std::string error;
    if (lease.TryAcquire(platform::InstanceRole::kClient, error) !=
        platform::InstanceResult::kAcquired) return EX_TEMPFAIL;
    device_cli_only_ = true;
    path_manager_ = std::make_unique<PathManager>("CrossDesk");
    const auto cache = path_manager_->GetCachePath();
    cache_path_ = PathToUtf8(cache);
    InitLogger(path_manager_->GetLogPath(), "crossdesk-x11-profile");
    if (!std::filesystem::is_regular_file(cache / "config.ini")) return EX_CONFIG;
    config_center_ = std::make_unique<ConfigCenter>(cache / "config.ini",
                                                   ConfigCenter::LoadMode::ReadOnly);
    if (!platform::InstalledLoginAutostart() || !IdConnectionsAllowed() ||
        !config_center_->GetProxySettings().credential.empty() ||
        !settings_.LoadDeviceStatus() || settings_.HasPendingPasswordChange())
      return EX_CONFIG;
    const auto identity = settings_.ActiveIdentity();
    if (!ServerIdentities::Valid(identity)) return EX_CONFIG;
    auto trusted = nlohmann::json::array();
    if (config_center_->IsTrustedDevicesOnly()) {
      InitializeTrustedDevices(path_manager_->GetConfigPath() / "trusted-devices");
      if (!trusted_devices_) return EX_CONFIG;
      for (const auto& device : trusted_devices_->List())
        trusted.push_back({device.public_key, device.name, device.device_id});
    }
    const auto packet = nlohmann::json{
        {"config", config_center_->ExportSharedHostConfig(false, false)},
        {"identity", identity}, {"trusted", trusted}}.dump();
    if (packet.size() > kMaxProfile || !X11Greeter::AuthorizedPeer(STDIN_FILENO))
      return EX_NOPERM;
    return send(STDIN_FILENO, packet.data(), packet.size(), MSG_NOSIGNAL) ==
        static_cast<ssize_t>(packet.size()) ? 0 : EX_IOERR;
  } catch (const std::exception&) {
    return EX_CONFIG;
  }
}

int GuiApplication::RunX11Login(const X11Greeter& greeter) {
  using namespace std::chrono_literals;
  unattended_host_ = true;
  greeter_ = &greeter;
  try {
    path_manager_ = std::make_unique<PathManager>("CrossDesk");
    exec_log_path_ = path_manager_->GetLogPath();
    dll_log_path_ = PathToUtf8(exec_log_path_);
    InitializeLogger();
    const auto cache = path_manager_->GetCachePath();
    cache_path_ = PathToUtf8(cache);
    const auto config = cache / "config.ini";
    if (std::getenv("CROSSDESK_X11_SHARED")) {
      auto profile = RequestProfile();
      // The previous desktop may still own the instance lease during logout.
      // Avoid restarting a service every few seconds for an offline profile.
      if (!profile.is_object())
        LOG_WARN("Waiting for the desktop's X11 login profile");
      for (int delay = 2; !profile.is_object(); delay = std::min(60, 2 * delay)) {
        for (int i = 0; i < delay; ++i) {
          if (!greeter.Active()) return 0;
          std::this_thread::sleep_for(1s);
        }
        if (!greeter.Active()) return 0;
        profile = RequestProfile();
      }
      if (!greeter.Active()) return 0;
      // The automatic unit uses a private RuntimeDirectory. Initialize a
      // separate local store before enforcing the owner's trusted-only flag.
      if (!path_manager_->CreateDirectories(cache)) return EX_TEMPFAIL;
      config_center_ = std::make_unique<ConfigCenter>(config);
      InitializeTrustedDevices(path_manager_->GetConfigPath() / "trusted-devices");
      if (!trusted_devices_ ||
          config_center_->ApplySharedHostConfig(profile.at("config"), nullptr, true) != 0 ||
          !IdConnectionsAllowed() || config_center_->SetLockOnDisconnect(false) != 0)
        return EX_TEMPFAIL;
      std::vector<TrustedDevices::Device> trusted;
      for (const auto& row : profile.at("trusted"))
        trusted.push_back({row.at(0), row.at(1), row.at(2)});
      trusted_devices_->Replace(trusted);
      if (!InitializeSettings() ||
          !settings_.ApplyHostIdentity(profile.at("identity"), config_center_->IsSelfHosted()))
        return EX_TEMPFAIL;
    } else if (!std::filesystem::is_regular_file(config)) {
      LOG_ERROR("Missing X11 login profile. Configure it with crossdesk-x11-login.");
      return EX_CONFIG;
    } else {
      config_center_ = std::make_unique<ConfigCenter>(config, ConfigCenter::LoadMode::ReadOnly);
      if (!IdConnectionsAllowed() || config_center_->IsEnablePrivacyScreen() ||
          config_center_->IsLockOnDisconnect() || !settings_.LoadDeviceStatus() ||
          !ServerIdentities::Valid(settings_.ActiveIdentity()) ||
          settings_.HasPendingPasswordChange()) {
        LOG_ERROR("X11 login host requires a provisioned ID and confirmed password");
        return EX_CONFIG;
      }
      InitializeTrustedDevices(path_manager_->GetConfigPath() / "trusted-devices");
      if (!trusted_devices_ || !InitializeSettings()) return EX_CONFIG;
    }
  } catch (const std::exception&) {
    if (std::getenv("CROSSDESK_X11_SHARED")) {
      std::cerr << "Cannot initialize the shared X11 login profile.\n";
      return EX_TEMPFAIL;
    }
    std::cerr << "Cannot load the X11 login profile. Configure it with crossdesk-x11-login.\n";
    return EX_CONFIG;
  }
  if (!greeter.Active() || !SDL_Init(SDL_INIT_EVENTS)) return 1;
  devices_.Initialize();
  const bool ready = devices_.EnsureCaptureReady() == 0;
  auto next_attempt = std::chrono::steady_clock::now();
  while (ready && greeter.Active()) {
    HandleSessionCleanup();
    TickDeviceCli();
    const auto now = std::chrono::steady_clock::now();
    if (!HasRegistration() && now >= next_attempt) {
      next_attempt = now + 3s;
      if (CreateConnectionPeer() != 0) CloseConnectionPeer();
    }
    TickSignalReconnect();
    TickControllerTrust();
    devices_.UpdateInteractions();
    ShareLocalCursorState();
    std::this_thread::sleep_for(16ms);
  }

  // Let systemd start a fresh waiter. No connection, queued input, or X11
  // handle should survive into a different session, even on the same VT.
  remote_input_.Stop();
  BeginShutdown();
  while (!ShutdownDrained()) std::this_thread::sleep_for(5ms);
  WaitForSessionCleanup();
  keyboard_.ReleaseAllRemotePressedKeys("x11_greeter_exit");
  devices_.DestroyDevices();
  devices_.DestroyFactories();
  privacy_.Shutdown();
  SDL_Quit();
  return ready ? 0 : 1;
}

}  // namespace crossdesk
