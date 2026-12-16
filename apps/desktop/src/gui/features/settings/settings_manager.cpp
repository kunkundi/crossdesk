#include "history_server_endpoint.h"
#include "features/settings/settings_manager.h"

#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <system_error>
#include <thread>

#if defined(_WIN32)
#include <io.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "credential_store.h"
#include "common/filesystem_utf8.h"
#include "common/private_file.h"
#include "localization.h"
#include "features/gallery/gallery_workspace.h"
#include "signal_server_settings.h"
#include "network/lan/lan_identity.h"
#include "rd_log.h"
#include "runtime/gui_runtime.h"

namespace crossdesk {
namespace {

#if defined(__linux__) && !defined(__OHOS__)
bool RestrictCachePermissions(const std::filesystem::path &path,
                              bool directory = false) {
  const int flags = O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK |
                    (directory ? O_DIRECTORY : 0);
  const int fd = open(path.c_str(), flags);
  if (fd < 0 && errno == ENOENT) return true;
  int error = fd < 0 ? errno : 0;
  if (fd >= 0) {
    struct stat info {};
    if (fstat(fd, &info) != 0) {
      error = errno;
    } else if (info.st_uid != geteuid() ||
               (directory ? !S_ISDIR(info.st_mode) : !S_ISREG(info.st_mode))) {
      error = EPERM;
    } else {
      const mode_t mode = directory ? 0700 : 0600;
      if ((info.st_mode & 07777) != mode && fchmod(fd, mode) != 0)
        error = errno;
    }
    close(fd);
  }
  if (error) {
    LOG_WARN("Cannot restrict credential cache permissions: {}",
             std::error_code(error, std::generic_category()).message());
  }
  return error == 0;
}
#endif

#if defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
constexpr const char *kCredentialCacheNames[] = {
    "secure_cache_v3.enc", "secure_cache_v2.enc", "secure_cache.enc"};

[[noreturn]] void CacheReadError(const std::filesystem::path &path, int error) {
  const std::system_error failure(
      error, std::generic_category(),
      "Cannot read credential cache; existing data was kept: " + path.string());
  LOG_ERROR("{}", failure.what());
  throw failure;
}

bool ReadCredentialCache(const std::filesystem::path &path, void *data,
                         size_t size) {
  const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
  if (fd < 0) {
    if (errno == ENOENT) return false;
    CacheReadError(path, errno);
  }
  struct stat info {};
  if (fstat(fd, &info) != 0) {
    const int error = errno;
    close(fd);
    CacheReadError(path, error);
  }
  if (!S_ISREG(info.st_mode)) {
    close(fd);
    CacheReadError(path, EINVAL);
  }
  size_t received = 0;
  while (received < size) {
    const auto count =
        read(fd, static_cast<char *>(data) + received, size - received);
    if (count < 0) {
      if (errno == EINTR) continue;
      const int error = errno;
      close(fd);
      CacheReadError(path, error);
    }
    if (count == 0) break;
    received += static_cast<size_t>(count);
  }
  close(fd);
  return received == size;
}

bool HasExistingCredentialCache(const std::filesystem::path &directory) {
  for (const char *name : kCredentialCacheNames) {
    const auto path = directory / name;
    struct stat info {};
    if (lstat(path.c_str(), &info) == 0) return true;
    if (errno != ENOENT) CacheReadError(path, errno);
  }
  return false;
}
#endif

template <size_t Size>
void CopyString(char (&destination)[Size], const char *source) {
  static_assert(Size > 0);
  std::memset(destination, 0, Size);
  if (source) {
    std::strncpy(destination, source, Size - 1);
  }
}

std::filesystem::path TemporaryPathFor(
    const std::filesystem::path &target) {
  const auto timestamp = std::chrono::steady_clock::now()
                             .time_since_epoch()
                             .count();
  const auto thread_id =
      std::hash<std::thread::id>{}(std::this_thread::get_id());
  std::filesystem::path temporary = target;
  temporary += ".tmp-" + std::to_string(timestamp) + "-" +
               std::to_string(thread_id);
  return temporary;
}

bool FlushFileToDisk(FILE *file) {
  if (!file || std::fflush(file) != 0) {
    return false;
  }
#if defined(_WIN32)
  return _commit(_fileno(file)) == 0;
#else
  return fsync(fileno(file)) == 0;
#endif
}

bool ReplaceFileAtomically(const std::filesystem::path &temporary,
                           const std::filesystem::path &target) {
#if defined(_WIN32)
  return MoveFileExW(temporary.c_str(), target.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
  if (::rename(temporary.c_str(), target.c_str()) != 0) {
    return false;
  }

  const std::filesystem::path parent = target.parent_path().empty()
                                           ? std::filesystem::path(".")
                                           : target.parent_path();
  int directory_flags = O_RDONLY;
#if defined(O_DIRECTORY)
  directory_flags |= O_DIRECTORY;
#endif
  const int directory = open(parent.c_str(), directory_flags);
  if (directory >= 0) {
    const bool synced = fsync(directory) == 0;
    close(directory);
    return synced;
  }
  return false;
#endif
}

bool WriteFileAtomically(const std::filesystem::path &target,
                         const void *data, size_t size) {
  std::error_code ec;
  const std::filesystem::path parent = target.parent_path();
  if (!parent.empty()) {
    std::filesystem::create_directories(parent, ec);
    if (ec) {
      return false;
    }
#if defined(__linux__) && !defined(__OHOS__)
    if (!RestrictCachePermissions(parent, true)) return false;
#endif
  }

#if defined(__linux__) && !defined(__OHOS__)
  // Never adopt another user's file or replace a link while saving credentials.
  struct stat previous {};
  if (lstat(target.c_str(), &previous) == 0) {
    if (!S_ISREG(previous.st_mode) || previous.st_uid != geteuid()) return false;
  } else if (errno != ENOENT) {
    return false;
  }
#endif

  const std::filesystem::path temporary = TemporaryPathFor(target);
#if defined(_WIN32)
  FILE *file = _wfopen(temporary.c_str(), L"wb");
#elif defined(__linux__) && !defined(__OHOS__)
  // Set permissions before writing any secret, including under umask(0000).
  // Exclusive creation also prevents following/reusing a pre-existing temp file.
  const int fd = open(temporary.c_str(),
                      O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (fd < 0) return false;
  if (fchmod(fd, 0600) != 0) {
    close(fd);
    std::filesystem::remove(temporary, ec);
    return false;
  }
  FILE *file = fdopen(fd, "wb");
  if (!file) {
    close(fd);
    std::filesystem::remove(temporary, ec);
    return false;
  }
#else
  FILE *file = std::fopen(temporary.c_str(), "wb");
#endif
  if (!file) {
    return false;
  }

  const bool written = std::fwrite(data, 1, size, file) == size;
  const bool flushed = written && FlushFileToDisk(file);
  const bool closed = std::fclose(file) == 0;
  if (!written || !flushed || !closed ||
      !ReplaceFileAtomically(temporary, target)) {
    std::filesystem::remove(temporary, ec);
    return false;
  }
  return true;
}

} // namespace

SettingsManager::SettingsManager(GuiRuntime &owner) : owner_(owner) {}

void SettingsManager::LoadIdentitiesLocked(bool read_only) {
  const auto path = PathFromUtf8(owner_.cache_path_) / ServerIdentities::kFile;
  if (std::filesystem::symlink_status(path).type() == std::filesystem::file_type::not_found) {
    if (ServerIdentities::Migrated(cache_v2_.self_hosted_id))
      throw std::runtime_error("Missing server identity table");
    identities_ = {};
    identities_.unassigned = cache_v2_.self_hosted_id;
    if (!identities_.unassigned.empty() && !ServerIdentities::Valid(identities_.unassigned))
      throw std::runtime_error("Invalid legacy identity");
    if (read_only) return;
    private_file::EnsureDirectory(path.parent_path(), true);
    private_file::Write(path, identities_.Encode().dump());
  } else {
    auto loaded = ServerIdentities::Decode(
        nlohmann::json::parse(private_file::Read(path), nullptr, false));
    for (const auto& [key, identity] : loaded.entries) {
      const auto server = SignalServer::Parse(key, 0);
      if (!server || server->Key() != key)
        throw std::runtime_error("Invalid identity endpoint");
    }
    identities_ = std::move(loaded);
  }
}

std::string SettingsManager::IdentityLocked(const std::string& key) const {
  if (key.empty()) return cache_v2_.client_id_with_password;
  auto identity = identities_.Find(key);
  // An interrupted password change is the only legacy record with an
  // explicit destination. Let the existing recovery protocol finish there.
  if (identity.empty() && cache_v3_.pending_self_hosted && cache_v3_.pending_identity[0] &&
      !identities_.unassigned.empty() &&
      identities_.unassigned.compare(0, 9, cache_v3_.pending_identity, 9) == 0 &&
      HistoryServerEndpoint(cache_v3_.pending_server_host, cache_v3_.pending_server_port) == key)
    identity = identities_.unassigned;
  return identity;
}

std::string SettingsManager::ServerIdentity(const std::string& key) const {
  std::lock_guard lock(cache_mutex_);
  return IdentityLocked(key);
}

std::string SettingsManager::UnassignedIdentity() const {
  std::lock_guard lock(cache_mutex_);
  return identities_.unassigned;
}

bool SettingsManager::HasPendingPasswordChange() const {
  std::lock_guard lock(cache_mutex_);
  return cache_v3_.pending_identity[0] != 0;
}

bool SettingsManager::CheckServerStorage() const {
  // A later retry must not import legacy history into a different server.
  if (!history_owner_recorded_) return false;
  std::lock_guard lock(cache_mutex_);
  try {
    const auto current = ServerIdentities::Decode(nlohmann::json::parse(
        private_file::Read(PathFromUtf8(owner_.cache_path_) / ServerIdentities::kFile), nullptr, false));
    return current.entries == identities_.entries && current.unassigned == identities_.unassigned;
  } catch (...) {
    return false;
  }
}

bool SettingsManager::BindLocked(const std::string& key, const std::string& identity, bool reuse) {
  if (!ServerIdentities::Valid(identity)) return false;
  if (key.empty()) return !reuse;
  if (!reuse && identities_.Find(key) == identity) return true;
  if (reuse && identities_.unassigned.compare(0, 9, identity, 0, 9) != 0) return false;
  try {
    auto updated = identities_;
    updated.entries[key] = identity;
    if (reuse) updated.unassigned.clear();
    private_file::Write(PathFromUtf8(owner_.cache_path_) / ServerIdentities::kFile,
                        updated.Encode().dump());
    identities_ = std::move(updated);
    return true;
  } catch (...) {
    LOG_ERROR("Failed to persist server identity");
    return false;
  }
}

bool SettingsManager::StoreAuthenticated(const std::string& key, const std::string& identity,
                                         bool reuse_legacy, bool publish) {
  std::lock_guard lock(cache_mutex_);
  if (!BindLocked(key, identity, reuse_legacy)) return false;
  ActivateIdentity(identity.c_str(), !key.empty());
  return SaveLocked(publish) == 0;
}

bool SettingsManager::ApplyHostIdentity(const std::string& identity, bool self_hosted) {
  if (self_hosted != owner_.config_center_->IsSelfHosted()) return false;
  return StoreAuthenticated(owner_.config_center_->ActiveServer().Key(), identity, false, true);
}

int SettingsManager::Save() {
  std::lock_guard<std::mutex> lock(cache_mutex_);
  return SaveLocked();
}

int SettingsManager::SaveLocked(bool publish) {
  CopyString(cache_v2_.client_id_with_password,
             owner_.client_id_with_password_);
  std::memcpy(cache_v2_.key, owner_.aes128_key_, sizeof(owner_.aes128_key_));
  std::memcpy(cache_v2_.iv, owner_.aes128_iv_, sizeof(owner_.aes128_iv_));
  std::memcpy(cache_v2_.self_hosted_id, ServerIdentities::kMigrated, sizeof(cache_v2_.self_hosted_id));

  cache_v3_.magic = credential_cache::kMagic;
  cache_v3_.version = credential_cache::kVersion;
  cache_v3_.base = cache_v2_;
  cache_v3_.pending_identity[sizeof(cache_v3_.pending_identity) - 1] = '\0';
  cache_v3_.pending_server_host[sizeof(cache_v3_.pending_server_host) - 1] =
      '\0';
  cache_v3_.pending_request_id[sizeof(cache_v3_.pending_request_id) - 1] =
      '\0';
  cache_v3_.checksum =
      credential_cache::Checksum(&cache_v3_, offsetof(CacheV3, checksum));

  if (!WriteFileAtomically(owner_.cache_path_ + "/secure_cache_v3.enc",
                           &cache_v3_, sizeof(cache_v3_))) {
    return -1;
  }

  if (!WriteFileAtomically(owner_.cache_path_ + "/secure_cache_v2.enc",
                           &cache_v2_, sizeof(cache_v2_))) {
    LOG_WARN("Failed to update legacy v2 credential cache");
  }

  // Keep writing the legacy cache while older installations may still read it.
  CopyString(cache_v1_.client_id_with_password,
             owner_.client_id_with_password_);
  std::memcpy(cache_v1_.key, owner_.aes128_key_, sizeof(owner_.aes128_key_));
  std::memcpy(cache_v1_.iv, owner_.aes128_iv_, sizeof(owner_.aes128_iv_));
  if (!WriteFileAtomically(owner_.cache_path_ + "/secure_cache.enc",
                           &cache_v1_, sizeof(cache_v1_))) {
    LOG_WARN("Failed to update legacy v1 credential cache");
  }

  return !publish || owner_.PublishSharedIdentity() ? 0 : -1;
}

bool SettingsManager::ReadV3Locked() {
  CacheV3 loaded{};
#if defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  if (!ReadCredentialCache(owner_.cache_path_ + "/secure_cache_v3.enc",
                           &loaded, sizeof(loaded))) {
    return false;
  }
#else
  std::ifstream cache_file(owner_.cache_path_ + "/secure_cache_v3.enc",
                           std::ios::binary);
  if (!cache_file) {
    return false;
  }

