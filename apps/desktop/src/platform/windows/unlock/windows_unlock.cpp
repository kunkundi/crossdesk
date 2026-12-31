#include "../service/interactive_desktop.h"
#include "windows_unlock.h"

#include <sddl.h>
#include <aclapi.h>
#include <dpapi.h>
#include <wtsapi32.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

namespace crossdesk::windows_unlock {
namespace {
constexpr wchar_t kMapping[] = L"Local\\CrossDesk.Unlock.Handoff.v2";

enum Phase : LONG { preparing, ready, consumed, rejected, completed, cancelled };
struct Grant {
  LONG phase;
  DWORD logon_pid;
  ULONGLONG issued;
  char nonce[64];
  DWORD password_size;
  BYTE encrypted[1024];  // Multiple of CRYPTPROTECTMEMORY_BLOCK_SIZE.
};
static_assert(sizeof(PasswordBuffer::text) <= sizeof(Grant::encrypted));

struct Mapping {
  HANDLE handle = nullptr;
  Grant* grant = nullptr;
  ~Mapping() {
    if (grant) UnmapViewOfFile(grant);
    if (handle) CloseHandle(handle);
  }
  bool Open() {
    handle = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE | READ_CONTROL, FALSE, kMapping);
    if (handle) grant = static_cast<Grant*>(MapViewOfFile(handle, FILE_MAP_WRITE, 0, 0, sizeof(Grant)));
    return grant != nullptr;
  }
};

bool ValidKey(const std::string& key) {
  return key.size() == 64 && std::all_of(key.begin(), key.end(), [](char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
  });
}

DWORD LogonProcess(DWORD session) {
  WTS_PROCESS_INFOW* processes = nullptr;
  DWORD count = 0;
  if (!WTSEnumerateProcessesW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &processes, &count)) return 0;
  DWORD pid = 0;
  for (DWORD i = 0; i < count; ++i) {
    const auto& process = processes[i];
    if (process.SessionId == session && process.pProcessName &&
        _wcsicmp(process.pProcessName, L"LogonUI.exe") == 0) {
      pid = process.ProcessId;
      break;
    }
  }
  WTSFreeMemory(processes);
  return pid;
}

bool CurrentConsole(DWORD& session) {
  return ProcessIdToSessionId(GetCurrentProcessId(), &session) && session != 0 &&
         session == WTSGetActiveConsoleSessionId();
}

std::vector<BYTE> TokenUserInfo(HANDLE token) {
  DWORD size = 0;
  GetTokenInformation(token, TokenUser, nullptr, 0, &size);
  std::vector<BYTE> info(size);
  if (!size || !GetTokenInformation(token, TokenUser, info.data(), size, &size))
    info.clear();
  return info;
}

std::vector<BYTE> EffectiveUser() {
  HANDLE token = nullptr;
  if (!OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &token) &&
      (GetLastError() != ERROR_NO_TOKEN ||
       !OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))) return {};
  auto info = TokenUserInfo(token);
  CloseHandle(token);
  return info;
}

}  // namespace

ConsoleUser::ConsoleUser() {
  DWORD session;
  if (!CurrentConsole(session)) return;
  auto info = EffectiveUser();
  if (info.empty()) return;
  if (IsWellKnownSid(reinterpret_cast<TOKEN_USER*>(info.data())->User.Sid, WinLocalSystemSid)) {
    HANDLE token = nullptr;
    if (!WTSQueryUserToken(session, &token)) return;
    impersonating_ = ImpersonateLoggedOnUser(token) != FALSE;
    CloseHandle(token);
    valid_ = impersonating_;
  } else {
    valid_ = true;
  }
}

ConsoleUser::~ConsoleUser() {
  if (impersonating_ && !RevertToSelf()) std::terminate();
}

std::wstring AccountSid() {
  auto info = EffectiveUser();
  LPWSTR text = nullptr;
  if (info.empty() || !ConvertSidToStringSidW(
      reinterpret_cast<TOKEN_USER*>(info.data())->User.Sid, &text)) return {};
  std::wstring value(text);
  LocalFree(text);
  return value;
}

bool ConsoleLocked() {
  DWORD session;
  if (!CurrentConsole(session)) return false;
  LPWSTR data = nullptr;
  DWORD bytes = 0;
  if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, session,
                                   WTSSessionInfoEx, &data, &bytes)) return false;
  const auto* info = reinterpret_cast<WTSINFOEXW*>(data);
  const bool locked = info && bytes >= sizeof(*info) && info->Level == 1 &&
      info->Data.WTSInfoExLevel1.SessionId == session &&
      info->Data.WTSInfoExLevel1.SessionState == WTSActive &&
      static_cast<LONG>(NormalizeWtsSessionFlags(
          info->Data.WTSInfoExLevel1.SessionFlags)) == WTS_SESSIONSTATE_LOCK &&
      info->Data.WTSInfoExLevel1.UserName[0];
  WTSFreeMemory(data);
  return locked;
}

