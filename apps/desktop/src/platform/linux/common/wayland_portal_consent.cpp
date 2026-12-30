#include "wayland_portal_consent.h"

#include <atomic>
#include <cstring>
#include <mutex>

#include "credential_store.h"
#include "private_file.h"
#include "wayland_portal_shared.h"

#if defined(CROSSDESK_HAS_WAYLAND_CAPTURER) && CROSSDESK_HAS_WAYLAND_CAPTURER
#include <dbus/dbus.h>
#endif

namespace crossdesk {
namespace {

using credential_store::Secret;
constexpr auto kPurpose = credential_store::Purpose::WaylandPortal;
constexpr char kPending[] = "pending";
constexpr uint32_t kKeyboard = 1u, kPointer = 2u, kTouch = 4u;

struct Preference {
  explicit Preference(const char* key) : name(key) {}
  const char* name;
  std::filesystem::path path;
  std::mutex mutex;
  std::atomic<bool> enabled{false};
  uint64_t generation = 0;
};

Preference& Get(PortalScope scope) {
  static Preference sharing{"sharing"}, keyboard{"keyboard"};
  return scope == PortalScope::Sharing ? sharing : keyboard;
}

// Only a non-secret on/off switch goes into the profile. In particular a
// locked keyring must not prevent disabling future attempts across restarts.
bool WriteSwitch(Preference& pref, bool enabled) {
  try {
    private_file::EnsureDirectory(pref.path.parent_path());
    private_file::Write(pref.path, enabled ? "on" : "off");
    return true;
  } catch (const std::exception&) {
    return false;
  }
}

bool ResetGrant(const Preference& pref) {
  Secret pending;
  pending.text = kPending;
  return credential_store::Save(kPurpose, pref.name, pending);
}

}  // namespace

void InitializePortalConsent(const std::filesystem::path& directory) {
  for (auto scope : {PortalScope::Sharing, PortalScope::Keyboard}) {
    auto& pref = Get(scope);
    std::lock_guard lock(pref.mutex);
    ++pref.generation;
    pref.enabled = false;
    pref.path.clear();
    if (!directory.is_absolute()) continue;
    pref.path = directory / pref.name;
    try {
      pref.enabled = private_file::Read(pref.path) == "on";
    } catch (const std::exception&) {
      // New, missing or unsafe profile. No keyring access on the default path.
    }
  }
}

bool PortalRememberSupported() {
#if defined(CROSSDESK_HAS_WAYLAND_CAPTURER) && CROSSDESK_HAS_WAYLAND_CAPTURER
  return credential_store::Available(kPurpose) && SupportsPortalPersistence(nullptr);
#else
  return false;
#endif
}

bool RememberPortalPermission(PortalScope scope) {
  return Get(scope).enabled;
}

bool SetRememberPortalPermission(PortalScope scope, bool enabled) {
  auto& pref = Get(scope);
  std::lock_guard lock(pref.mutex);
  if (pref.path.empty()) return false;
  if (enabled && pref.enabled) return true;
  ++pref.generation;
  if (!enabled) {
    pref.enabled = false;
    const bool saved = WriteSwitch(pref, false);
    const bool removed = credential_store::Remove(kPurpose, pref.name);
    return saved && removed;
  }
  // An explicit new opt-in always starts without an old grant, even after
  // a partial deletion. Refuse opt-in if the user keyring cannot be used.
  if (!PortalRememberSupported() || !ResetGrant(pref) || !WriteSwitch(pref, true))
    return false;
  pref.enabled = true;
  return true;
}

bool ForgetAllPortalPermissions() {
  const bool sharing = SetRememberPortalPermission(PortalScope::Sharing, false);
  const bool keyboard = SetRememberPortalPermission(PortalScope::Keyboard, false);
  return sharing && keyboard;
}

#if defined(CROSSDESK_HAS_WAYLAND_CAPTURER) && CROSSDESK_HAS_WAYLAND_CAPTURER
namespace {
void AddOption(DBusMessageIter* options, const char* name, int type,
               const char* signature, const void* value) {
  DBusMessageIter entry, variant;
  dbus_message_iter_open_container(options, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
  dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &name);
  dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, signature, &variant);
  dbus_message_iter_append_basic(&variant, type, value);
  dbus_message_iter_close_container(&entry, &variant);
  dbus_message_iter_close_container(options, &entry);
}
}  // namespace

void PortalConsent::AppendOptions(DBusConnection* connection,
                                  DBusMessageIter* options, uint32_t devices) {
  auto& pref = Get(scope_);
  const bool valid = scope_ == PortalScope::Keyboard
                         ? devices == kKeyboard
                         : devices == kPointer || devices == (kPointer | kTouch);
  if (!valid || !pref.enabled || !SupportsPortalPersistence(connection)) return;
  std::lock_guard lock(pref.mutex);
  if (!pref.enabled) return;
  Secret saved;
  if (!credential_store::Load(kPurpose, pref.name, saved)) return;

  // A restore token is single-use. Retire it before handing it to the portal,
  // including on cancellation, a missing replacement or a failed Start.
  if (saved.text != kPending && !ResetGrant(pref)) return;
  requested_ = devices;
  generation_ = ++pref.generation;
  const uint32_t persist = 2;
  AddOption(options, "persist_mode", DBUS_TYPE_UINT32, "u", &persist);
  const auto prefix = std::to_string(devices) + ":";
  if (saved.text.compare(0, prefix.size(), prefix) != 0) return;
  const char* token = saved.text.c_str() + prefix.size();
  if (*token && dbus_validate_utf8(token, nullptr))
    AddOption(options, "restore_token", DBUS_TYPE_STRING, "s", &token);
}

void PortalConsent::Granted(DBusMessageIter* results, uint32_t devices) {
  const uint32_t required = scope_ == PortalScope::Keyboard ? kKeyboard : kPointer;
  if (!generation_ || !(devices & required) || (devices & ~requested_)) return;
  DBusMessageIter items;
  dbus_message_iter_recurse(results, &items);
  while (dbus_message_iter_get_arg_type(&items) == DBUS_TYPE_DICT_ENTRY) {
    DBusMessageIter entry;
    dbus_message_iter_recurse(&items, &entry);
    const char* name = nullptr;
    if (dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_STRING) return;
    dbus_message_iter_get_basic(&entry, &name);
    if (std::strcmp(name, "restore_token") == 0) {
      if (!dbus_message_iter_next(&entry) ||
          dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_VARIANT) return;
      DBusMessageIter value;
      dbus_message_iter_recurse(&entry, &value);
      if (dbus_message_iter_get_arg_type(&value) != DBUS_TYPE_STRING) return;
      const char* token = nullptr;
      dbus_message_iter_get_basic(&value, &token);
      if (!token || !*token) return;
      auto& pref = Get(scope_);
      std::lock_guard lock(pref.mutex);
      if (!pref.enabled || pref.generation != generation_) return;
      // Do not recreate a keyring record the user removed during the prompt.
      Secret current;
      if (!credential_store::Load(kPurpose, pref.name, current) || current.text != kPending)
        return;
      Secret next;
      next.text = std::to_string(requested_) + ":";
      next.text.append(token);
      credential_store::Save(kPurpose, pref.name, next);
      return;
    }
    dbus_message_iter_next(&items);
  }
}
#endif

}  // namespace crossdesk