  cache_file.read(reinterpret_cast<char *>(&loaded), sizeof(loaded));
  if (cache_file.gcount() != static_cast<std::streamsize>(sizeof(loaded))) {
    LOG_WARN("Ignore invalid v3 credential cache");
    return false;
  }
#endif
  if (!credential_cache::Valid(loaded)) {
    LOG_WARN("Ignore invalid v3 credential cache");
    return false;
  }

  loaded.base.client_id_with_password
      [sizeof(loaded.base.client_id_with_password) - 1] = '\0';
  loaded.base.self_hosted_id[sizeof(loaded.base.self_hosted_id) - 1] = '\0';
  loaded.pending_identity[sizeof(loaded.pending_identity) - 1] = '\0';
  loaded.pending_server_host[sizeof(loaded.pending_server_host) - 1] = '\0';
  loaded.pending_request_id[sizeof(loaded.pending_request_id) - 1] = '\0';
  cache_v3_ = loaded;
  cache_v2_ = loaded.base;
  return true;
}

bool SettingsManager::ReadV2Locked() {
#if defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  if (!ReadCredentialCache(owner_.cache_path_ + "/secure_cache_v2.enc",
                           &cache_v2_, sizeof(cache_v2_))) {
    return false;
  }
#else
  std::ifstream cache_v2_file(owner_.cache_path_ + "/secure_cache_v2.enc",
                              std::ios::binary);
  if (!cache_v2_file) {
    return false;
  }
  cache_v2_file.read(reinterpret_cast<char *>(&cache_v2_), sizeof(cache_v2_));
  if (cache_v2_file.gcount() !=
      static_cast<std::streamsize>(sizeof(cache_v2_))) {
    return false;
  }