bool ProviderInstalled() {
  const std::wstring path = std::wstring(L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Authentication\\Credential Providers\\") + kProviderId;
  HKEY key;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, path.c_str(), 0,
                    KEY_READ | KEY_WOW64_64KEY, &key) != ERROR_SUCCESS) return false;
  RegCloseKey(key);
  return true;
}

struct HostRequest {
  Mapping mapping;
  ULONGLONG issued = 0;
  ~HostRequest() {
    if (auto* grant = mapping.grant) {
      InterlockedExchange(&grant->phase, cancelled);
      SecureZeroMemory(grant->encrypted, sizeof(grant->encrypted));
    }
  }
};

namespace {
std::wstring SessionString(DWORD session, WTS_INFO_CLASS field) {
  LPWSTR text = nullptr;
  DWORD bytes;
  if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, session, field, &text, &bytes))
    return {};
  std::wstring result(text ? text : L"");
  WTSFreeMemory(text);
  return result;
}

bool LocalAccount(DWORD session) {
  wchar_t computer[MAX_COMPUTERNAME_LENGTH + 1];
  DWORD length = MAX_COMPUTERNAME_LENGTH + 1;
  return GetComputerNameW(computer, &length) && length &&
         _wcsicmp(SessionString(session, WTSDomainName).c_str(), computer) == 0;
}

RequestInfo Identify(Mapping& mapping) {
  RequestInfo info;
  auto* grant = mapping.grant;
  if (InterlockedCompareExchange(&grant->phase, ready, ready) != ready ||
      grant->logon_pid != GetCurrentProcessId() || !ConsoleLocked() ||
      GetTickCount64() - grant->issued >= kRequestLifetimeMs) return {};
  const auto session = WTSGetActiveConsoleSessionId();
  const auto user = SessionString(session, WTSUserName);
  const auto domain = SessionString(session, WTSDomainName);
  if (user.empty() || domain.empty()) return {};
  info.account = domain + L"\\" + user;
  BYTE sid[SECURITY_MAX_SID_SIZE];
  DWORD sid_bytes = sizeof(sid), domain_chars = 256;
  wchar_t resolved_domain[256];
  SID_NAME_USE use;
  if (!LookupAccountNameW(nullptr, info.account.c_str(), sid, &sid_bytes,
                          resolved_domain, &domain_chars, &use) || use != SidTypeUser) return {};
  PSID owner = nullptr;
  PSECURITY_DESCRIPTOR security = nullptr;
  if (GetSecurityInfo(mapping.handle, SE_KERNEL_OBJECT, OWNER_SECURITY_INFORMATION,
                      &owner, nullptr, nullptr, nullptr, &security) != ERROR_SUCCESS) return {};
  const bool matches = owner && EqualSid(owner, sid);
  LocalFree(security);
  LPWSTR text = nullptr;
  if (!matches || !ConvertSidToStringSidW(sid, &text)) return {};
  info.sid = text;
  LocalFree(text);
  info.nonce.assign(grant->nonce, sizeof(grant->nonce));
  info.expires = grant->issued + kRequestLifetimeMs;
  return info;
}
}  // namespace

LockedConsole CurrentLock() {
  ConsoleUser user;
  if (!user || !ConsoleLocked() || !ProviderInstalled()) return {};
  const DWORD session = WTSGetActiveConsoleSessionId();
  return {AccountSid(), LogonProcess(session), LocalAccount(session)};
}

