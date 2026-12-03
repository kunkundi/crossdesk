// ConfigCenter's Windows translation unit also owns unrelated service actions.
// This persistence test must never touch an installed service or autostart entry.
// These link-only test doubles fail immediately if the tested path calls them;
// they do not simulate successful Windows service behavior.
#include "platform/windows/runtime_daemon.h"
#include "platform/windows/service/autostart_control.h"

#include <stdexcept>

namespace {
[[noreturn]] void RejectServiceAccess()
{
    throw std::logic_error("Settings persistence test attempted a Windows service operation");
}
} // namespace

namespace crossdesk {
bool SupportsServiceAutostart()
{
    RejectServiceAccess();
}

bool IsServiceAutostartEnabled()
{
    RejectServiceAccess();
}

bool ServiceAutostartMatches(bool)
{
    RejectServiceAccess();
}

bool SetServiceAutostart(bool, std::string &)
{
    RejectServiceAccess();
}
} // namespace crossdesk

namespace crossdesk::platform {
WindowsRuntimeDaemon &WindowsRuntimeDaemon::Instance()
{
    RejectServiceAccess();
}

bool WindowsRuntimeDaemon::SetEnabled(bool, std::string &)
{
    RejectServiceAccess();
}
} // namespace crossdesk::platform