#endif
  cache_v2_
      .client_id_with_password[sizeof(cache_v2_.client_id_with_password) - 1] =
      '\0';
  cache_v2_.self_hosted_id[sizeof(cache_v2_.self_hosted_id) - 1] = '\0';
  return true;
}

std::string SettingsManager::ActiveIdentity() const {
  return ServerIdentity(owner_.config_center_->ActiveServer().Key());
}

#if CROSSDESK_HAS_DEVICE_CLI
// A status query must not create a first-run identity or migrate existing files.
bool SettingsManager::LoadDeviceStatus() {
  std::lock_guard lock(cache_mutex_);
  const auto cache = PathFromUtf8(owner_.cache_path_);
  if (std::filesystem::exists(cache / "secure_cache_v3.enc")) {
    if (!ReadV3Locked()) return false;
  } else if (std::filesystem::exists(cache / "secure_cache_v2.enc")) {
    if (!ReadV2Locked()) return false;
  } else if (std::filesystem::exists(cache / "secure_cache.enc")) {
#ifdef _WIN32
    std::ifstream file(cache / "secure_cache.enc", std::ios::binary);
    if (!file.read(reinterpret_cast<char*>(&cache_v1_), sizeof(cache_v1_))) return false;
#else
    if (!ReadCredentialCache(cache / "secure_cache.enc", &cache_v1_, sizeof(cache_v1_)))
      return false;
#endif
    CopyString(cache_v2_.client_id_with_password, cache_v1_.client_id_with_password);
  }
  LoadIdentitiesLocked(true);
  return true;
}
#endif

