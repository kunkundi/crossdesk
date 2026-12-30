// Run the real Wayland worker without accessing the user's desktop.
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>

#include "linux_cursor_shape.h"
#include "screen_capturer_wayland.h"

using namespace std::chrono_literals;

namespace {
std::atomic<int> requests{0}, polls{0}, opens{0}, ended{0};
std::atomic<bool> pending{false}, denied{false}, revoked{false};

void Expect(bool ok, const char* message) {
  if (ok) return;
  std::cerr << "FAIL: " << message << '\n';
  std::exit(1);
}

template <class F>
void Wait(F ready, const char* message) {
  const auto deadline = std::chrono::steady_clock::now() + 3s;
  while (!ready() && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(5ms);
  Expect(ready(), message);
}
}  // namespace

namespace crossdesk {
bool IsWaylandSession() { return true; }
struct LinuxCursorThemeMatcher::Impl {};
LinuxCursorThemeMatcher::LinuxCursorThemeMatcher() = default;
LinuxCursorThemeMatcher::~LinuxCursorThemeMatcher() = default;
WaylandPortalCapabilities QueryWaylandPortals(DBusConnection*) {
  WaylandPortalCapabilities portals;
  portals.remote_desktop = 2;
  return portals;
}
WaylandPortalStream SharedWaylandStream(uint32_t) { return {}; }
WaylandPortalClosedWatch::WaylandPortalClosedWatch(DBusConnection* bus, const std::string&)
    : connection_(bus) {}
WaylandPortalClosedWatch::~WaylandPortalClosedWatch() = default;
bool WaylandPortalClosedWatch::Poll(int) {
  ++polls;
  return revoked;
}

bool ScreenCapturerWayland::CheckPortalAvailability() const { return true; }
bool ScreenCapturerWayland::EnsurePipeWireRuntimeAvailable() const { return true; }
bool ScreenCapturerWayland::ConnectSessionBus() { return true; }
bool ScreenCapturerWayland::CreatePortalSession(bool*) { return true; }
bool ScreenCapturerWayland::SelectPortalDevices(PortalConsent&) { return true; }
bool ScreenCapturerWayland::SelectPortalSource(PortalConsent&) { return true; }
bool ScreenCapturerWayland::StartPortalSession(PortalConsent&) {
  ++requests;
  while (pending && running_) std::this_thread::sleep_for(5ms);
  return running_ && !denied;
}
bool ScreenCapturerWayland::OpenPipeWireRemote() {
  ++opens;
  return true;
}
bool ScreenCapturerWayland::SetupPipeWireStream(bool, PipeWireConnectMode) {
  pipewire_has_frame_ = true;
  return true;
}
void ScreenCapturerWayland::UpdateDisplayGeometry(int, int) {}
void ScreenCapturerWayland::CleanupPipeWire() {}
void ScreenCapturerWayland::ClosePortalSession() {}
void ScreenCapturerWayland::CleanupDbus() {}
}  // namespace crossdesk

int main() {
  crossdesk::ScreenCapturerWayland capture([] { ++ended; });
  Expect(capture.Init(60, [](auto...) {}) == 0, "initialize");

  capture.Preauthorize();
  Wait([] { return polls >= 2; }, "monitor idle grant for revocation");
  Expect(opens == 0, "no PipeWire connection while idle");
  capture.Start(false);
  Wait([] { return opens == 1; }, "first viewer starts capture");
  capture.Stop();
  Expect(requests == 1 && ended == 0, "reuse startup grant");

  pending = true;
  capture.Preauthorize();
  Wait([] { return requests == 2; }, "pending prompt");
  capture.Start(false);
  pending = false;
  Wait([] { return opens == 2; }, "viewer arriving during prompt");
  capture.Stop();
  Expect(requests == 2, "no duplicate prompt");

  denied = true;
  capture.Preauthorize();
  Wait([&] { return capture.WorkerExited(); }, "denial completes");
  capture.Stop();
  Expect(!capture.WorkerExited() && ended == 1 && opens == 2, "consume denial once");

  denied = false;
  revoked = true;
  capture.Preauthorize();
  Wait([&] { return capture.WorkerExited(); }, "idle revocation completes");
  capture.Stop();
  Expect(ended == 2 && opens == 2, "revocation does not start capture");

  revoked = false;
  pending = true;
  capture.Preauthorize();
  Wait([] { return requests == 5; }, "last prompt");
  capture.Stop();
  Expect(ended == 2 && opens == 2, "shutdown cancels the prompt");
}
