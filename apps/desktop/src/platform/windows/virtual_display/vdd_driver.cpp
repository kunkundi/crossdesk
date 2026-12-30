/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-17
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "vdd_display.h"

#include <bcrypt.h>
#include <cfgmgr32.h>
#include <initguid.h>
#include <SetupAPI.h>
#include <devguid.h>
#include <devpkey.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "rd_log.h"

namespace crossdesk {
namespace {
namespace fs = std::filesystem;

constexpr wchar_t kKey[] = L"SOFTWARE\\CrossDesk";
constexpr wchar_t kPublishedInf[] = L"VddPublishedInf";
constexpr wchar_t kLegacyMarker[] = L"UsbmmiddDriverInstalled";

DWORD Failure(std::string* error, const char* operation, DWORD code) {
  if (error) *error = std::string(operation) + ":" + std::to_string(code);
  return code;
}

fs::path WindowsDirectory() {
  wchar_t directory[MAX_PATH];
  const UINT size = GetSystemWindowsDirectoryW(directory, MAX_PATH);
  return size && size < MAX_PATH ? fs::path(directory) : fs::path{};
}

fs::path PackageDirectory() {
  // An x86 CrossDesk (or an emulated x64 one on ARM64) needs the OS driver.
  SYSTEM_INFO system{};
  GetNativeSystemInfo(&system);
  bool arm64 = system.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64;
  const auto query = reinterpret_cast<decltype(&IsWow64Process2)>(
      GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "IsWow64Process2"));
  USHORT process = 0, native = 0;
  if (query && query(GetCurrentProcess(), &process, &native))
    arm64 = native == IMAGE_FILE_MACHINE_ARM64;
  if (!arm64 && system.wProcessorArchitecture != PROCESSOR_ARCHITECTURE_AMD64) return {};
  wchar_t module[MAX_PATH];
  const DWORD size = GetModuleFileNameW(nullptr, module, MAX_PATH);
  if (!size || size >= MAX_PATH) return {};
  return fs::path(module).parent_path() / L"vdd" /
         (arm64 ? L"ARM64" : L"x64");
}

bool HasPackage(const fs::path& directory) {
  if (directory.empty()) return false;
  std::error_code ec;
  for (const auto file : {L"MttVDD.inf", L"MttVDD.cat", L"MttVDD.dll"}) {
    if (!fs::is_regular_file(directory / file, ec)) return false;
  }
  return true;
}

// Use the native PnP utility even from WOW64. /add-driver only stages the
// signed package. /install would also update unrelated, matching adapters.
DWORD RunPnpUtil(const std::wstring& arguments) {
  const auto windows = WindowsDirectory();
  if (windows.empty()) return ERROR_PATH_NOT_FOUND;
#ifdef _WIN64
  const auto program = windows / L"System32\\pnputil.exe";
#else
  const auto program = windows / L"Sysnative\\pnputil.exe";
#endif
  std::wstring command = L"\"" + program.wstring() + L"\" " + arguments;
  STARTUPINFOW startup{sizeof(startup)};
  PROCESS_INFORMATION process{};
  if (!CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, FALSE,
                      CREATE_NO_WINDOW, nullptr, windows.c_str(), &startup, &process))
    return GetLastError();
  CloseHandle(process.hThread);
  DWORD result = ERROR_TIMEOUT;
  const DWORD wait = WaitForSingleObject(process.hProcess, 90000);
  if (wait == WAIT_FAILED || (wait == WAIT_OBJECT_0 && !GetExitCodeProcess(process.hProcess, &result)))
    result = GetLastError();
  CloseHandle(process.hProcess);
  return result;
}