int SettingsManager::Load() {
  // First launch returns as soon as the credential cache has been created.
  LoadPreferences();

  std::unique_lock<std::mutex> lock(cache_mutex_);

#if defined(__linux__) && !defined(__OHOS__)
  // Migrate all generations in place, even when only v3 is used. A chmod
  // failure must not turn a readable identity into a missing/invalid cache.
  RestrictCachePermissions(owner_.cache_path_, true);
  for (const char *name : kCredentialCacheNames)
    RestrictCachePermissions(std::filesystem::path(owner_.cache_path_) / name);
#endif

  const bool loaded_v3 = ReadV3Locked();
  if (loaded_v3 || ReadV2Locked()) {
    CopyString(owner_.client_id_with_password_,
               cache_v2_.client_id_with_password);
    LoadIdentitiesLocked();
    std::memcpy(owner_.aes128_key_, cache_v2_.key, sizeof(cache_v2_.key));
    std::memcpy(owner_.aes128_iv_, cache_v2_.iv, sizeof(cache_v2_.iv));
    if (loaded_v3) {
      if (!ServerIdentities::Migrated(cache_v2_.self_hosted_id) && SaveLocked(false) != 0)
        throw std::runtime_error("Cannot finish identity migration");
      LOG_INFO("Load settings from v3 cache file");
    } else {
      cache_v3_ = {};
      if (SaveLocked() != 0) throw std::runtime_error("Cannot upgrade legacy identity cache");
      LOG_INFO("Migrated settings from v2 to v3 cache file");
    }
  } else {
#if defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
    const bool loaded_v1 = ReadCredentialCache(
        owner_.cache_path_ + "/secure_cache.enc", &cache_v1_, sizeof(cache_v1_));
    // An unreadable or invalid cache must never trigger first-run identity generation.
    if (!loaded_v1 && HasExistingCredentialCache(owner_.cache_path_))
      CacheReadError(owner_.cache_path_, EINVAL);
#else
    std::ifstream cache_v1_file(owner_.cache_path_ + "/secure_cache.enc",
                                std::ios::binary);
    const bool loaded_v1 = static_cast<bool>(cache_v1_file);
    if (loaded_v1)
      cache_v1_file.read(reinterpret_cast<char *>(&cache_v1_), sizeof(cache_v1_));
#endif
    LoadIdentitiesLocked();
    if (!loaded_v1) {
      lock.unlock();

      std::memset(owner_.password_saved_, 0, sizeof(owner_.password_saved_));
      std::memset(owner_.aes128_key_, 0, sizeof(owner_.aes128_key_));
      std::memset(owner_.aes128_iv_, 0, sizeof(owner_.aes128_iv_));
      std::memset(owner_.self_hosted_id_, 0, sizeof(owner_.self_hosted_id_));

      legacy_history_ =
          std::make_shared<Thumbnail>(owner_.cache_path_ + "/thumbnails/");
      legacy_history_->GetKeyAndIv(owner_.aes128_key_, owner_.aes128_iv_);

      if (Save() != 0) throw std::runtime_error("Cannot create credential cache");
      return -1;
    }

    cache_v1_
        .client_id_with_password[sizeof(cache_v1_.client_id_with_password) -
                                 1] = '\0';

    CopyString(cache_v2_.client_id_with_password,
               cache_v1_.client_id_with_password);
    std::memcpy(cache_v2_.key, cache_v1_.key, sizeof(cache_v1_.key));
    std::memcpy(cache_v2_.iv, cache_v1_.iv, sizeof(cache_v1_.iv));
    std::memset(cache_v2_.self_hosted_id, 0, sizeof(cache_v2_.self_hosted_id));

    CopyString(owner_.client_id_with_password_,
               cache_v1_.client_id_with_password);
    std::memset(owner_.self_hosted_id_, 0, sizeof(owner_.self_hosted_id_));
    std::memcpy(owner_.aes128_key_, cache_v1_.key, sizeof(cache_v1_.key));
    std::memcpy(owner_.aes128_iv_, cache_v1_.iv, sizeof(cache_v1_.iv));

    cache_v3_ = {};
    if (SaveLocked() != 0) throw std::runtime_error("Cannot upgrade legacy identity cache");
    LOG_INFO("Migrated settings from v1 to v3 cache file");
  }

  lock.unlock();

  if (owner_.enable_self_hosted_) LoadCachedSelfHostedIdentity();
  else ActivateCachedPublicIdentity();

  legacy_history_ =
      std::make_shared<Thumbnail>(owner_.cache_path_ + "/thumbnails/",
                                  owner_.aes128_key_, owner_.aes128_iv_);

  LOG_INFO("Load settings from cache file");
  return 0;
}

