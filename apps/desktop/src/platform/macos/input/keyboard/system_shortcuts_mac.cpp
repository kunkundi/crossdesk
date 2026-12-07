#include "system_shortcuts_mac.h"

#include <ApplicationServices/ApplicationServices.h>
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>

#include "rd_log.h"

namespace crossdesk {

namespace {

// SkyLight's private interface, looked up at run time. UTM, VirtualBox, SDL
// and Moonlight use the hot key mode for their keyboard capture; AltTab turns
// off the app switcher's symbolic hot keys to take Command-Tab.
using CGSConnectionID = int;
constexpr int kHotKeyModeMask = 3;
constexpr int kHotKeysOffButUniversalAccess = 2;
// The app switcher is the Dock's and ignores the hot key mode.
constexpr int kSwitcherKeys[] = {1 /* Command-Tab */, 2 /* Command-Shift-Tab */};

const CFStringRef kDisabledSwitcherKeysPref =
    CFSTR("DisabledSystemShortcuts");

struct Api {
  CGSConnectionID (*connection)();
  CGError (*get_mode)(CGSConnectionID, int*);
  CGError (*set_mode)(CGSConnectionID, int);
  bool (*is_enabled)(int);
  CGError (*set_enabled)(int, bool);
};

const Api& GetApi() {
  static const Api api{
      reinterpret_cast<CGSConnectionID (*)()>(
          dlsym(RTLD_DEFAULT, "CGSMainConnectionID")),
      reinterpret_cast<CGError (*)(CGSConnectionID, int*)>(
          dlsym(RTLD_DEFAULT, "CGSGetGlobalHotKeyOperatingMode")),
      reinterpret_cast<CGError (*)(CGSConnectionID, int)>(
          dlsym(RTLD_DEFAULT, "CGSSetGlobalHotKeyOperatingMode")),
      reinterpret_cast<bool (*)(int)>(
          dlsym(RTLD_DEFAULT, "CGSIsSymbolicHotKeyEnabled")),
      reinterpret_cast<CGError (*)(int, bool)>(
          dlsym(RTLD_DEFAULT, "CGSSetSymbolicHotKeyEnabled")),
  };
  return api;
}

// Records the switcher keys to turn back on, before they are turned off, so
// the next launch can restore them after a crash.
void StoreDisabledSwitcherKeys(const std::vector<int>& keys) {
  CFArrayRef value = nullptr;
  if (!keys.empty()) {
    CFMutableArrayRef array =
        CFArrayCreateMutable(nullptr, 0, &kCFTypeArrayCallBacks);
    for (int key : keys) {
      CFNumberRef number = CFNumberCreate(nullptr, kCFNumberIntType, &key);
      CFArrayAppendValue(array, number);
      CFRelease(number);
    }
    value = array;
  }
  CFPreferencesSetAppValue(kDisabledSwitcherKeysPref, value,
                           kCFPreferencesCurrentApplication);
  CFPreferencesAppSynchronize(kCFPreferencesCurrentApplication);
  if (value) CFRelease(value);
}

void EnableSwitcherKeys(const std::vector<int>& keys) {
  const auto& api = GetApi();
  if (!api.set_enabled) return;
  for (int key : keys) {
    if (api.set_enabled(key, true) != kCGErrorSuccess)
      LOG_ERROR("Failed to turn the system shortcut {} back on", key);
  }
}

}  // namespace

void MacSystemShortcuts::SetPassedThrough(bool passed_through) {
  if (passed_through == passed_through_) return;
  passed_through_ = passed_through;
  const auto& api = GetApi();

  if (!passed_through) {
    if (saved_hot_key_mode_ >= 0 && api.connection && api.set_mode)
      api.set_mode(api.connection(), saved_hot_key_mode_);
    saved_hot_key_mode_ = -1;
    if (!disabled_switcher_keys_.empty()) {
      EnableSwitcherKeys(disabled_switcher_keys_);
      disabled_switcher_keys_.clear();
      StoreDisabledSwitcherKeys({});
    }
    return;
  }

  if (api.connection && api.get_mode && api.set_mode) {
    const auto connection = api.connection();
    int mode = 0;
    // The low bits hold the mode; leave shortcuts already off alone.
    if (api.get_mode(connection, &mode) == kCGErrorSuccess &&
        (mode & kHotKeyModeMask) == 0) {
      if (api.set_mode(connection, kHotKeysOffButUniversalAccess) ==
          kCGErrorSuccess) {
        saved_hot_key_mode_ = mode;
      } else {
        LOG_ERROR("Failed to pass system shortcuts through");
      }
    }
  }

  if (api.is_enabled && api.set_enabled) {
    std::vector<int> keys;
    for (int key : kSwitcherKeys)
      if (api.is_enabled(key)) keys.push_back(key);
    if (!keys.empty()) {
      StoreDisabledSwitcherKeys(keys);
      for (int key : keys) {
        if (api.set_enabled(key, false) == kCGErrorSuccess)
          disabled_switcher_keys_.push_back(key);
      }
      if (disabled_switcher_keys_.size() != keys.size()) {
        LOG_ERROR("Failed to pass the app switcher shortcuts through");
        StoreDisabledSwitcherKeys(disabled_switcher_keys_);
      }
    }
  }
}

void MacSystemShortcuts::RestoreAfterExit() {
  CFPropertyListRef value = CFPreferencesCopyAppValue(
      kDisabledSwitcherKeysPref, kCFPreferencesCurrentApplication);
  if (!value) return;
  std::vector<int> keys;
  if (CFGetTypeID(value) == CFArrayGetTypeID()) {
    const auto array = static_cast<CFArrayRef>(value);
    for (CFIndex i = 0; i < CFArrayGetCount(array); ++i) {
      const auto item = CFArrayGetValueAtIndex(array, i);
      int key = 0;
      if (CFGetTypeID(item) == CFNumberGetTypeID() &&
          CFNumberGetValue(static_cast<CFNumberRef>(item), kCFNumberIntType,
                           &key)) {
        for (int switcher_key : kSwitcherKeys)
          if (key == switcher_key) keys.push_back(key);
      }
    }
  }
  CFRelease(value);
  LOG_INFO("Turning back on system shortcuts left off by the last run");
  EnableSwitcherKeys(keys);
  StoreDisabledSwitcherKeys({});
}

}  // namespace crossdesk
