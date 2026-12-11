#include "unattended_config.h"

#include <ShlObj.h>

#include <cstdint>
#include <ctime>
#include <nlohmann/json.hpp>
#include <vector>

#include "build_identity.h"

namespace crossdesk {
namespace {
constexpr wchar_t kRegistryKey[] = L"SOFTWARE\\CrossDesk\\Unattended";

uint64_t ProcessCreationTime(HANDLE process) {
  FILETIME created{}, exited{}, kernel{}, user{};
  if (!GetProcessTimes(process, &created, &exited, &kernel, &user)) return 0;
  return (static_cast<uint64_t>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
}

std::filesystem::path KnownFolder(REFKNOWNFOLDERID id) {
  PWSTR value = nullptr;
  if (FAILED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &value)))
    return {};
  const std::filesystem::path path(value);
  CoTaskMemFree(value);
  return path;
}
}  // namespace

std::filesystem::path UnattendedDataPath() {
  const auto base = KnownFolder(FOLDERID_ProgramData);
  return base.empty() ? base : base / L"CrossDeskUnattended";
}

std::filesystem::path UnattendedLogPath() {
  // The logger opens and rotates files by name. Keep these writes in the
  // SYSTEM profile even when the machine identity directory needs recovery.
  const auto base = KnownFolder(FOLDERID_LocalAppData);
  return base.empty() ? base : base / L"CrossDesk" / L"logs" / L"unattended";
}

DWORD RemoveUninstallData() {
  if (!IsAdministratorProcess()) return ERROR_ACCESS_DENIED;
  std::vector<std::filesystem::path> folders = {
      KnownFolder(FOLDERID_LocalAppData), KnownFolder(FOLDERID_RoamingAppData)};
  const auto windows = KnownFolder(FOLDERID_Windows);
  if (folders[0].empty() || folders[1].empty() || windows.empty()) return ERROR_PATH_NOT_FOUND;

  // An installation can have logs from both x86 and x64 services after an upgrade.
  BOOL wow64 = FALSE;
  if (!IsWow64Process(GetCurrentProcess(), &wow64)) return GetLastError();
  const auto system_profile = std::filesystem::path(L"config") / L"systemprofile" / L"AppData";
  const auto add_system_profile = [&](const wchar_t* system_dir) {
    const auto profile = windows / system_dir / system_profile;
    folders.push_back(profile / L"Local");
    folders.push_back(profile / L"Roaming");
  };
  add_system_profile(wow64 ? L"Sysnative" : L"System32");
  if (wow64 || sizeof(void*) == 8) add_system_profile(L"SysWOW64");

  const auto result = unattended_detail::RemovePrivateDirectory(UnattendedDataPath());
  if (result != ERROR_SUCCESS) return result;
  for (const auto& folder : folders) {
    const auto error = unattended_detail::RemoveCrossDeskAppData(folder);
    if (error != ERROR_SUCCESS) return error;
  }
  return ERROR_SUCCESS;
}

namespace {
bool ReadStartupValue(const wchar_t* name, std::optional<DWORD>& result) {
  result.reset();
  DWORD value = 0;
  DWORD size = sizeof(value);
  const LONG status = RegGetValueW(HKEY_LOCAL_MACHINE, kRegistryKey, name,
      RRF_RT_REG_DWORD | RRF_SUBKEY_WOW6464KEY, nullptr, &value, &size);
  if (status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND) return true;
  if (status != ERROR_SUCCESS) return false;
  result = value;
  return true;
}

bool WriteStartupValue(HKEY key, const wchar_t* name, std::optional<DWORD> value) {
  if (!value) {
    const LONG status = RegDeleteValueW(key, name);
    return status == ERROR_SUCCESS || status == ERROR_FILE_NOT_FOUND;
  }
  return RegSetValueExW(key, name, 0, REG_DWORD,
                        reinterpret_cast<const BYTE*>(&*value), sizeof(DWORD)) == ERROR_SUCCESS;
}
}  // namespace

bool QueryUnattendedPreference(std::optional<bool>& enabled) {
  enabled.reset();
  std::optional<DWORD> value;
  if (!ReadStartupValue(L"Enabled", value) || (value && *value > 1)) return false;
  if (value) enabled = *value == 1;
  return true;
}