void SettingsManager::LoadPreferences() {
  owner_.language_button_value_ =
      static_cast<int>(owner_.config_center_->GetLanguage());
  owner_.video_encode_format_button_value_ =
      owner_.config_center_->GetVideoEncodeFormatIndex();
  owner_.enable_self_hosted_ = owner_.config_center_->IsSelfHosted();
  owner_.enable_autostart_ = owner_.config_center_->IsEnableAutostart();
  owner_.enable_daemon_ = owner_.config_center_->IsEnableDaemon();
#if _WIN32 && CROSSDESK_PORTABLE
  owner_.portable_service_prompt_suppressed_ =
      owner_.config_center_->IsPortableServicePromptSuppressed();
  owner_.portable_service_do_not_remind_ =
      owner_.portable_service_prompt_suppressed_;
#endif

  const std::string saved_path =
      owner_.config_center_->GetFileTransferSavePath();
  CopyString(owner_.file_transfer_save_path_buf_, saved_path.c_str());
  owner_.file_transfer_save_path_last_ = saved_path;

  owner_.language_button_value_last_ = owner_.language_button_value_;
  owner_.video_encode_format_button_value_last_ =
      owner_.video_encode_format_button_value_;
  owner_.enable_self_hosted_last_ = owner_.enable_self_hosted_;
  owner_.enable_autostart_last_ = owner_.enable_autostart_;
  owner_.enable_daemon_last_ = owner_.enable_daemon_;
}

bool SettingsManager::LoadCachedSelfHostedIdentity() {
  std::lock_guard<std::mutex> lock(cache_mutex_);
  const auto identity = IdentityLocked(owner_.config_center_->ActiveServer().Key());
  ActivateIdentity(identity.c_str(), true);
  return !identity.empty();
}

bool SettingsManager::ActivateCachedPublicIdentity() {
  if (owner_.client_id_with_password_[0] == '\0') {
    std::memset(owner_.client_id_, 0, sizeof(owner_.client_id_));
    std::memset(owner_.password_saved_, 0, sizeof(owner_.password_saved_));
    return false;
  }

  const char *at_pos = std::strchr(owner_.client_id_with_password_, '@');
  if (at_pos == nullptr) {
    CopyString(owner_.client_id_, owner_.client_id_with_password_);
    std::memset(owner_.password_saved_, 0, sizeof(owner_.password_saved_));
  } else {
    const std::string id(owner_.client_id_with_password_,
                         at_pos - owner_.client_id_with_password_);
    CopyString(owner_.client_id_, id.c_str());
    CopyString(owner_.password_saved_, at_pos + 1);
  }
  return owner_.client_id_[0] != '\0';
}

void SettingsManager::ActivateIdentity(const char *identity,
                                       bool self_hosted) {
  if (!identity) {
    return;
  }

  if (self_hosted) {
    CopyString(owner_.self_hosted_id_, identity);
  } else {
    CopyString(owner_.client_id_with_password_, identity);
  }

  const char *at_pos = std::strchr(identity, '@');
  if (at_pos == nullptr) {
    CopyString(owner_.client_id_, identity);
    std::memset(owner_.password_saved_, 0, sizeof(owner_.password_saved_));
    return;
  }

  const std::string id(identity, at_pos - identity);
  CopyString(owner_.client_id_, id.c_str());
  CopyString(owner_.password_saved_, at_pos + 1);
}

