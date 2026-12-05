#include "credential_store.h"

#ifdef _WIN32
#include <windows.h>
#include <wincred.h>
#elif defined(__APPLE__)
#include <Security/Security.h>
#elif defined(__linux__) && !defined(__OHOS__)
#include <dlfcn.h>
#endif

namespace crossdesk::credential_store {
#ifdef _WIN32
bool Available(Purpose) { return true; }
bool Load(Purpose, const std::string& target, Secret& result) {
  const std::wstring name(target.begin(), target.end());
  PCREDENTIALW item = nullptr;
  if (!CredReadW(name.c_str(), CRED_TYPE_GENERIC, 0, &item)) return false;
  const bool valid = item->CredentialBlobSize && item->CredentialBlobSize <= 1024;
  if (valid)
    result.text.assign(reinterpret_cast<char*>(item->CredentialBlob), item->CredentialBlobSize);
  SecureZeroMemory(item->CredentialBlob, item->CredentialBlobSize);
  CredFree(item);
  return valid;
}
bool Save(Purpose, const std::string& target, const Secret& value) {
  std::wstring name(target.begin(), target.end());
  CREDENTIALW item{};
  item.Type = CRED_TYPE_GENERIC;
  item.TargetName = name.data();
  item.Persist = CRED_PERSIST_LOCAL_MACHINE;
  item.CredentialBlobSize = static_cast<DWORD>(value.text.size());
  item.CredentialBlob = reinterpret_cast<BYTE*>(const_cast<char*>(value.text.data()));
  return CredWriteW(&item, 0) != FALSE;
}
bool Remove(Purpose, const std::string& target) {
  const std::wstring name(target.begin(), target.end());
  return CredDeleteW(name.c_str(), CRED_TYPE_GENERIC, 0) || GetLastError() == ERROR_NOT_FOUND;
}
#elif defined(__APPLE__)
namespace {
struct Item {
  CFMutableDictionaryRef query = CFDictionaryCreateMutable(
      nullptr, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
  Item(Purpose purpose, const std::string& target) {
    auto account = CFStringCreateWithCString(nullptr, target.c_str(), kCFStringEncodingUTF8);
    CFDictionarySetValue(query, kSecClass, kSecClassGenericPassword);
    CFDictionarySetValue(query, kSecAttrService, purpose == Purpose::WindowsUnlock
        ? CFSTR("CrossDesk Windows Unlock") : CFSTR("CrossDesk Connection"));
    CFDictionarySetValue(query, kSecAttrAccount, account);
    CFRelease(account);
  }
  ~Item() { CFRelease(query); }
};
}  // namespace
bool Available(Purpose) { return true; }
bool Load(Purpose purpose, const std::string& target, Secret& result) {
  Item item(purpose, target);
  CFDictionarySetValue(item.query, kSecReturnData, kCFBooleanTrue);
  CFTypeRef data = nullptr;
  if (SecItemCopyMatching(item.query, &data) != errSecSuccess) return false;
  const auto bytes = static_cast<CFDataRef>(data);
  const auto size = CFDataGetLength(bytes);
  if (size > 0 && size <= 1024)
    result.text.assign(reinterpret_cast<const char*>(CFDataGetBytePtr(bytes)), size);
  CFRelease(data);
  return size > 0 && size <= 1024;
}
bool Save(Purpose purpose, const std::string& target, const Secret& value) {
  Item item(purpose, target);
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
bool Remove(Purpose purpose, const std::string& target) {
  const auto status = SecItemDelete(Item(purpose, target).query);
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
  using Search = void* (*)(const void*, int, void*, void**, ...);
  Search search = Symbol<Search>("secret_password_search_sync");
  void (*unref)(void*) = Symbol<void (*)(void*)>("g_object_unref");
  void (*free_list)(void*, void (*)(void*)) =
      Symbol<void (*)(void*, void (*)(void*))>("g_list_free_full");
  void (*free_error)(void*) = Symbol<void (*)(void*)>("g_error_free");
  void* MakeSchema(const char* name) const {
    return make && lookup && store && clear && free_password && free_error
               ? make(name, 0, "target", 0, nullptr) : nullptr;
  }
  void* connection = MakeSchema("org.crossdesk.Connection");
  void* unlock = MakeSchema("org.crossdesk.WindowsUnlock");
  void* Schema(Purpose purpose) const {
    return purpose == Purpose::WindowsUnlock ? unlock : connection;
  }
};
SecretService& Backend() {
  static SecretService service;
  return service;
}
}  // namespace
bool Available(Purpose purpose) { return Backend().Schema(purpose) != nullptr; }
bool Load(Purpose purpose, const std::string& target, Secret& result) {
  auto& b = Backend();
  if (!b.Schema(purpose)) return false;
  char* value = b.lookup(b.Schema(purpose), nullptr, nullptr, "target", target.c_str(), nullptr);
  if (!value) return false;
  result.text.assign(value);
  b.free_password(value);
  return true;
}
bool Save(Purpose purpose, const std::string& target, const Secret& value) {
  auto& b = Backend();
  const char* label = purpose == Purpose::WindowsUnlock ? "CrossDesk Windows Unlock"
                                                        : "CrossDesk Connection";
  return b.Schema(purpose) && b.store(b.Schema(purpose), "default", label, value.text.c_str(),
                                      nullptr, nullptr, "target", target.c_str(), nullptr);
}
bool Remove(Purpose purpose, const std::string& target) {
  auto& b = Backend();
  if (!b.Schema(purpose)) return false;
  void* error = nullptr;
  const bool removed = b.clear(b.Schema(purpose), nullptr, &error, "target", target.c_str(), nullptr);
  if (error) {
    b.free_error(error);
    return false;
  }
  // Clear skips locked items. Search metadata without unlocking to distinguish
  // an absent item from one that still needs deletion on the next load.
  if (!b.search || !b.unref || !b.free_list) return removed;
  void* remaining = b.search(b.Schema(purpose), 0, nullptr, &error, "target", target.c_str(), nullptr);
  const bool absent = !remaining && !error;
  if (remaining) b.free_list(remaining, b.unref);
  if (error) b.free_error(error);
  return absent;
}
#else
bool Available(Purpose) { return false; }
bool Load(Purpose, const std::string&, Secret&) { return false; }
bool Save(Purpose, const std::string&, const Secret&) { return false; }
bool Remove(Purpose, const std::string&) { return false; }
#endif
}  // namespace crossdesk::credential_store
