#include "platform/linux/gui/cuda_graphics.h"

#include <cstdlib>
#include <initializer_list>
#include <memory>
#include <string_view>

#include <X11/Xlib.h>
#include <X11/extensions/Xrandr.h>

#include "rd_log.h"

#include "platform/common/gui/cuda_opengl_interop.h"

namespace crossdesk {
namespace {

#if USE_CUDA && (defined(__x86_64__) || defined(__amd64__))
bool HasNvidiaRenderOffloadPair() {
  const char* display_name = std::getenv("DISPLAY");
  if (!display_name || display_name[0] == '\0') return false;
  std::unique_ptr<Display, decltype(&XCloseDisplay)> display(
      XOpenDisplay(display_name), XCloseDisplay);
  if (!display) return false;

  int major = 0, minor = 0;
  if (!XRRQueryVersion(display.get(), &major, &minor) || major < 1 ||
      (major == 1 && minor < 4)) return false;

  const auto root = XDefaultRootWindow(display.get());
  std::unique_ptr<XRRScreenResources, decltype(&XRRFreeScreenResources)> screen(
      XRRGetScreenResourcesCurrent(display.get(), root), XRRFreeScreenResources);
  std::unique_ptr<XRRProviderResources, decltype(&XRRFreeProviderResources)>
      providers(XRRGetProviderResources(display.get(), root),
                XRRFreeProviderResources);
  if (!screen || !providers || !providers->providers) return false;

  // __NV_PRIME_RENDER_OFFLOAD=1 selects the first NVIDIA GPU screen for
  // the whole process. Avoid guessing which GPU drives a multi-GPU desktop.
  if (providers->nproviders != 2) {
    LOG_INFO("X11 RandR provider count: {}", providers->nproviders);
    return false;
  }
  bool modesetting_display = false;
  bool nvidia_render_only = false;
  for (int i = 0; i < providers->nproviders; ++i) {
    std::unique_ptr<XRRProviderInfo, decltype(&XRRFreeProviderInfo)> provider(
        XRRGetProviderInfo(display.get(), screen.get(), providers->providers[i]),
        XRRFreeProviderInfo);
    if (!provider || !provider->name) return false;
    // libXrandr NUL-terminates name but leaves nameLen uninitialized.
    const std::string_view name(provider->name);
    const auto caps = provider->capabilities;
    LOG_INFO("X11 RandR provider {}: name={}, capabilities={:#x}, crtcs={}, outputs={}",
             i, name, caps, provider->ncrtcs, provider->noutputs);

    // When the server reports capabilities, require modesetting to be an
    // output source. It can also be a sink on an NVIDIA-driven desktop.
    if (name == "modesetting") {
      modesetting_display = caps == 0 || (caps & RR_Capability_SourceOutput);
      continue;
    }

    // NVIDIA-G* can also drive outputs (Reverse PRIME). A render-only
    // provider may have zero capabilities, so don't require SourceOffload.
    constexpr std::string_view prefix = "NVIDIA-G";
    if (name.size() > prefix.size() && name.substr(0, prefix.size()) == prefix &&
        name.find_first_not_of("0123456789", prefix.size()) ==
            std::string_view::npos) {
      constexpr auto output_caps =
          RR_Capability_SourceOutput | RR_Capability_SinkOutput;
      nvidia_render_only = provider->noutputs == 0 && !(caps & output_caps);
    }
  }
  return modesetting_display && nvidia_render_only;
}
#endif

}  // namespace

void ConfigureLinuxCudaGraphics() {
#if USE_CUDA && (defined(__x86_64__) || defined(__amd64__))
  // Respect explicit GPU/driver selection, including a request to use Mesa
  // or software rendering. Native frames can still use the CPU fallback.
  for (const char* name : {"__NV_PRIME_RENDER_OFFLOAD",
                           "__NV_PRIME_RENDER_OFFLOAD_PROVIDER",
                           "__GLX_VENDOR_LIBRARY_NAME",
                           "__EGL_VENDOR_LIBRARY_FILENAMES",
                           "__EGL_VENDOR_LIBRARY_DIRS", "DRI_PRIME",
                           "LIBGL_ALWAYS_SOFTWARE",
                           "MESA_LOADER_DRIVER_OVERRIDE"}) {
    const char* value = std::getenv(name);
    if (value && value[0] != '\0') {
      LOG_INFO("Keeping explicit Linux graphics selection: {}={}", name,
               value);
      return;
    }
  }

  if (!HasNvidiaRenderOffloadPair()) {
    LOG_INFO("Keeping default Linux graphics selection: no unambiguous "
             "NVIDIA PRIME render offload pair");
    return;
  }
  if (!IsCudaDeviceAvailable()) {
    return;
  }

  // Both EGL and GLX need to render on NVIDIA to share CUDA frame buffers.
  // These are process-local, not desktop settings.
  // https://download.nvidia.com/XFree86/Linux-x86_64/595.45.04/README/primerenderoffload.html
  if (setenv("__NV_PRIME_RENDER_OFFLOAD", "1", 1) != 0 ||
      setenv("__GLX_VENDOR_LIBRARY_NAME", "nvidia", 1) != 0) {
    LOG_WARN("Unable to select NVIDIA PRIME rendering for CUDA video");
    return;
  }
  LOG_INFO("Selected NVIDIA PRIME rendering for CUDA/OpenGL video interop");
#endif
}

}  // namespace crossdesk