bool SettingsManager::StagePendingPasswordChange(
    const std::string &identity, bool self_hosted,
    const std::string &server_host, int server_port,
    const std::string &request_id) {
  if (identity.empty() || identity.size() >= sizeof(cache_v3_.pending_identity) ||
      server_host.empty() ||
      server_host.size() >= sizeof(cache_v3_.pending_server_host) ||
      server_port <= 0 || request_id.empty() ||
      request_id.size() >= sizeof(cache_v3_.pending_request_id)) {
    return false;
  }

  std::lock_guard<std::mutex> lock(cache_mutex_);
  if (cache_v3_.pending_identity[0] != '\0' &&
      (cache_v3_.pending_self_hosted != self_hosted ||
       cache_v3_.pending_server_port != server_port ||
       server_host != cache_v3_.pending_server_host ||
       request_id != cache_v3_.pending_request_id)) {
    LOG_WARN("Refuse to overwrite an unresolved password change");
    return false;
  }
  const CacheV3 previous = cache_v3_;
  CopyString(cache_v3_.pending_identity, identity.c_str());
  CopyString(cache_v3_.pending_server_host, server_host.c_str());
  cache_v3_.pending_server_port = server_port;
  cache_v3_.pending_self_hosted = self_hosted;
  CopyString(cache_v3_.pending_request_id, request_id.c_str());
  if (SaveLocked() != 0) {
    cache_v3_ = previous;
    return false;
  }
  return true;
}

std::string SettingsManager::PendingPasswordChangeIdentity(
    bool self_hosted, const std::string &server_host, int server_port,
    std::string* request_id) const {
  std::lock_guard<std::mutex> lock(cache_mutex_);
  if (request_id) request_id->clear();
  if (cache_v3_.pending_identity[0] == '\0' ||
      cache_v3_.pending_self_hosted != self_hosted ||
      HistoryServerEndpoint(server_host, server_port) !=
          HistoryServerEndpoint(cache_v3_.pending_server_host, cache_v3_.pending_server_port)) {
    return {};
  }
  if (request_id) *request_id = cache_v3_.pending_request_id;
  return cache_v3_.pending_identity;
}

bool SettingsManager::PromotePendingPasswordChange() {
  std::lock_guard<std::mutex> lock(cache_mutex_);
  if (cache_v3_.pending_identity[0] == '\0') {
    return true;
  }

  const CacheV3 previous = cache_v3_;
  const std::string identity = cache_v3_.pending_identity;
  const bool self_hosted = cache_v3_.pending_self_hosted;
  const auto server = owner_.config_center_->ActiveServer();
  if (self_hosted == server.Public() || (self_hosted &&
      (server.Key() != HistoryServerEndpoint(previous.pending_server_host, previous.pending_server_port) ||
       !BindLocked(server.Key(), identity, identities_.Find(server.Key()).empty())))) return false;
  ActivateIdentity(identity.c_str(), self_hosted);
  std::memset(cache_v3_.pending_identity, 0,
              sizeof(cache_v3_.pending_identity));
  std::memset(cache_v3_.pending_server_host, 0,
              sizeof(cache_v3_.pending_server_host));
  cache_v3_.pending_server_port = 0;
  cache_v3_.pending_self_hosted = false;
  std::memset(cache_v3_.pending_request_id, 0,
              sizeof(cache_v3_.pending_request_id));
  if (SaveLocked() != 0) {
    // The already-durable pending credential remains the recovery source on
    // disk. Keep it in memory as well so a reconnect in this process retries
    // the credential that the server has accepted.
    cache_v3_ = previous;
    return false;
  }
  return true;
}

bool SettingsManager::ClearPendingPasswordChange() {
  std::lock_guard<std::mutex> lock(cache_mutex_);
  if (cache_v3_.pending_identity[0] == '\0') {
    return true;
  }

  const CacheV3 previous = cache_v3_;
  const auto key = owner_.config_center_->ActiveServer().Key();
  if (previous.pending_self_hosted && identities_.Find(key).empty() &&
      !BindLocked(key, IdentityLocked(key), true)) return false;
  std::memset(cache_v3_.pending_identity, 0,
              sizeof(cache_v3_.pending_identity));
  std::memset(cache_v3_.pending_server_host, 0,
              sizeof(cache_v3_.pending_server_host));
  cache_v3_.pending_server_port = 0;
  cache_v3_.pending_self_hosted = false;
  std::memset(cache_v3_.pending_request_id, 0,
              sizeof(cache_v3_.pending_request_id));
  if (SaveLocked() != 0) {
    cache_v3_ = previous;
    return false;
  }
  return true;
}

std::filesystem::path SettingsManager::ConfiguredHistoryDirectory() const {
  const auto [_, address, port] = GetSignalServerSettings(*owner_.config_center_);
  return std::filesystem::path(owner_.cache_path_) / "recent_servers" /
         Thumbnail::Digest(HistoryServerEndpoint(address, port));
}

