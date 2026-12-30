#pragma once

#include <cstdint>
#include <filesystem>

struct DBusConnection;
struct DBusMessageIter;

namespace crossdesk {

enum class PortalScope { Sharing, Keyboard };

// Only the interactive host sets the profile and enables reuse. The settings
// describe a preference, never a grant. The desktop decides on every Start.
void InitializePortalConsent(const std::filesystem::path& directory);
bool PortalRememberSupported();
bool RememberPortalPermission(PortalScope scope);
bool SetRememberPortalPermission(PortalScope scope, bool enabled);
bool ForgetAllPortalPermissions();

#if defined(CROSSDESK_HAS_WAYLAND_CAPTURER) && CROSSDESK_HAS_WAYLAND_CAPTURER
// One instance per RemoteDesktop request, from SelectDevices to Start.
// ScreenCast.SelectSources must not receive these options in a combined session.
class PortalConsent {
 public:
  explicit PortalConsent(PortalScope scope) : scope_(scope) {}
  void AppendOptions(DBusConnection* connection, DBusMessageIter* options,
                     uint32_t devices);
  // Only after verifying the grant (including the stream for sharing).
  void Granted(DBusMessageIter* results, uint32_t devices);

 private:
  PortalScope scope_;
  uint64_t generation_ = 0;
  uint32_t requested_ = 0;
};
#endif

}  // namespace crossdesk
