#include "vb_cable_setup.h"

#include <windows.h>
#include <cfgmgr32.h>
#include <shellapi.h>
#include <wincrypt.h>

#include <filesystem>
#include <string>

#include "features/devices/virtual_microphone.h"
#include "platform/path_backend.h"
#include "rd_log.h"

namespace crossdesk {
namespace {

bool HasCableDriver() {
  ULONG size = 0;
  return CM_Get_Device_ID_List_SizeW(&size, L"VBAudioVACMME",
      CM_GETIDLIST_FILTER_SERVICE | CM_GETIDLIST_FILTER_PRESENT) == CR_SUCCESS && size > 1;
}

std::wstring Base64(const std::wstring& value) {
  const auto* bytes = reinterpret_cast<const BYTE*>(value.data());
  const auto size = static_cast<DWORD>(value.size() * sizeof(wchar_t));
  constexpr DWORD flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
  DWORD length = 0;
  if (!CryptBinaryToStringW(bytes, size, flags, nullptr, &length)) return {};
  std::wstring result(length, L'\0');
  if (!CryptBinaryToStringW(bytes, size, flags, result.data(), &length)) return {};
  result.resize(length);
  return result;
}

DWORD RunSetup(bool request_elevation) {
  const auto directory = platform::GetExecutableDirectory();
  const auto archive = directory / L"VBCABLE_Driver_Pack46.zip";
  std::error_code error;
  if (directory.empty() || !std::filesystem::is_regular_file(archive, error))
    return ERROR_FILE_NOT_FOUND;

  // The elevated command comes from our executable. Only the ZIP is external.
  // Encode the path as data, including quotes or Unicode in portable paths.
  const HRSRC resource = FindResourceW(nullptr, L"VBCABLE_INSTALL", MAKEINTRESOURCEW(10));
  const auto size = resource ? SizeofResource(nullptr, resource) : 0;
  const char* script = resource ? static_cast<const char*>(LockResource(LoadResource(nullptr, resource))) : nullptr;
  const auto encoded_path = Base64(archive.wstring());
  if (!script || !size || encoded_path.empty()) return ERROR_INVALID_DATA;
  std::wstring command = L"$archive=[Text.Encoding]::Unicode.GetString([Convert]::FromBase64String('" +
                         encoded_path + L"'))\n";
  command.append(script, script + size);  // The embedded PowerShell source is ASCII.
  const auto encoded = Base64(command);
  if (encoded.empty()) return ERROR_INVALID_DATA;
  const std::wstring args = L"-NoProfile -NonInteractive -EncodedCommand " + encoded;

  wchar_t system[MAX_PATH];
  const UINT length = GetSystemDirectoryW(system, MAX_PATH);
  if (!length || length >= MAX_PATH) return ERROR_PATH_NOT_FOUND;
  const auto shell = std::filesystem::path(system) / L"WindowsPowerShell/v1.0/powershell.exe";
  SHELLEXECUTEINFOW launch{sizeof(launch)};
  launch.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
  launch.lpVerb = request_elevation ? L"runas" : L"open";
  launch.lpFile = shell.c_str();
  launch.lpDirectory = system;
  launch.lpParameters = args.c_str();
  launch.nShow = SW_HIDE;
  if (!ShellExecuteExW(&launch)) return GetLastError();
  if (!launch.hProcess) return ERROR_INVALID_HANDLE;
  DWORD result = ERROR_TIMEOUT;
  if (WaitForSingleObject(launch.hProcess, 120000) == WAIT_OBJECT_0)
    GetExitCodeProcess(launch.hProcess, &result);
  CloseHandle(launch.hProcess);
  return result;
}

}  // namespace

bool VbCableRestartPending() {
  HKEY key{};
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\CrossDesk\\VbCablePendingRestart",
                    0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &key) != ERROR_SUCCESS) return false;
  DWORD required = 0;
  DWORD size = sizeof(required);
  const LONG result = RegGetValueW(key, nullptr, L"Required", RRF_RT_REG_DWORD, nullptr, &required, &size);
  RegCloseKey(key);
  // Old packages also left an empty marker after a successful install.
  return result != ERROR_FILE_NOT_FOUND || !HasCableDriver();
}

DWORD InstallVbCableDriver() {
  if (!VbCableRestartPending() && HasCableDriver()) return ERROR_SUCCESS;
  return RunSetup(false);  // The installer already holds an administrator token.
}

VbCableSetup PrepareVbCable() {
  if (VbCableRestartPending()) return VbCableSetup::restart_required;
  if (VirtualMicrophone::HasCableEndpoint()) return VbCableSetup::ready;
  if (HasCableDriver()) return VbCableSetup::check_device;
  const DWORD result = RunSetup(true);
  LOG_INFO("VB-CABLE setup returned {}", result);
  if (result == ERROR_SUCCESS_REBOOT_REQUIRED || result == ERROR_FAIL_REBOOT_REQUIRED)
    return VbCableSetup::restart_required;
  if (result != ERROR_SUCCESS) return VbCableSetup::failed;
  // PnP can publish the device before SDL enumerates its playback endpoint.
  for (int attempt = 0; attempt < 20; ++attempt) {
    if (VirtualMicrophone::HasCableEndpoint()) return VbCableSetup::ready;
    Sleep(250);
  }
  return VbCableSetup::check_device;
}

}  // namespace crossdesk