void SettingsManager::UpgradeHistory() try {
  // The desktop client holds the single-instance guard throughout startup.
  // Commit the owner before moving anything so an interrupted upgrade can
  // resume even when the configured server has since changed.
  const auto current = ConfiguredHistoryDirectory();
  const auto servers = current.parent_path();
  std::filesystem::create_directories(servers);
  const auto marker = servers / "upgrade.json";
  nlohmann::json state;
  if (std::filesystem::exists(marker)) {
    std::ifstream(marker) >> state;
    if (state.at("complete").get<bool>()) {
      history_owner_recorded_ = true;
      return;
    }
  } else {
    state = {{"owner", current.filename().string()}, {"complete", false}};
    if (!gallery::WriteAtomically(marker, state.dump())) {
      LOG_ERROR("Could not record the original history server in '{}'", PathToUtf8(marker));
      return;
    }
  }
  const auto owner = state.at("owner").get<std::string>();
  if (owner.size() != 64 || owner.find_first_not_of("0123456789abcdef") != std::string::npos)
    throw std::runtime_error("Invalid history server in upgrade marker");
  history_owner_recorded_ = true;
  if (MoveLegacyHistory(servers / owner)) {
    state["complete"] = true;
    if (gallery::WriteAtomically(marker, state.dump())) return;
  }
  LOG_WARN("History upgrade incomplete; will retry for the original server on next launch");
} catch (const std::filesystem::filesystem_error& error) {
  LOG_WARN("Cannot upgrade history under '{}/recent_servers': {} ({})",
           owner_.cache_path_, error.code().message(), error.code().value());
} catch (const std::exception& error) {
  LOG_WARN("Could not upgrade recent history: {}", error.what());
}

bool SettingsManager::MoveLegacyHistory(const std::filesystem::path& directory) {
  if (!legacy_history_->Available()) return false;
  credential_store::ScopedAccess access(credential_store::ScopedAccess::Mode::Background);
  const std::filesystem::path root(owner_.cache_path_);
  Thumbnail destination((directory / "thumbnails").string(), owner_.aes128_key_, owner_.aes128_iv_);
  if (!destination.Available()) return false;
  // Older versions encoded the entire record in the screenshot filename.
  if (legacy_history_->SetSavePreviews(false) != 0) return false;
  std::vector<std::pair<std::string, Thumbnail::RecentConnection>> records;
  bool complete = legacy_history_->LoadForImport(records);

  const auto alias_file = "recent_connection_aliases.json";
  Aliases source_aliases, aliases;
  if (ReadAliases(root / alias_file, source_aliases) != 0 ||
      ReadAliases(directory / alias_file, aliases) != 0) return false;
  for (auto& [filename, record] : records) {
    const auto source_id = record.remote_id;
    if (record.lan.address.empty()) continue;
    if (lan::IsIpAddress(record.lan.address))
      record.lan.address = lan::NormalizeAddress(record.lan.address);
    record.remote_id = Thumbnail::LanRecordId(record.lan.address, record.lan.port);
    if (source_id == record.remote_id) continue;
    if (auto alias = source_aliases.extract(source_id)) {
      alias.key() = record.remote_id;
      source_aliases.insert(std::move(alias));
    }
  }
  if (!source_aliases.empty()) {
    aliases.merge(source_aliases);
    if (WriteAliases(directory / alias_file, aliases) != 0) return false;
    std::filesystem::remove(root / alias_file);
  }

  for (const auto& [filename, record] : records) {
    const auto source = root / "thumbnails" / filename;
    const auto target = directory / "thumbnails" / (record.remote_id + ".json");
    const auto original_name = target.parent_path() / filename;
    if (filename.compare(0, record.remote_id.size(), record.remote_id) == 0 &&
        !std::filesystem::exists(target) && !std::filesystem::exists(original_name)) {
      // Retain the original ciphertext in its server directory. An offline
      // vault must not prevent this device from appearing in recent history.
      std::filesystem::rename(source, original_name);
    } else if (destination.ImportRecord(record, std::filesystem::last_write_time(source))) {
      std::filesystem::remove(source);
    } else {
      complete = false;
    }
  }
  if (!complete) return false;

  const auto wall = root / "deskhub.json";
  if (std::filesystem::exists(wall)) {
    gallery::Workspace legacy;
    if (!legacy.Load(wall)) return false;
    const auto target = directory / "deskhub.json";
    if (!std::filesystem::exists(target)) {
      if (!legacy.Save(target)) return false;
    } else if (!legacy.members.empty()) {
      gallery::Workspace existing;
      if (!existing.Load(target)) return false;
      std::map<std::string, std::vector<std::string>> groups;
      for (const auto& member : legacy.members) groups[member.id].push_back(member.group);
      for (const auto& [id, names] : groups)
        if (!existing.HasAssignments(id)) existing.SetGroups(id, names);
      existing.lan_endpoints.merge(legacy.lan_endpoints);
      for (const auto& id : legacy.Ids()) existing.Add(id);
      if (!existing.Save(target)) return false;
    }
    gallery::Workspace preferences;
    preferences.stream_settings = legacy.stream_settings;
    if (!preferences.Save(wall)) return false;
  }
  return true;
}

