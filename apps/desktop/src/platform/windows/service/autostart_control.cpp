#include "platform/windows/service/autostart_control.h"

#include <windows.h>

#include <cstring>
#include <filesystem>

#include "SimpleIni.h"
#include "config_center.h"
#include "path_manager.h"
#include "platform/autostart_backend.h"
#include "platform/single_instance.h"
#include "platform/windows/autostart_task.h"
#include "platform/windows/executable_path.h"
#include "platform/windows/virtual_display/usbmmidd_virtual_display.h"
#include "rd_log.h"
#include "service_host.h"
#include "shared_identity.h"
#include "unattended_config.h"

namespace crossdesk {

bool SupportsServiceAutostart() {
  return platform::kAutostartRequiresElevation;
}

namespace {

enum class StartupChange { enable, disable, migrate_at_install, migrate_in_gui };

bool ApplyServiceAutostart(StartupChange change, std::string& error,
                           const std::function<bool(std::string&)>& attach_gui = {}) {
  error.clear();
  const bool migrate = change == StartupChange::migrate_at_install ||
                       change == StartupChange::migrate_in_gui;
  if (!SupportsServiceAutostart()) {
    if (migrate) return true;
    if (change == StartupChange::enable) {
      error = "Unattended startup requires the installed Release build";
      return false;
    }
  }
  if (!IsAdministratorProcess()) {
    error = "Administrator privileges are required to configure boot startup";
    return false;
  }
  // GUI and CLI use the same operation and command lease. No second GUI
  // executable is launched, and saving settings never stops a current service.
  platform::SingleInstanceGuard command;
  if (command.TryAcquire(platform::InstanceRole::kServiceCli, error) !=
      platform::InstanceResult::kAcquired) {
    if (error.empty()) error = "Another service configuration is in progress";
    return false;
  }
  if (change == StartupChange::disable) {
    // Disarm the host without stopping the lock-screen service used by GUI
    // sessions. A missing service/binary must not prevent disabling startup.
    if (!SetUnattendedEnabled(false))
      error = "Could not save the unattended startup preference";
    else if (!SetCrossDeskServiceAutoStart(false))
      error = "Could not change the Windows service to manual startup";
    else if (!platform::RemoveInstalledAutostart("CrossDesk"))
      error = "Could not remove the user-session login task";
    else
      return true;
    return false;
  }

  std::optional<bool> previous;
  if (!QueryUnattendedPreference(previous)) {
    error = "Could not read the unattended startup preference";
    return false;
  }
  PathManager paths("CrossDesk");
  const auto config = paths.GetCachePath() / "config.ini";
  if (migrate) {
    // A machine-level decision (including a later CLI disable) supersedes the
    // older per-user switch. Only an explicit legacy opt-in promotes a host.
    if (previous == false) {
      if (platform::RemoveInstalledAutostart("CrossDesk")) return true;
      error = "Could not clean up disabled login startup";
      return false;
    }
    if (previous == true) {
      // Only the installed copy owning the boot service may rebind this
      // user's existing logon task after an installer or GUI service repair.
      if (!platform::MigrateInstalledAutostart("CrossDesk", IsServiceAutostartEnabled())) {
        error = "Could not update the existing login entry";
        return false;
      }
      if (ServiceAutostartMatches(true)) return true;
    }
    std::error_code ec;
    if (!std::filesystem::exists(config, ec)) {
      if (!ec) return true;
      error = ec.message();
      return false;
    }
    CSimpleIniA legacy;
    legacy.SetUnicode(true);
    if (legacy.LoadFile(config.c_str()) < 0) {
      error = "Could not read the previous CrossDesk settings";
      return false;
    }
    // SimpleIni's generic boolean reader also accepts truncated or malformed
    // words by their first letter. Enable pre-login access only for a saved true.
    const char* saved = legacy.GetValue("Settings", "enable_autostart", "");
    if (_stricmp(saved, "true") != 0 && std::strcmp(saved, "1") != 0) return true;
  }

  const auto executable = platform::GetAutostartExecutablePath();
  const auto service = platform::SiblingExecutablePath(L"crossdesk_service.exe");
  std::error_code file_error;
  if (executable.empty() || !std::filesystem::is_regular_file(service, file_error) ||
      !std::filesystem::is_regular_file(service.parent_path() / L"crossdesk_session_helper.exe", file_error)) {
    error = "The Windows service or session helper is missing. Repair the installation";
    return false;
  }
  // An old credential cache may need conversion by the GUI. Preserve the
  // user's login opt-in so that login itself can finish the unattended setup.
  if (migrate && !platform::EnableAutostart("CrossDesk", executable)) {
    error = "Could not configure the user-session login task";
    return false;
  }
  platform::SingleInstanceGuard bootstrap_client;
  if (change != StartupChange::migrate_in_gui && !attach_gui && !SharedHostIdentity::GuiPresent() &&
      bootstrap_client.TryAcquire(platform::InstanceRole::kClient, error) !=
          platform::InstanceResult::kAcquired) {
    error = "Enable boot startup from the running GUI settings, or close the GUI first";
    return false;
  }
  DWORD start_type = SERVICE_DEMAND_START;
  const auto registration =
      QueryCrossDeskServiceRegistration(service.wstring(), nullptr, &start_type);
  if (registration == ServiceRegistrationState::query_failed) {
    error = "Could not query Windows service startup configuration";
    return false;
  }
  std::optional<DWORD> previous_version;
  if (!QuerySharedIdentityVersion(previous_version)) {
    error = "Could not read the unattended startup preference";
    return false;
  }
  const bool current = previous_version == 1 &&
                       registration == ServiceRegistrationState::current;
  const ConfigCenter source(config.string(), ConfigCenter::LoadMode::ReadOnly);
  // Older dual-mode installations may have no direct-IP credentials yet.
  if (source.IsIpDirectOnly() || (source.IsIpDirectEnabled() &&
      std::filesystem::exists(paths.GetConfigPath() / "lan" / "password-key", file_error))) {
    try {
      SharedHostIdentity::PrepareLanProfile(paths.GetConfigPath() / "lan");
    } catch (const std::exception& failure) {
      error = failure.what();
      return false;
    }
  }
  std::string initial_snapshot;
  if (!SharedHostIdentity::PrepareInitialSnapshot(paths.GetCachePath(),
          paths.GetConfigPath() / "trusted-devices", source.ExportSharedHostConfig(),
          source.IsIpDirectOnly(), initial_snapshot, error)) return false;
  if (!current && registration != ServiceRegistrationState::not_installed &&
      !StopCrossDeskService(20000)) {
    error = "Could not stop the old service to configure shared identity";
    return false;
  }
  ResolveVirtualDisplayMode();  // Persist the console mode while enabling boot startup.
  const bool update_service = !current || start_type != SERVICE_AUTO_START;
  bool preference_attempted = false;
  const auto finish_setup = [&] {
    // The GUI owns its existing connection until the service and logon task
    // are ready. Its temporary claim is released if first publication fails.
    if (attach_gui && !attach_gui(error)) return false;
    preference_attempted = true;
    if (!SetUnattendedEnabled(true)) {
      error = "Could not save the unattended startup preference";
      return false;
    }
    return SharedHostIdentity::CommitInitialSnapshot(initial_snapshot, error);
  };
  if (update_service && !InstallCrossDeskService(service.wstring(), SERVICE_AUTO_START)) {
    error = "Could not register the Windows service for boot startup";
  } else if (!StartAndWaitForCrossDeskService()) {
    error = "The Windows service did not start or respond";
  } else if (migrate ? finish_setup()
                     : platform::EnableAutostart("CrossDesk", executable, finish_setup)) {
    return true;
  } else if (error.empty()) {
    error = "Could not configure the user-session login task";
  }

  if (preference_attempted && !RestoreUnattendedPreference(previous, previous_version))
    LOG_ERROR("Could not restore the previous unattended startup preference");
  if (update_service && !SetCrossDeskServiceStartType(start_type))
    LOG_ERROR("Could not restore the previous Windows service start type");
  return false;
}

}  // namespace

bool SetServiceAutostart(bool enabled, std::string& error,
                         const std::function<bool(std::string&)>& attach_gui) {
  return ApplyServiceAutostart(enabled ? StartupChange::enable : StartupChange::disable,
                               error, attach_gui);
}

bool MigrateServiceAutostart(bool running_gui, std::string& error) {
  if (ApplyServiceAutostart(running_gui ? StartupChange::migrate_in_gui
                                       : StartupChange::migrate_at_install, error)) return true;
  LOG_WARN("Could not migrate the previous autostart setting: {}", error);
  return false;
}

}  // namespace crossdesk
