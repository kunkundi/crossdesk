#define SECURITY_WIN32
#include <windows.h>
#include <credentialprovider.h>
#include <ntsecapi.h>
#include <sddl.h>
#include <shlwapi.h>
#include <wrl.h>

#include <atomic>
#include <climits>
#include <string_view>
#include <memory>
#include <new>
#include <utility>
#include <vector>

#include "windows_unlock.h"

namespace {
using namespace crossdesk::windows_unlock;
using namespace Microsoft::WRL;

constexpr CLSID kProvider = {0xfbec31a3, 0x7425, 0x4eb0,
    {0x9a, 0x95, 0xc0, 0xf6, 0x1b, 0x79, 0xcf, 0x3a}};
std::atomic<long> objects{0};
struct Lifetime {
  Lifetime() { ++objects; }
  ~Lifetime() { --objects; }
};

struct Password {
  std::vector<wchar_t> bytes;
  ~Password() { SecureZeroMemory(bytes.data(), bytes.size() * sizeof(wchar_t)); }
};

HRESULT NegotiatePackage(ULONG* package) {
  HANDLE lsa;
  NTSTATUS status = LsaConnectUntrusted(&lsa);
  if (status < 0) return HRESULT_FROM_WIN32(LsaNtStatusToWinError(status));
  char name[] = "Negotiate";
  LSA_STRING auth{sizeof(name) - 1, sizeof(name), name};
  status = LsaLookupAuthenticationPackage(lsa, &auth, package);
  LsaDeregisterLogonProcess(lsa);
  return HRESULT_FROM_WIN32(LsaNtStatusToWinError(status));
}

HRESULT Serialize(CREDENTIAL_PROVIDER_USAGE_SCENARIO scenario,
                  const std::wstring& account, PasswordBuffer& password,
                  CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION* result) {
  // Protect in LogonUI's security context before passing the packed credential to Winlogon.
  const auto characters = DWORD(wcslen(password.text.data()) + 1);
  Password protected_password;
  std::wstring_view secret;
  if (characters > 1) {
    DWORD length = 0;
    CredProtectW(FALSE, password.text.data(), characters, nullptr, &length, nullptr);
    if (!length) return HRESULT_FROM_WIN32(GetLastError());
    protected_password.bytes.resize(length);
    if (!CredProtectW(FALSE, password.text.data(), characters,
                      protected_password.bytes.data(), &length, nullptr))
      return HRESULT_FROM_WIN32(GetLastError());
    secret = protected_password.bytes.data();
  }

  ULONG package;
  HRESULT hr = NegotiatePackage(&package);
  if (FAILED(hr)) return hr;
  const auto separator = account.find(L'\\');
  if (separator == std::wstring::npos) return E_INVALIDARG;
  const std::wstring_view domain(account.data(), separator);
  const std::wstring_view name(account.data() + separator + 1, account.size() - separator - 1);
  if (domain.size() > USHRT_MAX / sizeof(wchar_t) || name.size() > USHRT_MAX / sizeof(wchar_t) ||
      secret.size() > USHRT_MAX / sizeof(wchar_t)) return E_INVALIDARG;
  const DWORD bytes = DWORD(sizeof(KERB_INTERACTIVE_UNLOCK_LOGON) +
                            (domain.size() + name.size() + secret.size()) * sizeof(wchar_t));
  auto* packed = static_cast<BYTE*>(CoTaskMemAlloc(bytes));
  if (!packed) return E_OUTOFMEMORY;
  auto* logon = reinterpret_cast<KERB_INTERACTIVE_UNLOCK_LOGON*>(packed);
  *logon = {};
  logon->Logon.MessageType = scenario == CPUS_UNLOCK_WORKSTATION ?
      KerbWorkstationUnlockLogon : KerbInteractiveLogon;
  size_t offset = sizeof(*logon);
  const auto append = [&](std::wstring_view text, UNICODE_STRING& field) {
    field.Length = field.MaximumLength = USHORT(text.size() * sizeof(wchar_t));
    // Packed KERB strings use offsets from the start of the serialization.
    field.Buffer = reinterpret_cast<PWSTR>(offset);
    memcpy(packed + offset, text.data(), field.Length);
    offset += field.Length;
  };
  append(domain, logon->Logon.LogonDomainName);
  append(name, logon->Logon.UserName);
  // Windows validates the account even when the password field is empty.
  if (!secret.empty()) append(secret, logon->Logon.Password);
  result->ulAuthenticationPackage = package;
  result->clsidCredentialProvider = kProvider;
  result->cbSerialization = bytes;
  result->rgbSerialization = packed;
  return S_OK;
}

class CredentialTile final : public RuntimeClass<RuntimeClassFlags<ClassicCom>,
    ChainInterfaces<ICredentialProviderCredential2, ICredentialProviderCredential>>, private Lifetime {
 public:
  RequestInfo request;
  CREDENTIAL_PROVIDER_USAGE_SCENARIO scenario = CPUS_INVALID;
  bool submitted = false;

  IFACEMETHODIMP GetUserSid(LPWSTR* value) override { return SHStrDupW(request.sid.c_str(), value); }
  IFACEMETHODIMP Advise(ICredentialProviderCredentialEvents*) override { return S_OK; }
  IFACEMETHODIMP UnAdvise() override { return S_OK; }
  IFACEMETHODIMP SetSelected(BOOL* automatic) override {
    *automatic = !submitted && request.expires > GetTickCount64() && ConsoleLocked();
    return S_OK;
  }
  IFACEMETHODIMP SetDeselected() override { return S_OK; }
  IFACEMETHODIMP GetFieldState(DWORD id, CREDENTIAL_PROVIDER_FIELD_STATE* state,
                              CREDENTIAL_PROVIDER_FIELD_INTERACTIVE_STATE* interactive) override {
    if (id > 1) return E_INVALIDARG;
    *state = CPFS_DISPLAY_IN_SELECTED_TILE;
    *interactive = CPFIS_NONE;
    return S_OK;
  }
  IFACEMETHODIMP GetStringValue(DWORD id, LPWSTR* value) override {
    return id == 0 ? SHStrDupW(L"CrossDesk", value) : E_INVALIDARG;
  }
  IFACEMETHODIMP GetSubmitButtonValue(DWORD id, DWORD* adjacent) override {
    if (id != 1) return E_INVALIDARG;
    *adjacent = 0;
    return S_OK;
  }
  IFACEMETHODIMP GetBitmapValue(DWORD, HBITMAP*) override { return E_NOTIMPL; }
  IFACEMETHODIMP GetCheckboxValue(DWORD, BOOL*, LPWSTR*) override { return E_NOTIMPL; }
  IFACEMETHODIMP GetComboBoxValueCount(DWORD, DWORD*, DWORD*) override { return E_NOTIMPL; }
  IFACEMETHODIMP GetComboBoxValueAt(DWORD, DWORD, LPWSTR*) override { return E_NOTIMPL; }
  IFACEMETHODIMP SetStringValue(DWORD, LPCWSTR) override { return E_NOTIMPL; }
  IFACEMETHODIMP SetCheckboxValue(DWORD, BOOL) override { return E_NOTIMPL; }
  IFACEMETHODIMP SetComboBoxSelectedValue(DWORD, DWORD) override { return E_NOTIMPL; }
  IFACEMETHODIMP CommandLinkClicked(DWORD) override { return E_NOTIMPL; }

  IFACEMETHODIMP GetSerialization(CREDENTIAL_PROVIDER_GET_SERIALIZATION_RESPONSE* response,
      CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION* result, LPWSTR* text,
      CREDENTIAL_PROVIDER_STATUS_ICON* icon) override {
    *response = CPGSR_NO_CREDENTIAL_FINISHED;
    *result = {};
    *text = nullptr;
    *icon = CPSI_NONE;
    PasswordBuffer password;
    if (submitted || !Consume(request, password)) return S_OK;
    submitted = true;
    const auto hr = Serialize(scenario, request.account, password, result);
    if (SUCCEEDED(hr)) *response = CPGSR_RETURN_CREDENTIAL_FINISHED;
    return hr;
  }
  IFACEMETHODIMP ReportResult(NTSTATUS status, NTSTATUS substatus, LPWSTR* text,
                              CREDENTIAL_PROVIDER_STATUS_ICON* icon) override {
    *text = nullptr;
    *icon = CPSI_NONE;
    Report(request, status >= 0 && substatus >= 0);
    return S_OK;
  }
};

// The session-local event contains no credential. Marshal notifications back to LogonUI's COM
// apartment; UnAdvise must never wait for a callback into that apartment.
struct Notification {
  HANDLE stop = nullptr, event = nullptr;
  IStream* stream = nullptr;
  UINT_PTR context = 0;
  HMODULE module = nullptr;
  ~Notification() {
    if (stop) CloseHandle(stop);
    if (event) CloseHandle(event);
    if (stream) stream->Release();
  }
};

DWORD WINAPI Watch(void* parameter) {
  std::unique_ptr<Notification> state(static_cast<Notification*>(parameter));
  const auto module = state->module;
  if (SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {
    {
      ComPtr<ICredentialProviderEvents> events;
      if (SUCCEEDED(CoGetInterfaceAndReleaseStream(std::exchange(state->stream, nullptr),
                                                  IID_PPV_ARGS(&events)))) {
        HANDLE waits[] = {state->stop, state->event};
        while (WaitForMultipleObjects(2, waits, FALSE, INFINITE) == WAIT_OBJECT_0 + 1)
          events->CredentialsChanged(state->context);
      }
    }
    state.reset();
    CoUninitialize();
  } else state.reset();
  FreeLibraryAndExitThread(module, 0);
}

class Provider final : public RuntimeClass<RuntimeClassFlags<ClassicCom>, ICredentialProvider,
                                            ICredentialProviderSetUserArray>, private Lifetime {
 public:
  ~Provider() { UnAdvise(); }
  IFACEMETHODIMP SetUsageScenario(CREDENTIAL_PROVIDER_USAGE_SCENARIO scenario, DWORD) override {
    if (scenario != CPUS_LOGON && scenario != CPUS_UNLOCK_WORKSTATION) return E_NOTIMPL;
    scenario_ = scenario;
    return S_OK;
  }
  IFACEMETHODIMP SetUserArray(ICredentialProviderUserArray*) override { return S_OK; }
  IFACEMETHODIMP SetSerialization(const CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION*) override {
    return E_NOTIMPL;
  }
  IFACEMETHODIMP Advise(ICredentialProviderEvents* events, UINT_PTR context) override {
    UnAdvise();
    auto state = std::make_unique<Notification>();
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
          L"D:P(A;;GA;;;SY)(A;;0x2;;;IU)", SDDL_REVISION_1, &sd, nullptr)) return E_FAIL;
    SECURITY_ATTRIBUTES security{sizeof(security), sd, FALSE};
    state->event = CreateEventW(&security, FALSE, FALSE, kNotifyEvent);
    LocalFree(sd);
    state->stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    state->context = context;
    if (!state->stop || !state->event || !DuplicateHandle(GetCurrentProcess(), state->stop,
        GetCurrentProcess(), &stop_, 0, FALSE, DUPLICATE_SAME_ACCESS)) return E_FAIL;
    auto hr = CoMarshalInterThreadInterfaceInStream(IID_ICredentialProviderEvents, events, &state->stream);
    if (FAILED(hr)) return hr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                            reinterpret_cast<LPCWSTR>(&Watch), &state->module)) return E_FAIL;
    auto* raw = state.release();
    const HANDLE thread = CreateThread(nullptr, 0, Watch, raw, 0, nullptr);
    if (!thread) {
      FreeLibrary(raw->module);
      delete raw;
      return E_FAIL;
    }
    CloseHandle(thread);
    return S_OK;
  }
  IFACEMETHODIMP UnAdvise() override {
    if (stop_) { SetEvent(stop_); CloseHandle(stop_); stop_ = nullptr; }
    return S_OK;
  }
  IFACEMETHODIMP GetFieldDescriptorCount(DWORD* count) override { *count = 2; return S_OK; }
  IFACEMETHODIMP GetFieldDescriptorAt(DWORD id, CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR** field) override {
    *field = nullptr;
    if (id > 1) return E_INVALIDARG;
    auto* desc = static_cast<CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR*>(CoTaskMemAlloc(sizeof(**field)));
    if (!desc) return E_OUTOFMEMORY;
    *desc = {id, id == 0 ? CPFT_LARGE_TEXT : CPFT_SUBMIT_BUTTON, nullptr, GUID_NULL};
    const auto hr = SHStrDupW(id == 0 ? L"CrossDesk" : L"OK", &desc->pszLabel);
    if (FAILED(hr)) CoTaskMemFree(desc);
    else *field = desc;
    return hr;
  }
  IFACEMETHODIMP GetCredentialCount(DWORD* count, DWORD* selected, BOOL* automatic) override {
    *count = 0; *selected = CREDENTIAL_PROVIDER_NO_DEFAULT; *automatic = FALSE;
    if (scenario_ == CPUS_INVALID || !ConsoleLocked()) { tile_.Reset(); return S_OK; }
    auto request = PendingRequest();
    if (request.nonce.empty()) return S_OK;
    if (!tile_ || tile_->request.nonce != request.nonce) {
      auto tile = Make<CredentialTile>();
      if (!tile) return E_OUTOFMEMORY;
      tile->scenario = scenario_;
      tile->request = std::move(request);
      tile_ = std::move(tile);
    }
    if (!tile_->submitted) { *count = 1; *selected = 0; *automatic = TRUE; }
    return S_OK;
  }
  IFACEMETHODIMP GetCredentialAt(DWORD index, ICredentialProviderCredential** credential) override {
    *credential = nullptr;
    return index == 0 && tile_ ? tile_.CopyTo(credential) : E_INVALIDARG;
  }
 private:
  CREDENTIAL_PROVIDER_USAGE_SCENARIO scenario_ = CPUS_INVALID;
  ComPtr<CredentialTile> tile_;
  HANDLE stop_ = nullptr;
};

class Factory final : public RuntimeClass<RuntimeClassFlags<ClassicCom>, IClassFactory>, private Lifetime {
 public:
  IFACEMETHODIMP CreateInstance(IUnknown* outer, REFIID iid, void** value) override {
    *value = nullptr;
    if (outer) return CLASS_E_NOAGGREGATION;
    auto instance = Make<Provider>();
    return instance ? instance.CopyTo(iid, value) : E_OUTOFMEMORY;
  }
  IFACEMETHODIMP LockServer(BOOL lock) override { objects += lock ? 1 : -1; return S_OK; }
};
}  // namespace

STDAPI DllGetClassObject(REFCLSID clsid, REFIID iid, void** value) {
  *value = nullptr;
  if (clsid != kProvider) return CLASS_E_CLASSNOTAVAILABLE;
  auto factory = Make<Factory>();
  return factory ? factory.CopyTo(iid, value) : E_OUTOFMEMORY;
}

STDAPI DllCanUnloadNow() { return objects == 0 ? S_OK : S_FALSE; }
