#include "app/identity_migration.h"
#include "common/identity_migration.h"
#include "path_manager.h"
#include "platform/path_backend.h"
#include "platform/single_instance.h"
#include <iostream>
#ifdef _WIN32
#include <cstdio>
#include <windows.h>
#include "platform/windows/service/shared_identity.h"
#include "platform/windows/service/unattended_security.h"
#endif

namespace crossdesk {
#ifdef _WIN32
namespace {
// An elevated installer must not follow user-controlled paths with admin rights.
class UserProfileToken {
 public:
  UserProfileToken() {
    if (!IsAdministratorProcess()) return;
    HANDLE process = nullptr;
    DWORD sid[SECURITY_MAX_SID_SIZE / sizeof(DWORD)]{};
    DWORD size = sizeof(sid);
    SID_AND_ATTRIBUTES disabled{sid, 0};
    const bool made = CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, sid, &size) &&
        OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY, &process) &&
        CreateRestrictedToken(process, DISABLE_MAX_PRIVILEGE, 1, &disabled, 0, nullptr,
                              0, nullptr, &token_);
    if (process) CloseHandle(process);
    if (!made || !ImpersonateLoggedOnUser(token_)) {
      if (token_) CloseHandle(token_);
      token_ = nullptr;
      throw std::runtime_error("cannot_restrict_user_profile_access");
    }
  }
  ~UserProfileToken() { if (token_) { RevertToSelf(); CloseHandle(token_); } }
  UserProfileToken(const UserProfileToken&) = delete;
  UserProfileToken& operator=(const UserProfileToken&) = delete;
 private:
  HANDLE token_ = nullptr;
};
}
#endif
int HandleIdentityMigration(int argc, char* argv[]) {
  using namespace crossdesk;
#ifdef _WIN32
  // Keep installer/pipe output redirected; do not allocate a visible console.
  const auto output = GetStdHandle(STD_OUTPUT_HANDLE);
  if ((!output || output == INVALID_HANDLE_VALUE) && AttachConsole(ATTACH_PARENT_PROCESS)) {
    FILE* stream = nullptr;
    freopen_s(&stream, "CONOUT$", "w", stdout);
    SetConsoleOutputCP(CP_UTF8);
  }
#endif
  const auto error = [](const char* code, int result) {
    std::cout << nlohmann::json{{"error", code}}.dump() << '\n';
    return result;
  };
  try {
    const auto request = identity_migration::Parse(argc, argv);
    const bool write = request.action != "status" && !request.check;
    platform::SingleInstanceGuard launcher, client;
    if (write) {
      std::string reason;
      if (launcher.TryAcquire(platform::InstanceRole::kLauncher, reason) != platform::InstanceResult::kAcquired ||
          client.TryAcquire(platform::InstanceRole::kClient, reason) != platform::InstanceResult::kAcquired)
        return error("close_crossdesk_and_its_supervisor", 4);
    }
    if (request.machine) {
#ifdef _WIN32
      if (!IsAdministratorProcess() && !IsLocalSystemProcess()) return error("administrator_required", 5);
      const auto snapshot = SharedHostIdentity::MigrationSnapshot();
      if (snapshot.is_null()) {
        if (request.action != "status") return error("machine_profile_missing", 1);
        std::cout << nlohmann::json{{"state", "not_required"}}.dump() << '\n';
        return 0;
      }
      identity_migration::Profile profile(snapshot.at("host_config").get<std::string>(),
          ServerIdentityStore(snapshot.at("server_identities")));
      if (request.action != "status") {
        profile.Choose(request);
        if (write) SharedHostIdentity::ChooseLegacyMigration(snapshot, request.server,
            request.device, request.action == "reuse");
      }
      auto summary = profile.Summary();
      if (request.check) summary["state"] = "choice_validated_not_saved";
      summary["written"] = write;
      std::cout << summary.dump() << '\n';
      return profile.Pending() ? 3 : 0;
#else
      return error("machine_scope_requires_windows", 2);
#endif
    }
#ifdef _WIN32
    if (IsLocalSystemProcess()) return error("user_scope_requires_original_user", 6);
    UserProfileToken user_access;
#else
    if (request.installed_user) return error("installed_user_scope_requires_windows", 2);
#endif
    PathManager paths("CrossDesk");
    const auto directory = request.installed_user
        ? platform::GetCachePath("CrossDesk") : paths.GetCachePath();
    if (!directory.is_absolute()) return error("profile_directory_unavailable", 1);
    auto profile = identity_migration::ReadUser(directory);
    if (request.action != "status") {
      profile.Choose(request);
      if (write) {
        if (!std::filesystem::is_directory(std::filesystem::symlink_status(directory)))
          return error("invalid_profile_directory", 1);
        private_file::Write(directory / ServerIdentityStore::kFile, profile.identities.Data().dump());
      }
    }
    auto summary = profile.Summary();
    if (request.check) summary["state"] = "choice_validated_not_saved";
    summary["written"] = write;
    std::cout << summary.dump() << '\n';
    return profile.Pending() ? 3 : 0;
  } catch (const std::invalid_argument&) {
    return error("usage: --identity-migration status|reuse|new --scope user|installed-user|machine [--server ENDPOINT --device OLD_ID] [--check]", 2);
  } catch (const std::exception& failure) {
    // Parsing failures may contain credentials in what(); never print them.
    const std::string message = failure.what();
    for (const char* safe : {"invalid_cache", "password_recovery_pending", "invalid_endpoint",
         "missing_configuration", "invalid_configuration", "migration_target_changed", "unreadable_profile",
         "cannot_restrict_user_profile_access"})
      if (message == safe) return error(safe, 1);
    if (message == "Stop the service before choosing a migration" ||
        message == "Close the GUI before choosing a migration" || message == "Machine identity is in use")
      return error("stop_service_and_close_gui_before_migration", 4);
    return error("migration_failed_check_profile_permissions_and_target", 1);
  }
}
}  // namespace crossdesk
