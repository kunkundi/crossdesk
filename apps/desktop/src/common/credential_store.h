/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-06
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CREDENTIAL_STORE_H_
#define _CREDENTIAL_STORE_H_

#include <openssl/crypto.h>

#include <string>
#ifdef __APPLE__
#include <vector>
#endif

namespace crossdesk::credential_store {
enum class Purpose { Connection, ScreenUnlock, WaylandPortal };

struct Secret {
  std::string text;
  Secret() = default;
  Secret(const Secret&) = delete;
  Secret& operator=(const Secret&) = delete;
  ~Secret() { OPENSSL_cleanse(text.data(), text.size()); }
};

// A manual reconnect can request access to its old Keychain item. Nested
// work in a background migration must stay noninteractive.
class ScopedAccess {
 public:
  enum class Mode { Normal, Background, SelectedConnection };
#ifdef __APPLE__
  explicit ScopedAccess(Mode mode) : previous_(current_) {
    if (current_ != Mode::Background) current_ = mode;
  }
  ~ScopedAccess() { current_ = previous_; }
  static Mode Current() { return current_; }
 private:
  inline static thread_local Mode current_ = Mode::Normal;
  Mode previous_;
#else
  explicit ScopedAccess(Mode) {}
#endif
  ScopedAccess(const ScopedAccess&) = delete;
  ScopedAccess& operator=(const ScopedAccess&) = delete;
};

#ifdef __APPLE__
// Returns true after preparing access for a new signing identity.
bool PrepareMacKeychain(const std::string& cache_directory,
                        const std::vector<std::string>& remembered_targets);
#endif
bool Available(Purpose purpose);
// Set missing only when the store confirms that the item does not exist.
bool Load(Purpose purpose, const std::string& target, Secret& result, bool* missing = nullptr);
bool Save(Purpose purpose, const std::string& target, const Secret& value);
// An already absent item counts as deleted.
bool Remove(Purpose purpose, const std::string& target);
}  // namespace crossdesk::credential_store

#endif
