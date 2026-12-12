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
#include <unistd.h>
#endif
#if defined(__linux__) && !defined(__OHOS__)
#include <sys/stat.h>
#endif

#include "credential_store.h"
#include "localization.h"
#include "features/gallery/gallery_workspace.h"
#include "signal_server_settings.h"
#include "network/lan/lan_identity.h"
#include "rd_log.h"
#include "private_file.h"
#include "runtime/gui_runtime.h"

namespace crossdesk {
namespace {

#if defined(__linux__) && !defined(__OHOS__)
constexpr const char *kCredentialCacheNames[] = {
    "secure_cache_v3.enc", "secure_cache_v2.enc", "secure_cache.enc"};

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

bool SettingsManager::ApplyHostIdentity(const std::string& identity, bool self_hosted) try {
  if (self_hosted != owner_.config_center_->IsSelfHosted() ||
      identity.size() != 16 || identity[9] != '@' ||
      identity.substr(0, 9).find_first_not_of("0123456789") != std::string::npos)
    return false;
  std::lock_guard lock(cache_mutex_);
  ActivateIdentity(identity.c_str(), self_hosted, SelfHostedEndpoint());
  return SaveLocked() == 0;
} catch (const std::exception& error) {
  LOG_ERROR("Cannot apply host identity: {}", error.what());
  return false;
}

int SettingsManager::Save() {
  std::lock_guard<std::mutex> lock(cache_mutex_);
  return SaveLocked();
}

int SettingsManager::SaveLocked() {
  try {
    LoadServerIdentitiesLocked();
    private_file::Write(std::filesystem::path(owner_.cache_path_) /
        ServerIdentityStore::kFile, server_identities_->Data().dump());
  } catch (const std::exception& error) {
    LOG_ERROR("Cannot save server identities: {}", error.what());
    return -1;
  }
  CopyString(cache_v2_.client_id_with_password,
             owner_.client_id_with_password_);
  std::memcpy(cache_v2_.key, owner_.aes128_key_, sizeof(owner_.aes128_key_));
  std::memcpy(cache_v2_.iv, owner_.aes128_iv_, sizeof(owner_.aes128_iv_));
  CopyString(cache_v2_.self_hosted_id, owner_.self_hosted_id_);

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

  return owner_.PublishSharedIdentity() ? 0 : -1;
}

bool SettingsManager::ReadV3Locked() {
  CacheV3 loaded{};
#if defined(__linux__) && !defined(__OHOS__)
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
#if defined(__linux__) && !defined(__OHOS__)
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
  std::lock_guard<std::mutex> lock(cache_mutex_);
  return owner_.config_center_->IsSelfHosted()
             ? (server_identities_ ? server_identities_->Get(SelfHostedEndpoint()) : std::string{})
             : cache_v2_.client_id_with_password;
}

int SettingsManager::Load() {
  std::unique_lock<std::mutex> lock(cache_mutex_);
  // Reject an unreadable identity table before first-run/history initialization.
  LoadServerIdentitiesLocked(false);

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
    CopyString(owner_.self_hosted_id_, cache_v2_.self_hosted_id);
    std::memcpy(owner_.aes128_key_, cache_v2_.key, sizeof(cache_v2_.key));
    std::memcpy(owner_.aes128_iv_, cache_v2_.iv, sizeof(cache_v2_.iv));
    if (loaded_v3) {
      LOG_INFO("Load settings from v3 cache file");
    } else {
      cache_v3_ = {};
      SaveLocked();
      LOG_INFO("Migrated settings from v2 to v3 cache file");
    }
  } else {
#if defined(__linux__) && !defined(__OHOS__)
    const bool loaded_v1 = ReadCredentialCache(
        owner_.cache_path_ + "/secure_cache.enc", &cache_v1_, sizeof(cache_v1_));
    if (!loaded_v1) {
      // Permission/I/O errors throw above. Invalid existing files also must
      // never trigger first-run identity generation or thumbnail deletion.
      if (HasExistingCredentialCache(owner_.cache_path_))
        CacheReadError(owner_.cache_path_, EINVAL);
#else
    std::ifstream cache_v1_file(owner_.cache_path_ + "/secure_cache.enc",
                                std::ios::binary);
    if (!cache_v1_file) {
#endif
      lock.unlock();

      std::memset(owner_.password_saved_, 0, sizeof(owner_.password_saved_));
      std::memset(owner_.aes128_key_, 0, sizeof(owner_.aes128_key_));
      std::memset(owner_.aes128_iv_, 0, sizeof(owner_.aes128_iv_));
      std::memset(owner_.self_hosted_id_, 0, sizeof(owner_.self_hosted_id_));

      legacy_history_ =
          std::make_shared<Thumbnail>(owner_.cache_path_ + "/thumbnails/");
      legacy_history_->GetKeyAndIv(owner_.aes128_key_, owner_.aes128_iv_);

      Save();
      return -1;
    }

#if !defined(__linux__) || defined(__OHOS__)
    cache_v1_file.read(reinterpret_cast<char *>(&cache_v1_), sizeof(cache_v1_));
#endif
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
    SaveLocked();
    LOG_INFO("Migrated settings from v1 to v3 cache file");
  }

  LoadServerIdentitiesLocked();
  lock.unlock();

  ActivateCachedPublicIdentity();

  legacy_history_ =
      std::make_shared<Thumbnail>(owner_.cache_path_ + "/thumbnails/",
                                  owner_.aes128_key_, owner_.aes128_iv_);

  owner_.language_button_value_ = static_cast<int>(owner_.config_center_->GetLanguage());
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

  LOG_INFO("Load settings from cache file");
  return 0;
}

bool SettingsManager::LoadCachedSelfHostedIdentity() {
  std::lock_guard<std::mutex> lock(cache_mutex_);
  LoadServerIdentitiesLocked();
  const auto identity = server_identities_->LoginIdentity(SelfHostedEndpoint());
  if (identity.empty()) {
    std::memset(owner_.self_hosted_id_, 0, sizeof(owner_.self_hosted_id_));
    std::memset(owner_.client_id_, 0, sizeof(owner_.client_id_));
    std::memset(owner_.password_saved_, 0, sizeof(owner_.password_saved_));
    return false;
  }

  CopyString(owner_.self_hosted_id_, identity.c_str());
  const char *at_pos = std::strchr(owner_.self_hosted_id_, '@');
  if (at_pos == nullptr) {
    CopyString(owner_.client_id_, owner_.self_hosted_id_);
    std::memset(owner_.password_saved_, 0, sizeof(owner_.password_saved_));
  } else {
    const std::string id(owner_.self_hosted_id_,
                         at_pos - owner_.self_hosted_id_);
    CopyString(owner_.client_id_, id.c_str());
    CopyString(owner_.password_saved_, at_pos + 1);
  }
  return true;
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
                                       bool self_hosted, const std::string& endpoint) {
  if (!identity) {
    return;
  }

  if (self_hosted) {
    LoadServerIdentitiesLocked();
    server_identities_->Put(endpoint, identity);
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
      cache_v3_.pending_server_port != server_port ||
      server_host != cache_v3_.pending_server_host) {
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
  if (self_hosted != owner_.config_center_->IsSelfHosted() ||
      (self_hosted && HistoryServerEndpoint(cache_v3_.pending_server_host,
          cache_v3_.pending_server_port) != SelfHostedEndpoint())) return false;
  ActivateIdentity(identity.c_str(), self_hosted,
      HistoryServerEndpoint(cache_v3_.pending_server_host, cache_v3_.pending_server_port));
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

void SettingsManager::PersistSelfHostedIdentity(const char *client_id,
                                               const std::string& endpoint) try {
  if (!client_id) {
    return;
  }

  std::lock_guard<std::mutex> lock(cache_mutex_);
  LoadServerIdentitiesLocked();
  server_identities_->Put(endpoint, client_id);
  CopyString(owner_.self_hosted_id_, client_id);
  if (SaveLocked() != 0) {
    LOG_ERROR("Failed to persist self-hosted identity atomically");
  }
} catch (const std::exception& error) {
  LOG_ERROR("Cannot persist self-hosted identity: {}", error.what());
}

std::string SettingsManager::SelfHostedEndpoint() const {
  return HistoryServerEndpoint(owner_.config_center_->GetSignalServerHost(),
                               owner_.config_center_->GetSignalServerPort());
}

nlohmann::json SettingsManager::ServerIdentities() const {
  std::lock_guard lock(cache_mutex_);
  return server_identities_ ? server_identities_->Data() : ServerIdentityStore{}.Data();
}

bool SettingsManager::ApplyServerIdentities(const nlohmann::json& data) try {
  ServerIdentityStore checked(data);
  std::lock_guard lock(cache_mutex_);
  private_file::Write(std::filesystem::path(owner_.cache_path_) /
      ServerIdentityStore::kFile, checked.Data().dump());
  server_identities_ = std::move(checked);
  return true;
} catch (const std::exception& error) {
  LOG_ERROR("Cannot import host server identities: {}", error.what());
  return false;
}

bool SettingsManager::LegacyIdentityPending() const {
  std::lock_guard lock(cache_mutex_);
  return owner_.config_center_->IsSelfHosted() && server_identities_ &&
      server_identities_->RequiresLegacyConfirmation(SelfHostedEndpoint());
}

std::string SettingsManager::LegacyDeviceId() const {
  std::lock_guard lock(cache_mutex_);
  return server_identities_ ? server_identities_->LegacyIdentity().substr(0, 9) : std::string{};
}

bool SettingsManager::ChooseLegacyIdentity(bool reuse, const std::string& endpoint,
                                           const std::string& expected_id) try {
  std::lock_guard lock(cache_mutex_);
  LoadServerIdentitiesLocked();
  if (!owner_.config_center_->IsSelfHosted() || endpoint != SelfHostedEndpoint() ||
      expected_id.empty() || expected_id != server_identities_->LegacyIdentity().substr(0, 9))
    return false;
  auto next = *server_identities_;
  next.ChooseLegacy(endpoint, reuse);
  private_file::Write(std::filesystem::path(owner_.cache_path_) /
      ServerIdentityStore::kFile, next.Data().dump());
  server_identities_ = std::move(next);
  return owner_.PublishSharedIdentity();
} catch (const std::exception& error) {
  LOG_ERROR("Cannot save legacy identity decision: {}", error.what());
  return false;
}

bool SettingsManager::AllowLegacyRegistration() {
  const auto data = ServerIdentities();
  const ServerIdentityStore store(data);
  const auto endpoint = SelfHostedEndpoint();
  if (!owner_.config_center_->IsSelfHosted() || !store.Get(endpoint).empty() ||
      store.LegacyIdentity().empty() || store.LoginIdentity(endpoint) != store.LegacyIdentity())
    return true;
  return ChooseLegacyIdentity(false, endpoint, store.LegacyIdentity().substr(0, 9));
}

bool SettingsManager::ConfirmLegacyIdentity(const std::string& endpoint,
                                            const std::string& device_id) try {
  std::lock_guard lock(cache_mutex_);
  if (!owner_.config_center_->IsSelfHosted() || endpoint != SelfHostedEndpoint()) return true;
  LoadServerIdentitiesLocked();
  if (!server_identities_->Get(endpoint).empty()) return true;
  const auto identity = server_identities_->LoginIdentity(endpoint);
  if (identity.empty()) return true;
  if (identity.substr(0, 9) != device_id) return false;
  auto next = *server_identities_;
  next.Put(endpoint, identity);
  private_file::Write(std::filesystem::path(owner_.cache_path_) /
      ServerIdentityStore::kFile, next.Data().dump());
  server_identities_ = std::move(next);
  return owner_.PublishSharedIdentity();
} catch (const std::exception& error) {
  LOG_ERROR("Cannot bind authenticated legacy identity: {}", error.what());
  return false;
}

void SettingsManager::LoadServerIdentitiesLocked(bool create) {
  if (server_identities_) return;
  const auto path = std::filesystem::path(owner_.cache_path_) / ServerIdentityStore::kFile;
  if (!create && !std::filesystem::exists(path)) return;
  private_file::EnsureDirectory(path.parent_path(), true);
  if (std::filesystem::exists(path)) {
    server_identities_.emplace(nlohmann::json::parse(private_file::Read(path)));
  } else {
    ServerIdentityStore store;
    store.PreserveLegacy(cache_v2_.self_hosted_id);
    // Commit the migration marker before any legacy slot can be overwritten.
    private_file::Write(path, store.Data().dump());
    server_identities_ = std::move(store);
  }
}

std::filesystem::path SettingsManager::ConfiguredHistoryDirectory() const {
  const auto [_, address, port] = GetSignalServerSettings(*owner_.config_center_);
  return std::filesystem::path(owner_.cache_path_) / "recent_servers" /
         Thumbnail::Digest(HistoryServerEndpoint(address, port));
}

bool SettingsManager::UpgradeHistory() try {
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
    if (state.at("complete").get<bool>()) return true;
  } else {
    state = {{"owner", current.filename().string()}, {"complete", false}};
    if (!gallery::WriteAtomically(marker, state.dump())) {
      LOG_ERROR("Could not record the original history server");
      return false;
    }
  }
  const auto owner = state.at("owner").get<std::string>();
  if (owner.size() != 64 || owner.find_first_not_of("0123456789abcdef") != std::string::npos)
    throw std::runtime_error("Invalid history server in upgrade marker");
  if (MoveLegacyHistory(servers / owner)) {
    state["complete"] = true;
    if (gallery::WriteAtomically(marker, state.dump())) return true;
  }
  LOG_WARN("History upgrade incomplete; will retry for the original server on next launch");
  return true;
} catch (const std::exception& error) {
  LOG_WARN("Could not upgrade recent history: {}", error.what());
  return false;
}

bool SettingsManager::MoveLegacyHistory(const std::filesystem::path& directory) {
  credential_store::ScopedAccess access(credential_store::ScopedAccess::Mode::Background);
  const std::filesystem::path root(owner_.cache_path_);
  Thumbnail destination((directory / "thumbnails").string(), owner_.aes128_key_, owner_.aes128_iv_);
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
    for (const auto& entry : std::filesystem::directory_iterator(history_directory_.parent_path())) {
      if (!entry.is_directory() || !std::filesystem::is_directory(entry.path() / "thumbnails"))
        continue;
      auto& store = history_stores_[entry.path()];
      if (!store) store = std::make_shared<Thumbnail>((entry.path() / "thumbnails").string(),
                                                      owner_.aes128_key_, owner_.aes128_iv_);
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
