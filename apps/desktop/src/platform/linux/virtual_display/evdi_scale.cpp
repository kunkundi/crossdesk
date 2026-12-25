#include "evdi_layout.h"
#include "../screen_capturer/display_scale_linux.h"
#include "wayland_portal_shared.h"

#include <systemd/sd-bus.h>

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>

namespace crossdesk {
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

struct MonitorState {
  uint32_t serial = 0;
  std::string owner, output, identity, mode;
  DisplayResolution size;
  double scale = 0;
  std::map<int, double> steps;
  bool normal = false;
  int Percent() const { return int(std::lround(scale * 100)); }
  DisplayResolution LogicalSize() const {
    return {int(std::lround(size.width / scale)), int(std::lround(size.height / scale))};
  }
};

// Use the current mode's opaque ID. RandR names and rounded refresh rates
// are not necessarily the IDs accepted by ApplyMonitorsConfig.
bool CurrentMode(sd_bus_message* m, const std::string& output, DisplayResolution size,
                 MonitorState& state, bool evdi) {
  constexpr char monitor[] = "(ssss)a(siiddada{sv})a{sv}";
  constexpr char mode[] = "siiddada{sv}";
  if (sd_bus_message_enter_container(m, 'a', "((ssss)a(siiddada{sv})a{sv})") <= 0) return false;
  while (sd_bus_message_enter_container(m, 'r', monitor) > 0) {
    const char *name, *vendor, *product, *serial;
    if (sd_bus_message_read(m, "(ssss)", &name, &vendor, &product, &serial) <= 0) return false;
    if ((output.empty() || output == name) &&
        (!evdi || (!std::strcmp(vendor, "CDS") && !std::strcmp(product, "CrossDesk")))) {
      if (sd_bus_message_enter_container(m, 'a', "(siiddada{sv})") <= 0) return false;
      while (sd_bus_message_enter_container(m, 'r', mode) > 0) {
        const char* id;
        int32_t width, height;
        int active = 0;
        const void* data = nullptr;
        size_t bytes = 0;
        if (sd_bus_message_read(m, "sii", &id, &width, &height) <= 0 ||
            sd_bus_message_skip(m, "dd") <= 0 ||
            sd_bus_message_read_array(m, 'd', &data, &bytes) <= 0 ||
            !ReadProperty(m, "is-current", "b", &active))
          return false;
        if (active) {
          if (!state.mode.empty() || (size.width && !(size == DisplayResolution{width, height})))
            return false;
          state.output = name;
          state.mode = id;
          state.size = {width, height};
          state.identity = state.output + "|" + vendor + "|" + product + "|" + serial;
          const auto* scales = static_cast<const double*>(data);
          for (size_t i = 0; i < bytes / sizeof(double); ++i) {
            if (ValidDesktopScale(scales[i]))
              state.steps.emplace(int(std::lround(scales[i] * 100)), scales[i]);
          }
        }
        if (sd_bus_message_exit_container(m) < 0) return false;
      }
      if (sd_bus_message_exit_container(m) < 0) return false;
    } else if (sd_bus_message_skip(m, "a(siiddada{sv})") <= 0) {
      return false;
    }
    if (sd_bus_message_skip(m, "a{sv}") <= 0 || sd_bus_message_exit_container(m) < 0)
      return false;
  }
  return sd_bus_message_exit_container(m) >= 0 && !state.mode.empty();
}

bool ReadState(sd_bus* bus, const std::string& output, DisplayResolution size,
               MonitorState& state, bool evdi = false) {
  sd_bus_message* reply = nullptr;
  if (sd_bus_call_method(bus, kService, kPath, kService, "GetCurrentState", nullptr,
                         &reply, "") < 0) return false;
  Message message(reply, sd_bus_message_unref);
  if (sd_bus_message_read(reply, "u", &state.serial) <= 0) return false;
  if (!CurrentMode(reply, output, size, state, evdi)) return false;
  // A user bus can be shared by multiple desktops. Require the same sole
  // active output, with no mirroring, rotation or additional logical monitor.
  const char *name, *vendor, *product, *number;
  int32_t x, y, legacy = 0;
  uint32_t transform;
  int primary;
  uint32_t layout = 0;
  if (sd_bus_message_enter_container(reply, 'a', "(iiduba(ssss)a{sv})") <= 0 ||
      sd_bus_message_enter_container(reply, 'r', "iiduba(ssss)a{sv}") <= 0 ||
      sd_bus_message_read(reply, "iiduba(ssss)", &x, &y, &state.scale, &transform, &primary,
                          1, &name, &vendor, &product, &number) <= 0 ||
      state.output != name || x || y || transform || !primary ||
      sd_bus_message_skip(reply, "a{sv}") <= 0 || sd_bus_message_exit_container(reply) < 0 ||
      sd_bus_message_exit_container(reply) < 0 ||
      !ValidDisplayResolution(state.size) || !ValidDesktopScale(state.scale))
    return false;
  state.owner = sd_bus_message_get_sender(reply);
  state.identity = state.owner + "|" + state.identity;
  if (evdi) {
    if (!ReadProperty(reply, "legacy-ui-scaling-factor", "i", &legacy)) return false;
    state.normal = state.scale == 1.0 && legacy <= 1;
  } else if (output.empty()) {
    // The portal bounds below are only meaningful in logical layout mode.
    if (!ReadProperty(reply, "layout-mode", "u", &layout) || layout != 1) return false;
  }
  return true;
}

Bus OpenMutter() {
  const auto* desktop = std::getenv("XDG_CURRENT_DESKTOP");
  sd_bus* raw = nullptr;
  if (desktop && (":" + std::string(desktop) + ":").find(":GNOME:") != std::string::npos &&
      sd_bus_open_user(&raw) >= 0) {
    Bus bus(raw, sd_bus_flush_close_unref);
    if (sd_bus_set_method_call_timeout(raw, kTimeoutUs) >= 0) return bus;
  }
  return Bus(nullptr, sd_bus_flush_close_unref);
}

// Preserve the active mode. Only use temporary configurations (method 1).
void ApplyScale(sd_bus* bus, const MonitorState& state, double scale) {
  constexpr uint32_t temporary = 1;
  sd_bus_call_method(bus, state.owner.c_str(), kPath, kService, "ApplyMonitorsConfig",
                     nullptr, nullptr, "uua(iiduba(ssa{sv}))a{sv}", state.serial, temporary,
                     1, 0, 0, scale, 0u, 1, 1, state.output.c_str(), state.mode.c_str(), 0, 0);
}

bool MatchesStream(const MonitorState& state, uint32_t id) {
  const auto stream = SharedWaylandStream(id);
  const auto size = state.LogicalSize();
  return stream.id == id && std::abs(stream.width - size.width) <= 1 &&
         std::abs(stream.height - size.height) <= 1;
}

bool SetMutterScale(const std::string& output, const std::string& identity,
                    uint32_t stream, int expected, int percent, bool restoring) {
  auto bus = OpenMutter();
  MonitorState before;
  if (!bus || !ReadState(bus.get(), output, {}, before) || before.identity != identity)
    return false;
  if (before.Percent() != expected) return restoring;
  if (stream && !restoring && !MatchesStream(before, stream)) return false;
  const auto step = before.steps.find(percent);
  if (step == before.steps.end()) return false;
  ApplyScale(bus.get(), before, step->second);
  MonitorState after;
  if (!ReadState(bus.get(), output, before.size, after) || after.identity != identity ||
      after.Percent() != percent) return false;
  if (stream) {
    const auto size = after.LogicalSize();
    UpdateSharedWaylandScale(stream, size.width, size.height, after.scale);
  }
  return true;
}
}  // namespace