bool QuerySharedIdentityVersion(std::optional<DWORD>& version) {
  return ReadStartupValue(L"SharedIdentityVersion", version);
}

bool QueryUnattendedEnabled(bool& enabled) {
  std::optional<bool> preference;
  const bool ok = QueryUnattendedPreference(preference);
  enabled = preference.value_or(false);
  return ok;
}

bool IsUnattendedEnabled() {
  bool enabled = false;
  return QueryUnattendedEnabled(enabled) && enabled;
}

namespace {
bool WriteStartupPreference(std::optional<bool> enabled, const std::optional<DWORD>* version) {
  if (!IsAdministratorProcess()) return false;
  HKEY key = nullptr;
  if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, kRegistryKey, 0, nullptr, 0,
                      KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &key, nullptr) != ERROR_SUCCESS)
    return false;
  const bool ok = WriteStartupValue(key, L"Enabled", enabled) &&
                  (!version || WriteStartupValue(key, L"SharedIdentityVersion", *version));
  RegCloseKey(key);
  return ok;
}
}  // namespace

bool SetUnattendedEnabled(std::optional<bool> enabled) {
  const std::optional<DWORD> version = 1;
  return WriteStartupPreference(enabled, enabled.value_or(false) ? &version : nullptr);
}

bool RestoreUnattendedPreference(std::optional<bool> enabled, std::optional<DWORD> version) {
  return WriteStartupPreference(enabled, &version);
}

bool IsSharedIdentityServiceConfigured() {
  std::optional<DWORD> version;
  return QuerySharedIdentityVersion(version) && version == 1;
}

bool PrepareUnattendedDirectory(bool create, std::string* error) {
  return unattended_detail::PreparePrivateDirectory(UnattendedDataPath(),
                                                    create, error);
}

bool RepairUnattendedDirectory(bool create, std::string* error,
                               bool* repaired) {
  if (!IsLocalSystemProcess() && !IsAdministratorProcess()) {
    if (error) *error = "administrator or SYSTEM privileges required";
    if (repaired) *repaired = false;
    return false;
  }
  return unattended_detail::RepairPrivateDirectory(UnattendedDataPath(), create,
                                                   error, repaired);
}

bool PrepareUnattendedDirectoryForService(std::string* error, bool* repaired) {
  if (!IsLocalSystemProcess()) {
    if (error) *error = "SYSTEM privileges required";
    if (repaired) *repaired = false;
    return false;
  }
  return unattended_detail::RepairPrivateDirectory(UnattendedDataPath(), true,
                                                   error, repaired);
}

std::string WindowsHostBuildId() {
  const auto& source = GetBuildIdentity();
  // This object is linked into both executables. Include its compile stamp
  // to distinguish local builds without Git metadata or with uncommitted edits.
  return std::string(CROSSDESK_VERSION) + (sizeof(void*) == 8 ? "/x64/" : "/x86/") +
      source.crossdesk_revision + "/" + source.crossdesk_state + "/" +
      source.minirtc_revision + "/" + source.minirtc_state + "/" + __DATE__ " " __TIME__;
}

bool WriteUnattendedStatus(const std::string& identity, bool online,
                           DWORD session_id, std::string* diagnostic, bool server_restarting) {
  if (diagnostic) diagnostic->clear();
  const auto root = UnattendedDataPath();
  if (root.empty()) return false;
  if (IsLocalSystemProcess() &&
      !unattended_detail::PreparePrivateDirectory(root, false) &&
      !unattended_detail::RepairPrivateDirectory(root, false, diagnostic)) return false;
  const auto separator = identity.find('@');
  static const auto created = ProcessCreationTime(GetCurrentProcess());
  nlohmann::json status = {
      {"online", online},
      {"server_restarting", !online && server_restarting},
      {"mode", "service"},
      {"process_id", GetCurrentProcessId()},
      {"process_created", created},
      {"build_id", WindowsHostBuildId()},
      {"session_id", session_id},
      {"updated_at", std::time(nullptr)},
      {"device_id",
       separator == std::string::npos ? "" : identity.substr(0, separator)},
      {"password",
       separator == std::string::npos ? "" : identity.substr(separator + 1)}};
  if (unattended_detail::WritePrivateMachineFile(root, root / L"status.json", status.dump(),
                                                unattended_detail::FileDurability::Buffered))
    return true;
  const DWORD code = GetLastError();
  if (diagnostic) *diagnostic = "Cannot write status.json (Win32=" + std::to_string(code) + ")";
  return false;
}

