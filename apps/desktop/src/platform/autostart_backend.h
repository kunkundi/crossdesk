#ifndef CROSSDESK_PLATFORM_AUTOSTART_BACKEND_H_
#define CROSSDESK_PLATFORM_AUTOSTART_BACKEND_H_

#include <cstddef>
#include <optional>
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
// Keep a disabled desktop entry distinct from a missing one, including
// when rolling back an autostart change after a cancelled system prompt.
struct AutostartEntry {
  bool Read(const std::string& app_name);
  bool Enabled(bool require_installed = false) const;
  bool Migrate(const std::string& app_name, bool restore_missing = false) const;
  bool Restore(const std::string& app_name) const;

 private:
  std::optional<std::string> contents_;
  std::size_t exec_start_ = 0, exec_size_ = 0;
  bool disabled_ = false;
};
bool InstalledLoginAutostart();
bool SupportsX11LoginAutostart();
bool SetX11LoginAutostart(bool enabled);
#endif

}  // namespace crossdesk::platform

#endif  // CROSSDESK_PLATFORM_AUTOSTART_BACKEND_H_
