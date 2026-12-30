// Real D-Bus dictionaries and private profile files. No bus or keyring access.
#include "wayland_portal_consent.h"

#include <dbus/dbus.h>
#include <unistd.h>

#include <cstdlib>
#include <iostream>
#include <map>
#include <memory>
#include <string>

#include "credential_store.h"
#include "private_file.h"
#include "wayland_portal_shared.h"

namespace {
using namespace crossdesk;
namespace fs = std::filesystem;
constexpr auto sharing = PortalScope::Sharing;
constexpr auto keyboard = PortalScope::Keyboard;
constexpr uint32_t keys = 1, pointer = 2, touch = 4;

void Check(bool ok, const char* message) {
  if (!ok) {
    std::cerr << "FAIL: " << message << '\n';
    std::exit(1);
  }
}

bool supported = true, installed = true, locked = false, writable = true;
int user = 0, accesses = 0;
std::map<std::string, std::string> keyrings[2];

struct Dictionary {
  std::unique_ptr<DBusMessage, decltype(&dbus_message_unref)> message{
      dbus_message_new(DBUS_MESSAGE_TYPE_METHOD_RETURN), dbus_message_unref};
  DBusMessageIter root{}, items{};

  Dictionary() {
    dbus_message_iter_init_append(message.get(), &root);
    dbus_message_iter_open_container(&root, DBUS_TYPE_ARRAY, "{sv}", &items);
  }
  void Add(const char* key, int type, const void* value) {
    DBusMessageIter entry, variant;
    dbus_message_iter_open_container(&items, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT,
                                     type == DBUS_TYPE_STRING ? "s" : "u", &variant);
    dbus_message_iter_append_basic(&variant, type, value);
    dbus_message_iter_close_container(&entry, &variant);
    dbus_message_iter_close_container(&items, &entry);
  }
  DBusMessageIter* Read() {
    dbus_message_iter_close_container(&root, &items);
    Check(dbus_message_iter_init(message.get(), &root), "read a{sv}");
    return &root;
  }
};

// nullptr expects ordinary confirmation, "" requests persistence without restoring.
PortalConsent Select(PortalScope scope, uint32_t devices, const char* expected) {
  PortalConsent request(scope);
  Dictionary options;
  request.AppendOptions(nullptr, &options.items, devices);
  DBusMessageIter iter;
  dbus_message_iter_recurse(options.Read(), &iter);
  bool mode = false, token = false;
  while (dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_INVALID) {
    DBusMessageIter entry, value;
    dbus_message_iter_recurse(&iter, &entry);
    const char* name = nullptr;
    dbus_message_iter_get_basic(&entry, &name);
    dbus_message_iter_next(&entry);
    dbus_message_iter_recurse(&entry, &value);
    if (std::string(name) == "persist_mode") {
      Check(!mode && dbus_message_iter_get_arg_type(&value) == DBUS_TYPE_UINT32, "mode type");
      uint32_t n;
      dbus_message_iter_get_basic(&value, &n);
      Check(n == 2, "persist until revoked");
      mode = true;
    } else {
      Check(!token && std::string(name) == "restore_token" &&
            dbus_message_iter_get_arg_type(&value) == DBUS_TYPE_STRING, "token type");
      const char* text = nullptr;
      dbus_message_iter_get_basic(&value, &text);
      Check(expected && *expected && std::string(expected) == text, "only restore expected grant");
      token = true;
    }
    dbus_message_iter_next(&iter);
  }
  Check(mode == (expected != nullptr) && token == (expected && *expected), "SelectDevices options");
  return request;
}

void Grant(PortalConsent request, uint32_t devices, const char* token) {
  Dictionary results;
  results.Add("devices", DBUS_TYPE_UINT32, &devices);
  if (token) results.Add("restore_token", DBUS_TYPE_STRING, &token);
  request.Granted(results.Read(), devices);
}
}  // namespace

namespace crossdesk {
bool SupportsPortalPersistence(DBusConnection*) { return supported; }
namespace credential_store {
bool Available(Purpose purpose) {
  Check(purpose == Purpose::WaylandPortal, "isolated keyring schema");
  return installed;
}
bool Load(Purpose purpose, const std::string& target, Secret& result, bool* missing) {
  ++accesses;
  if (missing) *missing = false;
  if (!Available(purpose) || locked) return false;
  const auto it = keyrings[user].find(target);
  if (it == keyrings[user].end()) {
    if (missing) *missing = true;
    return false;
  }
  result.text = it->second;
  return true;
}
bool Save(Purpose purpose, const std::string& target, const Secret& value) {
  ++accesses;
  if (!Available(purpose) || locked || !writable) return false;
  keyrings[user][target] = value.text;
  return true;
}
bool Remove(Purpose purpose, const std::string& target) {
  ++accesses;
  if (!Available(purpose) || locked) return false;
  keyrings[user].erase(target);
  return true;
}
}  // namespace credential_store
}  // namespace crossdesk

