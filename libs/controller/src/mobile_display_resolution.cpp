#include "mobile_display_resolution.h"

#include <cmath>

#include <display_resolution_match.h>
#include <display_resolution_preferences.h>

namespace crossdesk::mobile_controller {

std::string MatchDisplayResolution(const std::string& request) {
  using json = nlohmann::json;
  if (request.size() > 65536) return "{}";
  try {
    const auto value = json::parse(request);
    DisplayResolution target;
    std::vector<DisplayResolutionInfo> displays;
    if (!ReadResolution(value, target) ||
        !ReadDisplayResolutions(json::array({value.at("display")}), displays)) return "{}";
    auto& info = displays.front();
    if (value.value("fixed", false)) {
      // The size hint is the last physical mode, already in host units.
      const auto mode = FixedDisplayMode(info, target);
      if (!ValidDisplayResolution(mode)) return "{}";
      return json{{"width", mode.width}, {"height", mode.height}}.dump();
    }
    target.width &= ~1;
    target.height &= ~1;
    if (!FitsVirtualFramebuffer(target, {16384, 16384})) return "{}";

    // The mobile surface is measured in pixels. Windows VDD and X11 use
    // those directly. A Retina desktop can use a 2x backing while retaining
    // enough logical space for a macOS viewport (at least 480 x 360).
    int scale = info.viewport_follow == ViewportFollow::none ? 0 : 1;
    const bool mac = value.value("mac", false);
    if (scale && mac && target.width >= 960 && target.height >= 720) {
      target = {target.width / 2 & ~1, target.height / 2 & ~1};
      scale = 2;
    }
    if (value.value("fallback", false)) {
      // A rejected resize must never dismantle an active privacy display.
      if (info.virtual_follow) return "{}";
      info.supports_virtual_follow = false;
      if (scale) info.viewport_follow = ViewportFollow::modes;
    }
    DisplayMatchContext context;
    context.physical_mode = info.current;
    const auto resolve = [&](DisplayResolution size) {
      // Mobile supplies screen dimensions without desktop window timings.
      // Keep an existing isolated output attached across orientation changes.
      return MatchControllerDisplay(info, size, context, info.desktop_scale,
                                    info.virtual_follow, scale, value.value("privacy", false));
    };
    auto match = resolve(target);
    if (!match) return "{}";
    // A 602 pt landscape desktop leaves only ~508 pt above the Dock.
    // Reserve room for 600 pt windows plus the menu bar and Dock. Only
    // enlarge a custom Mac desktop, preserving the video aspect and density.
    constexpr int kLandscapeHeight = 720;
    if (mac && scale && match->virtual_follow && target.width > target.height &&
        target.height < kLandscapeHeight) {
      const int width = 2 * int(std::lround(double(target.width) * kLandscapeHeight /
                                           (2 * target.height)));
      if (width * scale <= 4096 && width <= 4 * kLandscapeHeight) {
        if (auto larger = resolve({width, kLandscapeHeight})) match = larger;
      }
    }
    return json{{"width", match->mode.width}, {"height", match->mode.height},
                {"virtual_follow", match->virtual_follow},
                {"viewport_scale", match->viewport_scale}}.dump();
  } catch (const json::exception&) {
    return "{}";
  }
}

}  // namespace crossdesk::mobile_controller
