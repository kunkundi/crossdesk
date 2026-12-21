#include "device_registration.h"
#include "application/gui_application.h"

#include <Windows.h>
#include <SDL3/SDL.h>

#include "filesystem_utf8.h"
#include "rd_log.h"
#include "unattended_config.h"
#include "unattended_power.h"
#include "shared_identity.h"
#include "platform/windows/winrt_apartment.h"

namespace crossdesk {

int GuiApplication::RunUnattended(void* stop_event, UnattendedPower& power) {
  if (!stop_event || !IsLocalSystemProcess() ||
      !RepairUnattendedDirectory(false) ||
      (!IsUnattendedEnabled() && !SharedHostIdentity::GuiPresent()))
    return 1;
  unattended_host_ = true;
  DWORD session = 0;
  if (!ProcessIdToSessionId(GetCurrentProcessId(), &session) || session == 0)
    return 1;

  path_manager_ = std::make_unique<PathManager>("CrossDesk");
  std::string identity_error;
  shared_identity_ = SharedHostIdentity::AcquireHost(identity_error);
  if (!shared_identity_) {
    LOG_ERROR("Cannot acquire the unattended host identity: {}", identity_error);
    return 1;
  }
  cache_path_ = PathToUtf8(shared_identity_->CachePath());
  const auto log_directory = UnattendedLogPath();
  if (log_directory.empty()) return 1;
  exec_log_path_ = log_directory;
  dll_log_path_ = PathToUtf8(exec_log_path_);
  InitializeLogger();
  LOG_INFO("Unattended host initialized in session {}", session);
  // Reconnect starts WGC on this main thread, whereas the first unlock can
  // start it on the capture recovery thread. Both need their own WinRT scope.
  ScopedWinRtApartment apartment;
  if (!apartment.ready()) return 1;
  config_center_ = std::make_unique<ConfigCenter>(shared_identity_->CachePath() / "config.ini");
  InitializeTrustedDevices(shared_identity_->TrustedDevicesPath());
  // The registration belongs to this host even when the GUI is attached.
  // Advertising the protocol does not opt the machine into unattended power.
  power_endpoint_ = trusted_devices_ != nullptr;
  if (config_center_->SetPrivacyScreen(false) != 0 ||
      config_center_->SetSaveRemotePreviews(false) != 0)
    return 1;
  if (!InitializeSettings()) return 1;

  // The transport and device controllers do not need a Slint window, an SDL
  // video driver, a tray icon, or a logged-in user's audio/clipboard session.
  if (!SDL_Init(SDL_INIT_EVENTS)) return 1;
  devices_.Initialize();
  local_host_ = std::make_shared<LocalHostChannel>(true);
  ULONGLONG next_heartbeat = 0;
  ULONGLONG next_status_check = 0;
  ULONGLONG next_status_heartbeat = 0;
  bool published_online = false;
  bool published_server_restarting = false;
  std::string published_identity;
  ULONGLONG next_peer_attempt = 0;
  ULONGLONG next_lan_check = 0;
  while (WaitForSingleObject(stop_event, 16) == WAIT_TIMEOUT) {
    HandleSessionCleanup();
    HandlePasswordChangeResult();
    HandleCredentialRecovery();
    TickServerSwitch();
    TickLocalHost();
    TickDeviceCli();
    const auto now = GetTickCount64();
    if (now >= next_lan_check) {
      next_lan_check = now + 1000;
      const bool enabled = config_center_->IsIpDirectEnabled() && IsUnattendedEnabled();
      if (!enabled && lan_ && !lan_stopping_) {
        lan_stopping_ = true;
        lan_->Stop();
      } else if (enabled && !lan_stopping_) {
        const bool accept = !local_gui_ready_ && !SharedHostIdentity::GuiPresent() &&
                            !UpdateMaintenanceActive();
        try {
          if (accept && !lan_ && std::filesystem::exists(LanDirectory() / "identity.json"))
            InitializeLan();
          if (lan_) lan_->SetAccepting(accept);
        } catch (const std::exception& failure) {
          LOG_WARN("Cannot resume unattended LAN listener: {}", failure.what());
        }
      }
    }
    TickLan();
    if (power_endpoint_) power_.Tick(PowerContext());
    if (IdConnectionsAllowed() && !HasRegistration() && now >= next_peer_attempt) {
      next_peer_attempt = now + 3000;
      if (CreateConnectionPeer() != 0) CloseConnectionPeer();
    }
    if (power.ConsumeResume()) {
      devices_.OnSystemResume();
      if (HasRegistration() && IdConnectionsAllowed() &&
          !peer_events_->Login().IdentityRejected()) {
        signal_retry_at_ = {};
        registration_.load()->Resume();
      }
    }
    TickSignalReconnect();
    TickControllerTrust();
    // The GUI owns presence/announcement subscriptions on this transport.
    // Publishing an empty headless subscription would replace its device list.
    HandleScreenLock();
    HandleWindowsServiceIntegration();
    devices_.UpdateInteractions();
    ShareLocalCursorState();
    if (now >= next_heartbeat) {
      power.SignalHeartbeat();
      next_heartbeat = now + 1000;
    }
    if (now >= next_status_check) {
      next_status_check = now + 250;
      const bool online = signal_connected_.load();
      const bool server_restarting = !online && signal_status_ == MiniRtcSignalServerRestarting;
      const auto identity = settings_.ActiveIdentity();
      if (now >= next_status_heartbeat || online != published_online ||
          server_restarting != published_server_restarting ||
          identity != published_identity) {
        std::string diagnostic;
        if (WriteUnattendedStatus(identity, online, session, &diagnostic, server_restarting)) {
          published_online = online;
          published_server_restarting = server_restarting;
          published_identity = identity;
          // The CLI expires samples at ten seconds and also checks the PID.
          next_status_heartbeat = now + 5000;
          if (!diagnostic.empty())
            LOG_WARN("Repaired machine identity directory permissions: {}", diagnostic);
        } else {
          next_status_check = now + 1000;
          LOG_WARN("Could not publish unattended host status: {}", diagnostic);
        }
      }
    }
    // Pump native device messages without constructing an application window.
    MSG message{};
    for (unsigned count = 0;
         count < 64 && PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE); ++count) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
  }

  // Quiesce network callbacks before destroying the controllers they use.
  remote_input_.Stop();
  BeginShutdown();
  while (!ShutdownDrained()) Sleep(5);
  lan_.reset();
  WaitForSessionCleanup();
  local_host_.reset();
  keyboard_.ReleaseAllRemotePressedKeys("unattended_host_exit");
  devices_.DestroyDevices();
  devices_.DestroyFactories();
  privacy_.Shutdown();
  HandleScreenLock();
  WriteUnattendedStatus(settings_.ActiveIdentity(), false, session);
  SDL_Quit();
  return 0;
}
}  // namespace crossdesk
