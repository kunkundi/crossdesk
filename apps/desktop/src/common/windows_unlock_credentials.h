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
struct SavedPassword {
  Secret password;
  std::string history, target;
  uint64_t revision = 0;
  bool confirm = false;
};
bool VaultAvailable();
// The caller supplies the account target derived from the signed lock offer.
std::shared_ptr<SavedPassword> LookupPassword(const std::string& history, const std::string& target);
bool IsCurrent(const SavedPassword& saved);
bool FinishPassword(const SavedPassword& saved, bool accepted, const Secret* remember);
bool EditPassword(const std::string& history, const Secret& value);
bool ForgetPassword(const std::string& history);
}  // namespace crossdesk::unlock

#endif
