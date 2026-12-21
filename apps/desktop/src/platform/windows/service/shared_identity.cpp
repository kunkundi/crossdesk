#include "shared_identity.h"

#include <algorithm>
#include <cstring>
#include <nlohmann/json.hpp>
#include <openssl/rand.h>
#include <set>
#include <stdexcept>
#include <system_error>

#include "common/credential_cache.h"
#include "common/server_identities.h"
#include "private_file.h"
#include "unattended_config.h"

namespace crossdesk {
namespace {
using Json = nlohmann::json;
constexpr wchar_t kPowerGrant[] = L"unattended-power.json";
constexpr wchar_t kSnapshot[] = L"shared-identity.json";
constexpr wchar_t kGuiOwner[] = L"gui-owner.json";

struct Handle {
  HANDLE value = INVALID_HANDLE_VALUE;
  ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};
void Require(bool ok, const char* message) {
  if (!ok) throw std::runtime_error(message);
}
void RequireMachineDirectory(bool create) {
  std::string diagnostic;
  if (!RepairUnattendedDirectory(create, &diagnostic))
    throw std::runtime_error("Cannot prepare machine identity directory: " + diagnostic);
}
[[noreturn]] void ThrowIoError(DWORD code, const char* operation) {
  throw std::system_error(static_cast<int>(code), std::system_category(), operation);
}
uint64_t Created(HANDLE process) {
  FILETIME created{}, exited{}, kernel{}, user{};
  if (!GetProcessTimes(process, &created, &exited, &kernel, &user)) return 0;
  return (uint64_t(created.dwHighDateTime) << 32) | created.dwLowDateTime;
}
std::wstring ProcessPath(HANDLE process) {
  wchar_t path[32768]{};
  DWORD count = 32768;
  if (!QueryFullProcessImageNameW(process, 0, path, &count)) return {};
  return {path, count};
}
std::string Read(const std::filesystem::path& path, DWORD limit = 256 * 1024) {
  const DWORD sharing = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
  const auto root = UnattendedDataPath();
  std::string diagnostic;
  Handle file{path.parent_path() == root
      ? unattended_detail::OpenPrivateMachineFile(root, path, GENERIC_READ,
            sharing, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, &diagnostic)
      : CreateFileW(path.c_str(), GENERIC_READ, sharing, nullptr, OPEN_EXISTING,
                    FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
  if (file.value == INVALID_HANDLE_VALUE) {
    const DWORD code = GetLastError();
    const auto name = path.filename().string();
    if (!diagnostic.empty()) {
      const auto recovery = path.filename() == kSnapshot
          ? ". Restore the machine identity from a trusted backup." : "";
      throw std::runtime_error(name + ": " + diagnostic + recovery);
    }
    throw std::system_error(static_cast<int>(code), std::system_category(),
                            "Cannot open " + name);
  }
  BY_HANDLE_FILE_INFORMATION info{};
  Require(GetFileInformationByHandle(file.value, &info) &&
      !(info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) &&
      info.nNumberOfLinks == 1 && !info.nFileSizeHigh && info.nFileSizeLow <= limit,
      "Invalid shared identity file");
  std::string value(info.nFileSizeLow, '\0');
  DWORD read = 0;
  if (!ReadFile(file.value, value.data(), static_cast<DWORD>(value.size()), &read, nullptr))
    ThrowIoError(GetLastError(), "Cannot read shared identity data");
  Require(read == value.size(), "Incomplete shared identity data");
  return value;
}
Json Document(const std::filesystem::path& path) {
  auto document = Json::parse(Read(path), nullptr, false);
  Require(document.is_object(), "Invalid shared identity document");
  return document;
}
Json PrivateDocument(const std::filesystem::path& path) {
  auto document = Json::parse(private_file::Read(path), nullptr, false);
  Require(document.is_object(), "Invalid private identity document");
  return document;
}
void WriteMachine(const wchar_t* name, const std::string& contents) {
  const auto root = UnattendedDataPath();
  if (!unattended_detail::WritePrivateMachineFile(root, root / name, contents))
    ThrowIoError(GetLastError(), "Cannot persist machine identity");
}
HANDLE Lock(const wchar_t* name) {
  const auto root = UnattendedDataPath();
  return unattended_detail::OpenPrivateMachineFile(root,
      root / name, GENERIC_READ | GENERIC_WRITE, 0, OPEN_ALWAYS);
}
std::string Hex(const std::string& bytes) {
  constexpr char digits[] = "0123456789abcdef";
  std::string result;
  for (unsigned char byte : bytes) { result += digits[byte >> 4]; result += digits[byte & 15]; }
  return result;
}
std::string Unhex(const std::string& text) {
  Require(text.size() % 2 == 0, "Invalid identity cache encoding");
  const auto nibble = [](char c) -> unsigned {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    throw std::runtime_error("Invalid identity cache encoding");
  };
  std::string bytes;
  for (size_t i = 0; i < text.size(); i += 2)
    bytes += static_cast<char>((nibble(text[i]) << 4) | nibble(text[i + 1]));
  return bytes;
}
credential_cache::CacheV3 ValidateCache(const std::string& bytes, bool allow_unregistered) {
  Require(bytes.size() == sizeof(credential_cache::CacheV3), "Missing valid v3 identity cache");
  credential_cache::CacheV3 cache{};
  std::memcpy(&cache, bytes.data(), sizeof(cache));
  Require(credential_cache::Valid(cache), "Invalid identity cache checksum");
  const auto valid = [](const char* identity) {
    if (!identity[0]) return true;
    if (identity[16] || identity[9] != '@') return false;
    for (int i = 0; i < 9; ++i) if (identity[i] < '0' || identity[i] > '9') return false;
    for (int i = 10; i < 16; ++i) if (!identity[i]) return false;
    return true;
  };
  Require(valid(cache.base.client_id_with_password) && valid(cache.base.self_hosted_id) &&
          valid(cache.pending_identity), "Invalid device identity in the local cache");
  Require(allow_unregistered || cache.base.client_id_with_password[0] || cache.base.self_hosted_id[0],
          "Connect once to obtain a device ID before enabling unattended startup");
  return cache;
}
void PreserveLocalCipher(const std::filesystem::path& directory,
                         credential_cache::CacheV3& destination, bool gui) {
  bool existing = false;
  for (const char* name : {"secure_cache_v3.enc", "secure_cache_v2.enc", "secure_cache.enc"}) {
    const auto path = directory / name;
    if (!std::filesystem::exists(path)) continue;
    existing = true;
    const auto bytes = Read(path);
    if (std::strcmp(name, "secure_cache_v3.enc") == 0 &&
        bytes.size() == sizeof(credential_cache::CacheV3)) {
      credential_cache::CacheV3 local{};
      std::memcpy(&local, bytes.data(), sizeof(local));
      if (!credential_cache::Valid(local)) continue;
      std::memcpy(destination.base.key, local.base.key, sizeof(local.base.key));
      std::memcpy(destination.base.iv, local.base.iv, sizeof(local.base.iv));
      return;
    }
    if (std::strcmp(name, "secure_cache_v2.enc") == 0 &&
        bytes.size() == sizeof(credential_cache::CacheV2)) {
      credential_cache::CacheV2 local{};
      std::memcpy(&local, bytes.data(), sizeof(local));
      std::memcpy(destination.base.key, local.key, sizeof(local.key));
      std::memcpy(destination.base.iv, local.iv, sizeof(local.iv));
      return;
    }
    if (std::strcmp(name, "secure_cache.enc") == 0 &&
        bytes.size() == sizeof(credential_cache::CacheV1)) {
      credential_cache::CacheV1 local{};
      std::memcpy(&local, bytes.data(), sizeof(local));
      std::memcpy(destination.base.key, local.key, sizeof(local.key));
      std::memcpy(destination.base.iv, local.iv, sizeof(local.iv));
      return;
    }
  }
  Require(!gui || !existing, "Cannot preserve this user's saved-connection encryption keys");
  Require(RAND_bytes(destination.base.key, sizeof(destination.base.key)) == 1 &&
          RAND_bytes(destination.base.iv, sizeof(destination.base.iv)) == 1,
          "Cannot create local cache encryption keys");
}
void ValidateTrustedDevices(const Json& devices) {
  Require(devices.at("version") == 2 && !devices.contains("private_key") &&
          devices.at("devices").is_array() && devices.at("devices").size() <= 128,
          "Invalid shared trusted device store");
  std::set<std::string> keys;
  for (const auto& device : devices.at("devices")) {
    const auto key = device.at("public_key").get<std::string>();
    Require(Unhex(key).size() == 32 && keys.insert(key).second,
            "Invalid shared trusted device key");
    for (const char* field : {"name", "device_id"}) {
      const auto label = device.at(field).get<std::string>();
      Require(label.size() <= 128 && std::none_of(label.begin(), label.end(),
                  [](unsigned char c) { return c < 32 || c == 127; }),
              "Invalid shared trusted device label");
    }
  }
}
Json Snapshot() {
  std::string diagnostic;
  if (!PrepareUnattendedDirectory(false, &diagnostic))
    throw std::runtime_error("Machine identity directory is not private: " + diagnostic);
  auto data = Document(UnattendedDataPath() / kSnapshot);
  Require(data.at("version") == 1 && data.at("host_config").is_string(),
          "Unsupported shared identity version");
  const auto servers = data.contains("server_identities")
      ? ServerIdentities::Decode(data.at("server_identities")) : ServerIdentities{};
  const auto cache = ValidateCache(Unhex(data.at("cache_v3").get<std::string>()),
                data.value("lan_bootstrap", false) || !servers.entries.empty() ||
                !servers.unassigned.empty());
  Require(data.contains("server_identities") || !ServerIdentities::Migrated(cache.base.self_hosted_id),
          "Missing shared server identities");
  Require(Unhex(data.at("trust_private_key").get<std::string>()).size() == 32,
          "Invalid shared device identity key");
  ValidateTrustedDevices(data.at("trusted_devices"));
  return data;
}
bool SameOwner(const Json& owner) {
  return owner.value("pid", 0u) == GetCurrentProcessId() &&
         owner.value("created", uint64_t{0}) == Created(GetCurrentProcess());
}
void RemoveGuiOwner() {
  try {
    if (SameOwner(Document(UnattendedDataPath() / kGuiOwner)))
      DeleteFileW((UnattendedDataPath() / kGuiOwner).c_str());
  } catch (...) {}
}
// Initial publication runs under the service command lease before the host starts.
// Only migrate scoped UUIDs. Local credentials and arbitrary profile files stay in place.
void SeedDiagnosticIds(const std::filesystem::path& source) {
  try {
    const auto destination = UnattendedDataPath() / L"diagnostics";
    if (!std::filesystem::is_directory(std::filesystem::symlink_status(source)) ||
        !unattended_detail::PreparePrivateDirectory(destination, true)) return;
    for (const auto& entry : std::filesystem::directory_iterator(source)) {
      const auto name = entry.path().filename().wstring();
      if (name.size() != 67 || name.substr(64) != L".id" ||
          name.substr(0, 64).find_first_not_of(L"0123456789abcdef") != std::wstring::npos ||
          std::filesystem::exists(destination / name)) continue;
      const auto value = Read(entry.path(), 36);
      if (value.size() != 36 || value[14] != '4' || value[8] != '-' || value[13] != '-' ||
          value[18] != '-' || value[23] != '-' || std::count(value.begin(), value.end(), '-') != 4 ||
          value.find_first_not_of("0123456789abcdef-") != std::string::npos ||
          std::string("89ab").find(value[19]) == std::string::npos) continue;
      unattended_detail::WritePrivateMachineFile(destination, destination / name, value);
    }
  } catch (const std::exception&) {}  // Optional diagnostic storage.
}
}  // namespace

SharedHostIdentity::SharedHostIdentity(std::filesystem::path cache,
    std::filesystem::path trusted, HANDLE lease, bool gui)
    : cache_(std::move(cache)), trusted_(std::move(trusted)), lease_(lease), gui_(gui) {}

SharedHostIdentity::~SharedHostIdentity() {
  if (gui_) RemoveGuiOwner();
  if (lease_ != INVALID_HANDLE_VALUE) CloseHandle(lease_);
}

bool SharedHostIdentity::Configured() {
  const auto path = UnattendedDataPath() / kSnapshot;
  const DWORD attributes = GetFileAttributesW(path.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES;
}

SharedHostIdentity::StoredStatus SharedHostIdentity::ReadStoredStatus() {
  const auto data = Snapshot();
  StoredStatus result;
  result.config = data.at("host_config").get<std::string>();
  const auto bytes = Unhex(data.at("cache_v3").get<std::string>());
  const auto cache = ValidateCache(bytes, true);
  result.password_pending = cache.pending_identity[0] != 0;
  if (cache.base.client_id_with_password[0])
    result.device_ids[""] = std::string(cache.base.client_id_with_password, 9);
  if (data.contains("server_identities")) {
    const auto identities = ServerIdentities::Decode(data.at("server_identities"));
    for (const auto& [key, identity] : identities.entries)
      result.device_ids[key] = identity.substr(0, 9);
  }
  return result;
}

std::filesystem::path SharedHostIdentity::LanDirectory() {
  static const auto directory = [] {
    const auto root = UnattendedDataPath();
    return root.empty() ? root : root / L"lan";
  }();
  return directory;
}

std::shared_ptr<void> SharedHostIdentity::ClaimLanListeners() {
  HANDLE handle = Lock(L"lan-listeners.lock");
  if (handle == INVALID_HANDLE_VALUE) return {};
  return {handle, [](HANDLE owned) { CloseHandle(owned); }};
}

std::string SharedHostIdentity::ReadLanFile(const std::filesystem::path& path) {
  const auto directory = LanDirectory();
  Require(!directory.empty() && path.parent_path() == directory &&
          PrepareUnattendedDirectory(false), "Invalid machine LAN directory");
  Handle file{unattended_detail::OpenPrivateMachineFile(directory, path, GENERIC_READ,
      FILE_SHARE_READ | FILE_SHARE_DELETE, OPEN_EXISTING)};
  if (file.value == INVALID_HANDLE_VALUE) ThrowIoError(GetLastError(), "Cannot open machine LAN profile");
  LARGE_INTEGER size{};
  Require(GetFileSizeEx(file.value, &size) && size.QuadPart >= 0 && size.QuadPart <= 65536,
          "Invalid machine LAN profile size");
  std::string bytes(static_cast<size_t>(size.QuadPart), '\0');
  DWORD count = 0;
  Require(ReadFile(file.value, bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr) &&
          count == bytes.size(), "Cannot read machine LAN profile");
  return bytes;
}

void SharedHostIdentity::WriteLanFile(const std::filesystem::path& path, const std::string& data) {
  const auto directory = LanDirectory();
  Require(!directory.empty() && path.parent_path() == directory && PrepareUnattendedDirectory(false) &&
          unattended_detail::WritePrivateMachineFile(directory, path, data), "Cannot save machine LAN profile");
}

void SharedHostIdentity::PrepareLanProfile(const std::filesystem::path& source) {
  RequireMachineDirectory(true);
  const auto directory = LanDirectory();
  Require(unattended_detail::PreparePrivateDirectory(directory, true), "Cannot protect machine LAN directory");
  Handle claim{Lock(L"lan-setup.lock")};
  Require(claim.value != INVALID_HANDLE_VALUE, "Machine LAN profile is busy");
  // identity.json is the commit marker. A retry can finish a partial first copy.
  if (Configured() && std::filesystem::exists(directory / L"identity.json")) return;
  for (const char* name : {"certificate.pem", "private-key.pem", "password-key", "identity.json"})
    WriteLanFile(directory / name, private_file::Read(source / name));
}

std::optional<std::string> SharedHostIdentity::ReadPowerGrant(const std::string& owner) {
  try {
    if (!PrepareUnattendedDirectory(false) || owner.size() != 64) return std::nullopt;
    const auto path = UnattendedDataPath() / kPowerGrant;
    if (std::filesystem::symlink_status(path).type() == std::filesystem::file_type::not_found)
      return std::string{};
    const auto j = Json::parse(Read(path, 1024));
    if (!j.is_object() || j.size() != 3 || j.at("version") != 1 ||
        !j.at("owner").is_string() || !j.at("grant").is_string())
      return std::nullopt;
    // A changed device identity must be explicitly authorized again.
    if (j.at("owner") != owner) return std::string{};
    const auto grant = j.at("grant").get<std::string>();
    if (!grant.empty() && Unhex(grant).size() != 32) return std::nullopt;
    return grant;
  } catch (...) {
    return std::nullopt;
  }
}

bool SharedHostIdentity::SetPowerEnabled(const std::string& owner, bool enabled) {
  try {
    if (!IsAdministratorProcess() || IsLocalSystemProcess() || !PrepareUnattendedDirectory(false) ||
        Unhex(owner).size() != 32) return false;
    std::string grant;
    if (enabled) {
      // Changing the grant invalidates a challenge even if the switch is turned back on.
      std::string nonce(32, '\0');
      if (RAND_bytes(reinterpret_cast<unsigned char*>(nonce.data()), 32) != 1) return false;
      grant = Hex(nonce);
    }
    WriteMachine(kPowerGrant, Json{{"version", 1}, {"owner", owner}, {"grant", grant}}.dump());
    return true;
  } catch (...) {
    return false;
  }
}

bool SharedHostIdentity::GuiPresent(bool* owns_registration) {
  if (owns_registration) *owns_registration = false;
  try {
    if (!PrepareUnattendedDirectory(false)) return false;
    const auto owner = Document(UnattendedDataPath() / kGuiOwner);
    Handle process{OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION,
                                FALSE, owner.at("pid").get<DWORD>())};
    if (!process.value || WaitForSingleObject(process.value, 0) != WAIT_TIMEOUT ||
        !Created(process.value) || Created(process.value) != owner.at("created")) return false;
    DWORD session = 0;
    const bool present = ProcessIdToSessionId(owner.at("pid").get<DWORD>(), &session) && session != 0 &&
        session == owner.at("session").get<DWORD>() &&
        std::filesystem::path(ProcessPath(process.value)).u8string() == owner.at("executable");
    if (present && owns_registration) *owns_registration = owner.value("standalone", false);
    return present;
  } catch (...) { return false; }
}

std::unique_ptr<SharedHostIdentity> SharedHostIdentity::AttachGui(
    const std::filesystem::path& cache, const std::filesystem::path& trusted,
    bool import_existing, std::string& error, bool& retryable) {
  error.clear();
  retryable = false;
  Handle claim;
  bool reserved = false;
  try {
    Require(IsAdministratorProcess() && !IsLocalSystemProcess(), "Shared GUI identity requires an administrator");
    RequireMachineDirectory(true);
    claim.value = Lock(L"gui-claim.lock");
    if (claim.value == INVALID_HANDLE_VALUE)
      ThrowIoError(GetLastError(), "Cannot acquire the GUI attachment lock");
    Require(!GuiPresent(), "Another GUI is already using this machine identity");
    DWORD session = 0;
    Require(ProcessIdToSessionId(GetCurrentProcessId(), &session) && session != 0,
            "A GUI identity requires an interactive session");
    // On a disarmed machine the manually opened GUI may hold the network lease.
    std::optional<bool> preference;
    Handle network;
    if (import_existing && QueryUnattendedPreference(preference) && preference != true)
      network.value = Lock(L"identity-owner.lock");
    const bool standalone = network.value != INVALID_HANDLE_VALUE;
    WriteMachine(kGuiOwner, Json{{"standalone", standalone}, {"pid", GetCurrentProcessId()}, {"created", Created(GetCurrentProcess())},
        {"session", session}, {"executable", std::filesystem::path(ProcessPath(GetCurrentProcess())).u8string()}}.dump());
    reserved = true;
    auto result = std::unique_ptr<SharedHostIdentity>(
        new SharedHostIdentity(cache, trusted, network.value, true));
    network.value = INVALID_HANDLE_VALUE;
    // First-time setup reserves the GUI owner before publishing the snapshot.
    if (import_existing) result->Import();
    return result;
  } catch (const std::system_error& failure) {
    const auto code = failure.code();
    retryable = code.category() == std::system_category() &&
        (code.value() == ERROR_SHARING_VIOLATION || code.value() == ERROR_LOCK_VIOLATION ||
         code.value() == ERROR_USER_MAPPED_FILE || code.value() == ERROR_BUSY);
    error = failure.what();
  } catch (const std::exception& failure) {
    error = failure.what();
  }
  if (reserved) RemoveGuiOwner();
  return nullptr;
}

std::unique_ptr<SharedHostIdentity> SharedHostIdentity::AcquireHost(std::string& error) {
  error.clear();
  try {
    Require(IsLocalSystemProcess(), "Machine identity requires SYSTEM");
    RequireMachineDirectory(false);
    HANDLE lease = Lock(L"identity-owner.lock");
    Require(lease != INVALID_HANDLE_VALUE, "Machine identity is already in use");
    const auto cache = UnattendedDataPath() / L"host";
    auto result = std::unique_ptr<SharedHostIdentity>(
        new SharedHostIdentity(cache, cache / L"trusted-devices", lease, false));
    result->Import();
    private_file::Write(cache / "config.ini", result->host_config_);
    return result;
  } catch (const std::exception& failure) { error = failure.what(); return nullptr; }
}

void SharedHostIdentity::Import() {
  const auto data = Snapshot();
  lan_bootstrap_ = data.value("lan_bootstrap", false);
  private_file::EnsureDirectory(cache_, gui_);
  private_file::EnsureDirectory(trusted_);
  Json identity{{"version", 1}};
  if (std::filesystem::exists(trusted_ / "identity.json"))
    identity = PrivateDocument(trusted_ / "identity.json");
  else if (std::filesystem::exists(cache_ / "identity.json"))
    identity = PrivateDocument(cache_ / "identity.json");
  Require(identity.is_object() && identity.value("version", 0) == 1,
          "Invalid existing device identity store");
  identity["trust_private_key"] = data.at("trust_private_key");
  const auto bytes = Unhex(data.at("cache_v3").get<std::string>());
  credential_cache::CacheV3 cache{};
  std::memcpy(&cache, bytes.data(), sizeof(cache));
  // These keys encrypt local thumbnails/recent credentials, not the device
  // identity. Sharing them would make another user's saved history unreadable.
  PreserveLocalCipher(cache_, cache, gui_);
  cache.checksum = credential_cache::Checksum(&cache, offsetof(credential_cache::CacheV3, checksum));
  // Validate everything before replacing any user identity data. Both stores
  // stay private to this process's user; their DACLs are never relaxed.
  private_file::Write(trusted_ / "identity.json", identity.dump());
  private_file::Write(trusted_ / "devices.json", data.at("trusted_devices").dump());
  // A legacy machine snapshot must not inherit bindings from a different user.
  ServerIdentities servers;
  if (data.contains("server_identities")) servers = ServerIdentities::Decode(data.at("server_identities"));
  else servers.unassigned = cache.base.self_hosted_id;
  private_file::Write(cache_ / ServerIdentities::kFile, servers.Encode().dump());
  private_file::Write(cache_ / "secure_cache_v3.enc",
                      std::string(reinterpret_cast<const char*>(&cache), sizeof(cache)));
  private_file::Write(cache_ / "secure_cache_v2.enc",
                      std::string(reinterpret_cast<const char*>(&cache.base), sizeof(cache.base)));
  host_config_ = data.at("host_config").get<std::string>();
}

std::string SharedHostIdentity::SerializeSnapshot(const std::string& configuration) const {
  const auto path = cache_ / ServerIdentities::kFile;
  const bool migrated = std::filesystem::exists(path);
  const auto servers = migrated ? ServerIdentities::Decode(PrivateDocument(path)) : ServerIdentities{};
  auto cache = ValidateCache(Read(cache_ / "secure_cache_v3.enc"),
      lan_bootstrap_ || !servers.entries.empty() || !servers.unassigned.empty());
  Require(migrated || !ServerIdentities::Migrated(cache.base.self_hosted_id),
          "Missing private server identities");
  std::memset(cache.base.key, 0, sizeof(cache.base.key));
  std::memset(cache.base.iv, 0, sizeof(cache.base.iv));
  cache.checksum = credential_cache::Checksum(&cache, offsetof(credential_cache::CacheV3, checksum));
  const std::string identity_cache(reinterpret_cast<const char*>(&cache), sizeof(cache));
  // CLI setup can publish an installation that has not run GUI migration yet.
  const auto identity = PrivateDocument(
      std::filesystem::exists(trusted_ / "identity.json")
          ? trusted_ / "identity.json" : cache_ / "identity.json");
  const auto key = identity.at("trust_private_key").get<std::string>();
  Require(Unhex(key).size() == 32, "Invalid device identity key");
  const auto devices = PrivateDocument(trusted_ / "devices.json");
  ValidateTrustedDevices(devices);
  Require(!configuration.empty(), "Shared host configuration is missing");
  Json snapshot{{"version", 1}, {"cache_v3", Hex(identity_cache)}, {"trust_private_key", key},
                {"trusted_devices", devices}, {"host_config", configuration}};
  if (migrated) snapshot["server_identities"] = servers.Encode();
  if (lan_bootstrap_) snapshot["lan_bootstrap"] = true;
  const auto contents = snapshot.dump();
  Require(contents.size() <= 256 * 1024, "Shared identity is too large");
  return contents;
}

bool SharedHostIdentity::Publish(const std::string& host_config, std::string& error) {
  std::lock_guard<std::mutex> lock(mutex_);
  error.clear();
  try {
    Require(lease_ != INVALID_HANDLE_VALUE, "Machine identity lease is unavailable");
    const auto& configuration = host_config.empty() ? host_config_ : host_config;
    WriteMachine(kSnapshot, SerializeSnapshot(configuration));
    host_config_ = configuration;
    return true;
  } catch (const std::exception& failure) { error = failure.what(); return false; }
}

bool SharedHostIdentity::PrepareInitialSnapshot(const std::filesystem::path& cache,
    const std::filesystem::path& trusted, const std::string& host_config, bool ip_only,
    std::string& contents, std::string& error) {
  contents.clear();
  error.clear();
  try {
    Require(IsAdministratorProcess() || IsLocalSystemProcess(),
            "Shared machine identity requires administrator privileges");
    RequireMachineDirectory(true);
    if (Configured()) { Snapshot(); return true; }
    Require(!GuiPresent(), "Enable shared startup from the running GUI settings");
    HANDLE lease = Lock(L"identity-owner.lock");
    Require(lease != INVALID_HANDLE_VALUE, "Machine identity is already in use");
    SharedHostIdentity snapshot(cache, trusted, lease, false);
    snapshot.lan_bootstrap_ = ip_only;
    contents = snapshot.SerializeSnapshot(host_config);
    SeedDiagnosticIds(trusted.parent_path() / "diagnostics");
    return true;
  } catch (const std::exception& failure) { error = failure.what(); return false; }
}

bool SharedHostIdentity::CommitInitialSnapshot(const std::string& contents, std::string& error) {
  if (contents.empty()) return true;
  try {
    WriteMachine(kSnapshot, contents);
    return true;
  } catch (const std::exception& failure) { error = failure.what(); return false; }
}

}  // namespace crossdesk
