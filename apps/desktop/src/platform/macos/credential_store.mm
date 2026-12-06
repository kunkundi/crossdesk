#include "credential_store.h"

#import <Foundation/Foundation.h>
#import <Security/Security.h>

#include <mutex>

namespace crossdesk::credential_store {
namespace {
// The desktop client holds its per-user single-instance lease. Serialize its
// UI and worker threads across each read/modify/write of the shared item.
std::mutex vault_mutex;
constexpr size_t kMaxEntrySize = 1025;

NSDictionary* Query(NSString* service, NSString* account) {
  return @{(__bridge id)kSecClass: (__bridge id)kSecClassGenericPassword,
           (__bridge id)kSecAttrService: service, (__bridge id)kSecAttrAccount: account};
}

NSDictionary* VaultQuery() {
  return Query(@"CrossDesk Saved Passwords", @"CrossDesk/v1");
}

NSDictionary* LegacyQuery(Purpose purpose, NSString* target) {
  return Query(purpose == Purpose::Connection ? @"CrossDesk Connection" : @"CrossDesk Windows Unlock",
               target);
}

NSString* EntryKey(Purpose purpose, NSString* target) {
  return [(purpose == Purpose::Connection ? @"connection/" : @"unlock/") stringByAppendingString:target];
}

// The file-based login keychain uses a process-wide UI setting. Hold the vault
// mutex throughout the scope and restore the caller's setting on every exit.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
class Interaction {
 public:
  explicit Interaction(bool silent) {
    if (silent) {
      allowed_ = SecKeychainGetUserInteractionAllowed(&previous_) == errSecSuccess &&
                 (!previous_ || SecKeychainSetUserInteractionAllowed(false) == errSecSuccess);
      restore_ = allowed_ && previous_;
    }
  }
  ~Interaction() { if (restore_) SecKeychainSetUserInteractionAllowed(previous_); }
  bool allowed() const { return allowed_; }

 private:
  Boolean previous_ = false;
  bool allowed_ = true;
  bool restore_ = false;
};
#pragma clang diagnostic pop

OSStatus Read(NSDictionary* query, NSData** data) {
  NSMutableDictionary* search = [query mutableCopy];
  search[(__bridge id)kSecReturnData] = @YES;
  CFTypeRef result = nullptr;
  const OSStatus status = SecItemCopyMatching((__bridge CFDictionaryRef)search, &result);
  *data = CFBridgingRelease(result);
  return status;
}

OSStatus Delete(NSDictionary* query) {
  return SecItemDelete((__bridge CFDictionaryRef)query);
}

bool AbsentOrDeleted(OSStatus status) {
  return status == errSecSuccess || status == errSecItemNotFound;
}

struct Vault {
  NSMutableDictionary<NSString*, NSData*>* entries;
  bool exists;
  OSStatus status = errSecSuccess;

  bool Open() {
    NSData* data = nil;
    status = Read(VaultQuery(), &data);
    exists = status == errSecSuccess;
    if (status == errSecItemNotFound) {
      entries = [NSMutableDictionary dictionary];
      return true;
    }
    if (!exists) return false;
    id decoded = [NSPropertyListSerialization propertyListWithData:data
        options:NSPropertyListMutableContainers format:nil error:nil];
    if (![decoded isKindOfClass:[NSMutableDictionary class]]) return false;
    entries = decoded;
    return true;
  }

  bool Write() {
    NSData* data = [NSPropertyListSerialization dataWithPropertyList:entries
        format:NSPropertyListBinaryFormat_v1_0 options:0 error:nil];
    if (!data) return false;
    NSDictionary* query = VaultQuery();
    NSDictionary* changes = @{(__bridge id)kSecValueData: data};
    if (exists) {
      status = SecItemUpdate((__bridge CFDictionaryRef)query, (__bridge CFDictionaryRef)changes);
    } else {
      NSMutableDictionary* item = [query mutableCopy];
      [item addEntriesFromDictionary:changes];
      item[(__bridge id)kSecAttrAccessible] = (__bridge id)kSecAttrAccessibleWhenUnlockedThisDeviceOnly;
      status = SecItemAdd((__bridge CFDictionaryRef)item, nullptr);
      exists = status == errSecSuccess;
    }
    return status == errSecSuccess;
  }