// PnPUtil's output is localized. Windows publishes the original INF bytes
// under an assigned oemNN.inf name. Never trust a saved number on its own.
std::optional<std::wstring> PublishedInf(const fs::path& directory) {
  const auto windows = WindowsDirectory();
  if (windows.empty() || directory.empty()) return std::nullopt;
  std::ifstream bundled(directory / L"MttVDD.inf", std::ios::binary);
  const std::string expected{std::istreambuf_iterator<char>(bundled), {}};
  if (expected.empty() || bundled.bad()) return std::nullopt;
  const auto inf = windows / L"INF";
  WIN32_FIND_DATAW entry{};
  HANDLE search = FindFirstFileW((inf / L"oem*.inf").c_str(), &entry);
  if (search == INVALID_HANDLE_VALUE) {
    if (GetLastError() == ERROR_FILE_NOT_FOUND) return std::wstring{};
    return std::nullopt;
  }
  std::optional<std::wstring> result;
  do {
    if (entry.nFileSizeHigh || entry.nFileSizeLow != expected.size()) continue;
    std::ifstream file(inf / entry.cFileName, std::ios::binary);
    const std::string contents{std::istreambuf_iterator<char>(file), {}};
    if (contents.size() != expected.size() || file.bad()) {
      FindClose(search);
      return std::nullopt;
    }
    if (contents == expected) {
      result = entry.cFileName;
      break;
    }
  } while (FindNextFileW(search, &entry));
  if (!result && GetLastError() == ERROR_NO_MORE_FILES) result = std::wstring{};
  FindClose(search);
  return result;
}

struct DriverLock {
  HANDLE mutex = CreateMutexW(nullptr, FALSE, L"Global\\CrossDesk.VddSetup");
  bool acquired = false;

  bool Acquire(DWORD timeout = 10000) {
    if (!mutex) return false;
    const DWORD wait = WaitForSingleObject(mutex, timeout);
    acquired = wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED;
    return acquired;
  }

  ~DriverLock() {
    if (acquired) ReleaseMutex(mutex);
    if (mutex) CloseHandle(mutex);
  }
};

// Fingerprints of the last usbmmidd_v2 payload shipped by CrossDesk (b34755c5).
// Never use an INF from a writable application folder to select a system driver.
constexpr char kLegacyInf[] = "a8750ca15a86742f3012886c9932bb974158cd2d9779cf891c730d976a47726a";
constexpr char kLegacyCat[] = "470149c4cf9970ba59070aa7c9409c9f63a15727de99bab53e7e51f55310779f";

struct LegacyEntry {
  HANDLE handle;
  explicit LegacyEntry(const fs::path& path, DWORD access)
      : handle(CreateFileW(path.c_str(), access, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr)) {
    if (handle == INVALID_HANDLE_VALUE) {
      const auto error = GetLastError();
      if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND)
        LOG_WARN("Cannot inspect legacy display resource, error={}", error);
    }
  }
  ~LegacyEntry() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
  LegacyEntry(const LegacyEntry&) = delete;
  LegacyEntry& operator=(const LegacyEntry&) = delete;

  bool IsDirectory() const {
    BY_HANDLE_FILE_INFORMATION info{};
    return GetFileInformationByHandle(handle, &info) &&
           (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
           !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT);
  }

  std::string Digest() const {
    // The largest original file (deviceinstaller64.exe) is 161792 bytes.
    constexpr DWORD kMaxResourceBytes = 161792;
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(handle, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
        info.nFileSizeHigh || !info.nFileSizeLow || info.nFileSizeLow > kMaxResourceBytes) return {};
    std::vector<BYTE> bytes(info.nFileSizeLow);
    DWORD read = 0;
    BYTE digest[32]{};
    if (!ReadFile(handle, bytes.data(), info.nFileSizeLow, &read, nullptr) ||
        read != info.nFileSizeLow ||
        !BCRYPT_SUCCESS(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, bytes.data(), read,
                                   digest, sizeof(digest)))) return {};
    constexpr char hex[] = "0123456789abcdef";
    std::string result;
    for (const auto byte : digest) {
      result += hex[byte >> 4];
      result += hex[byte & 15];
    }
    return result;
  }

  // Delete the verified handle, never a path that could have changed since
  // inspection. Directories containing extra or modified files stay in place.
  void Remove() const {
    FILE_DISPOSITION_INFO disposition{TRUE};
    if (!SetFileInformationByHandle(handle, FileDispositionInfo, &disposition, sizeof(disposition))) {
      const auto error = GetLastError();
      if (error != ERROR_DIR_NOT_EMPTY)
        LOG_WARN("Legacy display resource cleanup failed, error={}", error);
    }
  }
};