bool SettingsManager::SelectHistoryServer() {
  const auto directory = ConfiguredHistoryDirectory();
  if (directory == history_directory_) return false;
  auto& store = history_stores_[directory];
  if (!store) {
    store = std::make_shared<Thumbnail>((directory / "thumbnails").string(),
                                        owner_.aes128_key_, owner_.aes128_iv_);
    store->SetSavePreviews(owner_.config_center_->IsSaveRemotePreviews());
  }
  owner_.thumbnail_ = store;
  history_directory_ = directory;
  ReadAliases(directory / "recent_connection_aliases.json", recent_connection_aliases_);
  return true;
}

void SettingsManager::ApplyPreviewPreference() {
  const bool enabled = owner_.config_center_->IsSaveRemotePreviews();
  if (save_previews_ == enabled) return;
  // Directories that have not been opened in this process must also be cleared.
  bool success = true;
  if (!enabled) {
    const auto servers = history_directory_.parent_path();
    std::error_code error;
    for (std::filesystem::directory_iterator it(servers, error), end;
         !error && it != end; it.increment(error)) {
      std::error_code status;
      const auto directory = it->path() / "thumbnails";
      if (it->is_directory(status) && std::filesystem::is_directory(directory, status)) {
        auto& store = history_stores_[it->path()];
        if (!store) store = std::make_shared<Thumbnail>(directory.string(), owner_.aes128_key_,
                                                        owner_.aes128_iv_);
      } else if (status && status != std::errc::no_such_file_or_directory) {
        success = false;
        LOG_WARN("Cannot check preview directory '{}': {}", PathToUtf8(directory), status.message());
      }
    }
    if (error) {
      success = false;
      LOG_WARN("Cannot scan history directory '{}': {}", PathToUtf8(servers), error.message());
    }
  }
  for (const auto& [_, store] : history_stores_)
    success &= store->SetSavePreviews(enabled) == 0;
  if (!enabled) success &= legacy_history_->SetSavePreviews(false) == 0;
  if (success) save_previews_ = enabled;
  else {
    save_previews_.reset();
    LOG_ERROR("Failed to clear saved remote previews");
  }
}

int SettingsManager::ReadAliases(const std::filesystem::path& path, Aliases& result) {
  result.clear();
  std::ifstream alias_file(path);
  if (!alias_file.good()) {
    std::error_code error;
    const bool exists = std::filesystem::exists(path, error);
    return (exists || error) ? -1 : 0;
  }

  try {
    nlohmann::json alias_json;
    alias_file >> alias_json;

    const nlohmann::json *aliases = &alias_json;
    if (alias_json.contains("aliases") && alias_json["aliases"].is_object()) {
      aliases = &alias_json["aliases"];
    }
    if (!aliases->is_object()) {
      LOG_WARN("Invalid recent connection alias file");
      return -1;
    }

    for (auto it = aliases->begin(); it != aliases->end(); ++it) {
      if (it.value().is_string()) {
        const std::string remote_id = it.key();
        const std::string alias = it.value().get<std::string>();
        if (!remote_id.empty() && !alias.empty()) {
          result[remote_id] = alias;
        }
      }
    }
  } catch (const std::exception &e) {
    LOG_WARN("Load recent connection aliases failed: {}", e.what());
    return -1;
  }
  return 0;
}

int SettingsManager::SaveRecentConnectionAliases() const {
  return WriteAliases(history_directory_ / "recent_connection_aliases.json", recent_connection_aliases_);
}

int SettingsManager::WriteAliases(const std::filesystem::path& path, const Aliases& aliases) {
  nlohmann::json alias_json;
  alias_json["aliases"] = nlohmann::json::object();
  for (const auto &[remote_id, alias] : aliases) {
    if (!remote_id.empty() && !alias.empty()) {
      alias_json["aliases"][remote_id] = alias;
    }
  }

  return gallery::WriteAtomically(path, alias_json.dump(2)) ? 0 : -1;
}

std::string SettingsManager::RecentConnectionDisplayName(
    const Thumbnail::RecentConnection &connection) const {
  const auto alias_it = recent_connection_aliases_.find(connection.remote_id);
  if (alias_it != recent_connection_aliases_.end() &&
      !alias_it->second.empty()) {
    return alias_it->second;
  }
  if (!connection.remote_host_name.empty() &&
      connection.remote_host_name != "unknown") {
    return connection.remote_host_name;
  }
  if (!connection.controller_id.empty()) return connection.controller_id;
  if (!connection.lan.address.empty())
    return lan::FormatEndpoint(connection.lan.address, connection.lan.port);
  return connection.remote_id;
}

void SettingsManager::SetRecentConnectionAlias(const std::string &remote_id,
                                               const std::string &alias) {
  if (!remote_id.empty()) {
    recent_connection_aliases_[remote_id] = alias;
  }
}

void SettingsManager::EraseRecentConnectionAlias(const std::string &remote_id) {
  recent_connection_aliases_.erase(remote_id);
}

} // namespace crossdesk
