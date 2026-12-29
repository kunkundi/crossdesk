#ifndef CROSSDESK_PLATFORM_WINDOWS_GUI_DESKTOP_SHORTCUT_H_
#define CROSSDESK_PLATFORM_WINDOWS_GUI_DESKTOP_SHORTCUT_H_

#include <filesystem>
#include <string>

namespace crossdesk::platform {

bool CreateDesktopShortcut(const std::string& display_name, const std::string& token);

// Also used by the Windows shell integration test with a temporary directory.
bool CreateRecentShortcutIn(const std::filesystem::path& directory,
                            const std::string& display_name, const std::string& token);

}  // namespace crossdesk::platform

#endif