LinuxScaleControl QueryMutterScale(const std::string& output, DisplayResolutionInfo& info,
                                   uint32_t stream) {
  auto bus = OpenMutter();
  MonitorState state;
  if (!bus || !ReadState(bus.get(), output, info.current, state) ||
      state.steps.size() < 2 || state.steps.size() > kMaxDisplayScaleOptions ||
      state.steps.find(state.Percent()) == state.steps.end()) return {};
  const auto identity = state.identity;
  if (stream) {
    if (!MatchesStream(state, stream)) return {};
    info.current = state.size;
    info.display_key = "mutter|" + std::to_string(std::hash<std::string>{}(identity)) +
                       "|" + std::to_string(stream);
  }
  const int current = state.Percent();
  info.scale_percent = current;
  for (const auto& step : state.steps) info.scale_percentages.push_back(step.first);
  return {identity,
          [=](int percent) {
            return SetMutterScale(output, identity, stream, current, percent, false);
          },
          [=](int applied) {
            return SetMutterScale(output, identity, stream, applied, current, true);
          }};
}

namespace evdi {
UiScale Layout::NormalizeScale(DisplayResolution size) {
  if (extend_) return UiScale::unavailable;
  auto bus = OpenMutter();
  MonitorState before;
  if (!bus || !ReadState(bus.get(), output_name_, size, before, true)) return UiScale::unavailable;
  // Even at logical scale 1 and an identity RandR transform Mutter can
  // leave XSettings at 2x (192 DPI) after hotplug. The viewport already uses
  // logical pixels. Reapply only this output at 1x, temporarily (method 1).
  if (before.normal) return UiScale::normal;
  if (!Verify(size)) return UiScale::unavailable;
  ApplyScale(bus.get(), before, 1.0);

  // The compositor can finish the modeset even if the reply timed out.
  // Check the effective scale on the same output before reporting success.
  MonitorState after;
  return ReadState(bus.get(), output_name_, size, after, true) &&
             after.identity == before.identity && after.normal
      ? UiScale::applied : UiScale::unconfirmed;
}

}  // namespace evdi
}  // namespace crossdesk
