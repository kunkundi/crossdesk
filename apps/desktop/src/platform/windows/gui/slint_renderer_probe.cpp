#include <SDL3/SDL.h>
#include <windows.h>
#include <GL/gl.h>
#include <winternl.h>

#include <chrono>
#include <iostream>
#include <string_view>

#include "crossdesk_ui.h"
#include "platform/windows/gui/slint_backend.h"

namespace crossdesk {
namespace {

bool NeedsRadeonFlickerWorkaround() {
  // Use the probe window's active GL renderer on hybrid and virtual-display
  // systems. The affected APUs report this unqualified Radeon name (#217, #649).
  const auto* name = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
  const std::string_view renderer = name ? name : "";
  if (renderer != "AMD Radeon(TM) Graphics" && renderer != "AMD Radeon Graphics") {
    return false;
  }

  using GetVersion = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
  const auto get_version = reinterpret_cast<GetVersion>(
      GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"));
  RTL_OSVERSIONINFOEXW version{};
  version.dwOSVersionInfoSize = sizeof(version);
  return get_version &&
         get_version(reinterpret_cast<PRTL_OSVERSIONINFOW>(&version)) == 0 &&
         version.wProductType == VER_NT_WORKSTATION &&
         version.dwMajorVersion == 10 && version.dwBuildNumber < 22000;
}

}  // namespace

int RunSlintRendererProbe() {
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
  // Renderer probing should not inhibit automatic display sleep either.
  SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "1");
  if (!SDL_Init(SDL_INIT_VIDEO)) {
    return 1;
  }

  int result = kSlintProbeNoFrame;
  {
    // Reuse the application's single AOT entry point. Independently generated
    // headers can contain colliding internal component names across TUs.
    auto probe = ui::MainWindow::create();
    // Winit pre-renders before showing the HWND. Windows can discard that
    // frame, so require a draw after ShowWindow even for this off-screen probe.
    bool finishing = false;
    const auto notifier_error = probe->window().set_rendering_notifier(
        [&](slint::RenderingState state, slint::GraphicsAPI api) {
          if (state != slint::RenderingState::AfterRendering || finishing ||
              !IsWindowVisible(probe->window().win32_hwnd())) {
            return;
          }
          finishing = true;
          const bool use_software = api == slint::GraphicsAPI::NativeOpenGL &&
                                    NeedsRadeonFlickerWorkaround();
          // FemtoVG calls AfterRendering before swap_buffers(). Only accept
          // the frame once the render call has returned to the event loop.
          slint::invoke_from_event_loop([&result, use_software] {
            result = use_software ? kSlintProbeWindows10Radeon : 0;
            slint::quit_event_loop();
          });
        });
    probe->window().set_position(
        slint::PhysicalPosition(slint::Point<int32_t>{-32000, -32000}));
    probe->show();
    slint::Timer timer;
    // Allow slow drivers time to deliver WM_PAINT. A successful GL draw
    // exits immediately; the parent also bounds a hung driver call.
    timer.start(slint::TimerMode::SingleShot,
                notifier_error ? std::chrono::milliseconds(100) : std::chrono::seconds(2),
                [&] {
                  // Renderers without a rendering notifier (software) support
                  // snapshots.
                  if (notifier_error) {
                    const auto pixels = probe->window().take_snapshot();
                    if (pixels && pixels->width() > 0 && pixels->height() > 0) {
                      result = 0;
                    } else {
                      std::cerr << "Slint probe could not read rendered pixels"
                                << std::endl;
                    }
                  }
                  slint::quit_event_loop();
                });
    slint::run_event_loop();
    probe->hide();
  }
  SDL_Quit();
  return result;
}

}  // namespace crossdesk
