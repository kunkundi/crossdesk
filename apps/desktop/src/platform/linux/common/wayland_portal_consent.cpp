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

// Automatic requests a new grant without looking up a token from an old
// profile. Only a profile with an "on" record may restore an existing grant.
enum class Choice { Disabled, Automatic, Enabled };

struct Preference {
  explicit Preference(const char* key) : name(key) {}
  const char* name;
  std::filesystem::path path;
  std::mutex mutex;
  std::atomic<Choice> choice{Choice::Disabled};
  std::atomic<bool> storage_failed{false};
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

#if defined(CROSSDESK_HAS_WAYLAND_CAPTURER) && CROSSDESK_HAS_WAYLAND_CAPTURER
bool LoadGrant(Preference& pref, Secret& grant) {
  bool missing = false;
  if (credential_store::Load(kPurpose, pref.name, grant, &missing)) return true;
  // A deleted entry or a copied profile needs a new local opt-in. A locked
  // keyring can recover, so keep the preference on transient failures.
  if (missing) {
    ++pref.generation;
    pref.choice = Choice::Disabled;
    WriteSwitch(pref, false);
  }
  pref.storage_failed = true;
  return false;
}
#endif

}  // namespace

void InitializePortalConsent(const std::filesystem::path& directory) {
  for (auto scope : {PortalScope::Sharing, PortalScope::Keyboard}) {
    auto& pref = Get(scope);
    std::lock_guard lock(pref.mutex);
    ++pref.generation;
    pref.choice = Choice::Disabled;
    pref.storage_failed = false;
    pref.path.clear();
    if (!directory.is_absolute()) continue;
    pref.path = directory / pref.name;
    try {
      if (std::filesystem::symlink_status(pref.path).type() == std::filesystem::file_type::not_found)
        pref.choice = Choice::Automatic;
      else if (private_file::Read(pref.path) == "on")
        pref.choice = Choice::Enabled;
    } catch (const std::exception&) {
      // An unreadable or unsafe file is not a new preference.
    }
  }
}

PortalRememberSupport QueryPortalRememberSupport() {
  if (!credential_store::Available(kPurpose)) return {};
  const auto portals = QueryWaylandPortals(nullptr);
  return {portals.CanRememberScreen(), portals.CanRememberKeyboard(), portals.ScreenOnly()};
}

bool PortalStorageFailed() {
  return Get(PortalScope::Sharing).storage_failed || Get(PortalScope::Keyboard).storage_failed;
}

bool RememberPortalPermission(PortalScope scope, bool supported) {
  const auto choice = Get(scope).choice.load();
  // A previously saved permission can still be forgotten after a downgrade.
  return choice == Choice::Enabled || (supported && choice == Choice::Automatic);
}

bool SetRememberPortalPermission(PortalScope scope, bool enabled) {
  auto& pref = Get(scope);
  std::lock_guard lock(pref.mutex);
  if (pref.path.empty()) return false;
  if (enabled && pref.choice == Choice::Enabled) return true;
  ++pref.generation;
  pref.storage_failed = false;
  if (!enabled) {
    pref.choice = Choice::Disabled;
    const bool saved = WriteSwitch(pref, false);
    const bool removed = credential_store::Remove(kPurpose, pref.name);
    pref.storage_failed = !saved || !removed;
    return saved && removed;
  }
  // An explicit new opt-in always starts without an old grant, even after
  // a partial deletion. Refuse opt-in if the user keyring cannot be used.
  const auto support = QueryPortalRememberSupport();
  if (!(scope == PortalScope::Sharing ? support.sharing : support.keyboard)) return false;
  if (!ResetGrant(pref) || !WriteSwitch(pref, true)) return false;
  pref.choice = Choice::Enabled;
  return true;
}

bool ForgetAllPortalPermissions() {
  const bool sharing = SetRememberPortalPermission(PortalScope::Sharing, false);
  const bool keyboard = SetRememberPortalPermission(PortalScope::Keyboard, false);
  return sharing && keyboard;
}

#if defined(CROSSDESK_HAS_WAYLAND_CAPTURER) && CROSSDESK_HAS_WAYLAND_CAPTURER
namespace {
void AddOption(DBusMessageIter* options, const char* name, int type, const char* signature,
               const void* value) {
  DBusMessageIter entry, variant;
  dbus_message_iter_open_container(options, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
  dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &name);
  dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, signature, &variant);
  dbus_message_iter_append_basic(&variant, type, value);
  dbus_message_iter_close_container(&entry, &variant);
  dbus_message_iter_close_container(options, &entry);
}
}  // namespace

void PortalConsent::AppendOptions(const WaylandPortalCapabilities& portals,
                                  DBusMessageIter* options, uint32_t devices) {
  auto& pref = Get(scope_);
  if (pref.choice == Choice::Disabled) return;
  if (scope_ == PortalScope::Keyboard) {
    if (devices != kKeyboard || !portals.CanRememberKeyboard()) return;
  } else {
    if (!portals.CanRememberScreen()) return;
    const bool sharing_devices = devices == kPointer || devices == (kPointer | kTouch);
    if (portals.ScreenOnly() ? devices != 0 : !sharing_devices) return;
  }
  std::lock_guard lock(pref.mutex);
  if (pref.choice == Choice::Disabled) return;
  if (pref.choice == Choice::Automatic && !credential_store::Available(kPurpose)) return;
  Secret saved;
  if (pref.choice == Choice::Enabled) {
    if (!LoadGrant(pref, saved)) return;
    // Restore tokens are single-use, even on cancellation or a failed Start.
    if (saved.text != kPending && !ResetGrant(pref)) {
      pref.storage_failed = true;
      return;
    }
  }
  pref.storage_failed = false;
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
  if (!generation_ || (devices & ~requested_)) return;
  if (scope_ == PortalScope::Keyboard && devices != kKeyboard) return;
  if (scope_ == PortalScope::Sharing && devices && !(devices & kPointer)) return;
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
          dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_VARIANT)
        return;
      DBusMessageIter value;
      dbus_message_iter_recurse(&entry, &value);
      if (dbus_message_iter_get_arg_type(&value) != DBUS_TYPE_STRING) return;
      const char* token = nullptr;
      dbus_message_iter_get_basic(&value, &token);
      if (!token || !*token) return;
      auto& pref = Get(scope_);
      std::lock_guard lock(pref.mutex);
      if (pref.choice == Choice::Disabled || pref.generation != generation_) return;
      if (pref.choice == Choice::Enabled) {
        // Do not recreate a keyring record the user removed during the prompt.
        Secret current;
        if (!LoadGrant(pref, current)) return;
        if (current.text != kPending) {
          pref.storage_failed = true;
          return;
        }
      }
      Secret next;
      next.text = std::to_string(requested_) + ":";
      next.text.append(token);
      pref.storage_failed = !credential_store::Save(kPurpose, pref.name, next);
      if (!pref.storage_failed && pref.choice == Choice::Automatic) {
        // A cancelled first request or an absent token leaves no local state.
        if (WriteSwitch(pref, true)) {
          pref.choice = Choice::Enabled;
        } else {
          credential_store::Remove(kPurpose, pref.name);
          pref.storage_failed = true;
        }
      }
      return;
    }
    dbus_message_iter_next(&items);
  }
}
#endif

}  // namespace crossdesk
