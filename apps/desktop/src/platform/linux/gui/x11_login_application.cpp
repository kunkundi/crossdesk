#include "application/gui_application.h"

#include <SDL3/SDL.h>
#include <nlohmann/json.hpp>
#include <sysexits.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <thread>
#include <vector>

#include "filesystem_utf8.h"
#include "platform/autostart_backend.h"
#include "platform/single_instance.h"
#include "platform/linux/x11_greeter.h"
#include "platform/linux/x11_session.h"
#include "rd_log.h"
#include "screen_lock.h"

namespace crossdesk {

// Compare the public identity and admission policy loaded by the two
// processes. Neither a connection password nor a private key goes over IPC.
std::string GuiApplication::X11LoginBinding() {
  if (!trusted_devices_ || !IdConnectionsAllowed() || settings_.HasPendingPasswordChange() ||
      !config_center_->GetProxySettings().credential.empty() ||
      !platform::InstalledLoginAutostart())
    return {};
  const auto identity = settings_.ActiveIdentity();
  if (!ServerIdentities::Valid(identity)) return {};
  const bool restricted = config_center_->IsTrustedDevicesOnly();
  auto binding = nlohmann::json::array({config_center_->ActiveServer().Key(), identity.substr(0, 9),
                                        trusted_devices_->PublicKey(), restricted});
  if (restricted) {
    for (const auto& device : trusted_devices_->List()) binding.push_back(device.public_key);
  }
  return binding.dump();
}

void GuiApplication::SyncX11Desktop(bool stopping) {
  if (!x11_desktop_) return;
  const auto now = std::chrono::steady_clock::now();
  stopping = stopping || !x11_desktop_->Running();
  if (!stopping && now >= x11_binding_check_) {
    x11_binding_check_ = now + std::chrono::seconds(1);
    stopping = !x11_desktop_->Matches(X11LoginBinding());
  }
  if (!stopping && !x11_desktop_->Changed()) return;

  // Only the GUI has the user's session bus. Count the service's viewers
  // alongside LAN controllers for the normal last-disconnect lock policy.
  // Join before reading the final list, including very short connections.
  const bool lock_on_exit =
      stopping && x11_desktop_->Stop() && config_center_->IsLockOnDisconnect();
  auto ids = x11_desktop_->Controllers();
  {
    std::unique_lock lock(connection_status_mutex_);
    for (const auto& id : ids) disconnect_lock_.Connected(id);
    for (const auto& id : x11_controllers_) {
      if (std::find(ids.begin(), ids.end(), id) == ids.end())
        disconnect_lock_.Disconnected(id, false);
    }
    if (stopping) {
      for (const auto& id : ids) disconnect_lock_.Disconnected(id, lock_on_exit);
      ids.clear();
    }
  }
  x11_controllers_ = std::move(ids);
  if (stopping) {
    x11_desktop_.reset();
  } else if (auto request = x11_desktop_->TakeLockRequest()) {
    // Recheck the current desktop and LAN controllers after the potentially
    // blocking D-Bus query. Only this GUI owns the interactive session bus.
    const bool locked = x11_desktop_->CanLock(*request) &&
                        QueryScreenLock() == ScreenLockState::locked;
    bool accepted = false;
    {
      std::unique_lock lock(connection_status_mutex_);
      if (x11_controllers_.size() == 1 && disconnect_lock_.IsOnlyController(x11_controllers_[0]) &&
          !config_center_->IsLockOnDisconnect() && x11_desktop_->CanLock(*request)) {
        accepted = locked || LockScreen();
      }
    }
    x11_desktop_->ReplyLock(*request, accepted);
  }
  incoming_controllers_changed_ = true;
}

// Socket activation starts the persistent network endpoint as the enrolled
// account. The display manager gets a frame buffer and device commands only.
int GuiApplication::ServeX11LoginProfile() {
  try {
    const char* runtime = std::getenv("RUNTIME_DIRECTORY");
    if (!runtime || !*runtime || !X11Greeter::AuthorizedPeer(STDIN_FILENO)) return EX_NOPERM;
    platform::SingleInstanceGuard lease;
    std::string error;
    if (lease.TryAcquire(platform::InstanceRole::kClient, error) !=
        platform::InstanceResult::kAcquired)
      return EX_TEMPFAIL;
    device_cli_only_ = true;
    path_manager_ = std::make_unique<PathManager>("CrossDesk");
    const auto cache = path_manager_->GetCachePath();
    cache_path_ = PathToUtf8(cache);
    if (!std::filesystem::is_regular_file(cache / "config.ini")) return EX_CONFIG;
    config_center_ =
        std::make_unique<ConfigCenter>(cache / "config.ini", ConfigCenter::LoadMode::ReadOnly);
    if (!settings_.LoadDeviceStatus()) return EX_CONFIG;
    const auto identity = settings_.ActiveIdentity();
    trusted_devices_ = std::make_unique<TrustedDevices>(
        path_manager_->GetConfigPath() / "trusted-devices", cache, /*require_existing=*/true);
    const auto binding = X11LoginBinding();
    if (binding.empty()) return EX_CONFIG;
    const auto profile = config_center_->ExportSharedHostConfig(false, false);
    // Only the snapshot needs the desktop's lease. In particular, don't
    // hold it while waiting for the greeter to open its X display.
    lease.Release();

    // Signaling may write credentials and history. Keep those updates in
    // the service's private runtime directory, separate from the live GUI.
    if (setenv("XDG_CACHE_HOME", runtime, 1) || setenv("XDG_CONFIG_HOME", runtime, 1))
      return EX_CONFIG;
    X11Greeter session;
    X11SessionHost bridge(session);
    if (!bridge.Open(binding)) return EX_TEMPFAIL;
    auto host = std::make_unique<GuiApplication>();
    host->x11_host_ = &bridge;
    host->greeter_ = &session;
    host->unattended_host_ = true;
    host->path_manager_ = std::make_unique<PathManager>("CrossDesk");
    host->exec_log_path_ = host->path_manager_->GetLogPath();
    host->dll_log_path_ = PathToUtf8(host->exec_log_path_);
    host->InitializeLogger();
    const auto local = host->path_manager_->GetCachePath();
    if (!host->path_manager_->CreateDirectories(local)) return EX_TEMPFAIL;
    host->cache_path_ = PathToUtf8(local);
    host->config_center_ = std::make_unique<ConfigCenter>(local / "config.ini");
    host->trusted_devices_ = std::move(trusted_devices_);
    if (host->config_center_->ApplySharedHostConfig(profile, nullptr, true) ||
        host->config_center_->SetLockOnDisconnect(false) || !host->InitializeSettings() ||
        !host->settings_.ApplyHostIdentity(identity, host->config_center_->IsSelfHosted()))
      return EX_TEMPFAIL;
    return host->RunX11Host(session);
  } catch (const std::exception&) {
    std::cerr << "Cannot initialize the shared X11 login host.\n";
    return EX_CONFIG;
  }
}

int GuiApplication::RunX11Login(const X11Greeter& greeter) {
  unattended_host_ = true;
  greeter_ = &greeter;
  try {
    path_manager_ = std::make_unique<PathManager>("CrossDesk");
    exec_log_path_ = path_manager_->GetLogPath();
    dll_log_path_ = PathToUtf8(exec_log_path_);
    InitializeLogger();
    if (std::getenv("CROSSDESK_X11_SHARED")) return RunX11GreeterAgent(greeter);
    // A manually provisioned greeter has an independent identity. There
    // is no enrolled desktop account to which it can transfer control.
    const auto cache = path_manager_->GetCachePath();
    cache_path_ = PathToUtf8(cache);
    const auto config = cache / "config.ini";
    if (!std::filesystem::is_regular_file(config)) {
      LOG_ERROR("Missing X11 login profile. Configure it with crossdesk-x11-login.");
      return EX_CONFIG;
    }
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
  } catch (const std::exception&) {
    std::cerr << "Cannot load the X11 login profile. Configure it with crossdesk-x11-login.\n";
    return EX_CONFIG;
  }
  return RunX11Host(greeter);
}

int GuiApplication::RunX11Host(const X11Greeter& session) {
  using namespace std::chrono_literals;
  if (!session.Active() || !SDL_Init(SDL_INIT_EVENTS)) return 1;
  devices_.Initialize();
  const bool ready = devices_.EnsureCaptureReady() == 0;
  auto next_attempt = std::chrono::steady_clock::now();
  auto deadline = std::chrono::steady_clock::time_point{};
  enum class Phase { Greeter, Waiting, Desktop };
  auto phase = Phase::Greeter;
  std::optional<PendingDisconnectLock> forwarded_lock;
  // Only viewers authorized on the greeter can keep the peer alive.
  // An ID may reconnect while the desktop is still opening.
  decltype(controller_connection_epochs_) greeter_viewers;
  // Caller holds connection_status_mutex_.
  const auto current = [this](const std::string& id, uint64_t epoch) {
    const auto it = controller_connection_epochs_.find(id);
    return it != controller_connection_epochs_.end() && it->second == epoch;
  };
  const auto sync_viewers = [&](Phase stage) {
    std::erase_if(greeter_viewers, [this](const auto& viewer) {
      return !IsAuthorizedController(viewer.first);
    });
    std::shared_lock lock(connection_status_mutex_);
    std::erase_if(greeter_viewers, [&](const auto& viewer) {
      return !current(viewer.first, viewer.second);
    });
    if (stage != Phase::Waiting) {
      for (const auto& [id, epoch] : greeter_viewers) {
        if (stage == Phase::Greeter) remote_input_.Disconnect(id, /*reset_display=*/false);
        else remote_input_.Connect(id);
      }
    }
    return !greeter_viewers.empty();
  };
  while (ready) {
    SDL_Event event;
    bool quit = false;
    while (SDL_PollEvent(&event)) {
      if (event.type == SDL_EVENT_QUIT) quit = true;
    }
    if (quit) break;
    const auto now = std::chrono::steady_clock::now();
    if (!x11_host_) {
      if (!session.Active()) break;
      TickDeviceCli();
    } else {
      std::vector<std::string> disconnect;
      if (phase != Phase::Waiting && !x11_host_->Pump(disconnect)) {
        // Revoke both directions before accepting the new agent, including
        // queued input and held key/button state. Keep the RTC peer alive.
        x11_host_->Detach();
        if (phase == Phase::Desktop) break;
        {
          std::shared_lock lock(connection_status_mutex_);
          greeter_viewers = controller_connection_epochs_;
        }
        if (!sync_viewers(Phase::Greeter)) break;
        remote_input_.WaitIdle();
        deadline = now + X11SessionHost::kDesktopTimeout;
        phase = Phase::Waiting;
        RefreshHostCapabilities();
        LOG_INFO("X11 login ended, waiting for the enrolled desktop");
      }
      for (const auto& id : disconnect) CloseServerController(id);
      // Without an existing viewer the ordinary desktop takes registration
      // back, including full clipboard, audio and file-transfer support.
      if (phase == Phase::Waiting) {
        if (!sync_viewers(Phase::Waiting)) break;
        if (now >= deadline || !session.CanWaitForDesktop()) {
          LOG_INFO("X11 desktop handoff cancelled: {}",
                   now >= deadline ? "timeout" : "session changed");
          break;
        }
        const auto result = x11_host_->AcceptDesktop();
        if (result == X11SessionHost::DesktopResult::Rejected) {
          LOG_WARN("X11 desktop handoff rejected: could not validate the desktop agent");
          break;
        }
        if (result == X11SessionHost::DesktopResult::Attached) {
          if (!sync_viewers(Phase::Desktop)) break;
          phase = Phase::Desktop;
          LOG_INFO("X11 desktop attached to the existing RTC connection");
        }
      }
      if (phase == Phase::Desktop) {
        auto ids = ConnectedControllers();
        std::erase_if(ids, [this](const auto& id) { return !IsAuthorizedController(id); });
        std::sort(ids.begin(), ids.end());
        if (ids.empty() || !x11_host_->Publish(signal_connected_.load(), ids)) break;
        // Keep pumping video and input while the GUI talks to its lock
        // service. Never reply to a new connection reusing the same ID.
        std::optional<PendingDisconnectLock> request;
        auto result = x11_host_->TakeLockResult();
        {
          std::unique_lock lock(connection_status_mutex_);
          request = std::exchange(pending_disconnect_lock_, std::nullopt);
          if (request && !current(request->id, request->epoch)) request.reset();
          if (forwarded_lock && !current(forwarded_lock->id, forwarded_lock->epoch))
            forwarded_lock.reset();
          if (forwarded_lock && now >= forwarded_lock->deadline + 5s) result = false;
        }
        if (forwarded_lock && result) {
          SendDisconnectLockResult(forwarded_lock->id, forwarded_lock->request, *result);
          forwarded_lock.reset();
        }
        if (request) {
          if (!forwarded_lock && x11_host_->RequestLock(request->id, request->deadline))
            forwarded_lock = std::move(request);
          else
            SendDisconnectLockResult(request->id, request->request, false);
        }
      }
    }
    HandleSessionCleanup();
    if (!HasRegistration() && now >= next_attempt) {
      next_attempt = now + 3s;
      if (CreateConnectionPeer() != 0) CloseConnectionPeer();
    }
    TickSignalReconnect();
    TickControllerTrust();
    devices_.UpdateInteractions();
    // SyncDisplayInfo runs in UpdateInteractions. Publish the new layout
    // only after that snapshot is current, including equal-size rearrangements.
    if (x11_host_ && phase != Phase::Waiting) {
      // Before login there's no desktop to publish viewer changes to.
      // Notify existing viewers when their shared display becomes fixed/free.
      const bool viewers_changed = incoming_controllers_changed_.exchange(false);
      if (x11_host_->TakeHostInfoChange() || viewers_changed) RefreshHostCapabilities();
    }
    if (x11_host_) RetryX11HostInformation();
    if (!x11_host_) ShareLocalCursorState();
    // An attached agent already waits for frames in Pump().
    if (!x11_host_ || phase == Phase::Waiting) std::this_thread::sleep_for(16ms);
  }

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