std::shared_ptr<HostRequest> Request(const LockedConsole& expected, const std::string& nonce,
                                     std::string_view utf8_password, bool blank) {
  ConsoleUser user;
  if (!user || !ValidKey(nonce) || !expected.pid || !ConsoleLocked() ||
      AccountSid() != expected.sid || LogonProcess(WTSGetActiveConsoleSessionId()) != expected.pid ||
      (blank && (!expected.local_account || !LocalAccount(WTSGetActiveConsoleSessionId()))) ||
      blank != utf8_password.empty() || utf8_password.size() > 1024 ||
      utf8_password.find('\0') != std::string_view::npos) return {};
  PasswordBuffer password;
  // An explicit blank is one encrypted UTF-16 NUL. A missing grant still has size zero.
  const int length = blank ? 1 : MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8_password.data(),
      static_cast<int>(utf8_password.size()), password.text.data(), CREDUI_MAX_PASSWORD_LENGTH);
  if (!length) return {};
  const DWORD bytes = length * sizeof(wchar_t);
  BYTE encrypted[sizeof(Grant::encrypted)]{};
  memcpy(encrypted, password.text.data(), bytes);
  if (!CryptProtectMemory(encrypted, sizeof(encrypted), CRYPTPROTECTMEMORY_CROSS_PROCESS)) {
    SecureZeroMemory(encrypted, sizeof(encrypted));
    return {};
  }
  auto request = std::make_shared<HostRequest>();
  auto& mapping = request->mapping;
  const auto& sid = expected.sid;
  const auto sddl = L"O:" + sid + L"D:P(A;;GA;;;SY)(A;;GA;;;" + sid + L")";
  PSECURITY_DESCRIPTOR sd = nullptr;
  if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
                                                            &sd, nullptr)) return {};
  SECURITY_ATTRIBUTES attributes{sizeof(attributes), sd, FALSE};
  mapping.handle = CreateFileMappingW(INVALID_HANDLE_VALUE, &attributes, PAGE_READWRITE,
                                      0, sizeof(Grant), kMapping);
  const DWORD error = GetLastError();
  LocalFree(sd);
  if (!mapping.handle || error == ERROR_ALREADY_EXISTS) return {};
  mapping.grant = static_cast<Grant*>(MapViewOfFile(mapping.handle, FILE_MAP_WRITE, 0, 0, sizeof(Grant)));
  if (!mapping.grant) return {};
  auto& grant = *mapping.grant;
  request->issued = grant.issued = GetTickCount64();
  grant.logon_pid = expected.pid;
  memcpy(grant.nonce, nonce.data(), sizeof(grant.nonce));
  grant.password_size = bytes;
  memcpy(grant.encrypted, encrypted, sizeof(encrypted));
  SecureZeroMemory(encrypted, sizeof(encrypted));
  InterlockedExchange(&grant.phase, ready);

  if (HANDLE event = OpenEventW(EVENT_MODIFY_STATE, FALSE, kNotifyEvent)) {
    SetEvent(event);
    CloseHandle(event);
  }
  return request;
}

Outcome Poll(const std::shared_ptr<HostRequest>& request) {
  const LONG phase = InterlockedCompareExchange(&request->mapping.grant->phase, preparing, preparing);
  if (phase == completed) return Outcome::accepted;
  if (phase == rejected) return Outcome::rejected;
  if (phase == cancelled || GetTickCount64() - request->issued >=
      (phase == consumed ? 30000 : kRequestLifetimeMs)) return Outcome::expired;
  return Outcome::pending;
}

RequestInfo PendingRequest() {
  Mapping mapping;
  return mapping.Open() ? Identify(mapping) : RequestInfo{};
}

bool Consume(const RequestInfo& request, PasswordBuffer& password) {
  Mapping mapping;
  if (request.nonce.empty() || !mapping.Open()) return false;
  auto& grant = *mapping.grant;
  const auto current = Identify(mapping);
  if (current.nonce != request.nonce || current.sid != request.sid ||
      current.account != request.account ||
      InterlockedCompareExchange(&grant.phase, consumed, ready) != ready) return false;
  const DWORD size = grant.password_size;
  if (!size || size % sizeof(wchar_t) != 0 || size >= sizeof(password.text)) return false;
  BYTE local[sizeof(grant.encrypted)];
  memcpy(local, grant.encrypted, sizeof(local));
  SecureZeroMemory(grant.encrypted, sizeof(grant.encrypted));
  const bool ok = CryptUnprotectMemory(local, sizeof(local), CRYPTPROTECTMEMORY_CROSS_PROCESS) &&
      InterlockedCompareExchange(&grant.phase, consumed, consumed) == consumed;
  if (ok) memcpy(password.text.data(), local, size);
  SecureZeroMemory(local, sizeof(local));
  if (!ok) return false;
  if (password.text[0] == L'\0')
    return size == sizeof(wchar_t) && LocalAccount(WTSGetActiveConsoleSessionId());
  return wcslen(password.text.data()) == size / sizeof(wchar_t);
}

void Report(const RequestInfo& request, bool accepted) {
  Mapping mapping;
  if (mapping.Open() && request.nonce.size() == sizeof(Grant::nonce) &&
      memcmp(request.nonce.data(), mapping.grant->nonce, sizeof(Grant::nonce)) == 0)
    InterlockedCompareExchange(&mapping.grant->phase, accepted ? completed : rejected, consumed);
}

}  // namespace crossdesk::windows_unlock
