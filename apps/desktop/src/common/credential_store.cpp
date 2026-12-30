#include "credential_store.h"

#ifdef _WIN32
#include <windows.h>
#include <wincred.h>

#include "rd_log.h"
#elif defined(__linux__) && !defined(__OHOS__)
#include <dlfcn.h>

#include <memory>
#include <string_view>
#endif

namespace crossdesk::credential_store {
// A staged Windows password includes one byte identifying it as unconfirmed.
constexpr size_t kMaxEntrySize = 1025;
#ifdef _WIN32
bool Available(Purpose) { return true; }
bool Load(Purpose, const std::string& target, Secret& result, bool* missing) {
  if (missing) *missing = false;
  const std::wstring name(target.begin(), target.end());
  PCREDENTIALW item = nullptr;
  if (!CredReadW(name.c_str(), CRED_TYPE_GENERIC, 0, &item)) {
    const auto error = GetLastError();
    if (missing) *missing = error == ERROR_NOT_FOUND;
    if (error != ERROR_NOT_FOUND) LOG_WARN("CredReadW failed: error={}", error);
    return false;
  }
  const bool valid = item->CredentialBlobSize && item->CredentialBlobSize <= kMaxEntrySize;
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
  if (CredWriteW(&item, 0)) return true;
  const auto error = GetLastError();
  LOG_WARN("CredWriteW failed: error={}", error);
  return false;
}
bool Remove(Purpose, const std::string& target) {
  const std::wstring name(target.begin(), target.end());
  if (CredDeleteW(name.c_str(), CRED_TYPE_GENERIC, 0)) return true;
  const auto error = GetLastError();
  if (error == ERROR_NOT_FOUND) return true;
  LOG_WARN("CredDeleteW failed: error={}", error);
  return false;
}
#elif defined(__linux__) && !defined(__OHOS__)
// Secret Service is optional at runtime. Keep one-time unlock available on minimal desktops.
namespace {
// Older GNOME Keyring text collections write the secret as a raw key-file
// value but read it as an escaped string. Keep new values on one ASCII line,
// including the line breaks in LAN and proxy bindings. The keyring still
// provides the actual protection for these reversible bytes.
constexpr std::string_view kSecretPrefix = "CrossDesk:hex:v1:";
// A legacy unlock password can literally be the prefix followed by hex.
// Pad this schema beyond the old 1025-byte limit to keep it unambiguous.
constexpr size_t kUnlockRecordSize = kSecretPrefix.size() + 2 * kMaxEntrySize;

bool DecodeSecret(Purpose purpose, std::string_view value, Secret& result) {
  if (value.empty()) return false;
  const bool unlock = purpose == Purpose::ScreenUnlock;
  const bool tagged = value.substr(0, kSecretPrefix.size()) == kSecretPrefix;
  if (value.size() <= kMaxEntrySize && (unlock || !tagged)) {
    // Existing items use the same schema and target, with an unencoded value.
    result.text.assign(value);
    return true;
  }
  if (!tagged || (unlock && value.size() != kUnlockRecordSize)) return false;
  if (unlock) value = value.substr(0, value.find_last_not_of('.') + 1);
  value.remove_prefix(kSecretPrefix.size());
  if (value.empty() || value.size() % 2 || value.size() > 2 * kMaxEntrySize) return false;
  Secret decoded;
  decoded.text.resize(value.size() / 2);
  for (size_t i = 0; i < decoded.text.size(); ++i) {
    const int high = OPENSSL_hexchar2int(value[2 * i]);
    const int low = OPENSSL_hexchar2int(value[2 * i + 1]);
    if (high < 0 || low < 0 || (high == 0 && low == 0)) return false;
    decoded.text[i] = static_cast<char>((high << 4) | low);
  }
  result.text.swap(decoded.text);
  return true;
}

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
  using Retrieve = void* (*)(void*, void*, void**);
  Retrieve retrieve = Symbol<Retrieve>("secret_retrievable_retrieve_secret_sync");
  using GetService = void* (*)(int, void*, void**);
  GetService get_service = Symbol<GetService>("secret_service_get_sync");
  using Collection = void* (*)(void*, const char*, int, void*, void**);
  Collection collection_for_alias = Symbol<Collection>("secret_collection_for_alias_sync");
  int (*locked)(void*) = Symbol<int (*)(void*)>("secret_collection_get_locked");
  void* (*nth)(void*, unsigned) = Symbol<void* (*)(void*, unsigned)>("g_list_nth_data");
  const char* (*text)(void*) = Symbol<const char* (*)(void*)>("secret_value_get_text");
  void (*free_value)(void*) = Symbol<void (*)(void*)>("secret_value_unref");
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
  void* portal = search && retrieve && nth && text && free_value && free_list && unref
                     ? MakeSchema("org.crossdesk.WaylandPortal") : nullptr;
  bool PortalKeyringUnlocked() const {
    if (!get_service || !collection_for_alias || !locked || !unref) return false;
    void* service = get_service(0, nullptr, nullptr);
    if (!service) return false;
    void* collection = collection_for_alias(service, "default", 0, nullptr, nullptr);
    unref(service);
    if (!collection) return false;
    const bool unlocked = !locked(collection);
    unref(collection);
    return unlocked;
  }
  void* Schema(Purpose purpose) const {
    if (purpose == Purpose::WaylandPortal) return portal;
    return purpose == Purpose::ScreenUnlock ? unlock : connection;
  }
};
SecretService& Backend() {
  static SecretService service;
  return service;
}
}  // namespace
bool Available(Purpose purpose) { return Backend().Schema(purpose) != nullptr; }
bool Load(Purpose purpose, const std::string& target, Secret& result, bool* missing) {
  if (missing) *missing = false;
  auto& b = Backend();
  if (!b.Schema(purpose)) return false;
  void* error = nullptr;
  if (purpose == Purpose::WaylandPortal) {
    // An incoming connection must not trigger the password lookup helper's
    // unlock prompt. Search without SECRET_SEARCH_UNLOCK, then read the item
    // directly. A missing, locked or ambiguous record means normal consent.
    constexpr int kSearchAll = 1 << 1;
    void* items = b.search(b.portal, kSearchAll, nullptr, &error, "target", target.c_str(), nullptr);
    if (!items) {
      if (missing) *missing = !error;
      if (error) b.free_error(error);
      return false;
    }
    void* value = b.nth(items, 1) ? nullptr : b.retrieve(b.nth(items, 0), nullptr, nullptr);
    b.free_list(items, b.unref);
    if (!value) return false;
    const std::unique_ptr<void, decltype(b.free_value)> guard(value, b.free_value);
    const char* text = b.text(value);
    return text && DecodeSecret(purpose, text, result);
  }
  char* value = b.lookup(b.Schema(purpose), nullptr, &error, "target", target.c_str(), nullptr);
  if (!value) {
    if (missing) *missing = !error;
    if (error) b.free_error(error);
    return false;
  }
  const std::unique_ptr<char, decltype(b.free_password)> password(value, b.free_password);
  return DecodeSecret(purpose, password.get(), result);
}
bool Save(Purpose purpose, const std::string& target, const Secret& value) {
  auto& b = Backend();
  if (!b.Schema(purpose) || value.text.empty() || value.text.size() > kMaxEntrySize ||
      value.text.find('\0') != std::string::npos) return false;
  // An incoming session must not prompt to create or unlock a keyring
  // just because the desktop returned a new restore token.
  if (purpose == Purpose::WaylandPortal && !b.PortalKeyringUnlocked()) return false;
  constexpr char digits[] = "0123456789abcdef";
  Secret encoded;
  const size_t size = purpose == Purpose::ScreenUnlock
                          ? kUnlockRecordSize : kSecretPrefix.size() + 2 * value.text.size();
  encoded.text.reserve(size);
  encoded.text.append(kSecretPrefix);
  for (unsigned char byte : value.text) {
    encoded.text.push_back(digits[byte >> 4]);
    encoded.text.push_back(digits[byte & 15]);
  }
  encoded.text.resize(size, '.');
  const char* label = purpose == Purpose::ScreenUnlock ? "CrossDesk Screen Unlock"
                                                        : "CrossDesk Connection";
  if (purpose == Purpose::WaylandPortal) label = "CrossDesk Wayland";
  return b.store(b.Schema(purpose), "default", label, encoded.text.c_str(),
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
#elif !defined(__APPLE__)
bool Available(Purpose) { return false; }
bool Load(Purpose, const std::string&, Secret&, bool* missing) {
  if (missing) *missing = false;
  return false;
}
bool Save(Purpose, const std::string&, const Secret&) { return false; }
bool Remove(Purpose, const std::string&) { return false; }
#endif
}  // namespace crossdesk::credential_store