void RemoveLegacyResources(const fs::path& application) {
  // The installer records its directory in the 32-bit uninstall view. Do
  // not clean a portable copy or an unrelated directory next to a helper.
  wchar_t installed[MAX_PATH]{};
  DWORD size = sizeof(installed);
  if (RegGetValueW(HKEY_LOCAL_MACHINE,
          L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\CrossDesk", L"InstallLocation",
          RRF_RT_REG_SZ | RRF_SUBKEY_WOW6432KEY, nullptr, installed, &size) != ERROR_SUCCESS ||
      _wcsicmp(installed, application.c_str())) return;

  LegacyEntry install(application, FILE_READ_ATTRIBUTES);
  if (!install.IsDirectory()) return;
  const auto root = application / L"usbmmidd_v2";
  LegacyEntry directory(root, FILE_READ_ATTRIBUTES | DELETE);
  if (!directory.IsDirectory()) return;
  const auto remove = [](const fs::path& path, const char* expected, const char* crlf = nullptr) {
    LegacyEntry file(path, GENERIC_READ | DELETE);
    if (file.handle == INVALID_HANDLE_VALUE) return;
    const auto digest = file.Digest();
    if (digest == expected || (crlf && digest == crlf)) file.Remove();
    else LOG_INFO("Keeping modified legacy display resource");
  };
  const auto remove_arch = [&](const wchar_t* arch, const char* digest) {
    const auto path = root / arch;
    LegacyEntry subdirectory(path, FILE_READ_ATTRIBUTES | DELETE);
    if (!subdirectory.IsDirectory()) return;
    remove(path / L"usbmmIdd.dll", digest);
    subdirectory.Remove();
  };
  remove_arch(L"Win32", "07ceebaecf203fef39117576d8b49d803c0fb1f6c7aa5175a6ebab110d54fed2");
  remove_arch(L"x64", "dc135d675127113915a7e5aa9fe57c84edad6be41d0890b265ef124ab26ea9e3");
  remove(root / L"usbmmIdd.inf", kLegacyInf);
  remove(root / L"usbmmidd.cat", kLegacyCat);
  remove(root / L"deviceinstaller.exe", "918be90cccf70ccd20d42f564710335f1b6a7322ecef8e432737b6a4d2743a6c");
  remove(root / L"deviceinstaller64.exe", "e9baa02cdae921acf0aae4d8e8c29a4cdf4057ab61f9c60862b7cc439e2753f7");
  remove(root / L"License.txt", "6373ea5d85aa6ed8c9907e897c6ffa26b25d690400089b7e887793718aac2dde",
         "44c73fc4110979899dbb5054662de581f7d4350939f19bb2d50574f613314ba2");
  remove(root / L"idd_instructions.txt", "ac67bbbb3746eda78062607cf99d6b441567c2e2788ec0c67fe12aed0ce56054",
         "4928ad8aca39eec287d5ceaaf13f0e44a29f519821b495898692a62ece97c4c3");
  remove(root / L"usbmmidd.bat", "dea4f97850efa94180ad4d24a5b5da7d479c85d6e7ae95ed11e088a3edd776b9",
         "442f084b310de46ed9c70f64574fa79559554ea8931c92ee05f8ed7c8d8c0dfc");
  directory.Remove();
}

