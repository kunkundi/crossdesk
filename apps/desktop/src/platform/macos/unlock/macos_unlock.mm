/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-18
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "macos_unlock.h"

#include <ApplicationServices/ApplicationServices.h>
#include <CoreFoundation/CoreFoundation.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

#include "../../../common/credential_store.h"
#include "../input/mac_injected_event.h"

namespace crossdesk::macos_unlock {
namespace {
using Clock = std::chrono::steady_clock;
constexpr CGKeyCode kReturnKey = 36;
constexpr uid_t kFirstRegularUser = 500;

struct SessionState {
  bool on_console = false;
  bool login_done = false;
  bool locked = false;
  uid_t uid = 0;
  std::string user;
};

bool BooleanValue(CFDictionaryRef session, CFStringRef key) {
  const auto value = CFDictionaryGetValue(session, key);
  return value && CFGetTypeID(value) == CFBooleanGetTypeID() && CFBooleanGetValue(
      static_cast<CFBooleanRef>(value));
}

std::string UTF8String(CFStringRef value) {
  if (!value || CFGetTypeID(value) != CFStringGetTypeID()) return {};
  const auto maximum = CFStringGetMaximumSizeForEncoding(CFStringGetLength(value),
                                                         kCFStringEncodingUTF8);
  if (maximum <= 0 || maximum > 4096) return {};
  std::string result(static_cast<size_t>(maximum) + 1, '\0');
  if (!CFStringGetCString(value, result.data(), result.size(), kCFStringEncodingUTF8)) return {};
  result.resize(std::strlen(result.c_str()));
  return result;
}

bool ReadSession(SessionState& result) {
  const auto session = CGSessionCopyCurrentDictionary();
  if (!session) return false;
  result.on_console = BooleanValue(session, kCGSessionOnConsoleKey);
  result.login_done = BooleanValue(session, kCGSessionLoginDoneKey);
  result.locked = BooleanValue(session, CFSTR("CGSSessionScreenIsLocked"));
  const auto uid = CFDictionaryGetValue(session, kCGSessionUserIDKey);
  if (uid && CFGetTypeID(uid) == CFNumberGetTypeID()) {
    long long value = 0;
    if (CFNumberGetValue(static_cast<CFNumberRef>(uid), kCFNumberLongLongType, &value) &&
        value > 0) {
      result.uid = static_cast<uid_t>(value);
    }
  }
  result.user = UTF8String(static_cast<CFStringRef>(
      CFDictionaryGetValue(session, kCGSessionUserNameKey)));
  CFRelease(session);
  return true;
}

bool SameAccount(const SessionState& session, const LockedConsole& expected) {
  return session.on_console && session.login_done && session.uid == expected.uid &&
         session.user == expected.user;
}

bool PostEvent(CGEventRef event) {
  if (!event) return false;
  CGEventSetIntegerValueField(event, kCGEventSourceUserData, kCrossDeskInjectedEvent);
  CGEventSetFlags(event, 0);
  CGEventPost(kCGHIDEventTap, event);
  CFRelease(event);
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  return true;
}

bool LockedBeforeInput(const LockedConsole& expected,
                       const std::weak_ptr<HostRequest>& request) {
  if (request.expired()) return false;
  const auto current = CurrentLock();
  return current.account == expected.account;
}

bool PostPassword(const LockedConsole& expected, std::string_view password,
                  const std::weak_ptr<HostRequest>& request) {
  const auto utf8 = CFStringCreateWithBytes(nullptr,
      reinterpret_cast<const UInt8*>(password.data()), static_cast<CFIndex>(password.size()),
      kCFStringEncodingUTF8, false);
  if (!utf8) return false;
  const auto length = CFStringGetLength(utf8);
  std::vector<UniChar> characters(static_cast<size_t>(length));
  if (length > 0) CFStringGetCharacters(utf8, CFRangeMake(0, length), characters.data());
  CFRelease(utf8);
  const auto source = CGEventSourceCreate(kCGEventSourceStateHIDSystemState);
  if (!source) return false;

  bool ok = true;
  for (CFIndex index = 0; index < length && ok; ) {
    if (!LockedBeforeInput(expected, request)) {
      ok = false;
      break;
    }
    // Keep a surrogate pair in one event; a lone Utf16 code unit is not a
    // complete text commit.
    const CFIndex count = CFStringIsSurrogateHighCharacter(characters[index]) &&
                                  index + 1 < length ? 2 : 1;
    const auto down = CGEventCreateKeyboardEvent(source, 0, true);
    const auto up = CGEventCreateKeyboardEvent(source, 0, false);
    if (!down || !up) {
      if (down) CFRelease(down);
      if (up) CFRelease(up);
      ok = false;
      break;
    }
    CGEventKeyboardSetUnicodeString(down, static_cast<UniCharCount>(count),
                                    characters.data() + index);
    CGEventKeyboardSetUnicodeString(up, static_cast<UniCharCount>(count),
                                    characters.data() + index);
    ok = PostEvent(down) && PostEvent(up);
    index += count;
  }

  if (ok && LockedBeforeInput(expected, request)) {
    const auto down = CGEventCreateKeyboardEvent(source, kReturnKey, true);
    const auto up = CGEventCreateKeyboardEvent(source, kReturnKey, false);
    if (!down || !up) {
      if (down) CFRelease(down);
      if (up) CFRelease(up);
      ok = false;
    } else {
      ok = PostEvent(down) && PostEvent(up);
    }
  } else {
    ok = false;
  }
  CFRelease(source);
  return ok;
}

Outcome AwaitUnlock(const LockedConsole& expected, const std::weak_ptr<HostRequest>& request) {
  const auto deadline = Clock::now() + std::chrono::seconds(10);
  while (Clock::now() < deadline) {
    if (request.expired()) return Outcome::expired;
    SessionState session;
    if (!ReadSession(session)) return Outcome::expired;
    if (!SameAccount(session, expected)) return Outcome::expired;
    if (!session.locked) return Outcome::accepted;
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  SessionState session;
  return ReadSession(session) && SameAccount(session, expected) && session.locked
             ? Outcome::rejected
             : Outcome::expired;
}
}  // namespace

struct HostRequest {
  std::atomic<Outcome> outcome{Outcome::pending};
};

bool CurrentLockAvailable() { return AXIsProcessTrusted(); }

LockedConsole CurrentLock() {
  if (!CurrentLockAvailable()) return {};
  SessionState session;
  if (!ReadSession(session) || !session.on_console || !session.login_done || !session.locked ||
      session.uid < kFirstRegularUser || session.uid != getuid() || session.user.empty() ||
      std::any_of(session.user.begin(), session.user.end(), [](unsigned char c) {
        return c < 32 || c == 127 || c == ':';
      })) {
    return {};
  }
  LockedConsole console;
  console.uid = session.uid;
  console.user = std::move(session.user);
  console.account = "macos:" + std::to_string(console.uid) + ":" + console.user;
  return console.account.size() <= 184 ? console : LockedConsole{};
}

bool StillLocked(const LockedConsole& expected) {
  return !expected.account.empty() && CurrentLock().account == expected.account;
}

std::shared_ptr<HostRequest> Request(const LockedConsole& expected, std::string_view password) {
  if (expected.account.empty() || password.empty() || password.size() > 1024 ||
      password.find('\0') != std::string_view::npos || !StillLocked(expected)) {
    return {};
  }
  auto secret = std::make_shared<credential_store::Secret>();
  secret->text.assign(password);
  auto request = std::make_shared<HostRequest>();
  std::thread([expected, secret = std::move(secret), weak = std::weak_ptr<HostRequest>(request)] {
    // Only one controller at a time may type into this process's login window.
    static std::mutex conversation;
    std::unique_lock<std::mutex> lock(conversation, std::try_to_lock);
    auto outcome = Outcome::expired;
    if (lock.owns_lock() && StillLocked(expected) &&
        PostPassword(expected, secret->text, weak))
      outcome = AwaitUnlock(expected, weak);
    if (auto active = weak.lock()) active->outcome.store(outcome);
  }).detach();
  return request;
}

Outcome Poll(const std::shared_ptr<HostRequest>& request) {
  return request ? request->outcome.load() : Outcome::expired;
}
}  // namespace crossdesk::macos_unlock
