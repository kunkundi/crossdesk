/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-06
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _WINDOWS_UNLOCK_CREDENTIALS_H_
#define _WINDOWS_UNLOCK_CREDENTIALS_H_

#include <cstdint>
#include <memory>

#include "credential_store.h"

namespace crossdesk::unlock {
using credential_store::Secret;
struct Password : Secret {
  // An empty editor, a missing item and a failed vault read never imply a blank password.
  bool blank = false;
  bool HasValue() const { return blank || !text.empty(); }
  bool Valid() const {
    return blank == text.empty() && text.size() <= 1024 && text.find('\0') == std::string::npos;
  }
};
struct SavedPassword {
  Password password;
  std::string history, target;
  uint64_t revision = 0;
  bool confirm = false;
};
bool VaultAvailable();
// The caller supplies the account target derived from the signed lock offer.
std::shared_ptr<SavedPassword> LookupPassword(const std::string& history, const std::string& target,
                                              bool allow_blank);
bool IsCurrent(const SavedPassword& saved);
bool FinishPassword(const SavedPassword& saved, bool accepted, const Password* remember);
bool EditPassword(const std::string& history, const Password& value);
bool ForgetPassword(const std::string& history);
}  // namespace crossdesk::unlock

#endif
