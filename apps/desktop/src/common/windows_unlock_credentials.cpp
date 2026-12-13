#include "windows_unlock_credentials.h"

#include <algorithm>
#include <mutex>
#include <string_view>
#include <unordered_map>

namespace crossdesk::unlock {
namespace {
constexpr auto purpose = credential_store::Purpose::ScreenUnlock;
std::mutex vault_mutex;
uint64_t revision = 0;
std::unordered_map<std::string, uint64_t> revisions;

bool IsAccount(const std::string& entry) {
  const std::string_view prefix = entry.rfind("CrossDesk/LinuxUnlock/viewer/", 0) == 0
                                      ? "CrossDesk/LinuxUnlock/viewer/"
                                      : "CrossDesk/WindowsUnlock/viewer/";
  return entry.size() == prefix.size() + 64 && entry.compare(0, prefix.size(), prefix) == 0 &&
         entry.find_first_not_of("0123456789abcdef", prefix.size()) == std::string::npos;
}

bool LinkAccount(const std::string& history, const std::string& target) {
  Secret link;
  link.text = target;
  if (!credential_store::Save(purpose, history, link)) return false;
  revisions[history] = ++revision;
  return true;
}
}  // namespace

bool VaultAvailable() { return credential_store::Available(purpose); }

std::shared_ptr<SavedPassword> LookupPassword(const std::string& history, const std::string& target) {
  std::lock_guard lock(vault_mutex);
  auto result = std::make_shared<SavedPassword>();
  result->history = history;
  result->target = target;
  Secret entry;
  credential_store::Load(purpose, history, entry);
  // An offline edit before the first signed account offer is a draft. Only an
  // explicit submission in the control window may send it to this account.
  if (!entry.text.empty() && entry.text.front() == '?') {
    result->password.text.assign(entry.text, 1);
    result->confirm = !result->password.text.empty();
  } else {
    // Only a previously remembered account may become the offline edit target.
    // A different signed offer alone does not change that association.
    if (credential_store::Load(purpose, target, result->password) && entry.text != target)
      LinkAccount(history, target);
  }
  result->revision = std::max(revisions[history], revisions[target]);
  return result;
}

bool EditPassword(const std::string& history, const Secret& value) {
  if (value.text.empty() || value.text.size() > 1024 || value.text.find('\0') != std::string::npos)
    return false;
  std::lock_guard lock(vault_mutex);
  Secret entry;
  credential_store::Load(purpose, history, entry);
  if (IsAccount(entry.text)) {
    if (!credential_store::Save(purpose, entry.text, value)) return false;
    revisions[entry.text] = ++revision;
  } else {
    Secret draft;
    draft.text = "?";
    draft.text += value.text;
    if (!credential_store::Save(purpose, history, draft)) return false;
  }
  revisions[history] = ++revision;
  return true;
}

bool IsCurrent(const SavedPassword& saved) {
  std::lock_guard lock(vault_mutex);
  return saved.revision == std::max(revisions[saved.history], revisions[saved.target]);
}

bool FinishPassword(const SavedPassword& saved, bool accepted, const Secret* remember) {
  std::lock_guard lock(vault_mutex);
  if (saved.revision != std::max(revisions[saved.history], revisions[saved.target])) return true;
  if (accepted && remember) {
    if (!credential_store::Save(purpose, saved.target, *remember)) return false;
  } else if ((accepted && saved.confirm) || (!accepted && !saved.confirm && !saved.password.text.empty())) {
    if (!credential_store::Remove(purpose, saved.target)) return false;
  } else {
    return true;
  }
  revisions[saved.target] = ++revision;
  return !accepted || LinkAccount(saved.history, saved.target);
}

bool ForgetPassword(const std::string& history) {
  std::lock_guard lock(vault_mutex);
  revisions[history] = ++revision;
  Secret entry;
  bool missing = false;
  if (!credential_store::Load(purpose, history, entry, &missing) && !missing) return false;
  if (IsAccount(entry.text)) {
    revisions[entry.text] = ++revision;
    if (!credential_store::Remove(purpose, entry.text)) return false;
  }
  return credential_store::Remove(purpose, history);
}
}  // namespace crossdesk::unlock
