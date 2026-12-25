#include "display_scale_linux.h"

#include <systemd/sd-bus.h>

#include <cmath>
#include <cstdlib>
#include <locale>
#include <memory>
#include <optional>
#include <sstream>
#include <string_view>

#include "../headless/headless_session.h"
#include "randr_session.h"

namespace crossdesk {
namespace {
using namespace randr;

constexpr std::string_view kDpiPrefix = "Xft.dpi:";

struct XftDpi {
  std::string resources;
  bool present = false;
  size_t offset = 0, length = 0;
  int percent = 100;

  std::string Line() const { return resources.substr(offset, length); }
};

std::optional<int> ParseDpiPercent(std::string_view text) {
  const auto first = text.find_first_not_of(" \t");
  const auto last = text.find_last_not_of(" \t\r\n");
  if (first == text.npos || last == text.npos || text[first] == '+') return {};

  // GCC 10 lacks floating-point from_chars. Xft uses a decimal point in every locale.
  std::istringstream input{std::string(text.substr(first, last - first + 1))};
  input.imbue(std::locale::classic());
  double dpi = 0;
  if (!(input >> std::noskipws >> dpi) || !input.eof() || !ValidDesktopScale(dpi / 96))
    return {};
  return int(std::lround(dpi * 100 / 96));
}

// Keep the rest of the user's resource database byte-for-byte intact, even
// when another program edits unrelated settings during the remote session.
std::optional<XftDpi> ReadDpi(const RandrSession& session) {
  Atom type;
  int format;
  unsigned long count, remaining;
  unsigned char* data = nullptr;
  if (XGetWindowProperty(session.display, session.root, XA_RESOURCE_MANAGER, 0, 16384,
                         False, AnyPropertyType, &type, &format, &count, &remaining, &data) != Success)
    return {};
  std::unique_ptr<unsigned char, decltype(&XFree)> bytes(data, XFree);
  XftDpi dpi;
  if (type == None) return dpi;
  if (type != XA_STRING || format != 8 || remaining || (count && !data)) return {};
  dpi.present = true;
  if (count) dpi.resources.assign(reinterpret_cast<char*>(data), count);
  if (dpi.resources.find('\0') != std::string::npos) return {};
  for (size_t pos = 0; pos < count;) {
    const auto end = dpi.resources.find('\n', pos);
    const auto next = end == std::string::npos ? count : end + 1;
    const auto line = std::string_view(dpi.resources).substr(pos, next - pos);
    if (line.substr(0, kDpiPrefix.size()) == kDpiPrefix) {
      if (dpi.length) return {};
      const auto percent = ParseDpiPercent(line.substr(kDpiPrefix.size()));
      if (!percent) return {};
      dpi.offset = pos;
      dpi.length = line.size();
      dpi.percent = *percent;
    }
    pos = next;
  }
  return dpi;
}

// RESOURCE_MANAGER is shared by the whole X screen. Never expose a
// per-monitor control when another output would also be affected.
bool SingleOutput(const RandrSession& session, RROutput id, std::string& name, std::string& key) {
  if (!session.resources || ScreenCount(session.display) != 1) return false;
  auto output = session.GetOutput(id);
  if (!output) return false;
  name.assign(output->name, output->nameLen);
  ModeState state;
  if (!session.Resolve(id, name, state, key) || state.outputs.size() != 1) return false;
  for (int i = 0; i < session.resources->ncrtc; ++i) {
    const auto crtc = session.resources->crtcs[i];
    if (crtc == state.crtc) continue;
    const auto other = session.GetCrtc(crtc);
    if (!other || other->mode) return false;
  }
  return session.trap->SyncAndGetError() == 0;
}

int DpiValue(int percent) { return (percent * 96 + 50) / 100; }

std::string DpiLine(int percent) {
  return std::string(kDpiPrefix) + "\t" + std::to_string(DpiValue(percent)) + "\n";
}

bool WriteDpi(RROutput output, const std::string& key, const std::string& expected,
              const std::string& replacement, bool remove_empty, bool restoring) {
  RandrSession session(RandrAccess::Change);
  std::string name, actual;
  if (!SingleOutput(session, output, name, actual) || key != actual) return false;
  auto dpi = ReadDpi(session);
  if (!dpi) return false;
  if (dpi->Line() != expected) return restoring;
  dpi->resources.replace(dpi->offset, dpi->length, replacement);
  if (dpi->resources.size() > 65536) return false;
  if (dpi->resources.empty() && remove_empty) {
    XDeleteProperty(session.display, session.root, XA_RESOURCE_MANAGER);
  } else {
    XChangeProperty(session.display, session.root, XA_RESOURCE_MANAGER, XA_STRING, 8,
                    PropModeReplace, reinterpret_cast<const unsigned char*>(dpi->resources.data()),
                    int(dpi->resources.size()));
  }
  const auto after = ReadDpi(session);
  return after && after->Line() == replacement && !session.trap->SyncAndGetError();
}

// xfsettingsd publishes Xft/DPI through XSettings, which takes precedence
// over RESOURCE_MANAGER for running GTK applications. Preserve the distinction
// between an absent property, automatic DPI (-1), and a configured DPI.
constexpr char kXfconf[] = "org.xfce.Xfconf";
constexpr char kXfconfPath[] = "/org/xfce/Xfconf";
constexpr char kChannel[] = "xsettings";
constexpr char kDpi[] = "/Xft/DPI";
using XfceBus = std::unique_ptr<sd_bus, decltype(&sd_bus_flush_close_unref)>;

XfceBus OpenXfceBus() {
  sd_bus* raw = nullptr;
  if (sd_bus_open_user(&raw) >= 0) {
    XfceBus bus(raw, sd_bus_flush_close_unref);
    if (sd_bus_set_method_call_timeout(raw, 200000) >= 0 &&
        sd_bus_get_name_creds(raw, "org.xfce.SettingsDaemon", 0, nullptr) >= 0)
      return bus;
  }
  return XfceBus(nullptr, sd_bus_flush_close_unref);
}

bool ReadXfceDpi(sd_bus* bus, std::optional<int>& value) {
  sd_bus_message* reply = nullptr;
  sd_bus_error error = SD_BUS_ERROR_NULL;
  if (sd_bus_call_method(bus, kXfconf, kXfconfPath, kXfconf, "GetProperty", &error,
                         &reply, "ss", kChannel, kDpi) < 0) {
    const bool missing = sd_bus_error_has_name(&error, "org.xfce.Xfconf.Error.PropertyNotFound");
    sd_bus_error_free(&error);
    return missing;
  }
  int dpi = 0;
  const bool valid = sd_bus_message_read(reply, "v", "i", &dpi) > 0;
  sd_bus_message_unref(reply);
  if (valid) value = dpi;
  return valid;
}

bool WriteXfceDpi(std::optional<int> expected, std::optional<int> desired, bool restoring) {
  auto bus = OpenXfceBus();
  std::optional<int> current, actual;
  if (!bus || !ReadXfceDpi(bus.get(), current)) return false;
  if (current != expected) return restoring;
  if (desired)
    sd_bus_call_method(bus.get(), kXfconf, kXfconfPath, kXfconf, "SetProperty",
                       nullptr, nullptr, "ssv", kChannel, kDpi, "i", *desired);
  else
    sd_bus_call_method(bus.get(), kXfconf, kXfconfPath, kXfconf, "ResetProperty",
                       nullptr, nullptr, "ssb", kChannel, kDpi, 0);
  return ReadXfceDpi(bus.get(), actual) && actual == desired;
}

}  // namespace

LinuxScaleControl QueryLinuxDisplayScale(const std::vector<DisplayInfo>& displays,
    std::vector<DisplayResolutionInfo>& modes, uint32_t evdi_output) {
  if (displays.size() != 1 || !displays.front().handle) return {};
  const auto& display = displays.front();
  const auto id = uint32_t(reinterpret_cast<uintptr_t>(display.handle));
  if (IsWaylandSession()) {
    if (display.name != "WAYLAND0" || !modes.empty()) return {};
    DisplayResolutionInfo info;
    auto control = QueryMutterScale({}, info, id);
    if (control.apply) modes.push_back(std::move(info));
    return control;
  }
  if (modes.size() != 1 || modes.front().display_id != 0) return {};
  auto& info = modes.front();
  const RROutput output = evdi_output ? evdi_output : id;
  std::string key, name;
  std::optional<XftDpi> dpi;
  {
    RandrSession session(RandrAccess::Read);
    if (!SingleOutput(session, output, name, key) || (!evdi_output && key != info.display_key))
      return {};
    dpi = ReadDpi(session);
  }
  // Do not hold an X server grab or the Xlib error-handler lock across IPC.
  if (!evdi_output && private_xvfb_display.empty()) {
    if (auto control = QueryMutterScale(name, info, 0); control.apply) return control;
  }
  // Private headless desktops run on a separate session bus. Never change
  // the logged-in desktop's settings on behalf of an isolated X server.
  const char* desktop = std::getenv("XDG_CURRENT_DESKTOP");
  const bool xfce = private_xvfb_display.empty() && desktop && std::string_view(desktop) == "XFCE";
  std::optional<int> original;
  int percent = dpi ? dpi->percent : 100;
  if (xfce) {
    auto bus = OpenXfceBus();
    if (!bus || !ReadXfceDpi(bus.get(), original)) return {};
    if (original && *original > 0) {
      if (!ValidDesktopScale(*original / 96.0)) return {};
      percent = int(std::lround(*original * 100.0 / 96));
    }
  } else if (!dpi) {
    return {};
  }
  info.scale_percent = percent;
  info.scale_percentages = {100, 125, 150, 175, 200, 225, 250, 275, 300};
  auto& steps = info.scale_percentages;
  if (!info.SupportsScale(percent))
    steps.insert(std::lower_bound(steps.begin(), steps.end(), percent), percent);
  if (xfce) {
    return {"xfce|" + key,
            [original](int value) { return WriteXfceDpi(original, DpiValue(value), false); },
            [original](int applied) { return WriteXfceDpi(DpiValue(applied), original, true); }};
  }
  const auto line = dpi->Line();
  return {key,
          [output, key, line](int percent) {
            return WriteDpi(output, key, line, DpiLine(percent), false, false);
          },
          [output, key, line, present = dpi->present](int applied) {
            return WriteDpi(output, key, DpiLine(applied), line, !present, true);
          }};
}

bool LinuxScaleOverride::Apply(LinuxScaleControl control, int current, int percent) {
  if (applied_ && control.target != original_.target && !Restore()) return false;
  if (!control.apply || !control.restore || !control.apply(percent)) return false;
  if (control.target != original_.target || applied_ != current) original_ = std::move(control);
  applied_ = percent;
  return true;
}

bool LinuxScaleOverride::Restore() {
  if (original_.restore && !original_.restore(applied_)) return false;
  original_ = {};
  applied_ = 0;
  return true;
}

}  // namespace crossdesk
