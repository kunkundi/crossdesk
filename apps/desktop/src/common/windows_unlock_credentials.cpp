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

// Only history records carry metadata. A real password can contain any of these strings.
constexpr std::string_view kBlank = "blank:";
constexpr std::string_view kBlankDraft = "blank:pending";
constexpr std::string_view kWindows = "CrossDesk/WindowsUnlock/viewer/";
constexpr std::string_view kMac = "CrossDesk/MacUnlock/viewer/";
bool IsAccount(std::string_view entry) {
  const std::string_view prefix = entry.rfind("CrossDesk/LinuxUnlock/viewer/", 0) == 0
                                      ? "CrossDesk/LinuxUnlock/viewer/"
                                      : entry.rfind(kMac, 0) == 0 ? kMac : kWindows;
  return entry.size() == prefix.size() + 64 && entry.compare(0, prefix.size(), prefix) == 0 &&
         entry.find_first_not_of("0123456789abcdef", prefix.size()) == std::string::npos;
}

bool WindowsAccount(std::string_view target) {
  return target.rfind(kWindows, 0) == 0 && IsAccount(target);
}

bool BlankLink(std::string_view entry) {
  return entry.rfind(kBlank, 0) == 0 && WindowsAccount(entry.substr(kBlank.size()));
}

bool LinkAccount(const std::string& history, const std::string& target, bool blank = false) {
  Secret link;
  if (blank) link.text = kBlank;
  link.text += target;
  if (!credential_store::Save(purpose, history, link)) return false;
  revisions[history] = ++revision;
  return true;
}
}  // namespace

bool VaultAvailable() { return credential_store::Available(purpose); }

std::shared_ptr<SavedPassword> LookupPassword(const std::string& history, const std::string& target,
                                             bool allow_blank) {
  std::lock_guard lock(vault_mutex);
  auto result = std::make_shared<SavedPassword>();
  result->history = history;
  result->target = target;
  Secret entry;
  credential_store::Load(purpose, history, entry);
  // An offline edit before the first signed account offer is a draft. Only an
  // explicit submission in the control window may send it to this account.
  const bool can_use_blank = allow_blank && WindowsAccount(target);
  if (entry.text == kBlankDraft && can_use_blank) {
    result->password.blank = true;
    result->confirm = true;
  } else if (BlankLink(entry.text) && entry.text.compare(kBlank.size(), std::string::npos, target) == 0) {
    result->password.blank = can_use_blank;
  } else if (!entry.text.empty() && entry.text.front() == '?') {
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

bool EditPassword(const std::string& history, const Password& value) {
  if (!value.Valid()) return false;
  std::lock_guard lock(vault_mutex);
  Secret entry;
  bool missing = false;
  if (!credential_store::Load(purpose, history, entry, &missing) && !missing) return false;
  const bool was_blank = BlankLink(entry.text);
  if (was_blank) entry.text.erase(0, kBlank.size());
  if (value.blank) {
    // Even an already linked account must confirm the change once before automatic use.
    if (IsAccount(entry.text) && !WindowsAccount(entry.text)) return false;
    Secret draft;
    draft.text = kBlankDraft;
    if (!credential_store::Save(purpose, history, draft)) return false;
    if (IsAccount(entry.text) && !was_blank) {
      revisions[entry.text] = ++revision;
      if (!credential_store::Remove(purpose, entry.text)) {
        LinkAccount(history, entry.text);
        return false;
      }
    }
  } else if (IsAccount(entry.text)) {
    if (was_blank && !LinkAccount(history, entry.text)) return false;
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

bool FinishPassword(const SavedPassword& saved, bool accepted, const Password* remember) {
  std::lock_guard lock(vault_mutex);
  if (saved.revision != std::max(revisions[saved.history], revisions[saved.target])) return true;
  if (accepted && remember) {
    if (!remember->Valid()) return false;
    if (remember->blank) {
      if (!WindowsAccount(saved.target) || !credential_store::Remove(purpose, saved.target)) return false;
    } else if (!credential_store::Save(purpose, saved.target, *remember)) return false;
  } else if (!accepted && !saved.confirm && saved.password.blank) {
    return LinkAccount(saved.history, saved.target);
  } else if ((accepted && saved.confirm) || (!accepted && !saved.confirm && saved.password.HasValue())) {
    if (!credential_store::Remove(purpose, saved.target)) return false;
  } else {
    return true;
  }
  revisions[saved.target] = ++revision;
  return !accepted || LinkAccount(saved.history, saved.target, remember && remember->blank);
}

bool ForgetPassword(const std::string& history) {
  std::lock_guard lock(vault_mutex);
  revisions[history] = ++revision;
  Secret entry;
  bool missing = false;
  if (!credential_store::Load(purpose, history, entry, &missing) && !missing) return false;
  if (BlankLink(entry.text)) entry.text.erase(0, kBlank.size());
  if (IsAccount(entry.text)) {
    revisions[entry.text] = ++revision;
    if (!credential_store::Remove(purpose, entry.text)) return false;
  }
  return credential_store::Remove(purpose, history);
}
}  // namespace crossdesk::unlock
