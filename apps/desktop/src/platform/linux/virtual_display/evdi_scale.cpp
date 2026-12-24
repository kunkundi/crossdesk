#include "evdi_layout.h"

#include <systemd/sd-bus.h>

#include <cstdlib>
#include <cstring>
#include <memory>

namespace crossdesk::evdi {
namespace {
constexpr char kService[] = "org.gnome.Mutter.DisplayConfig";
constexpr char kPath[] = "/org/gnome/Mutter/DisplayConfig";
constexpr uint64_t kTimeoutUs = 200000;

using Message = std::unique_ptr<sd_bus_message, decltype(&sd_bus_message_unref)>;
using Bus = std::unique_ptr<sd_bus, decltype(&sd_bus_flush_close_unref)>;

// Consume a{sv}, including keys introduced by newer versions of Mutter.
bool ReadProperty(sd_bus_message* m, const char* key, const char* type, void* value) {
  if (sd_bus_message_enter_container(m, 'a', "{sv}") <= 0) return false;
  while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
    const char* name = nullptr;
    if (sd_bus_message_read(m, "s", &name) <= 0) return false;
    if (std::strcmp(name, key) == 0) {
      if (sd_bus_message_read(m, "v", type, value) <= 0) return false;
    } else if (sd_bus_message_skip(m, "v") <= 0) {
      return false;
    }
    if (sd_bus_message_exit_container(m) < 0) return false;
  }
  return sd_bus_message_exit_container(m) >= 0;
}

// Use the current mode's opaque ID. RandR names and rounded refresh rates
// are not necessarily the IDs accepted by ApplyMonitorsConfig.
const char* CurrentMode(sd_bus_message* m, const std::string& output, DisplayResolution size) {
  constexpr char monitor[] = "(ssss)a(siiddada{sv})a{sv}";
  constexpr char mode[] = "siiddada{sv}";
  const char* current = nullptr;
  if (sd_bus_message_enter_container(m, 'a', "((ssss)a(siiddada{sv})a{sv})") <= 0) return nullptr;
  while (sd_bus_message_enter_container(m, 'r', monitor) > 0) {
    const char *name, *vendor, *product, *serial;
    if (sd_bus_message_read(m, "(ssss)", &name, &vendor, &product, &serial) <= 0) return nullptr;
    if (output == name && !std::strcmp(vendor, "CDS") && !std::strcmp(product, "CrossDesk")) {
      if (sd_bus_message_enter_container(m, 'a', "(siiddada{sv})") <= 0) return nullptr;
      while (sd_bus_message_enter_container(m, 'r', mode) > 0) {
        const char* id;
        int32_t width, height;
        int active = 0;
        if (sd_bus_message_read(m, "sii", &id, &width, &height) <= 0 ||
            sd_bus_message_skip(m, "ddad") <= 0 || !ReadProperty(m, "is-current", "b", &active))
          return nullptr;
        if (active && width == size.width && height == size.height) current = id;
        if (sd_bus_message_exit_container(m) < 0) return nullptr;
      }
      if (sd_bus_message_exit_container(m) < 0) return nullptr;
    } else if (sd_bus_message_skip(m, "a(siiddada{sv})") <= 0) {
      return nullptr;
    }
    if (sd_bus_message_skip(m, "a{sv}") <= 0 || sd_bus_message_exit_container(m) < 0)
      return nullptr;
  }
  return sd_bus_message_exit_container(m) >= 0 ? current : nullptr;
}
struct MonitorState {
  uint32_t serial = 0;
  std::string owner, mode;
  bool normal = false;
};

bool ReadState(sd_bus* bus, const std::string& output, DisplayResolution size,
               MonitorState& state) {
  sd_bus_message* reply = nullptr;
  if (sd_bus_call_method(bus, kService, kPath, kService, "GetCurrentState", nullptr,
                         &reply, "") < 0) return false;
  Message message(reply, sd_bus_message_unref);
  if (sd_bus_message_read(reply, "u", &state.serial) <= 0) return false;
  const auto* mode = CurrentMode(reply, output, size);
  // A user bus can be shared by multiple desktops. Require the same sole
  // active output, with no mirroring, rotation or additional logical monitor.
  const char *name, *vendor, *product, *number;
  int32_t x, y, legacy = 0;
  uint32_t transform;
  int primary;
  double scale;
  if (!mode || sd_bus_message_enter_container(reply, 'a', "(iiduba(ssss)a{sv})") <= 0 ||
      sd_bus_message_enter_container(reply, 'r', "iiduba(ssss)a{sv}") <= 0 ||
      sd_bus_message_read(reply, "iiduba(ssss)", &x, &y, &scale, &transform, &primary,
                          1, &name, &vendor, &product, &number) <= 0 ||
      output != name || x || y || transform || !primary ||
      sd_bus_message_skip(reply, "a{sv}") <= 0 || sd_bus_message_exit_container(reply) < 0 ||
      sd_bus_message_exit_container(reply) < 0 ||
      !ReadProperty(reply, "legacy-ui-scaling-factor", "i", &legacy))
    return false;
  state.owner = sd_bus_message_get_sender(reply);
  state.mode = mode;
  state.normal = scale == 1.0 && legacy <= 1;
  return true;
}
}  // namespace

UiScale Layout::NormalizeScale(DisplayResolution size) {
  const auto* desktop = std::getenv("XDG_CURRENT_DESKTOP");
  if (!desktop || (":" + std::string(desktop) + ":").find(":GNOME:") == std::string::npos)
    return UiScale::unavailable;
  sd_bus* raw = nullptr;
  if (sd_bus_open_user(&raw) < 0) return UiScale::unavailable;
  Bus bus(raw, sd_bus_flush_close_unref);
  MonitorState before;
  if (sd_bus_set_method_call_timeout(raw, kTimeoutUs) < 0 ||
      !ReadState(raw, output_name_, size, before)) return UiScale::unavailable;
  // Even at logical scale 1 and an identity RandR transform Mutter can
  // leave XSettings at 2x (192 DPI) after hotplug. The viewport already uses
  // logical pixels. Reapply only this output at 1x, temporarily (method 1).
  if (before.normal) return UiScale::normal;
  if (!Verify(size)) return UiScale::unavailable;
  constexpr uint32_t temporary = 1;
  sd_bus_call_method(raw, before.owner.c_str(), kPath, kService, "ApplyMonitorsConfig",
                     nullptr, nullptr, "uua(iiduba(ssa{sv}))a{sv}", before.serial, temporary,
                     1, 0, 0, 1.0, 0u, 1, 1, output_name_.c_str(), before.mode.c_str(), 0, 0);

  // The compositor can finish the modeset even if the reply timed out.
  // Check the effective scale on the same output before reporting success.
  MonitorState after;
  return ReadState(raw, output_name_, size, after) && after.owner == before.owner && after.normal
      ? UiScale::applied : UiScale::unconfirmed;
}

}  // namespace crossdesk::evdi
