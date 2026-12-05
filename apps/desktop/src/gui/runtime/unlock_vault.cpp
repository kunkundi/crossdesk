#include "runtime/unlock_exchange.h"

#ifdef _WIN32
#include <windows.h>
#include <wincred.h>
#elif defined(__APPLE__)
#include <Security/Security.h>
#elif defined(__linux__) && !defined(__OHOS__)
#include <dlfcn.h>
#endif

namespace crossdesk::unlock {
#ifdef _WIN32
bool VaultAvailable() { return true; }
void LoadPassword(const std::string& target, Secret& result) {
  const std::wstring name(target.begin(), target.end());
  PCREDENTIALW item = nullptr;
  if (!CredReadW(name.c_str(), CRED_TYPE_GENERIC, 0, &item)) return;
  if (item->CredentialBlobSize && item->CredentialBlobSize <= 1024)
    result.text.assign(reinterpret_cast<char*>(item->CredentialBlob), item->CredentialBlobSize);
  SecureZeroMemory(item->CredentialBlob, item->CredentialBlobSize);
  CredFree(item);
}
bool SavePassword(const std::string& target, const Secret& value) {
  std::wstring name(target.begin(), target.end());
  CREDENTIALW item{};
  item.Type = CRED_TYPE_GENERIC;
  item.TargetName = name.data();
  item.Persist = CRED_PERSIST_LOCAL_MACHINE;
  item.CredentialBlobSize = static_cast<DWORD>(value.text.size());
  item.CredentialBlob = reinterpret_cast<BYTE*>(const_cast<char*>(value.text.data()));
  return CredWriteW(&item, 0) != FALSE;
}
bool DeletePassword(const std::string& target) {
  const std::wstring name(target.begin(), target.end());
  return CredDeleteW(name.c_str(), CRED_TYPE_GENERIC, 0) || GetLastError() == ERROR_NOT_FOUND;
}
#elif defined(__APPLE__)
namespace {
struct Item {
  CFMutableDictionaryRef query = CFDictionaryCreateMutable(
      nullptr, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
  explicit Item(const std::string& target) {
    auto account = CFStringCreateWithCString(nullptr, target.c_str(), kCFStringEncodingUTF8);
    CFDictionarySetValue(query, kSecClass, kSecClassGenericPassword);
    CFDictionarySetValue(query, kSecAttrService, CFSTR("CrossDesk Windows Unlock"));
    CFDictionarySetValue(query, kSecAttrAccount, account);
    CFRelease(account);
  }
  ~Item() { CFRelease(query); }
};
}  // namespace
bool VaultAvailable() { return true; }
void LoadPassword(const std::string& target, Secret& result) {
  Item item(target);
  CFDictionarySetValue(item.query, kSecReturnData, kCFBooleanTrue);
  CFTypeRef data = nullptr;
  if (SecItemCopyMatching(item.query, &data) != errSecSuccess) return;
  const auto bytes = static_cast<CFDataRef>(data);
  const auto size = CFDataGetLength(bytes);
  if (size > 0 && size <= 1024)
    result.text.assign(reinterpret_cast<const char*>(CFDataGetBytePtr(bytes)), size);
  CFRelease(data);
}
bool SavePassword(const std::string& target, const Secret& value) {
  Item item(target);
  auto data =
      CFDataCreate(nullptr, reinterpret_cast<const UInt8*>(value.text.data()), value.text.size());
  const void* keys[] = {kSecValueData};
  const void* values[] = {data};
  auto changes = CFDictionaryCreate(nullptr, keys, values, 1, &kCFTypeDictionaryKeyCallBacks,
                                    &kCFTypeDictionaryValueCallBacks);
  auto status = SecItemUpdate(item.query, changes);
  if (status == errSecItemNotFound) {
    CFDictionarySetValue(item.query, kSecValueData, data);
    CFDictionarySetValue(item.query, kSecAttrAccessible,
                         kSecAttrAccessibleWhenUnlockedThisDeviceOnly);
    status = SecItemAdd(item.query, nullptr);
  }
  CFRelease(changes);
  CFRelease(data);
  return status == errSecSuccess;
}
bool DeletePassword(const std::string& target) {
  const auto status = SecItemDelete(Item(target).query);
  return status == errSecSuccess || status == errSecItemNotFound;
}
#elif defined(__linux__) && !defined(__OHOS__)
// Secret Service is optional at runtime. Keep one-time unlock available on minimal desktops.
namespace {
struct SecretService {
  void* lib = dlopen("libsecret-1.so.0", RTLD_LAZY | RTLD_LOCAL);
  template <class F>
  F Symbol(const char* name) {
    return lib ? reinterpret_cast<F>(dlsym(lib, name)) : nullptr;
  }
  using NewSchema = void* (*)(const char*, int, ...);
  using Lookup = char* (*)(const void*, void*, void**, ...);
  using Store = int (*)(const void*, const char*, const char*, const char*, void*, void**, ...);
  using Clear = int (*)(const void*, void*, void**, ...);
  NewSchema make = Symbol<NewSchema>("secret_schema_new");
  Lookup lookup = Symbol<Lookup>("secret_password_lookup_sync");
  Store store = Symbol<Store>("secret_password_store_sync");
  Clear clear = Symbol<Clear>("secret_password_clear_sync");
  void (*free_password)(char*) = Symbol<void (*)(char*)>("secret_password_free");
  void* schema = make && lookup && store && clear && free_password
                     ? make("org.crossdesk.WindowsUnlock", 0, "target", 0, nullptr)
                     : nullptr;
};
SecretService& Backend() {
  static SecretService service;
  return service;
}
}  // namespace
bool VaultAvailable() { return Backend().schema; }
void LoadPassword(const std::string& target, Secret& result) {
  auto& b = Backend();
  if (!b.schema) return;
  if (char* value = b.lookup(b.schema, nullptr, nullptr, "target", target.c_str(), nullptr)) {
    result.text.assign(value);
    b.free_password(value);
  }
}
bool SavePassword(const std::string& target, const Secret& value) {
  auto& b = Backend();
  return b.schema && b.store(b.schema, "default", "CrossDesk Windows Unlock", value.text.c_str(),
                             nullptr, nullptr, "target", target.c_str(), nullptr);
}
bool DeletePassword(const std::string& target) {
  auto& b = Backend();
  return b.schema && b.clear(b.schema, nullptr, nullptr, "target", target.c_str(), nullptr);
}
#else
bool VaultAvailable() { return false; }
void LoadPassword(const std::string&, Secret&) {}
bool SavePassword(const std::string&, const Secret&) { return false; }
bool DeletePassword(const std::string&) { return false; }
#endif
}  // namespace crossdesk::unlock