  bool StoreVerified(NSString* key, NSData* data) {
    if ([entries[key] isEqual:data]) return true;
    entries[key] = data;
    Vault verified{};
    return Write() && verified.Open() && [verified.entries[key] isEqual:data];
  }
};

bool Valid(id data) {
  return [data isKindOfClass:[NSData class]] && [data length] > 0 && [data length] <= kMaxEntrySize;
}

bool RemoveLegacy(NSDictionary* query) {
  Interaction silent(true);
  return silent.allowed() && AbsentOrDeleted(Delete(query));
}

NSData* SigningRequirement() {
  SecCodeRef code = nullptr;
  SecRequirementRef requirement = nullptr;
  CFDataRef bytes = nullptr;
  if (SecCodeCopySelf(kSecCSDefaultFlags, &code) == errSecSuccess &&
      SecCodeCopyDesignatedRequirement(code, kSecCSDefaultFlags, &requirement) == errSecSuccess)
    SecRequirementCopyData(requirement, kSecCSDefaultFlags, &bytes);
  if (requirement) CFRelease(requirement);
  if (code) CFRelease(code);
  return CFBridgingRelease(bytes);
}

// Only touch old items referenced by remembered devices. An old item's own
// access policy can prevent migration until that device is manually selected.
void MigrateAccessibleConnections(Vault& vault, const std::vector<std::string>& targets) {
  Interaction silent(true);
  if (!silent.allowed()) return;
  NSMutableDictionary<NSString*, NSData*>* imported = [NSMutableDictionary dictionary];
  for (const auto& target : targets) {
    NSString* account = @(target.c_str());
    NSString* key = EntryKey(Purpose::Connection, account);
    if (vault.entries[key]) continue;
    NSData* data = nil;
    if (Read(LegacyQuery(Purpose::Connection, account), &data) == errSecSuccess && Valid(data)) {
      vault.entries[key] = data;
      imported[account] = data;
    }
  }
  if (!imported.count || !vault.Write()) return;
  Vault verified{};
  if (!verified.Open()) return;
  for (NSString* account in imported) {
    if ([verified.entries[EntryKey(Purpose::Connection, account)] isEqual:imported[account]])
      Delete(LegacyQuery(Purpose::Connection, account));
  }
}
}  // namespace

bool PrepareMacKeychain(const std::string& cache_directory,
                        const std::vector<std::string>& remembered_targets) {
  @autoreleasepool {
    std::lock_guard lock(vault_mutex);
    NSString* marker = [@(cache_directory.c_str()) stringByAppendingPathComponent:@"macos-keychain-access-v1"];
    NSData* identity = SigningRequirement();
    if (identity && [identity isEqual:[NSData dataWithContentsOfFile:marker]]) return false;

    Vault vault{};
    const bool ready = vault.Open() && (vault.exists || vault.Write());
    if (ready) MigrateAccessibleConnections(vault, remembered_targets);
    // Remember a completed attempt or an explicit refusal. A temporary vault
    // failure can retry next launch. This marker grants no Keychain access.
    if (identity && (ready || vault.status == errSecUserCanceled || vault.status == errSecAuthFailed))
      [identity writeToFile:marker atomically:YES];
    return ready;
  }
}

bool Available(Purpose) { return true; }

bool Load(Purpose purpose, const std::string& target, Secret& result, bool* missing) {
  if (missing) *missing = false;
  @autoreleasepool {
    std::lock_guard lock(vault_mutex);
    Interaction interaction(ScopedAccess::Current() == ScopedAccess::Mode::Background);
    Vault vault{};
    if (!interaction.allowed() || !vault.Open()) return false;
    NSString* account = [NSString stringWithUTF8String:target.c_str()];
    NSString* key = EntryKey(purpose, account);
    NSData* data = vault.entries[key];
    if (!data) {
      // The old item's ACL still applies. Keep it if migration cannot finish.
      NSDictionary* legacy = LegacyQuery(purpose, account);
      OSStatus status;
      {
        const bool selected = purpose == Purpose::Connection &&
                              ScopedAccess::Current() == ScopedAccess::Mode::SelectedConnection;
        Interaction legacy_access(!selected);
        if (!legacy_access.allowed()) return false;
        status = Read(legacy, &data);
      }
      if (missing) *missing = status == errSecItemNotFound;
      if (status != errSecSuccess || !Valid(data)) return false;
      // A failed migration must not discard a password the user just authorized.
      Interaction silent(true);
      if (silent.allowed() && vault.StoreVerified(key, data))
        Delete(legacy);
    }
    if (!Valid(data)) return false;
    result.text.assign(static_cast<const char*>(data.bytes), data.length);
    return true;
  }
}

bool Save(Purpose purpose, const std::string& target, const Secret& value) {
  if (value.text.empty() || value.text.size() > kMaxEntrySize) return false;
  @autoreleasepool {
    std::lock_guard lock(vault_mutex);
    Interaction interaction(ScopedAccess::Current() == ScopedAccess::Mode::Background);
    Vault vault{};
    if (!interaction.allowed() || !vault.Open()) return false;
    NSString* account = [NSString stringWithUTF8String:target.c_str()];
    NSString* key = EntryKey(purpose, account);
    NSData* data = [NSData dataWithBytes:value.text.data() length:value.text.size()];
    if (!vault.StoreVerified(key, data)) return false;
    RemoveLegacy(LegacyQuery(purpose, account));
    return true;
  }
}

bool Remove(Purpose purpose, const std::string& target) {
  @autoreleasepool {
    std::lock_guard lock(vault_mutex);
    Interaction interaction(ScopedAccess::Current() == ScopedAccess::Mode::Background);
    if (!interaction.allowed()) return false;
    NSString* account = [NSString stringWithUTF8String:target.c_str()];
    Vault vault{};
    if (!vault.Open()) return false;
    // Delete the fallback first, so it cannot reappear after a partial failure.
    if (!RemoveLegacy(LegacyQuery(purpose, account))) return false;
    NSString* key = EntryKey(purpose, account);
    if (!vault.entries[key]) return true;
    [vault.entries removeObjectForKey:key];
    return vault.Write();
  }
}
}  // namespace crossdesk::credential_store