int main() {
  std::string temp = (fs::temp_directory_path() / "crossdesk-consent-XXXXXX").string();
  Check(mkdtemp(temp.data()) != nullptr, "create private profile");
  const auto profile = fs::path(temp) / "host";
  InitializePortalConsent(profile);
  Check(!RememberPortalPermission(sharing) && !RememberPortalPermission(keyboard), "default off");
  Grant(Select(sharing, pointer, nullptr), pointer, "unsolicited");
  Select(keyboard, keys, nullptr);
  Check(accesses == 0, "default never touches credentials");

  Check(SetRememberPortalPermission(sharing, true), "opt into sharing");
  Grant(Select(sharing, pointer, ""), pointer, "first-share");
  Select(keyboard, keys, nullptr);
  Check(SetRememberPortalPermission(keyboard, true), "opt into keyboard");
  Select(sharing, keys, nullptr);
  Select(keyboard, keys | pointer, nullptr);
  Grant(Select(keyboard, keys, ""), keys, "first-keys");
  for (const auto& file : fs::directory_iterator(profile))
    Check(private_file::Read(file.path()).find("first-") == std::string::npos, "no plaintext grants");
  user = 1;
  InitializePortalConsent(profile);  // Even a copied preference has no grant.
  Select(sharing, pointer, nullptr);
  Select(keyboard, keys, nullptr);
  user = 0;
  InitializePortalConsent(profile);
  Grant(Select(sharing, pointer, "first-share"), pointer, "rotated");
  Grant(Select(keyboard, keys, "first-keys"), keys, "next-keys");
  Select(sharing, pointer, "rotated");  // Denied: no Granted callback.
  InitializePortalConsent(profile);
  Grant(Select(sharing, pointer, ""), pointer, "one-shot");
  Grant(Select(sharing, pointer, "one-shot"), pointer, nullptr);
  Dictionary malformed;
  malformed.Add("restore_token", DBUS_TYPE_UINT32, &pointer);
  Select(sharing, pointer, "").Granted(malformed.Read(), pointer);
  Grant(Select(sharing, pointer, ""), pointer | keys, "extra-device");
  Grant(Select(sharing, pointer | touch, ""), touch, "missing-pointer");
  Select(sharing, pointer | touch, "");
  auto forgotten = Select(sharing, pointer, "");
  keyrings[user].erase("sharing");
  Grant(forgotten, pointer, "removed-in-keyring");
  Select(sharing, pointer, nullptr);
  Check(SetRememberPortalPermission(sharing, false) &&
        SetRememberPortalPermission(sharing, true), "re-enable after deletion");
  Grant(Select(sharing, pointer, ""), pointer, "old-mask");
  Select(sharing, pointer | touch, "");  // Device set changed.

  auto older = Select(sharing, pointer, "");
  Grant(Select(sharing, pointer, ""), pointer, "newest");
  Grant(older, pointer, "obsolete");
  auto stale = Select(sharing, pointer, "newest");
  Check(SetRememberPortalPermission(sharing, false), "forget sharing only");
  Select(sharing, pointer, nullptr);
  Check(SetRememberPortalPermission(sharing, true), "fresh opt-in");
  Grant(stale, pointer, "late");
  Grant(Select(sharing, pointer, ""), pointer, "current");
  Grant(Select(keyboard, keys, "next-keys"), keys, "fresh-keys");

  supported = false;
  Check(!PortalRememberSupported(), "downgraded portal");
  Select(sharing, pointer, nullptr);
  Check(SetRememberPortalPermission(keyboard, false), "forget after downgrade");
  Check(!SetRememberPortalPermission(keyboard, true), "unsupported opt-in");
  supported = true;
  installed = false;
  Check(!SetRememberPortalPermission(keyboard, true), "missing secret service");
  Select(sharing, pointer, nullptr);
  installed = true;
  writable = false;
  Select(sharing, pointer, nullptr);  // Cannot retire a single-use token.
  writable = true;
  locked = true;
  Check(!SetRememberPortalPermission(sharing, false), "report failed deletion");
  locked = false;
  InitializePortalConsent(profile);
  Select(sharing, pointer, nullptr);
  Check(SetRememberPortalPermission(sharing, true), "reset orphaned grant");
  Grant(Select(sharing, pointer, ""), pointer, "last-share");
  Check(SetRememberPortalPermission(keyboard, true), "restore keyboard preference");
  Grant(Select(keyboard, keys, ""), keys, "last-keys");
  Check(ForgetAllPortalPermissions() && keyrings[user].empty(), "forget both");
  InitializePortalConsent(profile);
  Select(sharing, pointer, nullptr);
  Select(keyboard, keys, nullptr);
  fs::remove_all(temp);
}
