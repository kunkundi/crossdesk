/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-20
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _UPDATE_PLATFORM_H_
#define _UPDATE_PLATFORM_H_

#include "updater/update_core.h"
#include <memory>
#ifdef _WIN32
#include <stdexcept>
#endif
#include <vector>

namespace crossdesk::updater {
#ifdef _WIN32
class FileInstallFailure : public std::runtime_error {
 public:
  static constexpr int install_failed = 43;
  static constexpr int restore_failed = 44;
  explicit FileInstallFailure(int code) : std::runtime_error(code == restore_failed
      ? "Windows could not restore all CrossDesk files. Run the full installer in the original directory."
      : "Windows could not replace the CrossDesk files. Close other copies, check disk space and retry."),
      exit_code(code) {}
  const int exit_code;
};

class ServiceUpgradeIncomplete : public std::runtime_error {
 public:
  // The Windows installer returns this code after copying the application.
  static constexpr int exit_code = 42;
  explicit ServiceUpgradeIncomplete(const fs::path& application) : std::runtime_error(
      "Windows service upgrade incomplete. Double-click the following file and approve "
      "the administrator prompt to repair and verify the service:\n" +
      PathUtf8(application.parent_path() / "Repair-CrossDesk-Service.cmd")) {}
};
#endif
fs::path ExecutablePath();
fs::path HelperPath(const fs::path& application);
bool SupportedInstallation(const fs::path& application);
bool IsPrivileged();
bool OwnedJobDirectory(const fs::path& job);
void Launch(const fs::path& executable, const std::vector<std::string>& arguments);
#ifdef _WIN32
int Run(const fs::path& executable, const std::vector<std::string>& arguments,
        bool elevate = false);
void InstallPackage(const fs::path& package, const fs::path& application);
void RestoreServices();
#else
// Only explicit helper outcomes permit a restart. Other exit codes (including
// signals and errors from the authorization tool) leave installation state unknown.
enum class InstallResult {
  kInstalled = 0,
  kNotStarted = 45,
  kVerifiedAfterFailure = 46,
  kRepairRequired = 47
};
int Run(const fs::path& executable, const std::vector<std::string>& arguments,
        std::string* output = nullptr);
bool InstalledExecutable(const fs::path& path);
InstallResult InstallPackage(const fs::path& package, const fs::path& application,
                             const Artifact& artifact);
void NotifyRepairRequired(const std::string& message);
#endif
int RunElevated(const fs::path& executable, const fs::path& job);
void WaitForApplicationExit(const fs::path& application);
std::vector<std::string> RestartArguments();
void Restart(const fs::path& application, const std::vector<std::string>& arguments);
// Pin relocated helper files against changes during elevation (Windows).
std::shared_ptr<void> PinHelper(const fs::path& helper);

class MaintenanceLock {
 public:
  explicit MaintenanceLock(const fs::path& application);
  ~MaintenanceLock();
  MaintenanceLock(const MaintenanceLock&) = delete;
  MaintenanceLock& operator=(const MaintenanceLock&) = delete;
 private:
  std::intptr_t handle_ = -1;
#ifndef _WIN32
  int status_reader_ = -1;
#endif
};
bool MaintenanceActive(const fs::path& application);
}  // namespace crossdesk::updater

#endif
