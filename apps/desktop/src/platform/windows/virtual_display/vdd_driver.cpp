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
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "../executable_path.h"
#include "rd_log.h"

namespace crossdesk {
namespace {
namespace fs = std::filesystem;

constexpr wchar_t kKey[] = L"SOFTWARE\\CrossDesk";
constexpr wchar_t kPublishedInf[] = L"VddPublishedInf";
constexpr wchar_t kWin10PublishedInf[] = L"VddWin10PublishedInf";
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

// Windows 10 can accept the signed 26.x INF but never expose a monitor.
// Use the real host version even for an unmanifested service or helper.
bool IsWindows10Client() {
  using Version = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
  const auto query = reinterpret_cast<Version>(
      GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"));
  RTL_OSVERSIONINFOEXW os{};
  os.dwOSVersionInfoSize = sizeof(os);
  return query && !query(reinterpret_cast<PRTL_OSVERSIONINFOW>(&os)) &&
         os.wProductType == VER_NT_WORKSTATION && os.dwMajorVersion == 10 &&
         os.dwBuildNumber < 22000;
}

// These identities also authorize cleanup. Never derive them from a writable
// application directory. Keep in sync with the signed payloads in pkg.ps1.
struct VddPackage {
  const wchar_t* directory;
  const wchar_t* marker;
  DWORD inf_size;
  const char* inf;
  const char* catalog;
  const char* dll;
};

struct VddPackages {
  VddPackage current;
  VddPackage win10;

  const VddPackage& Selected() const { return IsWindows10Client() ? win10 : current; }
};

constexpr VddPackages kX64{
    {L"x64", kPublishedInf, 4132,
     "2cb2bbf71a3174bc37e5e12be245eb8b767b6b3aac0ab2b36da55ccc61f943b9",
     "ee3501e3120210e16cf198b57cac55b23f4ad41a58f597199d99c47d6a5f5ac8",
     "b0e39e6ea01171f1dca7b047d09100400f40883ce6a4fe1b37eb80ac095d7828"},
    {L"win10\\x64", kWin10PublishedInf, 4132,
     "550d211fe481e74dfe3f9d724ed78be48b3a9113405965d683d9373e8d672f5d",
     "08a0093fc9b2e32b287a6f8a77ca4de0a31830d29fc33d2b13a918dc859468f6",
     "c9ca837f57a98fbd43bc416a7f535a95843626e7759eaf85cf0cd7ce334dbb05"}};
constexpr VddPackages kArm64{
    {L"ARM64", kPublishedInf, 4132,
     "ffa14f3356037dacd8936158515f3fc8d1679aba6e39c196c9460cd55e7cc46b",
     "eb0b345b0c068b491fb2ee9fbd818db05f4e01889a228028e820834b507bd734",
     "b544a546faaef6d70be0fa4312d5034a858e538e5b0260fda3400167883ff22c"},
    {L"win10\\ARM64", kWin10PublishedInf, 4134,
     "77c5a9a999d14a7283a77d3d891c355266559a81ae627949f3aa09898ae7712f",
     "11806015a226be96e26d827bf46261fdb3bfdd8c08721c197b2ad2904efcb791",
     "01188e8c4a605fcb0dd796d69581acf7491b7be506b06a5456bb86d230a24ca6"}};

const VddPackages* NativePackages() {
  // An x86 CrossDesk (or an emulated x64 one on ARM64) needs the OS driver.
  SYSTEM_INFO system{};
  GetNativeSystemInfo(&system);
  const auto query = reinterpret_cast<decltype(&IsWow64Process2)>(
      GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "IsWow64Process2"));
  USHORT process = 0, native = 0;
  if (!query || !query(GetCurrentProcess(), &process, &native)) {
    if (system.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64) return &kArm64;
    return system.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64 ? &kX64 : nullptr;
  }
  if (native == IMAGE_FILE_MACHINE_ARM64) return &kArm64;
  return native == IMAGE_FILE_MACHINE_AMD64 ? &kX64 : nullptr;
}

fs::path PackageDirectory(const VddPackage& package) {
  const auto root = platform::SiblingExecutablePath(L"vdd");
  return root.empty() ? fs::path{} : root / package.directory;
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

struct DriverLock {
  explicit DriverLock(const wchar_t* name = L"Global\\CrossDesk.VddSetup")
      : mutex(CreateMutexW(nullptr, FALSE, name)) {}

  HANDLE mutex;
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

struct DriverFile {
  HANDLE handle;
  explicit DriverFile(const fs::path& path, DWORD access)
      : handle(CreateFileW(path.c_str(), access, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr)) {
    if (handle == INVALID_HANDLE_VALUE) {
      const auto error = GetLastError();
      if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND)
        LOG_WARN("Cannot inspect display driver file, error={}", error);
    }
  }
  ~DriverFile() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
  DriverFile(const DriverFile&) = delete;
  DriverFile& operator=(const DriverFile&) = delete;

  bool IsDirectory() const {
    BY_HANDLE_FILE_INFORMATION info{};
    return GetFileInformationByHandle(handle, &info) &&
           (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
           !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT);
  }

  std::string Digest() const {
    // Bound reads to the size range of the shipped UMDF and legacy files.
    constexpr DWORD kMaxResourceBytes = 512 * 1024;
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(handle, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
        info.nFileSizeHigh || !info.nFileSizeLow || info.nFileSizeLow > kMaxResourceBytes) return {};
    std::vector<BYTE> bytes(info.nFileSizeLow);
    DWORD read = 0;
    BYTE digest[32]{};
    // Use the explicit SHA-256 provider sequence instead of BCryptHash
    // (Windows 10+) so Windows 7 can load bcrypt.dll without missing imports.
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    const bool hashed =
        ReadFile(handle, bytes.data(), info.nFileSizeLow, &read, nullptr) &&
        read == info.nFileSizeLow &&
        BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM,
                                                   nullptr, 0)) &&
        BCRYPT_SUCCESS(BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0)) &&
        BCRYPT_SUCCESS(BCryptHashData(hash, bytes.data(), read, 0)) &&
        BCRYPT_SUCCESS(BCryptFinishHash(hash, digest, sizeof(digest), 0));
    if (hash) BCryptDestroyHash(hash);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    if (!hashed) return {};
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

bool MatchesPackage(const fs::path& directory, const VddPackage& package) {
  return !directory.empty() &&
         DriverFile(directory / L"MttVDD.inf", GENERIC_READ).Digest() == package.inf &&
         DriverFile(directory / L"MttVDD.cat", GENERIC_READ).Digest() == package.catalog &&
         DriverFile(directory / L"MttVDD.dll", GENERIC_READ).Digest() == package.dll;
}

// PnPUtil output is localized. Windows publishes the signed INF bytes
// under an assigned oemNN.inf name. Never trust a saved number on its own.
bool IsOemInf(const std::wstring& inf) {
  const auto suffix = inf.find_first_not_of(L"0123456789", 3);
  return !_wcsnicmp(inf.c_str(), L"oem", 3) && suffix != std::wstring::npos &&
         suffix != 3 && !_wcsicmp(inf.c_str() + suffix, L".inf");
}

std::optional<std::wstring> PublishedInf(const VddPackage& package) {
  const auto windows = WindowsDirectory();
  if (windows.empty()) return std::nullopt;
  const auto inf = windows / L"INF";
  WIN32_FIND_DATAW entry{};
  HANDLE search = FindFirstFileW((inf / L"oem*.inf").c_str(), &entry);
  if (search == INVALID_HANDLE_VALUE) {
    if (GetLastError() == ERROR_FILE_NOT_FOUND) return std::wstring{};
    return std::nullopt;
  }
  std::optional<std::wstring> result;
  do {
    if (entry.nFileSizeHigh || entry.nFileSizeLow != package.inf_size ||
        !IsOemInf(entry.cFileName)) continue;
    const auto digest = DriverFile(inf / entry.cFileName, GENERIC_READ).Digest();
    if (digest.empty()) {
      FindClose(search);
      return std::nullopt;
    }
    if (digest == package.inf) {
      result = entry.cFileName;
      break;
    }
  } while (FindNextFileW(search, &entry));
  if (!result && GetLastError() == ERROR_NO_MORE_FILES) result = std::wstring{};
  FindClose(search);
  return result;
}

bool StoredPackageMatches(const std::wstring& inf, const VddPackage& package) {
  const auto windows = WindowsDirectory();
  if (windows.empty() || !IsOemInf(inf)) return false;
  const auto published = windows / L"INF" / inf;
  wchar_t stored[MAX_PATH]{};
  return DriverFile(published, GENERIC_READ).Digest() == package.inf &&
         SetupGetInfDriverStoreLocationW(published.c_str(), nullptr, nullptr,
                                         stored, MAX_PATH, nullptr) &&
         MatchesPackage(fs::path(stored).parent_path(), package);
}

void RemoveLegacyResources(const fs::path& application) {
  // The installer records its directory in the 32-bit uninstall view. Do
  // not clean a portable copy or an unrelated directory next to a helper.
  wchar_t installed[MAX_PATH]{};
  DWORD size = sizeof(installed);
  if (RegGetValueW(HKEY_LOCAL_MACHINE,
          L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\CrossDesk", L"InstallLocation",
          RRF_RT_REG_SZ | RRF_SUBKEY_WOW6432KEY, nullptr, installed, &size) != ERROR_SUCCESS ||
      _wcsicmp(installed, application.c_str())) return;

  DriverFile install(application, FILE_READ_ATTRIBUTES);
  if (!install.IsDirectory()) return;
  const auto root = application / L"usbmmidd_v2";
  DriverFile directory(root, FILE_READ_ATTRIBUTES | DELETE);
  if (!directory.IsDirectory()) return;
  const auto remove = [](const fs::path& path, const char* expected, const char* crlf = nullptr) {
    DriverFile file(path, GENERIC_READ | DELETE);
    if (file.handle == INVALID_HANDLE_VALUE) return;
    const auto digest = file.Digest();
    if (digest == expected || (crlf && digest == crlf)) file.Remove();
    else LOG_INFO("Keeping modified legacy display resource");
  };
  const auto remove_arch = [&](const wchar_t* arch, const char* digest) {
    const auto path = root / arch;
    DriverFile subdirectory(path, FILE_READ_ATTRIBUTES | DELETE);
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

bool CrossDeskNode(const wchar_t* id) {
  return !_wcsicmp(id, kVddHeadlessInstance) || !_wcsicmp(id, kVddExtendedInstance) ||
         IsPrivacyVddInstance(id) || !_wcsicmp(id, L"SWD\\CrossDeskVDD\\ExtendedViewport");
}

enum class NodeQuery { usbmmidd, crossdesk, migration };

// Include disconnected devices. For migration also check other enumerators:
// every MttVDD adapter shares the same UMDF service and system DLL.
std::optional<std::vector<std::wstring>> DisplayNodes(NodeQuery query,
                                                      const std::wstring& retiring = {}) {
  const auto release = [](HDEVINFO set) { SetupDiDestroyDeviceInfoList(set); };
  const auto set = SetupDiGetClassDevsW(&GUID_DEVCLASS_DISPLAY, nullptr, nullptr, 0);
  if (set == INVALID_HANDLE_VALUE) return std::nullopt;
  std::unique_ptr<void, decltype(release)> guard(set, release);
  std::vector<std::wstring> nodes;
  SP_DEVINFO_DATA data{sizeof(data)};
  for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &data); ++i) {
    wchar_t id[MAX_DEVICE_ID_LEN]{};
    if (!SetupDiGetDeviceInstanceIdW(set, &data, id, MAX_DEVICE_ID_LEN, nullptr))
      return std::nullopt;
    if (query == NodeQuery::crossdesk) {
      if (CrossDeskNode(id)) nodes.emplace_back(id);
      continue;
    }
    wchar_t hardware[4096]{};
    DWORD type = 0;
    if (!SetupDiGetDeviceRegistryPropertyW(set, &data, SPDRP_HARDWAREID, &type,
            reinterpret_cast<BYTE*>(hardware), sizeof(hardware) - 2 * sizeof(wchar_t), nullptr) ||
        type != REG_MULTI_SZ) return std::nullopt;
    bool matches = false;
    for (auto hw = hardware; *hw; hw += wcslen(hw) + 1) {
      if (query == NodeQuery::usbmmidd ? !_wcsicmp(hw, L"usbmmIdd") : IsVddHardwareId(hw))
        matches = true;
    }
    if (!matches) continue;
    if (query == NodeQuery::migration) {
      DEVINST active;
      if (!CrossDeskNode(id) ||
          CM_Locate_DevNodeW(&active, id, CM_LOCATE_DEVNODE_NORMAL) != CR_NO_SUCH_DEVNODE) {
        LOG_WARN("VDD: keeping shared or active display driver");
        return std::nullopt;
      }
      wchar_t inf[MAX_PATH]{};
      DEVPROPTYPE prop;
      if (!SetupDiGetDevicePropertyW(set, &data, &DEVPKEY_Device_DriverInfPath, &prop,
              reinterpret_cast<BYTE*>(inf), sizeof(inf) - sizeof(wchar_t), nullptr, 0) ||
          prop != DEVPROP_TYPE_STRING) return std::nullopt;
      if (_wcsicmp(inf, retiring.c_str())) continue;
    }
    nodes.emplace_back(id);
  }
  if (GetLastError() != ERROR_NO_MORE_ITEMS) return std::nullopt;
  return nodes;
}

bool OriginalLegacyPackage(const std::wstring& inf) {
  if (!IsOemInf(inf)) return false;
  const auto windows = WindowsDirectory();
  if (windows.empty()) return false;
  const auto published = windows / L"INF" / inf;
  wchar_t stored[MAX_PATH]{};
  if (!SetupGetInfDriverStoreLocationW(published.c_str(), nullptr, nullptr,
                                       stored, MAX_PATH, nullptr)) return false;
  const auto catalog = fs::path(stored).parent_path() / L"usbmmidd.cat";
  return DriverFile(published, GENERIC_READ).Digest() == kLegacyInf &&
         DriverFile(catalog, GENERIC_READ).Digest() == kLegacyCat;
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
  const auto get_devnode_property = []() -> decltype(&CM_Get_DevNode_PropertyW) {
    const HMODULE module = GetModuleHandleW(L"cfgmgr32.dll");
    return module ? reinterpret_cast<decltype(&CM_Get_DevNode_PropertyW)>(
                        GetProcAddress(module, "CM_Get_DevNode_PropertyW"))
                  : nullptr;
  }();
  if (!get_devnode_property ||
      get_devnode_property(node, &DEVPKEY_Device_DriverInfPath, &type,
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
  const auto nodes = DisplayNodes(NodeQuery::usbmmidd);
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
    const auto remaining = DisplayNodes(NodeQuery::usbmmidd);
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

LONG ReadOwnership(const VddPackage& package, std::wstring& inf) {
  wchar_t marker[MAX_PATH]{};
  DWORD size = sizeof(marker);
  const LONG result = RegGetValueW(HKEY_LOCAL_MACHINE, kKey, package.marker,
      RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, marker, &size);
  if (result == ERROR_SUCCESS) inf = marker;
  return result;
}

void ClearOwnership(const VddPackage& package) {
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kKey, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, &key) == ERROR_SUCCESS) {
    RegDeleteValueW(key, package.marker);
    RegCloseKey(key);
  }
}

DWORD RemoveNodes(const std::vector<std::wstring>& nodes, std::string* error) {
  for (const auto& id : nodes) {
    const DWORD result = RunPnpUtil(L"/remove-device \"" + id + L"\"");
    if (result != ERROR_SUCCESS) return Failure(error, "vdd_remove_device_failed", result);
  }
  return ERROR_SUCCESS;
}

DWORD DeleteOwnedPackage(const VddPackage& package, const std::wstring& inf, std::string* error) {
  // Recheck after device removal. Never use /uninstall or /force.
  std::wstring marker;
  if (ReadOwnership(package, marker) != ERROR_SUCCESS || _wcsicmp(marker.c_str(), inf.c_str()) ||
      !StoredPackageMatches(inf, package))
    return Failure(error, "vdd_driver_conflict", ERROR_REVISION_MISMATCH);
  const DWORD result = RunPnpUtil(L"/delete-driver \"" + inf + L"\"");
  if (result != ERROR_SUCCESS) return Failure(error, "vdd_delete_driver_failed", result);
  ClearOwnership(package);
  return ERROR_SUCCESS;
}

// Equal-rank packages are ordered by DriverVer date. Pinning a single device
// is insufficient: the next role can reinstall 26.x for the entire UMDF group.
DWORD MigrateWindows10(const VddPackages& packages, const std::wstring& compatible,
                       const std::wstring& retiring, std::string* error) {
  DriverLock arrivals(kVddModeMutex);
  if (!arrivals.Acquire(0)) return Failure(error, "vdd_setup_busy", ERROR_BUSY);
  std::wstring marker;
  if (ReadOwnership(packages.current, marker) != ERROR_SUCCESS ||
      _wcsicmp(marker.c_str(), retiring.c_str()) ||
      !StoredPackageMatches(retiring, packages.current) ||
      !StoredPackageMatches(compatible, packages.win10))
    return Failure(error, "vdd_driver_conflict", ERROR_REVISION_MISMATCH);

  const auto idle = DisplayNodes(NodeQuery::migration, retiring);
  if (!idle) return Failure(error, "vdd_driver_conflict", ERROR_BUSY);
  const DWORD removed = RemoveNodes(*idle, error);
  if (removed != ERROR_SUCCESS) return removed;
  const auto remaining = DisplayNodes(NodeQuery::migration, retiring);
  if (!remaining || !remaining->empty() || !StoredPackageMatches(compatible, packages.win10))
    return Failure(error, "vdd_driver_conflict", ERROR_BUSY);
  const DWORD result = DeleteOwnedPackage(packages.current, retiring, error);
  if (result != ERROR_SUCCESS) return result;
  LOG_INFO("VDD: migrated the Windows 10 display driver to 24.12.24");
  return ERROR_SUCCESS;
}
}  // namespace

bool HasVddPackage() {
  const auto* packages = NativePackages();
  return packages && HasPackage(PackageDirectory(packages->Selected()));
}

bool IsVddDriverStaged() {
  const auto* packages = NativePackages();
  if (!packages || !HasPackage(PackageDirectory(packages->Selected()))) return false;
  const auto published = PublishedInf(packages->Selected());
  if (!published || published->empty()) return false;
  if (!IsWindows10Client()) return true;
  // A service must never skip the first-use migration by seeing only 24.x.
  const auto newer = PublishedInf(packages->current);
  return newer && newer->empty();
}

bool VddBindingMatches(std::wstring instance) {
  if (!IsWindows10Client()) return true;
  const auto* packages = NativePackages();
  const auto windows = WindowsDirectory();
  DEVINST node;
  if (!packages || windows.empty() ||
      CM_Locate_DevNodeW(&node, instance.data(), CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS)
    return false;
  wchar_t inf[MAX_PATH]{};
  DEVPROPTYPE type;
  ULONG bytes = sizeof(inf) - sizeof(wchar_t);
  const auto get_devnode_property = []() -> decltype(&CM_Get_DevNode_PropertyW) {
    const HMODULE module = GetModuleHandleW(L"cfgmgr32.dll");
    return module ? reinterpret_cast<decltype(&CM_Get_DevNode_PropertyW)>(
                        GetProcAddress(module, "CM_Get_DevNode_PropertyW"))
                  : nullptr;
  }();
  if (!get_devnode_property ||
      get_devnode_property(node, &DEVPKEY_Device_DriverInfPath, &type,
          reinterpret_cast<BYTE*>(inf), &bytes, 0) != CR_SUCCESS || type != DEVPROP_TYPE_STRING ||
      !IsOemInf(inf) || DriverFile(windows / L"INF" / inf, GENERIC_READ).Digest() != packages->win10.inf)
    return false;
#ifdef _WIN64
  const auto system = windows / L"System32";
#else
  const auto system = windows / L"Sysnative";
#endif
  return DriverFile(system / L"drivers\\UMDF\\MttVDD.dll", GENERIC_READ).Digest() == packages->win10.dll;
}

DWORD InstallVddDriver(std::string* error, bool silent) {
  const auto* packages = NativePackages();
  if (!packages) return Failure(error, "vdd_unsupported_architecture", ERROR_NOT_SUPPORTED);
  const auto& package = packages->Selected();
  const auto directory = PackageDirectory(package);
  if (!HasPackage(directory)) return Failure(error, "vdd_package_missing", ERROR_FILE_NOT_FOUND);
  DriverLock lock;
  if (!lock.Acquire()) return Failure(error, "vdd_setup_busy", ERROR_BUSY);

  std::wstring retiring;
  if (IsWindows10Client()) {
    const auto newer = PublishedInf(packages->current);
    if (!newer) return Failure(error, "vdd_query_failed", ERROR_READ_FAULT);
    if (!newer->empty()) {
      if (ReadOwnership(packages->current, retiring) != ERROR_SUCCESS ||
          _wcsicmp(retiring.c_str(), newer->c_str())) {
        LOG_WARN("VDD: cannot verify ownership of 26.12.3 for Windows 10 migration");
        return Failure(error, "vdd_driver_conflict", ERROR_REVISION_MISMATCH);
      }
    }
  }
  auto published = PublishedInf(package);
  if (!published) return Failure(error, "vdd_query_failed", ERROR_READ_FAULT);
  if (published->empty()) {
    if (!MatchesPackage(directory, package))
      return Failure(error, "vdd_stage_failed", ERROR_INVALID_DATA);
    LOG_INFO("VDD: staging signed driver {}", IsWindows10Client() ? "24.12.24" : "26.12.3");
    const auto inf = directory / L"MttVDD.inf";
    DWORD result = ERROR_SUCCESS;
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
    published = PublishedInf(package);
    if (!published || published->empty() || !StoredPackageMatches(*published, package))
      return Failure(error, "vdd_package_not_staged", ERROR_INSTALL_FAILURE);

    // Independent markers survive interrupted migration and an OS upgrade.
    HKEY key = nullptr;
    const LONG opened = RegCreateKeyExW(HKEY_LOCAL_MACHINE, kKey, 0, nullptr, 0,
        KEY_QUERY_VALUE | KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &key, nullptr);
    if (opened != ERROR_SUCCESS) return Failure(error, "vdd_marker_open_failed", opened);
    const LONG saved = RegSetValueExW(key, package.marker, 0, REG_SZ,
        reinterpret_cast<const BYTE*>(published->c_str()),
        static_cast<DWORD>((published->size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    if (saved != ERROR_SUCCESS) return Failure(error, "vdd_marker_write_failed", saved);
    if (result == ERROR_SUCCESS_REBOOT_REQUIRED)
      return Failure(error, "vdd_restart_required", result);
  }
  if (!retiring.empty()) return MigrateWindows10(*packages, *published, retiring, error);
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
  const auto root = platform::SiblingExecutablePath(L"vdd");
  if (!root.empty()) RemoveLegacyResources(root.parent_path());
}

DWORD UninstallVddDriver(std::string* error) {
  DriverLock lock;
  if (!lock.Acquire()) return Failure(error, "vdd_setup_busy", ERROR_BUSY);
  const auto nodes = DisplayNodes(NodeQuery::crossdesk);
  if (!nodes) return Failure(error, "vdd_nodes_query_failed", ERROR_READ_FAULT);
  const DWORD removed = RemoveNodes(*nodes, error);
  if (removed != ERROR_SUCCESS) return removed;
  const auto* packages = NativePackages();
  if (!packages) return ERROR_SUCCESS;
  for (const auto* package : {&packages->current, &packages->win10}) {
    std::wstring marker;
    const LONG read = ReadOwnership(*package, marker);
    if (read == ERROR_FILE_NOT_FOUND) continue;
    if (read != ERROR_SUCCESS) return Failure(error, "vdd_marker_read_failed", read);
    const auto published = PublishedInf(*package);
    if (!published) return Failure(error, "vdd_query_failed", ERROR_READ_FAULT);
    if (published->empty() || _wcsicmp(published->c_str(), marker.c_str())) {
      ClearOwnership(*package);
      continue;
    }
    const DWORD result = DeleteOwnedPackage(*package, marker, error);
    if (result != ERROR_SUCCESS) return result;
  }
  return ERROR_SUCCESS;
}

}  // namespace crossdesk
