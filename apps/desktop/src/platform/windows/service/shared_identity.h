/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-08
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SHARED_IDENTITY_H_
#define _SHARED_IDENTITY_H_

#include <windows.h>

#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace crossdesk {

// Credential snapshots live in the administrator/SYSTEM-only machine root.
// Each process imports them into its own user-only identity store. SYSTEM
// or a standalone GUI can take the exclusive network lease. The GUI marker records its role.
class SharedHostIdentity {
 public:
  ~SharedHostIdentity();
  static bool Configured();
  struct StoredStatus {
    std::string config;
    std::map<std::string, std::string> device_ids;
    bool password_pending = false;
  };
  static StoredStatus ReadStoredStatus();
  // No passwords or per-user target bindings belong to this machine grant.
  // Missing or disabled = empty string. Storage/validation failures = nullopt.
  static std::optional<std::string> ReadPowerGrant(const std::string& owner);
  static bool SetPowerEnabled(const std::string& owner, bool enabled);
  static bool GuiPresent(bool* owns_registration = nullptr);
  bool OwnsRegistration() const { return lease_ != INVALID_HANDLE_VALUE; }
  static std::filesystem::path LanDirectory();
  static std::shared_ptr<void> ClaimLanListeners();
  static std::string ReadLanFile(const std::filesystem::path& path);
  static void WriteLanFile(const std::filesystem::path& path, const std::string& data);
  static void PrepareLanProfile(const std::filesystem::path& source);
  // An empty initial snapshot means the existing machine identity was validated.
  // The service command lease serializes preparation and first publication.
  static bool PrepareInitialSnapshot(const std::filesystem::path& cache,
                                     const std::filesystem::path& trusted_devices,
                                     const std::string& host_config, bool ip_only, std::string& snapshot,
                                     std::string& error);
  static bool CommitInitialSnapshot(const std::string& snapshot, std::string& error);
  static std::unique_ptr<SharedHostIdentity> AttachGui(
      const std::filesystem::path& cache,
      const std::filesystem::path& trusted_devices, bool import_existing,
      std::string& error, bool& retryable);
  static std::unique_ptr<SharedHostIdentity> AcquireHost(std::string& error);

  bool Publish(const std::string& host_config, std::string& error);
  const std::string& HostConfig() const { return host_config_; }
  const std::filesystem::path& CachePath() const { return cache_; }
  const std::filesystem::path& TrustedDevicesPath() const { return trusted_; }

 private:
  SharedHostIdentity(std::filesystem::path cache, std::filesystem::path trusted,
                     HANDLE lease, bool gui);
  void Import();
  std::string SerializeSnapshot(const std::string& configuration) const;
  std::filesystem::path cache_, trusted_;
  HANDLE lease_ = INVALID_HANDLE_VALUE;
  bool gui_ = false;
  bool lan_bootstrap_ = false;
  std::string host_config_;
  std::mutex mutex_;
};

}  // namespace crossdesk

#endif