// Include non-present devices. A second matching adapter, even from another
// enumerator, makes the original CrossDesk device impossible to identify.
std::optional<std::vector<std::wstring>> DisplayNodes(bool legacy) {
  const auto release = [](HDEVINFO set) { SetupDiDestroyDeviceInfoList(set); };
  const auto set = SetupDiGetClassDevsW(&GUID_DEVCLASS_DISPLAY, nullptr, nullptr, 0);
  if (set == INVALID_HANDLE_VALUE) return std::nullopt;
  std::unique_ptr<void, decltype(release)> guard(set, release);
  std::vector<std::wstring> nodes;
  SP_DEVINFO_DATA data{sizeof(data)};
  for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &data); ++i) {
    wchar_t id[MAX_DEVICE_ID_LEN]{};
    if (!SetupDiGetDeviceInstanceIdW(set, &data, id, MAX_DEVICE_ID_LEN, nullptr)) {
      if (legacy) return std::nullopt;
      continue;
    }
    if (legacy) {
      wchar_t hardware[4096]{};
      DWORD type = 0;
      if (!SetupDiGetDeviceRegistryPropertyW(set, &data, SPDRP_HARDWAREID, &type,
              reinterpret_cast<BYTE*>(hardware), sizeof(hardware) - 2 * sizeof(wchar_t), nullptr) ||
          type != REG_MULTI_SZ)
        return std::nullopt;
      bool matches = false;
      for (auto hw = hardware; *hw; hw += wcslen(hw) + 1)
        if (!_wcsicmp(hw, L"usbmmIdd")) matches = true;
      if (!matches) continue;
    } else if (_wcsicmp(id, kVddHeadlessInstance) != 0 && _wcsicmp(id, kVddExtendedInstance) != 0 &&
               !IsPrivacyVddInstance(id)) {
      continue;
    }
    nodes.emplace_back(id);
  }
  if (GetLastError() != ERROR_NO_MORE_ITEMS) return std::nullopt;
  return nodes;
}

bool OriginalLegacyPackage(const std::wstring& inf) {
  const auto suffix = inf.find_first_not_of(L"0123456789", 3);
  if (_wcsnicmp(inf.c_str(), L"oem", 3) || suffix == std::wstring::npos ||
      suffix == 3 || _wcsicmp(inf.c_str() + suffix, L".inf")) return false;
  const auto windows = WindowsDirectory();
  if (windows.empty()) return false;
  const auto published = windows / L"INF" / inf;
  wchar_t stored[MAX_PATH]{};
  if (!SetupGetInfDriverStoreLocationW(published.c_str(), nullptr, nullptr,
                                       stored, MAX_PATH, nullptr)) return false;
  const auto catalog = fs::path(stored).parent_path() / L"usbmmidd.cat";
  return LegacyEntry(published, GENERIC_READ).Digest() == kLegacyInf &&
         LegacyEntry(catalog, GENERIC_READ).Digest() == kLegacyCat;
}

