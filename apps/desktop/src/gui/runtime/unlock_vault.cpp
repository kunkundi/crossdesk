#include "runtime/unlock_exchange.h"

namespace crossdesk::unlock {
using credential_store::Purpose;

bool VaultAvailable() { return credential_store::Available(Purpose::WindowsUnlock); }
void LoadPassword(const std::string& target, Secret& result) {
  credential_store::Load(Purpose::WindowsUnlock, target, result);
}
bool SavePassword(const std::string& target, const Secret& value) {
  return credential_store::Save(Purpose::WindowsUnlock, target, value);
}
bool DeletePassword(const std::string& target) {
  return credential_store::Remove(Purpose::WindowsUnlock, target);
}
}  // namespace crossdesk::unlock
