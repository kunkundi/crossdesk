#include "runtime/system_power.h"

#if defined(_WIN32)
#include <reason.h>
#include <windows.h>
#elif defined(__linux__) && !defined(__OHOS__)
#include <systemd/sd-bus.h>

#include <cerrno>
#include <cstring>
#include <memory>
#elif defined(__APPLE__)
#include <Carbon/Carbon.h>
#endif

namespace crossdesk::power {
bool Supported() {
#if defined(_WIN32) ||                                               \
    (defined(__APPLE__) && defined(CROSSDESK_MAC_POWER_VERIFIED)) || \
    (defined(__linux__) && !defined(__OHOS__))
  return true;
#else
  return false;
#endif
}

Result Submit(bool reboot) {
#if defined(_WIN32)
  // Enable the local shutdown privilege only for this worker, never
  // process-wide.
  if (!ImpersonateSelf(SecurityImpersonation)) return {"failed", "os_denied"};
  HANDLE token = nullptr;
  TOKEN_PRIVILEGES privileges{};
  privileges.PrivilegeCount = 1;
  privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
  const bool allowed =
      OpenThreadToken(GetCurrentThread(), TOKEN_QUERY | TOKEN_ADJUST_PRIVILEGES,
                      TRUE, &token) &&
      LookupPrivilegeValueW(nullptr, L"SeShutdownPrivilege",
                            &privileges.Privileges[0].Luid) &&
      AdjustTokenPrivileges(token, FALSE, &privileges, 0, nullptr, nullptr) &&
      GetLastError() == ERROR_SUCCESS;
  if (token) CloseHandle(token);
  const bool ok =
      allowed && InitiateSystemShutdownExW(nullptr, nullptr, 0, FALSE, reboot,
                                           SHTDN_REASON_MAJOR_APPLICATION |
                                               SHTDN_REASON_MINOR_MAINTENANCE |
                                               SHTDN_REASON_FLAG_PLANNED);
  const auto error = GetLastError();
  RevertToSelf();
  if (ok) return {"submitted", {}};
  if (!allowed || error == ERROR_ACCESS_DENIED ||
      error == ERROR_PRIVILEGE_NOT_HELD)
    return {"failed", "os_denied"};
  return {"failed",
          error == ERROR_SHUTDOWN_IN_PROGRESS ? "os_blocked" : "os_failed"};
#elif defined(__linux__) && !defined(__OHOS__)
  sd_bus* raw = nullptr;
  if (sd_bus_open_system(&raw) < 0) return {"failed", "unsupported"};
  std::unique_ptr<sd_bus, decltype(&sd_bus_unref)> bus(raw, sd_bus_unref);
  sd_bus_set_method_call_timeout(raw, 3000000);
  constexpr auto service = "org.freedesktop.login1";
  constexpr auto path = "/org/freedesktop/login1";
  constexpr auto manager = "org.freedesktop.login1.Manager";
  sd_bus_message* reply = nullptr;
  if (sd_bus_call_method(raw, service, path, manager,
                         reboot ? "CanReboot" : "CanPowerOff", nullptr, &reply,
                         "") < 0)
    return {"failed", "unsupported"};
  std::unique_ptr<sd_bus_message, decltype(&sd_bus_message_unref)> message(
      reply, sd_bus_message_unref);
  const char* value = nullptr;
  if (sd_bus_message_read(reply, "s", &value) <= 0 || !value ||
      std::strcmp(value, "yes"))
    return {"failed", "os_denied"};
  const int ret = sd_bus_call_method(raw, service, path, manager,
                                     reboot ? "Reboot" : "PowerOff", nullptr,
                                     nullptr, "b", 0);
  if (ret >= 0) return {"submitted", {}};
  if (ret == -ETIMEDOUT || ret == -ECONNRESET || ret == -ENOTCONN)
    return {"unknown", "timeout"};
  return {"failed",
          ret == -EACCES || ret == -EPERM ? "os_denied" : "os_blocked"};
#elif defined(__APPLE__)
  const ProcessSerialNumber system{0, kSystemProcess};
  AEAddressDesc target{typeNull, nullptr};
  AppleEvent event{typeNull, nullptr};
  auto err =
      AECreateDesc(typeProcessSerialNumber, &system, sizeof(system), &target);
  if (err == noErr)
    err = AECreateAppleEvent(
        kCoreEventClass,
        reboot ? AEEventID(kAERestart) : AEEventID(kAEShutDown), &target,
        kAutoGenerateReturnID, kAnyTransactionID, &event);
  AEDisposeDesc(&target);
  if (err == noErr)
    err = AESendMessage(&event, nullptr, kAENoReply | kAENeverInteract,
                        kAEDefaultTimeout);
  AEDisposeDesc(&event);
  if (err == noErr) return {"dispatched", {}};
  return {"failed", err == errAEEventNotPermitted ? "os_denied" : "os_failed"};
#else
  return {"failed", "unsupported"};
#endif
}
}  // namespace crossdesk::power
