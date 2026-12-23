#include "vb_cable_setup.h"

#include <windows.h>
#include <cfgmgr32.h>
#include <shellapi.h>
#include <wincrypt.h>

#include <ctime>
#include <cwchar>
#include <filesystem>
#include <string>
#include <utility>

#include "audio_endpoint_defaults.h"
#include "features/devices/virtual_microphone.h"
#include "platform/path_backend.h"
#include "rd_log.h"

namespace crossdesk {
namespace {
using namespace audio_defaults;

constexpr wchar_t kPlaybackValue[] = L"VbCablePlaybackDefaults";
constexpr wchar_t kCaptureValue[] = L"VbCableCaptureDefaults";
constexpr std::time_t kMaxSnapshotAge = 7 * 24 * 60 * 60;
// Empty strings terminate REG_MULTI_SZ. A missing role must not hide later roles.
constexpr wchar_t kSkip[] = L"-";

bool IsDesktopUser() {
  // The window station identifies the interactive logon SID (a token group),
  // not TokenUser. UAC with a different account must not change its defaults.
  alignas(SID) BYTE owner[SECURITY_MAX_SID_SIZE];
  DWORD size = 0;
  BOOL member = FALSE;
  return GetUserObjectInformationW(GetProcessWindowStation(), UOI_USER_SID, owner,
                                   sizeof(owner), &size) && size &&
         CheckTokenMembership(nullptr, owner, &member) && member;
}

Snapshot CaptureDefaults(EDataFlow flow) {
  if (!IsDesktopUser()) {
    LOG_WARN("Skipping audio defaults outside the desktop user's account");
    return {};
  }
  Apartment apartment;
  auto devices = apartment.Devices();
  if (!devices) return {};
  Snapshot before{L"", kSkip, kSkip, kSkip};
  for (auto role : kRoles) {
    ComPtr<IMMDevice> device;
    if (FAILED(devices->GetDefaultAudioEndpoint(flow, role, &device)) ||
        IsVbCableEndpoint(device.Get()))
      continue;
    auto id = DeviceId(device.Get());
    if (id.empty()) continue;
    before[1 + role] = std::move(id);
    if (before[0].empty()) before[0] = std::to_wstring(std::time(nullptr));
  }
  return before;
}

bool RestoreDefaults(const Snapshot& before, EDataFlow flow, bool wait_for_device) {
  Apartment apartment;
  auto devices = apartment.Devices();
  if (!devices) return false;
  // The PnP node can precede both the MMDevice endpoint and the default change.
  for (int attempt = 0; CableEndpointId(devices.Get(), flow).empty(); ++attempt) {
    if (!wait_for_device || attempt == 20) return false;
    Sleep(250);
  }
  if (wait_for_device) Sleep(500);

  ComPtr<AudioPolicy> policy;
  bool restored = true;
  for (auto role : kRoles) {
    const auto& id = before[1 + role];
    if (id == kSkip) continue;
    ComPtr<IMMDevice> current;
    if (FAILED(devices->GetDefaultAudioEndpoint(flow, role, &current))) {
      restored = false;
      continue;
    }
    // Re-read every role before writing. Windows can move two roles together,
    // and the user may have picked a different device while setup was running.
    if (!IsVbCableEndpoint(current.Get()) || DeviceId(current.Get()) == id) continue;
    ComPtr<IMMDevice> previous;
    ComPtr<IMMEndpoint> endpoint;
    EDataFlow previous_flow;
    DWORD state = 0;
    if (FAILED(devices->GetDevice(id.c_str(), &previous)) ||
        FAILED(previous.As(&endpoint)) || FAILED(endpoint->GetDataFlow(&previous_flow)) ||
        previous_flow != flow || FAILED(previous->GetState(&state)) || state != DEVICE_STATE_ACTIVE ||
        IsVbCableEndpoint(previous.Get())) {
      LOG_WARN("Previous audio device unavailable for role {}", static_cast<int>(role));
      continue;
    }
    if (!policy && FAILED(CoCreateInstance(__uuidof(PolicyConfigClient), nullptr, CLSCTX_ALL,
                                            IID_PPV_ARGS(&policy))))
      return false;
    const HRESULT hr = policy->SetDefaultEndpoint(id.c_str(), role);
    if (FAILED(hr)) {
      LOG_WARN("Cannot restore audio role {}, hr=0x{:08X}", static_cast<int>(role),
               static_cast<DWORD>(hr));
      restored = false;
    } else {
      LOG_INFO("Restored audio role {} after VB-CABLE setup", static_cast<int>(role));
    }
  }
  return restored;
}

void FinishSetup(const Snapshot& before, EDataFlow flow, DWORD result) {
  if (before[0].empty() || result == ERROR_FAIL_REBOOT_REQUIRED) return;
  const bool restored = RestoreDefaults(before, flow, result == ERROR_SUCCESS);
  // 3010 can publish a new endpoint only after reboot. 3017, on the other
  // hand, means the script deliberately did not run the vendor installer.
  if (result == ERROR_SUCCESS_REBOOT_REQUIRED || result == ERROR_TIMEOUT ||
      (result == ERROR_SUCCESS && !restored)) {
    if (!SaveSnapshot(flow == eRender ? kPlaybackValue : kCaptureValue, before))
      LOG_WARN("Cannot save audio defaults for VB-CABLE recovery");
  }
}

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
  // Keep both reads and writes in the caller, outside portable setup's runas.
  const bool pending = VbCableRestartPending();
  const auto playback = pending ? Snapshot{} : CaptureDefaults(eRender);
  const auto capture = pending ? Snapshot{} : CaptureDefaults(eCapture);
  if (!ShellExecuteExW(&launch)) return GetLastError();
  if (!launch.hProcess) return ERROR_INVALID_HANDLE;
  DWORD result = ERROR_TIMEOUT;
  if (WaitForSingleObject(launch.hProcess, 120000) == WAIT_OBJECT_0)
    GetExitCodeProcess(launch.hProcess, &result);
  CloseHandle(launch.hProcess);
  FinishSetup(playback, eRender, result);
  FinishSetup(capture, eCapture, result);
  return result;
}

}  // namespace

void RecoverVbCableDefaults(bool recording) {
  const auto key = recording ? kCaptureValue : kPlaybackValue;
  const auto before = ReadSnapshot(key);
  if (before[0].empty() || VbCableRestartPending() || !IsDesktopUser()) return;
  // Do not override a later intentional selection with an old install snapshot.
  const auto now = std::time(nullptr);
  const auto captured = std::wcstoll(before[0].c_str(), nullptr, 10);
  if (captured <= now && captured > now - kMaxSnapshotAge &&
      !RestoreDefaults(before, recording ? eCapture : eRender, false))
    return;
  RegDeleteKeyValueW(HKEY_CURRENT_USER, kKey, key);
}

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
