#include "thumbnail.h"

#include "credential_store.h"
#include "recent_shortcut.h"
#include "windows_unlock_credentials.h"
#include "../network/lan/lan_identity.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include <openssl/aes.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <nlohmann/json.hpp>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "libyuv.h"
#include "rd_log.h"

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

namespace crossdesk {
namespace {

bool OpenHistoryDirectory(const std::string& directory) {
  std::error_code error;
  std::filesystem::create_directories(directory, error);
  if (!error) {
    // An existing directory can still deny access to its contents.
    const std::filesystem::directory_iterator probe(directory, error);
  }
  if (!error) return true;
  LOG_WARN("Cannot open connection history directory '{}': {} ({})",
           directory, error.message(), error.value());
  return false;
}

// Keep enough detail for high-DPI cards, independently of the display used
// when the session closes. Preserve the source aspect ratio without bars.
constexpr int kPreviewMaxEdge = 1024;

bool ScaleNv12ToABGR(const char* src, int src_w, int src_h, int dst_w,
                     int dst_h, uint8_t* dst_rgba) {
  const auto* y = reinterpret_cast<const uint8_t*>(src);
  const auto* uv = y + size_t(src_w) * src_h;
  const int src_cw = (src_w + 1) / 2, src_ch = (src_h + 1) / 2;
  const int dst_cw = (dst_w + 1) / 2, dst_ch = (dst_h + 1) / 2;
  std::vector<uint8_t> y_i420(size_t(src_w) * src_h);
  std::vector<uint8_t> u_i420(size_t(src_cw) * src_ch);
  std::vector<uint8_t> v_i420(u_i420.size());
  if (libyuv::NV12ToI420(y, src_w, uv, src_cw * 2, y_i420.data(), src_w,
                         u_i420.data(), src_cw, v_i420.data(), src_cw,
                         src_w, src_h) != 0)
    return false;

  std::vector<uint8_t> y_fit(size_t(dst_w) * dst_h);
  std::vector<uint8_t> u_fit(size_t(dst_cw) * dst_ch);
  std::vector<uint8_t> v_fit(u_fit.size());
  if (libyuv::I420Scale(y_i420.data(), src_w, u_i420.data(), src_cw,
                        v_i420.data(), src_cw, src_w, src_h, y_fit.data(), dst_w,
                        u_fit.data(), dst_cw, v_fit.data(), dst_cw, dst_w,
                        dst_h, libyuv::kFilterBox) != 0)
    return false;
  return libyuv::I420ToABGR(y_fit.data(), dst_w, u_fit.data(), dst_cw,
                           v_fit.data(), dst_cw, dst_rgba, dst_w * 4,
                           dst_w, dst_h) == 0;
}

}  // namespace

Thumbnail::Thumbnail(std::string save_path)
    : save_path_(save_path.empty() ? "thumbnails/" : std::move(save_path)),
      available_(OpenHistoryDirectory(save_path_)) {
  RAND_bytes(aes128_key_, sizeof(aes128_key_));
  RAND_bytes(aes128_iv_, sizeof(aes128_iv_));
}

Thumbnail::Thumbnail(std::string save_path, unsigned char* aes128_key,
                     unsigned char* aes128_iv)
    : save_path_(save_path.empty() ? "thumbnails/" : std::move(save_path)),
      available_(OpenHistoryDirectory(save_path_)) {
  std::memcpy(aes128_key_, aes128_key, sizeof(aes128_key_));
  std::memcpy(aes128_iv_, aes128_iv, sizeof(aes128_iv_));
}

namespace {

bool IsRemoteId(const std::string& id) {
  return id.size() == 9 &&
         std::all_of(id.begin(), id.end(),
                     [](unsigned char c) { return c >= '0' && c <= '9'; });
}

bool IsLegacyFilename(const std::string& name) {
  return name.size() >= 10 && IsRemoteId(name.substr(0, 9)) &&
         (name[9] == 'Y' || name[9] == 'N');
}

bool IsIncomingRecordId(const std::string& id) {
  return id.size() == 73 && id.compare(0, 9, "incoming-") == 0 &&
         id.find_first_not_of("0123456789abcdef", 9) == std::string::npos;
}

bool IsPublicControllerId(const std::string& id) {
  return IsRemoteId(id) ||
         (id.size() == 13 &&
          (id.compare(0, 4, "cli-") == 0 || id.compare(0, 4, "web-") == 0) &&
          IsRemoteId(id.substr(4)));
}

bool SetConnectionTime(const std::filesystem::path& path, int64_t connected_at) {
  using FileTime = std::filesystem::file_time_type;
  using Seconds = std::chrono::duration<long double>;
  // C++17 file clocks have a platform-specific epoch. Sample their difference
  // in seconds so later metadata for one connection receives the same mtime.
  const Seconds file_now = FileTime::clock::now().time_since_epoch();
  const Seconds system_now = std::chrono::system_clock::now().time_since_epoch();
  const Seconds time(connected_at + std::round((file_now - system_now).count()));
  if (time <= Seconds(FileTime::min().time_since_epoch()) ||
      time >= Seconds(FileTime::max().time_since_epoch()))
    return false;
  std::error_code error;
  std::filesystem::last_write_time(path,
      FileTime(std::chrono::duration_cast<FileTime::duration>(time)), error);
  return !error;
}

}  // namespace

std::string Thumbnail::Digest(const std::string& input) {
  unsigned char digest[32]{};
  unsigned int size = 0;
  if (EVP_Digest(input.data(), input.size(), digest, &size, EVP_sha256(),
                 nullptr) != 1 ||
      size != 32)
    throw std::runtime_error("Cannot hash history key");
  std::ostringstream text;
  text << std::hex << std::setfill('0');
  for (const auto byte : digest) text << std::setw(2) << unsigned(byte);
  return text.str();
}

std::string Thumbnail::LanRecordId(const std::string& address, unsigned port) {
  return "lan-" + Digest("lan_endpoint/" + address + "/" + std::to_string(port));
}

std::string Thumbnail::IncomingCloudControllerId(const std::string& wire_id) {
  const auto id = wire_id.substr(0, wire_id.find('@'));
  if (id.empty()) return {};
  if (id.compare(0, 2, "C-") == 0 && IsRemoteId(id.substr(2)))
    return id.substr(2);
  if (IsPublicControllerId(id)) return id;
  return "peer-" + Digest(id).substr(0, 12);
}

std::string Thumbnail::IncomingRecordId(const std::string& controller_id,
                                        bool lan) {
  if (lan) {
    if (!lan::IsIpAddress(controller_id) ||
        lan::NormalizeAddress(controller_id) != controller_id)
      return {};
  } else {
    const bool anonymized =
        controller_id.size() == 17 && controller_id.compare(0, 5, "peer-") == 0 &&
        controller_id.find_first_not_of("0123456789abcdef", 5) == std::string::npos;
    if (!IsPublicControllerId(controller_id) && !anonymized) return {};
  }
  return "incoming-" + Digest((lan ? "lan_controller/" : "cloud_controller/") +
                              controller_id);
}

uint64_t Thumbnail::RecordGeneration(const std::string& id) {
  std::lock_guard lock(generation_mutex_);
  return generations_[id];
}

uint64_t Thumbnail::ClaimRecordGeneration(const std::string& id) {
  std::lock_guard lock(generation_mutex_);
  return ++generations_[id];
}

uint64_t Thumbnail::ClaimRecordGeneration(const std::string& id,
                                          uint64_t expected) {
  std::lock_guard lock(generation_mutex_);
  auto& current = generations_[id];
  return current == expected ? ++current : expected;
}

namespace {
using credential_store::Purpose;
using credential_store::Secret;
using FileTime = std::filesystem::file_time_type;

bool WriteMetadata(const std::filesystem::path& path, const nlohmann::json& record,
                   std::optional<FileTime> modified, int64_t connected_at = 0) {
  const auto temporary = path.string() + ".tmp";
  std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
  output << record.dump();
  output.close();
  if (!output) return false;
  std::error_code error;
  if (modified) std::filesystem::last_write_time(temporary, *modified, error);
  if (error || (connected_at && !SetConnectionTime(temporary, connected_at))) {
    std::filesystem::remove(temporary, error);
    return false;
  }
#ifdef _WIN32
  // Windows rename does not replace an existing destination.
  if (!MoveFileExW(std::filesystem::path(temporary).c_str(), path.c_str(),
                   MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    std::filesystem::remove(temporary, error);
    return false;
  }
#else
  std::filesystem::rename(temporary, path, error);
  if (error) {
    std::filesystem::remove(temporary, error);
    return false;
  }
#endif
  return true;
}

// Keep the TLS pin inside the credential as well as the history record.
// Changing a hostname's cached pin cannot authorize sending the saved password.
std::string CredentialBinding(const Thumbnail::RecentConnection& connection) {
  if (connection.lan.address.empty()) return {};
  return Thumbnail::LanRecordId(connection.lan.address, connection.lan.port) + "/" +
         (lan::IsDnsName(connection.lan.address) ? connection.lan.fingerprint : "") + "\n";
}

bool ValidConnectionPassword(const Thumbnail::RecentConnection& connection) {
  const auto& password = connection.password;
  if (!connection.lan.address.empty()) return lan::ValidPassword(password);
  return !password.empty() && password.size() <= 6 &&
         password.find('\0') == std::string::npos;
}

bool LoadStoredPassword(const std::string& target, Thumbnail::RecentConnection& connection) {
  if (lan::IsDnsName(connection.lan.address) && !lan::ValidFingerprint(connection.lan.fingerprint))
    return false;
  Secret value;
  const auto binding = CredentialBinding(connection);
  if (!credential_store::Load(Purpose::Connection, target, value) ||
      value.text.compare(0, binding.size(), binding) != 0) return false;
  connection.password = value.text.substr(binding.size());
  if (ValidConnectionPassword(connection)) return true;
  connection.password.clear();
  return false;
}

enum class StoreResult { Verified, WriteFailed, Unverified };

StoreResult StoreVerified(const std::string& target, const Thumbnail::RecentConnection& connection) {
  if (!ValidConnectionPassword(connection)) {
    LOG_WARN("Cannot store invalid connection password");
    return StoreResult::WriteFailed;
  }
  Secret desired;
  desired.text = CredentialBinding(connection) + connection.password;
#ifdef __APPLE__
  // Save verifies the shared item directly. A known password does not require
  // permission to read an older, per-device copy.
  if (credential_store::Save(Purpose::Connection, target, desired)) return StoreResult::Verified;
  LOG_WARN("Connection password Keychain save or verification failed");
  return StoreResult::WriteFailed;
#else
  Secret current;
  if (credential_store::Load(Purpose::Connection, target, current) && current.text == desired.text)
    return StoreResult::Verified;
  if (!credential_store::Save(Purpose::Connection, target, desired)) {
    LOG_WARN("Connection password write failed");
    return StoreResult::WriteFailed;
  }
  Secret verified;
  bool missing = false;
  bool loaded = credential_store::Load(Purpose::Connection, target, verified, &missing);
#ifdef _WIN32
  // Retry a transient read once without rewriting the item or blocking on a
  // timer. Later history saves can verify it again using the session password.
  if (!loaded) loaded = credential_store::Load(Purpose::Connection, target, verified, &missing);
#endif
  if (!loaded) {
    LOG_WARN("Connection password readback failed: missing={}", missing);
    return StoreResult::Unverified;
  }
  if (verified.text != desired.text) {
    LOG_WARN("Connection password readback mismatch");
    return StoreResult::Unverified;
  }
  return StoreResult::Verified;
#endif
}
}  // namespace

std::string Thumbnail::CredentialTarget(const std::string& id) const {
  // The parent of thumbnails is the digest of the signaling endpoint. Include
  // the installation IV to isolate independent profiles, including portable ones.
  auto directory = std::filesystem::path(save_path_).lexically_normal();
  if (directory.filename().empty()) directory = directory.parent_path();
  std::string scope(reinterpret_cast<const char*>(aes128_iv_), sizeof(aes128_iv_));
  scope += directory.parent_path().filename().string() + "/" + id;
  return "CrossDesk/Connection/" + Digest(scope);
}

bool Thumbnail::SupportsShortcut(const RecentConnection& record) {
  if (!record.controller_id.empty()) return false;
  if (record.lan.address.empty()) return IsRemoteId(record.remote_id);
  return IsLanRecordId(record.remote_id) && lan::IsIpAddress(record.lan.address) &&
         record.lan.port && record.lan.port <= 65535;
}

std::string Thumbnail::ShortcutToken(const RecentConnection& record) const {
  if (!shortcut::ValidToken(record.shortcut_nonce) || !SupportsShortcut(record)) return {};
  // CredentialTarget scopes the ID to this profile and signaling endpoint.
  // Also bind the endpoint explicitly for legacy LAN IDs based on device ID.
  const auto endpoint = record.lan.address.empty() ? std::string{} :
      LanRecordId(record.lan.address, record.lan.port);
  return Digest("shortcut/v1/" + CredentialTarget(record.remote_id) + "/" +
                endpoint + "/" + record.shortcut_nonce).substr(0, 32);
}

std::string Thumbnail::CreateShortcutToken(RecentConnection& record) try {
  if (!available_ || !SupportsShortcut(record)) return {};
  std::lock_guard lock(mutex_);
  const auto path = std::filesystem::path(save_path_) / (record.remote_id + ".json");
  RecentConnection current;
  if (!ReadRecord(path, &current, ReadMode::Edit) ||
      current.lan.address != record.lan.address || current.lan.port != record.lan.port ||
      current.shortcut_nonce != record.shortcut_nonce) return {};
  if (current.shortcut_nonce.empty()) {
    // Keep the existing credential state, preview and history order intact.
    std::ifstream input(path, std::ios::binary);
    auto metadata = nlohmann::json::parse(input, nullptr, false);
    input.close();
    if (!metadata.is_object()) return {};
    current.shortcut_nonce = lan::RandomHex(16);
    metadata["shortcut_nonce"] = current.shortcut_nonce;
    if (!WriteMetadata(path, metadata, std::filesystem::last_write_time(path))) return {};
    record.shortcut_nonce = current.shortcut_nonce;
  }
  return ShortcutToken(current);
} catch (const std::exception&) {
  return {};
}

std::string Thumbnail::ResolveShortcut(const std::string& token,
    const std::vector<std::pair<std::string, RecentConnection>>& history) try {
  if (!available_ || !shortcut::ValidToken(token)) return {};
  const RecentConnection* match = nullptr;
  for (const auto& [_, row] : history) {
    if (ShortcutToken(row) != token) continue;
    if (match) return {};
    match = &row;
  }
  if (!match) return {};
  // LAN autofill looks up the endpoint. Fail closed if a legacy device-based
  // record and an address-based one could select different credentials.
  if (!match->lan.address.empty()) {
    for (const auto& [_, other] : history)
      if (&other != match && other.lan.address == match->lan.address &&
          other.lan.port == match->lan.port) return {};
  }
  // The UI can still show a deleted row until outstanding preview writes drain.
  // Read metadata without loading any credential or accepting a delete marker.
  std::lock_guard lock(mutex_);
  RecentConnection current;
  const auto path = std::filesystem::path(save_path_) / (match->remote_id + ".json");
  if (!ReadRecord(path, &current, ReadMode::Edit) || ShortcutToken(current) != token) return {};
  return current.remote_id;
} catch (const std::exception&) {
  return {};
}

std::string Thumbnail::UnlockHistoryKey(const std::string& id) const {
  // Keep offline edits linked to credentials saved by Windows-only releases.
  return "CrossDesk/WindowsUnlock/history/" + Digest(CredentialTarget(id));
}

uint64_t Thumbnail::PasswordRevision(const std::string& id) {
  std::lock_guard lock(mutex_);
  return password_revisions_[id];
}

void Thumbnail::RejectSavedPassword(const std::string& id, uint64_t generation,
                                    uint64_t revision) try {
  if (!available_ || !IsRemoteId(id)) return;
  std::lock_guard lock(mutex_);
  // A late reply must not invalidate an edit or resurrect a deleted record.
  if (generation != RecordGeneration(id) || revision != password_revisions_[id]) return;
  const auto path = std::filesystem::path(save_path_) / (id + ".json");
  nlohmann::json record;
  FileTime modified;
  if (std::filesystem::exists(path)) {
    std::ifstream input(path, std::ios::binary);
    record = nlohmann::json::parse(input, nullptr, false);
    if (!record.is_object() || record.value("remote_id", "") != id ||
        record.value("kind", "cloud_id") != "cloud_id" ||
        (record.value("version", 0) >= 4 && record.value("credential_store", "") != "system"))
      return;
    modified = std::filesystem::last_write_time(path);
  } else {
    // A locked credential store can leave history in the old filename format.
    for (const auto& file : FindThumbnailPath(save_path_)) {
      const auto name = file.filename().string();
      RecentConnection legacy;
      if (name.compare(0, id.size(), id) != 0 || !ReadLegacyFilename(name, legacy)) continue;
      record = {{"version", 4}, {"kind", "cloud_id"}, {"remote_id", id},
                {"host_name", legacy.remote_host_name}};
      modified = std::filesystem::last_write_time(file);
      break;
    }
    if (record.is_null()) return;
  }
  // Leave the vault and the lock-screen credential untouched. Editing the
  // password or saving a successful fixed-password session enables autofill.
  record["credential_store"] = "rejected";
  if (!WriteMetadata(path, record, modified))
    LOG_WARN("Could not persist rejected connection password state");
} catch (const std::exception&) {
  LOG_WARN("Could not update rejected connection password state");
}

Thumbnail::PasswordEditResult Thumbnail::EditConnectionPassword(
    const std::string& id, const std::string& password) try {
  if (!available_) return PasswordEditResult::Failed;
  if (!IsRemoteId(id) && !IsLanRecordId(id)) return PasswordEditResult::Failed;
  std::lock_guard lock(mutex_);
  const auto path = std::filesystem::path(save_path_) / (id + ".json");
  RecentConnection connection;
  if (!ReadRecord(path, &connection, ReadMode::Edit)) return PasswordEditResult::Failed;
  const auto target = CredentialTarget(id);
  // A writable history file alone cannot authorize a new DNS password for a
  // different certificate. Require the pin already approved in the vault.
  if (lan::IsDnsName(connection.lan.address) && !LoadStoredPassword(target, connection))
    return PasswordEditResult::MissingFingerprint;
  std::ifstream input(path, std::ios::binary);
  auto record = nlohmann::json::parse(input, nullptr, false);
  input.close();
  if (!record.is_object()) return PasswordEditResult::Failed;
  const auto modified = std::filesystem::last_write_time(path);
  connection.password = password;
  const auto result = StoreVerified(target, connection);
  if (result != StoreResult::Verified) {
    // A completed write may have replaced an approved value. Do not let the
    // previous "system" marker authorize an unverified replacement.
    if (result == StoreResult::Unverified && record.value("version", 0) >= 4) {
      record["credential_store"] = "pending";
      if (WriteMetadata(path, record, modified)) ++password_revisions_[id];
    }
    return PasswordEditResult::Failed;
  }
  if (record.value("credential_store", "") != "system") {
    record["version"] = 4;
    record["credential_store"] = "system";
    if (lan::IsDnsName(connection.lan.address)) record["spki_sha256"] = connection.lan.fingerprint;
    record.erase("password");
    record.erase("domain_credential");
    if (!WriteMetadata(path, record, modified)) {
      credential_store::Remove(Purpose::Connection, target);
      return PasswordEditResult::Failed;
    }
  }
  ++password_revisions_[id];
  return PasswordEditResult::Saved;
} catch (const std::filesystem::filesystem_error&) {
  return PasswordEditResult::Failed;
}

bool Thumbnail::ImportRecord(const RecentConnection& record, FileTime modified) {
  if (!available_) return false;
  std::lock_guard lock(mutex_);
  const auto path = std::filesystem::path(save_path_) / (record.remote_id + ".json");
  if (std::filesystem::exists(path)) {
    RecentConnection existing;
    return ReadRecord(path, &existing, ReadMode::Import);
  }
  return WriteRecord(record, modified);
}

bool Thumbnail::WriteRecord(const RecentConnection& connection, std::optional<FileTime> modified,
                            WriteMode mode, bool* password_failed) {
  const auto path = std::filesystem::path(save_path_) / (connection.remote_id + ".json");
  nlohmann::json record = {{"version", 4},
                           {"remote_id", connection.remote_id},
                           {"host_name", connection.remote_host_name},
                           {"platform", HostPlatformName(connection.platform)}};
  if (!connection.controller_id.empty()) {
    record["kind"] = connection.incoming_lan ? "incoming_lan" : "incoming_cloud";
    record["controller_id"] = connection.controller_id;
    record["connected_at"] = connection.connected_at;
    return WriteMetadata(path, record, modified, connection.connected_at);
  }
  if (mode != WriteMode::Import && shortcut::ValidToken(connection.shortcut_nonce))
    record["shortcut_nonce"] = connection.shortcut_nonce;
  record["kind"] = connection.lan.address.empty() ? "cloud_id" : "lan_direct";
  record["lan"] = {{"address", connection.lan.address}, {"port", connection.lan.port}};
  if (connection.remember_password) {
    if (lan::IsDnsName(connection.lan.address)) {
      if (!lan::ValidFingerprint(connection.lan.fingerprint)) return false;
      record["spki_sha256"] = connection.lan.fingerprint;
    }
    const auto result = StoreVerified(CredentialTarget(connection.remote_id), connection);
    if (result == StoreResult::Verified) {
      record["credential_store"] = "system";
    } else {
      if (password_failed) *password_failed = true;
      // Preserve legacy copies and explicit deletion requests. A failed write
      // also leaves a previously verified system credential intact.
      if (mode == WriteMode::Import || mode == WriteMode::PreserveExisting ||
          (mode == WriteMode::System && result == StoreResult::WriteFailed))
        return false;
      record.erase("spki_sha256");
      // Keep a written item for the next save to verify. Only an explicit
      // opt-out or device deletion should schedule removal on history reload.
      if (result == StoreResult::Unverified || mode == WriteMode::Pending)
        record["credential_store"] = "pending";
    }
  } else if (mode != WriteMode::NewCredential && mode != WriteMode::Import) {
    // Disable autofill durably before attempting removal from a locked vault.
    record["credential_store"] = "forget";
    if (!WriteMetadata(path, record, modified)) return false;
    if (!credential_store::Remove(Purpose::Connection, CredentialTarget(connection.remote_id)))
      return true;  // ReadRecord retries the pending removal.
    record.erase("credential_store");
  }
  if (WriteMetadata(path, record, modified)) return true;
  // A first save has no legacy source to finish the operation on restart.
  if (mode == WriteMode::NewCredential && record.contains("credential_store"))
    credential_store::Remove(Purpose::Connection, CredentialTarget(connection.remote_id));
  return false;
}

bool Thumbnail::ReadRecord(const std::filesystem::path& path,
                           RecentConnection* connection, ReadMode mode, WriteMode* next_write) {
  std::ifstream input(path, std::ios::binary);
  auto record = nlohmann::json::parse(input, nullptr, false);
  input.close();
  if (!record.is_object()) return false;
  try {
    connection->remote_id = record.value("remote_id", "");
    if (path.stem() != connection->remote_id) return false;
    if (record.value("credential_store", "") == "delete") {
      if (!IsRemoteId(connection->remote_id) && !IsLanRecordId(connection->remote_id))
        return false;
      if (mode == ReadMode::Metadata) {
        connection->remember_password = true;
        if (next_write) *next_write = WriteMode::PreserveExisting;
        return true;
      }
      if (mode == ReadMode::List &&
          credential_store::Remove(Purpose::Connection, CredentialTarget(connection->remote_id)) &&
          unlock::ForgetPassword(UnlockHistoryKey(connection->remote_id)))
        std::filesystem::remove(path);
      return false;
    }
    const auto kind = record.value("kind", "cloud_id");
    connection->remote_host_name = record.value("host_name", "");
    connection->platform = ParseHostPlatform(record.value("platform", "unknown"));
    if (kind == "incoming_lan" || kind == "incoming_cloud") {
      connection->incoming_lan = kind == "incoming_lan";
      connection->controller_id = record.at("controller_id").get<std::string>();
      const auto& timestamp = record.at("connected_at");
      if (!timestamp.is_number_integer()) return false;
      connection->connected_at = timestamp.get<int64_t>();
      return connection->connected_at > 0 && IsIncomingRecordId(connection->remote_id) &&
             connection->remote_id ==
                 IncomingRecordId(connection->controller_id, connection->incoming_lan);
    }
    if (kind == "lan_direct") {
      const auto& target = record.at("lan");
      connection->lan = {target.at("address"), target.at("port")};
      const auto legacy_device = target.value("device_id", "");
      const bool legacy_id = legacy_device.size() == 32 &&
          connection->remote_id == "lan-" + Digest("lan_direct/" + legacy_device);
      if (!IsLanRecordId(connection->remote_id) ||
          (!legacy_id &&
           connection->remote_id !=
               LanRecordId(connection->lan.address, connection->lan.port)) ||
          !connection->lan.port || connection->lan.port > 65535 ||
          connection->lan.address.empty() ||
          (lan::IsDnsName(connection->lan.address)
               ? lan::ParseDialEndpoint(connection->lan.address,
                                        connection->lan.port)
                         .host != connection->lan.address
               : !lan::IsIpAddress(connection->lan.address)))
        return false;
    } else if (kind != "cloud_id" || !IsRemoteId(connection->remote_id))
      return false;
    const auto nonce = record.find("shortcut_nonce");
    if (nonce != record.end() && nonce->is_string() &&
        shortcut::ValidToken(nonce->get_ref<const std::string&>()))
      connection->shortcut_nonce = *nonce;
    const bool domain = lan::IsDnsName(connection->lan.address);
    const bool metadata_only = mode == ReadMode::Metadata || mode == ReadMode::Edit;
    const auto store = record.value("credential_store", "");
    if (record.value("version", 0) >= 4 || store == "rejected") {
      if (store == "pending" || store == "rejected") {
        // Count it for cleanup, never for autofill, list display or import.
        connection->remember_password = mode == ReadMode::Metadata;
        if (next_write) *next_write = WriteMode::Pending;
        if (domain && mode == ReadMode::Edit)
          connection->lan.fingerprint = record.value("spki_sha256", "");
        if (mode == ReadMode::Import) return false;
      } else if (store == "forget") {
        connection->remember_password = mode == ReadMode::Metadata;
        if (next_write) *next_write = WriteMode::PreserveExisting;
        if (mode == ReadMode::List &&
            credential_store::Remove(Purpose::Connection, CredentialTarget(connection->remote_id))) {
          record.erase("credential_store");
          WriteMetadata(path, record, std::filesystem::last_write_time(path));
        }
      } else if (store == "system") {
        if (next_write) *next_write = WriteMode::System;
        if (domain) connection->lan.fingerprint = record.value("spki_sha256", "");
        connection->remember_password = metadata_only || mode == ReadMode::List ||
            LoadStoredPassword(CredentialTarget(connection->remote_id), *connection);
        if (!connection->remember_password && mode == ReadMode::Import) return false;
      }
    } else {
      auto encrypted = record.value("password", "");
      if (domain) {
        encrypted.clear();
        const auto credential = record.find("domain_credential");
        if (credential != record.end() && credential->is_object() &&
            credential->value("version", 0) == 1 &&
            credential->value("target", "") == connection->remote_id &&
            lan::ValidFingerprint(credential->value("spki_sha256", ""))) {
          connection->lan.fingerprint = credential->at("spki_sha256");
          encrypted = credential->value("password", "");
        } else if (credential != record.end() && mode == ReadMode::Import) {
          return false;
        }
      }
      connection->remember_password = !encrypted.empty();
      if (next_write && !encrypted.empty()) *next_write = WriteMode::PreserveExisting;
      if (!encrypted.empty() && !metadata_only) {
        connection->password = DecryptLegacyPassword(encrypted);
        connection->remember_password = ValidConnectionPassword(*connection);
        if (!connection->remember_password) {
          connection->password.clear();
          if (mode == ReadMode::Import) return false;
        } else if ((mode == ReadMode::List || mode == ReadMode::Load) &&
                   StoreVerified(CredentialTarget(connection->remote_id), *connection) ==
                       StoreResult::Verified) {
          record["version"] = 4;
          record["credential_store"] = "system";
          if (domain) record["spki_sha256"] = connection->lan.fingerprint;
          record.erase("password");
          record.erase("domain_credential");
          WriteMetadata(path, record, std::filesystem::last_write_time(path));
        }
      }
    }
    const auto image = path.parent_path() / (connection->remote_id + ".png");
    if (save_previews_ && std::filesystem::is_regular_file(image)) {
      connection->image_path = image;
    }
    return true;
  } catch (const nlohmann::json::exception&) {
    return false;
  }
}

int Thumbnail::SetSavePreviews(bool enabled) try {
  std::lock_guard lock(mutex_);
  save_previews_ = enabled;
  if (enabled) return 0;
  if (!available_) return -1;
  // A legacy filename carries the record; its contents are only the preview.
  // Clearing previews must work even while the credential store is locked.
  std::error_code error;
  for (const auto& path : FindThumbnailPath(save_path_)) {
    const auto id = path.stem().string();
    if (IsLegacyFilename(path.filename().string()) && std::filesystem::file_size(path)) {
      const auto modified = std::filesystem::last_write_time(path);
      std::filesystem::resize_file(path, 0, error);
      if (!error) std::filesystem::last_write_time(path, modified, error);
    } else if (path.extension() == ".png" &&
               (IsRemoteId(id) || IsLanRecordId(id) || IsIncomingRecordId(id))) {
      std::filesystem::remove(path, error);
    }
    if (error) return -1;
  }
  return 0;
} catch (const std::filesystem::filesystem_error& error) {
  LOG_WARN("Could not clear previews in '{}': {}", save_path_, error.code().message());
  return -1;
}

int Thumbnail::SaveIncomingConnection(const RecentConnection& connection,
                                      uint64_t generation) {
  if (!available_) return -1;
  if (connection.connected_at <= 0 || !IsIncomingRecordId(connection.remote_id) ||
      connection.remote_id != IncomingRecordId(connection.controller_id,
                                               connection.incoming_lan))
    return -1;
  std::lock_guard lock(mutex_);
  if (generation != RecordGeneration(connection.remote_id)) return 0;
  RecentConnection previous;
  const auto path =
      std::filesystem::path(save_path_) / (connection.remote_id + ".json");
  const bool exists = ReadRecord(path, &previous);
  if (!exists) previous = {};
  if (exists && connection.connected_at < previous.connected_at) return 0;

  RecentConnection updated;
  updated.remote_id = connection.remote_id;
  updated.controller_id = connection.controller_id;
  updated.incoming_lan = connection.incoming_lan;
  updated.connected_at = connection.connected_at;
  updated.remote_host_name = connection.remote_host_name.empty()
                                 ? previous.remote_host_name : connection.remote_host_name;
  updated.platform = connection.platform == HostPlatform::Unknown
                         ? previous.platform : connection.platform;
  if (exists && updated.connected_at == previous.connected_at &&
      updated.remote_host_name == previous.remote_host_name &&
      updated.platform == previous.platform)
    return 0;
  return WriteRecord(updated) ? 0 : -1;
}

int Thumbnail::SaveToThumbnail(const char* nv12, int width, int height,
                               const std::string& remote_id,
                               const std::string& host_name,
                               const std::string& password,
                               HostPlatform platform, const LanTarget* lan, uint64_t generation,
                               uint64_t password_revision, bool preserve_password,
                               bool* password_failed) {
  if (password_failed) *password_failed = false;
  // Do not update the credential store if its history record cannot be saved.
  if (!available_) return -1;
  std::lock_guard lock(mutex_);
  if (generation != RecordGeneration(remote_id)) return 0;
  // Successful connections are history even without saved credentials.
  if (lan ? (!IsLanRecordId(remote_id) ||
             remote_id != LanRecordId(lan->address, lan->port))
          : !IsRemoteId(remote_id))
    return -1;
  RecentConnection connection;
  const auto path = std::filesystem::path(save_path_) / (remote_id + ".json");
  WriteMode mode = WriteMode::NewCredential;
  const bool has_record = ReadRecord(path, &connection, ReadMode::Metadata, &mode);
  if (!has_record) {
    connection = {};
    mode = WriteMode::NewCredential;
  }
  connection.remote_id = remote_id;
  if (!host_name.empty()) connection.remote_host_name = host_name;
  connection.lan = lan ? *lan : LanTarget{};
  connection.password = password;
  connection.remember_password = !connection.password.empty();
  if (platform != HostPlatform::Unknown) connection.platform = platform;
  if (password_revision == password_revisions_[remote_id] && !(preserve_password && has_record)) {
    if (!WriteRecord(connection, {}, mode, password_failed)) return -1;
  } else {
    // A session opened before a manual edit can still update its preview and
    // host metadata, but it no longer owns the saved password or its TLS pin.
    std::ifstream input(path, std::ios::binary);
    auto record = nlohmann::json::parse(input, nullptr, false);
    input.close();
    if (!record.is_object()) return -1;
    record["host_name"] = connection.remote_host_name;
    record["platform"] = HostPlatformName(connection.platform);
    if (!WriteMetadata(path, record, {})) return -1;
  }

  const auto image = std::filesystem::path(save_path_) / (remote_id + ".png");
  if (save_previews_ && nv12 && width > 0 && height > 0) {
    const double scale = std::min(1.0, double(kPreviewMaxEdge) /
                                          std::max(width, height));
    const int image_width = std::max(1, int(std::lround(width * scale)));
    const int image_height = std::max(1, int(std::lround(height * scale)));
    std::vector<uint8_t> rgba(size_t(image_width) * image_height * 4);
    if (!ScaleNv12ToABGR(nv12, width, height, image_width, image_height,
                         rgba.data()) ||
        !stbi_write_png(image.string().c_str(), image_width, image_height, 4,
                         rgba.data(), image_width * 4))
      return -1;
  } else if (!save_previews_) {
    std::error_code error;
    std::filesystem::remove(image, error);
    if (error) return -1;
  }
  return 0;
}

int Thumbnail::LoadThumbnail(
    std::vector<std::pair<std::string, RecentConnection>>& recent_connections) try {
  std::lock_guard lock(mutex_);
  recent_connections.clear();
  if (!available_) return -1;
  credential_store::ScopedAccess access(credential_store::ScopedAccess::Mode::Background);
  return LoadThumbnailLocked(recent_connections);
} catch (const std::filesystem::filesystem_error& error) {
  // Legacy filenames may include credentials. Log only the directory.
  LOG_WARN("Could not load history in '{}': {}", save_path_, error.code().message());
  return -1;
}

#ifdef __APPLE__
bool Thumbnail::PrepareMacKeychain(const std::string& cache_directory,
                                   const std::vector<std::string>& remembered_ids) const {
  if (!available_) return false;
  std::vector<std::string> targets;
  targets.reserve(remembered_ids.size());
  for (const auto& id : remembered_ids) targets.push_back(CredentialTarget(id));
  return credential_store::PrepareMacKeychain(cache_directory, targets);
}
#endif

std::string Thumbnail::LoadConnectionPassword(const std::string& id, ConnectionOrigin origin,
                                              const std::string& expected_fingerprint) try {
  if (!available_ || (!IsRemoteId(id) && !IsLanRecordId(id))) return {};
  std::lock_guard lock(mutex_);
  using Access = credential_store::ScopedAccess;
  Access access(origin == ConnectionOrigin::Foreground ? Access::Mode::SelectedConnection
                                                       : Access::Mode::Background);
  RecentConnection connection;
  const auto path = std::filesystem::path(save_path_) / (id + ".json");
  if (std::filesystem::exists(path)) {
    if (ReadRecord(path, &connection) && connection.remember_password &&
        connection.lan.fingerprint == expected_fingerprint)
      return connection.password;
  } else if (IsRemoteId(id)) {
    // A locked vault can leave the original filename pending migration.
    for (const auto& file : FindThumbnailPath(save_path_)) {
      const auto name = file.filename().string();
      if (IsLegacyFilename(name) && name.compare(0, id.size(), id) == 0 &&
          ReadLegacyFilename(name, connection))
        return connection.password;
    }
  }
  return {};
} catch (const std::filesystem::filesystem_error& error) {
  LOG_WARN("Could not read history in '{}': {}", save_path_, error.code().message());
  return {};
}

bool Thumbnail::ReadLegacyFilename(const std::string& name, RecentConnection& connection) {
  if (!IsLegacyFilename(name)) return false;
  connection.remote_id = name.substr(0, 9);
  connection.remember_password = name[9] == 'Y';
  const auto separator = connection.remember_password ? name.find('@', 10) : std::string::npos;
  connection.remote_host_name = name.substr(10, separator - 10);
  if (!connection.remember_password) return true;
  if (separator == std::string::npos) return false;
  connection.password = DecryptLegacyPassword(name.substr(separator + 1));
  return ValidConnectionPassword(connection);
}

bool Thumbnail::LoadForImport(std::vector<std::pair<std::string, RecentConnection>>& records) {
  std::lock_guard lock(mutex_);
  records.clear();
  if (!available_) return false;
  bool complete = true;
  const auto paths = FindThumbnailPath(save_path_);
  std::vector<std::pair<std::string, RecentConnection>> filenames;
  for (const auto& path : paths) {
    const auto name = path.filename().string();
    RecentConnection connection;
    if (IsLegacyFilename(name)) {
      if (ReadLegacyFilename(name, connection))
        filenames.emplace_back(name, std::move(connection));
      else
        complete = false;
    } else if (path.extension() == ".json") {
      if (ReadRecord(path, &connection, ReadMode::Import))
        records.emplace_back(name, std::move(connection));
      else
        complete = false;
    }
  }
  // JSON wins over older filenames on retry. Within each format, newest wins.
  records.insert(records.end(), std::make_move_iterator(filenames.begin()),
                 std::make_move_iterator(filenames.end()));
  return complete;
}

int Thumbnail::LoadThumbnailLocked(
    std::vector<std::pair<std::string, RecentConnection>>& recent_connections) {
  int result = 0;
  std::map<std::string, RecentConnection> records;
  std::set<std::string> deferred;
  const auto paths = FindThumbnailPath(save_path_);
  for (const auto& path : paths) {
    if (path.extension() != ".json") continue;
    RecentConnection connection;
    if (ReadRecord(path, &connection, ReadMode::List)) {
      OPENSSL_cleanse(connection.password.data(), connection.password.size());
      connection.password.clear();
      records.emplace(connection.remote_id, connection);
    }
  }
  for (const auto& path : paths) {
    const auto filename = path.filename().string();
    if (!IsLegacyFilename(filename)) continue;
    const auto remote_id = filename.substr(0, 9);
    if (deferred.count(remote_id)) continue;
    if (!records.count(remote_id)) {
      RecentConnection connection;
      if (!ReadLegacyFilename(filename, connection)) {
        result = -1;
        continue;
      }
      const bool migrated = WriteRecord(connection, std::filesystem::last_write_time(path));
      OPENSSL_cleanse(connection.password.data(), connection.password.size());
      connection.password.clear();
      if (!migrated) {
        deferred.insert(remote_id);
        result = -1;
        recent_connections.emplace_back(remote_id, connection);
        continue;
      }
      records.emplace(remote_id, connection);
    }
    auto& connection = records.at(remote_id);
    if (save_previews_ && connection.image_path.empty() && std::filesystem::file_size(path)) {
      const auto image =
          std::filesystem::path(save_path_) / (remote_id + ".png");
      std::error_code error;
      std::filesystem::copy_file(
          path, image, std::filesystem::copy_options::overwrite_existing,
          error);
      if (error) {
        // Keep the original preview available and retry migration next load.
        connection.image_path = path;
        result = -1;
        continue;
      }
      connection.image_path = image;
    }
    std::error_code error;
    std::filesystem::remove(path, error);
    if (error) result = -1;
  }
  // Sort by metadata timestamps, unaffected by preview deletion or migration.
  for (const auto& path : FindThumbnailPath(save_path_)) {
    if (path.extension() == ".json") {
      const auto it = records.find(path.stem().string());
      if (it != records.end()) {
        recent_connections.emplace_back(it->first, it->second);
      }
    } else if (!save_previews_ && path.extension() == ".png" &&
               (IsRemoteId(path.stem().string()) || IsLanRecordId(path.stem().string()) ||
                IsIncomingRecordId(path.stem().string()))) {
      std::error_code error;
      std::filesystem::remove(path, error);
      if (error) result = -1;
    }
  }
  return result;
}

bool Thumbnail::DecodeImage(const std::filesystem::path& image_path,
                            int target_width, int target_height,
                            std::vector<unsigned char>* rgba, int* width,
                            int* height) const {
  if (!rgba || !width || !height || target_width <= 0 || target_height <= 0) {
    return false;
  }
  rgba->clear();
  *width = *height = 0;
  int source_width = 0, source_height = 0, channels = 0;
  std::unique_lock lock(mutex_);
  const std::unique_ptr<unsigned char, decltype(&stbi_image_free)> pixels(
      stbi_load(image_path.string().c_str(), &source_width, &source_height,
                &channels, 4), stbi_image_free);
  lock.unlock();
  if (!pixels || source_width <= 0 || source_height <= 0)
    return false;

  // Match image-fit: cover, cropping once from the original cached image.
  int crop_width = source_width, crop_height = source_height;
  if (int64_t(source_width) * target_height >
      int64_t(source_height) * target_width)
    crop_width = std::max(1, int(int64_t(source_height) * target_width /
                                target_height));
  else
    crop_height = std::max(1, int(int64_t(source_width) * target_height /
                                 target_width));
  const double scale = std::min({1.0, double(crop_width) / target_width,
                                double(crop_height) / target_height});
  const int output_width = std::max(1, int(std::lround(target_width * scale)));
  const int output_height = std::max(1, int(std::lround(target_height * scale)));
  const auto* cropped = pixels.get() +
      (size_t((source_height - crop_height) / 2) * source_width +
       (source_width - crop_width) / 2) * 4;

  // ARGBScale falls back to bilinear for general box downsampling. Scale
  // separate color planes to get area filtering without another YUV conversion.
  const size_t source_area = size_t(crop_width) * crop_height;
  const size_t output_area = size_t(output_width) * output_height;
  std::vector<uint8_t> source_planes(source_area * 4);
  std::vector<uint8_t> output_planes(output_area * 4);
  libyuv::SplitARGBPlane(cropped, source_width * 4,
                         source_planes.data(), crop_width,
                         source_planes.data() + source_area, crop_width,
                         source_planes.data() + source_area * 2, crop_width,
                         source_planes.data() + source_area * 3, crop_width,
                         crop_width, crop_height);
  for (size_t channel = 0; channel < 4; ++channel) {
    if (libyuv::ScalePlane(source_planes.data() + source_area * channel,
                           crop_width, crop_width, crop_height,
                           output_planes.data() + output_area * channel,
                           output_width, output_width, output_height,
                           libyuv::kFilterBox) != 0)
      return false;
  }
  rgba->resize(output_area * 4);
  libyuv::MergeARGBPlane(output_planes.data(), output_width,
                         output_planes.data() + output_area, output_width,
                         output_planes.data() + output_area * 2, output_width,
                         output_planes.data() + output_area * 3, output_width,
                         rgba->data(), output_width * 4,
                         output_width, output_height);
  *width = output_width;
  *height = output_height;
  return true;
}

bool Thumbnail::DeleteMetadata(const std::filesystem::path& path, bool legacy_password) {
  const auto id = path.stem().string();
  RecentConnection connection;
  const bool saved = ReadRecord(path, &connection, ReadMode::Metadata)
      ? connection.remember_password
      : std::filesystem::exists(path) && (IsRemoteId(id) || IsLanRecordId(id));
  const bool forgot_unlock = IsIncomingRecordId(id) || unlock::ForgetPassword(UnlockHistoryKey(id));
  if (!forgot_unlock || ((saved || legacy_password) &&
      !credential_store::Remove(Purpose::Connection, CredentialTarget(id)))) {
    // Hide the row and erase the ciphertext now. Keep only the ID needed to
    // retry system credential deletion after the vault becomes available.
    return WriteMetadata(path, {{"version", 4}, {"remote_id", id}, {"credential_store", "delete"}}, {});
  }
  std::filesystem::remove(path);
  return true;
}

int Thumbnail::DeleteThumbnail(const std::string& filename_keyword) try {
  if (!available_) return -1;
  std::lock_guard lock(mutex_);
  auto id = filename_keyword;
  const bool cloud = IsRemoteId(id.substr(0, 9));
  if (cloud) id.resize(9);
  else if (!IsLanRecordId(id) && !IsIncomingRecordId(id)) return -1;
  ClaimRecordGeneration(id);
  const auto directory = std::filesystem::path(save_path_);
  std::filesystem::remove(directory / (id + ".png"));
  bool legacy_password = false;
  if (cloud) {
    for (const auto& entry : std::filesystem::directory_iterator(directory)) {
      const auto name = entry.path().filename().string();
      if (entry.is_regular_file() && IsLegacyFilename(name) && name.compare(0, 9, id) == 0) {
        legacy_password |= name[9] == 'Y';
        std::filesystem::remove(entry.path());
      }
    }
  }
  return DeleteMetadata(directory / (id + ".json"), legacy_password) ? 0 : -1;
} catch (const std::filesystem::filesystem_error& error) {
  LOG_ERROR("Could not delete recent connection: {}", error.code().message());
  return -1;
}

std::vector<std::filesystem::path> Thumbnail::FindThumbnailPath(
    const std::filesystem::path& directory) {
  std::vector<std::filesystem::path> thumbnails_path;

  // Let the caller distinguish an unreadable store from an empty one.
  for (const auto& entry : std::filesystem::directory_iterator(directory)) {
    if (entry.is_regular_file()) {
      thumbnails_path.push_back(entry.path());
    }
  }

  std::sort(thumbnails_path.begin(), thumbnails_path.end(),
            [](const std::filesystem::path& a, const std::filesystem::path& b) {
              return std::filesystem::last_write_time(a) >
                     std::filesystem::last_write_time(b);
            });

  return thumbnails_path;
}

int Thumbnail::DeleteAllFilesInDirectory() {
  if (!available_) return -1;
  std::lock_guard lock(mutex_);
  if (!std::filesystem::is_directory(save_path_)) return -1;
  std::map<std::filesystem::path, bool> metadata;
  for (const auto& entry : std::filesystem::directory_iterator(save_path_)) {
    if (!entry.is_regular_file()) continue;
    const auto path = entry.path();
    const auto name = path.filename().string();
    const auto id = path.stem().string();
    if (IsLegacyFilename(name)) {
      metadata[path.parent_path() / (name.substr(0, 9) + ".json")] |= name[9] == 'Y';
    } else if (path.extension() == ".json" &&
               (IsRemoteId(id) || IsLanRecordId(id) || IsIncomingRecordId(id))) {
      metadata.try_emplace(path, false);
      continue;
    }
    std::filesystem::remove(path);
  }
  for (const auto& [path, legacy_password] : metadata) {
    ClaimRecordGeneration(path.stem().string());
    if (!DeleteMetadata(path, legacy_password)) return -1;
  }
  return 0;
}

std::string Thumbnail::DecryptLegacyPassword(const std::string& hex) const {
  // Older JSON writers included the hex encoder's terminating NUL. Legacy
  // filenames omit it. Every supported connection password fits one CBC block.
  if (hex.size() != 2 * AES_BLOCK_SIZE &&
      !(hex.size() == 2 * AES_BLOCK_SIZE + 1 && hex.back() == '\0')) return {};
  unsigned char cipher[AES_BLOCK_SIZE];
  size_t size = 0;
  if (!OPENSSL_hexstr2buf_ex(cipher, sizeof(cipher), &size, hex.c_str(), '\0') ||
      size != sizeof(cipher)) return {};
  const std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> ctx(
      EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
  Secret plaintext;
  plaintext.text.resize(2 * AES_BLOCK_SIZE);
  auto* out = reinterpret_cast<unsigned char*>(plaintext.text.data());
  int written = 0, final = 0;
  if (!ctx || EVP_DecryptInit_ex(ctx.get(), EVP_aes_128_cbc(), nullptr, aes128_key_, aes128_iv_) != 1 ||
      EVP_DecryptUpdate(ctx.get(), out, &written, cipher, sizeof(cipher)) != 1 ||
      EVP_DecryptFinal_ex(ctx.get(), out + written, &final) != 1) return {};
  return plaintext.text.substr(0, written + final);
}
}  // namespace crossdesk