std::wstring IdleLegacyPackage(std::wstring id) {
  constexpr wchar_t prefix[] = L"ROOT\\DISPLAY\\";
  if (_wcsnicmp(id.c_str(), prefix, std::size(prefix) - 1) ||
      id.size() != std::size(prefix) - 1 + 4 ||
      id.find_first_not_of(L"0123456789", std::size(prefix) - 1) != std::wstring::npos) return {};
  DEVINST node, child;
  if (CM_Locate_DevNodeW(&node, id.data(), CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS ||
      CM_Get_Child(&child, node, 0) != CR_NO_SUCH_DEVNODE) return {};

  // Another application can have a monitor plugged on our adapter. Check
  // inactive paths as well, and defer on an inaccessible desktop.
  std::vector<DISPLAYCONFIG_PATH_INFO> paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes;
  if (!ReadWindowsDisplayConfig(QDC_ALL_PATHS | QDC_VIRTUAL_MODE_AWARE, paths, modes)) return {};
  for (const auto& path : paths) {
    if (!path.targetInfo.targetAvailable) continue;
    const auto instance = DisplayAdapterInstanceId(path.targetInfo);
    if (instance.empty() || !_wcsicmp(instance.c_str(), id.c_str())) return {};
  }
  wchar_t inf[MAX_PATH]{};
  DEVPROPTYPE type;
  ULONG bytes = sizeof(inf) - sizeof(wchar_t);
  if (CM_Get_DevNode_PropertyW(node, &DEVPKEY_Device_DriverInfPath, &type,
          reinterpret_cast<BYTE*>(inf), &bytes, 0) != CR_SUCCESS ||
      type != DEVPROP_TYPE_STRING || !OriginalLegacyPackage(inf)) return {};
  return inf;
}

void RetireLegacyDisplay(HKEY key) {
  DWORD marker = 0, size = sizeof(marker);
  const auto read = RegGetValueW(key, nullptr, kLegacyMarker, RRF_RT_REG_DWORD, nullptr,
                                 &marker, &size);
  if (read != ERROR_SUCCESS && read != ERROR_FILE_NOT_FOUND)
    LOG_WARN("Cannot read legacy display installation marker, error={}", read);
  if (read != ERROR_SUCCESS || marker != 1) return;
  const auto nodes = DisplayNodes(true);
  if (!nodes) {
    LOG_WARN("Keeping legacy display: device enumeration failed");
    return;
  }
  if (nodes->size() > 1) {
    // The old marker has no instance ID. Retire it even if a future probe
    // sees only one device: the survivor could belong to another application.
    LOG_WARN("Keeping all legacy displays and clearing ambiguous ownership");
  } else if (!nodes->empty()) {
    const auto inf = IdleLegacyPackage(nodes->front());
    if (inf.empty()) {
      LOG_WARN("Keeping legacy display: adapter busy or original package could not be verified");
      return;
    }
    // Consume the authorization before removal. An interrupted upgrade must
    // never remove a replacement device with a recycled instance ID.
    marker = 2;
    const auto saved = RegSetValueExW(key, kLegacyMarker, 0, REG_DWORD,
        reinterpret_cast<const BYTE*>(&marker), sizeof(marker));
    if (saved != ERROR_SUCCESS) {
      LOG_WARN("Keeping legacy display: cannot mark removal pending, error={}", saved);
      return;
    }
    const DWORD result = RunPnpUtil(L"/remove-device \"" + nodes->front() + L"\"");
    if (result != ERROR_SUCCESS) {
      LOG_WARN("Legacy virtual display removal returned {}", result);
      return;
    }
    // Check the published name again after PnP changes. Never use /force
    // or /uninstall: Windows must keep packages referenced by other devices.
    const auto remaining = DisplayNodes(true);
    if (!remaining || !remaining->empty() || !OriginalLegacyPackage(inf)) {
      LOG_WARN("Keeping legacy driver package: could not confirm exclusive removal");
      return;
    }
    const auto removed = RunPnpUtil(L"/delete-driver \"" + inf + L"\"");
    if (removed != ERROR_SUCCESS) {
      LOG_WARN("Legacy driver package removal returned {}", removed);
      return;
    }
    LOG_INFO("Removed the legacy CrossDesk display device and driver package");
  }
  const auto cleared = RegDeleteValueW(key, kLegacyMarker);
  if (cleared != ERROR_SUCCESS)
    LOG_WARN("Could not clear legacy display installation marker, error={}", cleared);
}
}  // namespace

bool HasVddPackage() {
  return HasPackage(PackageDirectory());
}

bool IsVddDriverStaged() {
  const auto published = PublishedInf(PackageDirectory());
  return published && !published->empty();
}

