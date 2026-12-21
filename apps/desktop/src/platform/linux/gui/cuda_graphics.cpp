#include "platform/linux/gui/cuda_graphics.h"

#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>

#include <X11/Xlib.h>
#include <X11/extensions/Xrandr.h>

#include "rd_log.h"

namespace crossdesk {
namespace {

const char* EnvironmentOr(const char* name, const char* fallback) {
  const char* value = std::getenv(name);
  return value && *value ? value : fallback;
}

void LogX11Providers() {
  const char* display_name = EnvironmentOr("DISPLAY", nullptr);
  if (!display_name) return;
  std::unique_ptr<Display, decltype(&XCloseDisplay)> display(
      XOpenDisplay(display_name), XCloseDisplay);
  if (!display) {
    LOG_INFO("Linux graphics: X11 display unavailable for RandR diagnostics");
    return;
  }

  int major = 0, minor = 0;
  if (!XRRQueryVersion(display.get(), &major, &minor) || major < 1 ||
      (major == 1 && minor < 4)) {
    LOG_INFO("Linux graphics: RandR provider queries unavailable ({}.{})",
             major, minor);
    return;
  }

  const auto root = XDefaultRootWindow(display.get());
  std::unique_ptr<XRRScreenResources, decltype(&XRRFreeScreenResources)> screen(
      XRRGetScreenResourcesCurrent(display.get(), root), XRRFreeScreenResources);
  std::unique_ptr<XRRProviderResources, decltype(&XRRFreeProviderResources)>
      providers(XRRGetProviderResources(display.get(), root),
                XRRFreeProviderResources);
  if (!screen || !providers) {
    LOG_INFO("Linux graphics: RandR resources unavailable");
    return;
  }

  LOG_INFO("Linux graphics: RandR {}.{}, providers={}", major, minor,
           providers->nproviders);
  if (!providers->providers) return;
  for (int i = 0; i < providers->nproviders; ++i) {
    std::unique_ptr<XRRProviderInfo, decltype(&XRRFreeProviderInfo)> provider(
        XRRGetProviderInfo(display.get(), screen.get(), providers->providers[i]),
        XRRFreeProviderInfo);
    if (!provider || !provider->name) {
      LOG_INFO("Linux graphics: RandR provider {} unavailable", i);
      continue;
    }
    // libXrandr NUL-terminates name but leaves nameLen uninitialized.
    LOG_INFO("Linux graphics: RandR provider {} id={:#x}, name={}, "
             "capabilities={:#x}, crtcs={}, outputs={}",
             i, providers->providers[i], provider->name, provider->capabilities,
             provider->ncrtcs, provider->noutputs);
  }
}

}  // namespace

void LogLinuxGraphicsStartup(const char* sdl_driver, bool xwayland) {
  // PRIME and GLX overrides affect every Slint window. Leave GPU selection
  // to the desktop even when CUDA video frames may need a CPU upload.
  std::string overrides;
  for (const char* name : {"__NV_PRIME_RENDER_OFFLOAD",
                           "__NV_PRIME_RENDER_OFFLOAD_PROVIDER",
                           "__GLX_VENDOR_LIBRARY_NAME",
                           "__EGL_VENDOR_LIBRARY_FILENAMES",
                           "__EGL_VENDOR_LIBRARY_DIRS", "DRI_PRIME",
                           "LIBGL_ALWAYS_SOFTWARE",
                           "MESA_LOADER_DRIVER_OVERRIDE"}) {
    const char* value = EnvironmentOr(name, nullptr);
    if (!value) continue;
    if (!overrides.empty()) overrides += ", ";
    overrides += name;
    overrides += '=';
    // EGL search paths can include user-specific directories.
    overrides += std::string_view(name).find("__EGL_") == 0 ? "set" : value;
  }
  LOG_INFO("Linux graphics: session={}, desktop={}, SDL={}, XWayland={}, "
           "SLINT_BACKEND={}, GPU selection={}, overrides=[{}]",
           EnvironmentOr("XDG_SESSION_TYPE", "unknown"),
           EnvironmentOr("XDG_CURRENT_DESKTOP", "unknown"),
           sdl_driver ? sdl_driver : "unknown", xwayland,
           EnvironmentOr("SLINT_BACKEND", "auto"),
           overrides.empty() ? "system default" : "inherited", overrides);
  // Keep explicit selections and native Wayland free of extra X11 queries.
  if (overrides.empty() && sdl_driver && std::string_view(sdl_driver) == "x11") {
    LogX11Providers();
  }
}

}  // namespace crossdesk
