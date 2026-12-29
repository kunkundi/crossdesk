/*
 * @Author: DI JUNKUN
 * @Date: 2024-11-07
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _THUMBNAIL_H_
#define _THUMBNAIL_H_

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>

#include "remote_action.h"

namespace crossdesk {

class Thumbnail {
 public:
  struct LanTarget {
    std::string address;
    unsigned port = 52888;
    std::string fingerprint;
  };
  static bool IsLanRecordId(const std::string& id) {
    return id.size() == 68 && id.compare(0, 4, "lan-") == 0 &&
           id.find_first_not_of("0123456789abcdef", 4) == std::string::npos;
  }
  static std::string Digest(const std::string& value);
  static std::string LanRecordId(const std::string& address, unsigned port);
  static std::string IncomingCloudControllerId(const std::string& wire_id);
  static std::string IncomingRecordId(const std::string& controller_id, bool lan);
  uint64_t PasswordRevision(const std::string& id);
  uint64_t RecordGeneration(const std::string& id);
  uint64_t ClaimRecordGeneration(const std::string& id);
  uint64_t ClaimRecordGeneration(const std::string& id, uint64_t expected);
  struct RecentConnection {
    std::filesystem::path image_path;
    std::string remote_id;
    std::string remote_host_name;
    std::string password;
    bool remember_password = false;
    LanTarget lan;
    HostPlatform platform = HostPlatform::Unknown;
    std::string controller_id;
    bool incoming_lan = false;
    int64_t connected_at = 0;
    // Assigned on demand. Unlike remote_id, deletion and recreation retire it.
    std::string shortcut_nonce;
  };

 public:
  static bool SupportsShortcut(const RecentConnection& record);
  std::string CreateShortcutToken(RecentConnection& record);
  std::string ResolveShortcut(const std::string& token,
      const std::vector<std::pair<std::string, RecentConnection>>& history);

  Thumbnail(std::string save_path);
  explicit Thumbnail(std::string save_path, unsigned char* aes128_key,
                     unsigned char* aes128_iv);
  bool Available() const { return available_; }

  // Serialized with writes so disabling also clears any in-flight preview.
  int SetSavePreviews(bool enabled);

  // Also records metadata without an image. Empty password means do not store
  // credentials (and clears any remembered password from a previous session).
  // Saving the device can succeed even if its password could not be verified.
  int SaveToThumbnail(const char* nv12, int width, int height,
                      const std::string& remote_id,
                      const std::string& host_name, const std::string& password,
                      HostPlatform platform = HostPlatform::Unknown,
                      const LanTarget* lan = nullptr, uint64_t generation = 0,
                      uint64_t password_revision = 0, bool preserve_password = false,
                      bool* password_failed = nullptr);

  // Merge late controller information without moving its connection time or
  // changing the outgoing credentials and preview for the same device.
  int SaveIncomingConnection(const RecentConnection& connection,
                             uint64_t generation);

  int LoadThumbnail(
      std::vector<std::pair<std::string, Thumbnail::RecentConnection>>&
          recent_connections);

#ifdef __APPLE__
  bool PrepareMacKeychain(const std::string& cache_directory,
                          const std::vector<std::string>& remembered_ids) const;
#endif
  enum class ConnectionOrigin { Foreground, Background };
  std::string LoadConnectionPassword(const std::string& id, ConnectionOrigin origin,
                                     const std::string& expected_fingerprint = {});
  void RejectSavedPassword(const std::string& id, uint64_t generation, uint64_t revision);

  // Read the pre-server history without changing its credentials. Keys are
  // source filenames so the caller can remove each only after importing it.
  bool LoadForImport(std::vector<std::pair<std::string, RecentConnection>>& records);

  // An existing destination wins when importing a legacy record or retrying.
  bool ImportRecord(const RecentConnection& record, std::filesystem::file_time_type modified);

  // Crop from the saved master and downsample for a physical-pixel viewport.
  // Low-resolution legacy images are never enlarged in the cache.
  bool DecodeImage(const std::filesystem::path& image_path,
                   int target_width, int target_height,
                   std::vector<unsigned char>* rgba, int* width,
                   int* height) const;

  enum class PasswordEditResult { Saved, MissingFingerprint, Failed };
  PasswordEditResult EditConnectionPassword(const std::string& id, const std::string& password);
  std::string UnlockHistoryKey(const std::string& id) const;

  int DeleteThumbnail(const std::string& filename_keyword);

  int DeleteAllFilesInDirectory();

  int GetKey(unsigned char* aes128_key) {
    std::memcpy(aes128_key, aes128_key_, sizeof(aes128_key_));
    return sizeof(aes128_key_);
  }

  int GetIv(unsigned char* aes128_iv) {
    std::memcpy(aes128_iv, aes128_iv_, sizeof(aes128_iv_));
    return sizeof(aes128_iv_);
  }

  int GetKeyAndIv(unsigned char* aes128_key, unsigned char* aes128_iv) {
    std::memcpy(aes128_key, aes128_key_, sizeof(aes128_key_));
    std::memcpy(aes128_iv, aes128_iv_, sizeof(aes128_iv_));
    return 0;
  }

 private:
  int LoadThumbnailLocked(
      std::vector<std::pair<std::string, RecentConnection>>& connections);
  enum class ReadMode { Load, List, Metadata, Edit, Import };
  enum class WriteMode { Import, NewCredential, System, Pending, PreserveExisting };
  bool WriteRecord(const RecentConnection& connection,
                   std::optional<std::filesystem::file_time_type> modified = {},
                   WriteMode mode = WriteMode::Import, bool* password_failed = nullptr);
  bool ReadRecord(const std::filesystem::path& path, RecentConnection* connection,
                  ReadMode mode = ReadMode::Load, WriteMode* next_write = nullptr);
  bool ReadLegacyFilename(const std::string& name, RecentConnection& connection);
  std::string ShortcutToken(const RecentConnection& record) const;
  std::string CredentialTarget(const std::string& id) const;
  bool DeleteMetadata(const std::filesystem::path& path, bool legacy_password);

  std::vector<std::filesystem::path> FindThumbnailPath(
      const std::filesystem::path& directory);

  std::string DecryptLegacyPassword(const std::string& hex) const;

 private:
  mutable std::mutex mutex_;
  // Admission callbacks claim a session without waiting for filesystem I/O.
  std::mutex generation_mutex_;
  std::unordered_map<std::string, uint64_t> generations_;
  std::unordered_map<std::string, uint64_t> password_revisions_;
  bool save_previews_ = true;
  const std::string save_path_;
  const bool available_;

  unsigned char aes128_key_[16];
  unsigned char aes128_iv_[16];
};
}  // namespace crossdesk
#endif
