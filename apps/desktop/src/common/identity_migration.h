#ifndef CROSSDESK_IDENTITY_MIGRATION_H_
#define CROSSDESK_IDENTITY_MIGRATION_H_

#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <string>

#include "credential_cache.h"
#include "server_identity_store.h"
#include "private_file.h"
#include "history_server_endpoint.h"
#include "config_center/SimpleIni.h"

namespace crossdesk::identity_migration {
// This entry point must not construct GuiRuntime or initialize an identity.
struct Request {
  std::string action, server, device;
  bool machine = false;
  bool installed_user = false;
  bool check = false;
};

inline Request Parse(int argc, const char* const* argv) {
  if (argc < 5) throw std::invalid_argument("migration_arguments");
  Request request;
  request.action = argv[2];
  if (request.action != "status" && request.action != "reuse" && request.action != "new")
    throw std::invalid_argument("migration_action");
  bool scope = false;
  for (int i = 3; i < argc; ++i) {
    const std::string option = argv[i];
    if (option == "--check" && !request.check) { request.check = true; continue; }
    if (++i == argc) throw std::invalid_argument("migration_arguments");
    const std::string value = argv[i];
    if (option == "--scope" && !scope &&
        (value == "user" || value == "machine" || value == "installed-user")) {
      scope = true;
      request.machine = value == "machine";
      request.installed_user = value == "installed-user";
    } else if (option == "--server" && request.server.empty() && !value.empty()) request.server = value;
    else if (option == "--device" && request.device.empty() && !value.empty()) request.device = value;
    else throw std::invalid_argument("migration_arguments");
  }
  if (!scope || (request.action == "status" &&
      (!request.server.empty() || !request.device.empty() || request.check)) ||
      (request.action != "status" && (request.server.empty() || request.device.empty())))
    throw std::invalid_argument("migration_arguments");
  return request;
}

inline std::string LegacyCache(const std::string& bytes, bool v3) {
  credential_cache::CacheV2 base{};
  if (v3) {
    if (bytes.size() != sizeof(credential_cache::CacheV3)) throw std::runtime_error("invalid_cache");
    credential_cache::CacheV3 cache{};
    std::memcpy(&cache, bytes.data(), sizeof(cache));
    if (!credential_cache::Valid(cache)) throw std::runtime_error("invalid_cache");
    if (cache.pending_identity[0]) throw std::runtime_error("password_recovery_pending");
    base = cache.base;
  } else {
    if (bytes.size() != sizeof(base)) throw std::runtime_error("invalid_cache");
    std::memcpy(&base, bytes.data(), sizeof(base));
  }
  if (!base.self_hosted_id[0]) return {};
  if (base.self_hosted_id[16]) throw std::runtime_error("invalid_cache");
  const std::string identity(base.self_hosted_id, 16);
  if (!ServerIdentityStore::ValidIdentity(identity)) throw std::runtime_error("invalid_cache");
  return identity;
}

struct Profile {
  ServerIdentityStore identities;
  std::string endpoint;
  bool active = false;

  Profile(const std::string& configuration, ServerIdentityStore store) : identities(std::move(store)) {
    CSimpleIniA ini;
    ini.SetUnicode(true);
    if (ini.LoadData(configuration.data(), configuration.size()) < 0)
      throw std::runtime_error("invalid_configuration");
    active = ini.GetBoolValue("Settings", "enable_self_hosted", false) &&
             !ini.GetBoolValue("Settings", "ip_direct_only", false);
    if (active) {
      const std::string host = ini.GetValue("Settings", "signal_server_host", "");
      const long port = ini.GetLongValue("Settings", "signal_server_port", 0);
      if (host.empty() || port < 1 || port > 65535) throw std::runtime_error("invalid_endpoint");
      endpoint = HistoryServerEndpoint(host, static_cast<int>(port));
      if (endpoint.compare(0, 8, "invalid/") == 0) throw std::runtime_error("invalid_endpoint");
    }
  }
  bool Pending() const { return active && identities.RequiresLegacyConfirmation(endpoint); }
  nlohmann::json Summary() const {
    const auto data = identities.Data();
    const auto choice = data.value("legacy_choices", nlohmann::json::object())
        .value(endpoint, std::string{});
    return {{"server", endpoint}, {"legacy_device", identities.LegacyIdentity().substr(0, 9)},
            {"state", Pending() ? "confirmation_required" :
                !active || choice.empty() ? "not_required" : "choice_saved"},
            {"choice", choice}, {"authentication_attempted", false}};
  }
  void Choose(const Request& request) {
    if (!active || request.server != endpoint || request.device.empty() ||
        request.device != identities.LegacyIdentity().substr(0, 9) ||
        !identities.Get(endpoint).empty()) throw std::runtime_error("migration_target_changed");
    identities.ChooseLegacy(endpoint, request.action == "reuse");
  }
};

inline bool ExistsEntry(const std::filesystem::path& path) {
  std::error_code error;
  const auto status = std::filesystem::symlink_status(path, error);
  if (error && error != std::errc::no_such_file_or_directory)
    throw std::runtime_error("unreadable_profile");
  return status.type() != std::filesystem::file_type::not_found;
}

inline Profile ReadUser(const std::filesystem::path& directory) {
  if (ExistsEntry(directory) &&
      !std::filesystem::is_directory(std::filesystem::symlink_status(directory)))
    throw std::runtime_error("unreadable_profile");
  ServerIdentityStore store;
  const auto table = directory / ServerIdentityStore::kFile;
  std::string legacy;
  const auto v3 = directory / "secure_cache_v3.enc";
  const auto v2 = directory / "secure_cache_v2.enc";
  if (ExistsEntry(v3)) legacy = LegacyCache(private_file::ReadLegacy(v3), true);
  else if (ExistsEntry(v2)) legacy = LegacyCache(private_file::ReadLegacy(v2), false);
  if (ExistsEntry(table)) store = ServerIdentityStore(nlohmann::json::parse(private_file::Read(table, false)));
  else store.PreserveLegacy(legacy);
  const auto config = directory / "config.ini";
  const bool configured = ExistsEntry(config);
  if (!configured && !store.LegacyIdentity().empty())
    throw std::runtime_error("missing_configuration");
  return Profile(configured ? private_file::ReadLegacy(config) : std::string{}, std::move(store));
}
}  // namespace crossdesk::identity_migration
#endif
