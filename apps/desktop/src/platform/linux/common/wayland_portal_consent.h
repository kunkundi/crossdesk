/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-30
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _WAYLAND_PORTAL_CONSENT_H_
#define _WAYLAND_PORTAL_CONSENT_H_

#include <cstdint>
#include <filesystem>

struct DBusMessageIter;

namespace crossdesk {

struct WaylandPortalCapabilities;
enum class PortalScope { Sharing, Keyboard };
struct PortalRememberSupport {
  bool sharing = false;
  bool keyboard = false;
  bool view_only = false;
};

// Only the interactive host sets the profile. By default, ask the desktop
// to remember a new grant on supported portals. It decides on every Start.
void InitializePortalConsent(const std::filesystem::path& directory);
PortalRememberSupport QueryPortalRememberSupport();
bool PortalStorageFailed();
bool RememberPortalPermission(PortalScope scope, bool supported = true);
bool SetRememberPortalPermission(PortalScope scope, bool enabled);
bool ForgetAllPortalPermissions();

#if defined(CROSSDESK_HAS_WAYLAND_CAPTURER) && CROSSDESK_HAS_WAYLAND_CAPTURER
// One instance per request. Zero devices denotes a standalone ScreenCast.
// A combined session must send all restore options via RemoteDesktop.
class PortalConsent {
 public:
  explicit PortalConsent(PortalScope scope) : scope_(scope) {}
  void AppendOptions(const WaylandPortalCapabilities& portals, DBusMessageIter* options,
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

#endif