namespace {
nlohmann::json ReadHostHeartbeat(nlohmann::json& diagnostic) {
  std::string detail;
  if (!IsAdministratorProcess() || !PrepareUnattendedDirectory(false, &detail)) {
    diagnostic["error"] = "administrator_required_or_private_directory_unavailable";
    if (!detail.empty()) diagnostic["detail"] = detail;
    return {};
  }
  const auto root = UnattendedDataPath();
  HANDLE input = unattended_detail::OpenPrivateMachineFile(
      root, root / L"status.json", GENERIC_READ,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, OPEN_EXISTING,
      FILE_ATTRIBUTE_NORMAL, &detail);
  if (input == INVALID_HANDLE_VALUE) {
    if (!detail.empty()) diagnostic["error"] = detail;
    return {};
  }
  char buffer[4096];
  DWORD size = 0;
  const bool read = ReadFile(input, buffer, sizeof(buffer), &size, nullptr);
  CloseHandle(input);
  if (!read || size == sizeof(buffer)) return {};
  return nlohmann::json::parse(buffer, buffer + size, nullptr, false);
}

bool IsLiveHostHeartbeat(const nlohmann::json& saved, bool verify_creation = false) {
  if (!saved.is_object() || !saved.contains("online") || !saved["online"].is_boolean() ||
      !saved.contains("updated_at") || !saved["updated_at"].is_number_unsigned() ||
      !saved.contains("process_id") || !saved["process_id"].is_number_unsigned() ||
      !saved.contains("session_id") || !saved["session_id"].is_number_unsigned()) return false;
  const auto updated = saved["updated_at"].get<std::time_t>();
  const auto now = std::time(nullptr);
  if (updated <= 0 || updated > now || now - updated >= 10) return false;
  const auto pid = saved["process_id"].get<DWORD>();
  HANDLE process = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!process) return false;
  DWORD session = 0;
  // A new host can reuse a recently exited process's PID and session.
  // Older presence callers still accept heartbeats written before this field.
  const auto created = verify_creation ? ProcessCreationTime(process) : 0;
  const bool live = WaitForSingleObject(process, 0) == WAIT_TIMEOUT &&
                    ProcessIdToSessionId(pid, &session) && saved["session_id"] == session &&
                    (!verify_creation || (created && saved.contains("process_created") &&
                                          saved["process_created"] == created));
  CloseHandle(process);
  return live;
}
}  // namespace

std::string ReadLiveHostBuildId(DWORD expected_pid) {
  if (!expected_pid) return {};
  nlohmann::json diagnostic;
  const auto saved = ReadHostHeartbeat(diagnostic);
  if (!saved.is_object() || saved.value("process_id", nlohmann::json{}) != expected_pid ||
      !IsLiveHostHeartbeat(saved, true)) return {};
  const auto build = saved.find("build_id");
  return build != saved.end() && build->is_string() ? build->get<std::string>() : std::string{};
}

std::string ReadUnattendedHostPresence() {
  nlohmann::json diagnostic;
  const auto saved = ReadHostHeartbeat(diagnostic);
  if (!IsLiveHostHeartbeat(saved)) return R"({"ok":false,"error":"host_status_pending"})";
  // The private heartbeat also contains credentials. Export only presence fields.
  return nlohmann::json{{"ok", true}, {"online", saved["online"]},
                        {"server_restarting", saved.contains("server_restarting") && saved["server_restarting"] == true},
                        {"session_id", saved["session_id"]}}.dump();
}

std::string ReadUnattendedStatus() {
  nlohmann::json status = {{"enabled", IsUnattendedEnabled()}, {"online", false}};
  const auto saved = ReadHostHeartbeat(status);
  if (saved.is_object()) {
    status.update(saved);
    const bool live = status["enabled"] == true && IsLiveHostHeartbeat(saved);
    status["online"] = live && saved["online"] == true;
    status["server_restarting"] = live && saved.contains("server_restarting") && saved["server_restarting"] == true;
  }
  return status.dump(2);
}
}  // namespace crossdesk