DWORD InstallVddDriver(std::string* error, bool silent) {
  const auto directory = PackageDirectory();
  if (directory.empty()) return Failure(error, "vdd_unsupported_architecture", ERROR_NOT_SUPPORTED);
  if (!HasPackage(directory)) return Failure(error, "vdd_package_missing", ERROR_FILE_NOT_FOUND);
  DriverLock lock;
  if (!lock.Acquire()) return Failure(error, "vdd_setup_busy", ERROR_BUSY);
  const auto before = PublishedInf(directory);
  if (!before) return Failure(error, "vdd_query_failed", ERROR_READ_FAULT);
  DWORD result = ERROR_SUCCESS;
  if (before->empty()) {
    LOG_INFO("VDD: staging the signed driver package");
    const auto inf = directory / L"MttVDD.inf";
    if (silent) {
      // SetupAPI's noninteractive mode is process-local. A separate pnputil
      // can still prompt for publisher approval on a logged-in desktop.
      const BOOL previous = SetupSetNonInteractiveMode(TRUE);
      if (!SetupCopyOEMInfW(inf.c_str(), nullptr, SPOST_PATH, 0, nullptr, 0, nullptr, nullptr))
        result = GetLastError();
      SetupSetNonInteractiveMode(previous);
    } else {
      result = RunPnpUtil(L"/add-driver \"" + inf.wstring() + L"\"");
    }
    if (result != ERROR_SUCCESS && result != ERROR_SUCCESS_REBOOT_REQUIRED)
      return Failure(error, "vdd_stage_failed", result);
  }
  HKEY key = nullptr;
  const LONG opened = RegCreateKeyExW(HKEY_LOCAL_MACHINE, kKey, 0, nullptr, 0,
      KEY_QUERY_VALUE | KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &key, nullptr);
  if (opened != ERROR_SUCCESS) return Failure(error, "vdd_marker_open_failed", opened);
  if (before->empty()) {
    const auto after = PublishedInf(directory);
    if (!after || after->empty()) {
      RegCloseKey(key);
      return Failure(error, "vdd_package_not_staged", ERROR_INSTALL_FAILURE);
    }
    const LONG saved = RegSetValueExW(key, kPublishedInf, 0, REG_SZ,
        reinterpret_cast<const BYTE*>(after->c_str()),
        static_cast<DWORD>((after->size() + 1) * sizeof(wchar_t)));
    if (saved != ERROR_SUCCESS) LOG_WARN("VDD: cannot record package ownership, error={}", saved);
  }
  RegCloseKey(key);
  if (result == ERROR_SUCCESS_REBOOT_REQUIRED)
    return Failure(error, "vdd_restart_required", result);
  return ERROR_SUCCESS;
}

void RetireLegacyDisplayAfterVddAttach() {
  // Staging the INF alone doesn't prove the driver can load on this host.
  // Recheck the active headless source even after a broker acknowledgement.
  DriverLock lock;
  if (!lock.Acquire(0) || FindVddDisplayDeviceName().empty()) return;
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kKey, 0,
          KEY_QUERY_VALUE | KEY_SET_VALUE | KEY_WOW64_64KEY, &key) != ERROR_SUCCESS) return;
  RetireLegacyDisplay(key);
  RegCloseKey(key);
  const auto directory = PackageDirectory();
  if (!directory.empty()) RemoveLegacyResources(directory.parent_path().parent_path());
}

DWORD UninstallVddDriver(std::string* error) {
  DriverLock lock;
  if (!lock.Acquire()) return Failure(error, "vdd_setup_busy", ERROR_BUSY);
  const auto nodes = DisplayNodes(false);
  if (!nodes) return Failure(error, "vdd_nodes_query_failed", ERROR_READ_FAULT);
  for (const auto& id : *nodes) {
    const DWORD result = RunPnpUtil(L"/remove-device \"" + id + L"\"");
    if (result != ERROR_SUCCESS) return Failure(error, "vdd_remove_device_failed", result);
  }
  wchar_t marker[MAX_PATH]{};
  DWORD size = sizeof(marker);
  const LONG read = RegGetValueW(HKEY_LOCAL_MACHINE, kKey, kPublishedInf,
      RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, marker, &size);
  if (read == ERROR_FILE_NOT_FOUND) return ERROR_SUCCESS;
  if (read != ERROR_SUCCESS) return Failure(error, "vdd_marker_read_failed", read);
  const auto published = PublishedInf(PackageDirectory());
  if (!published) return Failure(error, "vdd_query_failed", ERROR_READ_FAULT);
  if (!published->empty() && _wcsicmp(published->c_str(), marker) == 0) {
    // Do not force deletion or uninstall any other device using this INF.
    const DWORD result = RunPnpUtil(L"/delete-driver \"" + *published + L"\"");
    if (result != ERROR_SUCCESS) return Failure(error, "vdd_delete_driver_failed", result);
  }
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kKey, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, &key) == ERROR_SUCCESS) {
    RegDeleteValueW(key, kPublishedInf);
    RegCloseKey(key);
  }
  return ERROR_SUCCESS;
}

}  // namespace crossdesk
