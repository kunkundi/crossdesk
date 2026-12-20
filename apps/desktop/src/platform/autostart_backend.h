#ifndef CROSSDESK_PLATFORM_AUTOSTART_BACKEND_H_
#define CROSSDESK_PLATFORM_AUTOSTART_BACKEND_H_

#include <string>

namespace crossdesk::platform {

std::string GetAutostartExecutablePath();
bool EnableAutostart(const std::string& app_name,
                     const std::string& executable_path);
bool DisableAutostart(const std::string& app_name);
bool IsAutostartEnabled(const std::string& app_name);
// Upgrade existing login entries for this installation without enabling startup.
bool MigrateLegacyAutostart(const std::string& app_name);
#if defined(__linux__) && !defined(__OHOS__)
bool InstalledLoginAutostart();
bool SupportsX11LoginAutostart();
bool SetX11LoginAutostart(bool enabled);
#endif

}  // namespace crossdesk::platform

#endif  // CROSSDESK_PLATFORM_AUTOSTART_BACKEND_H_
