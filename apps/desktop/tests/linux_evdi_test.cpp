#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstdlib>
#include <thread>
#include <iostream>
#include <numeric>

#include <remote_action.h>
#include "gui/runtime/display_resolution_state.h"
#include "platform/linux/virtual_display/evdi_display.h"
#include "platform/linux/virtual_display/evdi_frames.h"
#include "platform/linux/virtual_display/evdi_connector.h"
#include "platform/linux/virtual_display/evdi_layout.h"

namespace crossdesk {
bool IsWaylandSession() { return false; }
}

namespace crossdesk::evdi {
// Pipe-driven stand-in for the single-consumer libevdi handle.
struct Device {
  int fd = -1;
  FrameApi::Buffer buffer{};
  std::atomic<int> connects{0}, disconnects{0}, registrations{0}, removals{0}, requests{0}, grabs{0};
  std::thread::id worker;
};
}

namespace {
using namespace crossdesk;
using namespace crossdesk::randr;

void Check(bool condition, const char* message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << '\n';
    std::exit(1);
  }
}

void TestMatch() {
  DisplayResolutionInfo info;
  info.display_key = "panel";
  info.current = {1920, 1080};
  info.modes = {info.current, {1280, 720}};
  info.viewport_follow = ViewportFollow::isolate_exact;
  DisplayResolutionState state;
  state.UpdateDisplays({info}, 0);
  state.StateFor(info).follow_enabled = true;
  Check(state.BeginFollowing(info, {1536, 864}, 1, 1, true, 1), "same aspect, non-native size");
  auto request = state.StateFor(info).requested;
  Check(request.virtual_follow && request.resolution == DisplayResolution{1536, 864}, "exact virtual size");
  RemoteAction reply{};
  reply.type = ControlType::display_resolution_status;
  reply.resolution_change = request;
  reply.display_resolutions = {info};
  RemoteAction decoded{};
  Check(decoded.from_json(reply.to_json()) && decoded.display_resolutions == reply.display_resolutions,
        "wire capability round trip");
  state.Complete(request, {info}, 2);
  state.BeginFollowing(info, {1536, 864}, 3, 1, true, 1);
  Check(!state.StateFor(info).pending || !state.StateFor(info).requested.virtual_follow,
        "driver rejection does not immediately repeat isolation");
  state.StateFor(info).SetPreference(true, true);
  Check(state.BeginFollowing(info, {1280, 720}, 4, 1, true, 1) &&
        !state.StateFor(info).requested.virtual_follow, "use exact panel mode before isolation");
  state.StateFor(info).SetPreference(true, true);
  Check(state.BeginFollowing(info, {1280, 720}, 5, 1, true, 1, true) &&
        state.StateFor(info).requested.virtual_follow, "privacy uses virtual output for a native size");
  info.virtual_follow = true;
  info.current = {1472, 926};
  state.UpdateDisplays({info}, 5);
  state.StateFor(info).SetPreference(true, true);
  Check(state.BeginFollowing(info, {1280, 720}, 6, 1, true, 1) &&
        state.StateFor(info).requested.virtual_follow, "reuse virtual screen while resizing");
  const auto rejected = state.StateFor(info).requested;
  state.Complete(rejected, {info}, 7);
  Check(!state.BeginFollowing(info, {1280, 720}, 8, 1, true, 1),
        "do not fall back to a panel mode after a declined virtual resize");
  Check(state.BeginFollowing(info, {2560, 1386}, 9, 1, true, 1) &&
        state.StateFor(info).requested.virtual_follow &&
        state.StateFor(info).requested.resolution == DisplayResolution{2560, 1386},
        "next window size still uses exact virtual matching");
}

template<class Test>
void Wait(Test test, const char* message) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!test() && std::chrono::steady_clock::now() < end)
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  Check(test(), message);
}

void TestFrames() {
  using namespace crossdesk::evdi;
  int pipe_fds[2];
  Check(pipe(pipe_fds) == 0, "frame notification pipe");
  Device fake;
  fake.fd = pipe_fds[0];
  FrameApi api{};
  api.connect = [](Device* d, const unsigned char*, unsigned, uint32_t, uint32_t) {
    d->worker = std::this_thread::get_id();
    ++d->connects;
  };
  api.disconnect = [](Device* d) {
    Check(!d->buffer.data && std::this_thread::get_id() == d->worker, "disconnect after cleanup");
    ++d->disconnects;
  };
  api.register_buffer = [](Device* d, FrameApi::Buffer buffer) {
    Check(buffer.data && !d->buffer.data && buffer.stride == 4 * buffer.width, "frame storage");
    d->buffer = buffer;
    ++d->registrations;
  };
  api.unregister_buffer = [](Device* d, int id) {
    Check(d->buffer.data && d->buffer.id == id, "registered buffer id");
    d->buffer = {};
    ++d->removals;
  };
  api.request_update = [](Device* d, int id) {
    Check(d->buffer.data && d->buffer.id == id, "request after registration");
    return ++d->requests == 1;
  };
  api.grab_pixels = [](Device* d, FrameApi::Rect* rects, int* count) {
    const auto& b = d->buffer;
    Check(b.data && (d->grabs == 0 ? b.width == 2560 : b.width == 1366), "current buffer");
    static_cast<uint32_t*>(b.data)[b.width * b.height - 1] = 1;
    rects[15] = {0, 0, b.width, b.height};
    *count = 16;
    ++d->grabs;
  };
  api.handle_events = [](Device* d, FrameApi::Events* events) {
    char op;
    Check(read(d->fd, &op, 1) == 1, "read notification");
    if (op == 'a') events->mode({2560, 1440, 60, 32, 0}, events->user);
    if (op == 'b') events->mode({1366, 758, 60, 32, 0}, events->user);
    if (op == 'r') events->ready(d->buffer.id, events->user);
    if (op == 'x') events->mode({65535, 65535, 60, 32, 0}, events->user);
  };
  FramePump frames;
  const auto edid = MakeEdid({{2560, 1440}}, 3);
  Check(frames.Start(api, &fake, fake.fd, edid), "start worker");
  const auto notify = [&](char op) { Check(write(pipe_fds[1], &op, 1) == 1, "notify"); };
  notify('a');
  // No health polling or X11 calls: the RandR thread could be blocked.
  Wait([&] { return fake.requests == 2; }, "immediate grab and rearm");
  Check(fake.worker != std::this_thread::get_id() && frames.HasFrame({2560, 1440}),
        "first flip completed independently");
  notify('b');
  Wait([&] { return fake.registrations == 2; }, "reallocate on mode change");
  Check(fake.requests == 2 && !frames.HasFrame({2560, 1440}) && !frames.HasFrame({1366, 758}),
        "outstanding update survives mode change");
  notify('r');
  Wait([&] { return fake.requests == 3; }, "asynchronous grab and rearm");
  Check(frames.HasFrame({1366, 758}) && !frames.Check(), "new frame confirmed");
  notify('r');
  Wait([&] { return fake.grabs == 3; }, "subsequent updates consumed");
  frames.Stop();
  Check(fake.disconnects == 1 && fake.removals == 2, "normal stop");
  Check(frames.Start(api, &fake, fake.fd, edid), "restart worker");
  notify('x');
  Wait([&] { return fake.disconnects == 2; }, "worker releases invalid mode without RandR");
  Check(frames.Check() && fake.registrations == 2 && !frames.HasFrame({1366, 758}), "invalid mode");
  frames.Stop();
  close(pipe_fds[0]);
  close(pipe_fds[1]);
}

void TestEdid() {
  for (auto size : {DisplayResolution{1366, 758}, {1472, 926}, {320, 320}, {3840, 2160}}) {
    const auto edid = evdi::MakeEdid({size}, 1);
    Check(edid[1] == 255 && std::accumulate(edid.begin(), edid.end(), 0) % 256 == 0,
          "EDID header and checksum");
    Check(edid[56] + ((edid[58] >> 4) << 8) == size.width &&
          edid[59] + ((edid[61] >> 4) << 8) == size.height, "EDID exact timing");
    Check(edid[21] && edid[22] &&
          edid[66] + ((edid[68] >> 4) << 8) == (size.width * 254 + 480) / 960 &&
          edid[67] + ((edid[68] & 15) << 8) == (size.height * 254 + 480) / 960,
          "physical dimensions available to hotplug policy");
  }
  for (auto size : {DisplayResolution{319, 480}, {1281, 720}, {4096, 2160}, {4094, 4094}})
    Check(!evdi::Timing{size}.Valid(), "reject unrepresentable EVDI timings");
}

class DummyConnector final : public evdi::Connector {
 public:
  bool Claim() override { return true; }
  bool Connect(const evdi::Edid& edid) override {
    RandrSession s(RandrAccess::Change);
    Check(bool(s.resources), "dummy guard Xorg");
    for (int i = 0; i < s.resources->noutput; ++i) {
      const auto id = s.resources->outputs[i];
      auto out = s.GetOutput(id);
      Check(out && std::string(out->name).starts_with("DUMMY"), "refuse non-dummy server");
      if (std::string(out->name) == "DUMMY1") output_ = id;
    }
    Check(output_ != None, "dummy connector");
    XRRChangeOutputProperty(s.display, output_, XInternAtom(s.display, "EDID", False),
                            XA_INTEGER, 8, PropModeReplace, edid.data(), edid.size());
    Check(!s.trap->SyncAndGetError(), "simulate EDID hotplug");
    return true;
  }
  const char* CheckHealth() override { return nullptr; }
  bool HasFrame(DisplayResolution size) const override {
    return !(size == DisplayResolution{1200, 800}); // Simulate a mode with no frame.
  }
  void Disconnect() override {
    // A delayed hotplug policy can override an already successful restore.
    RandrSession s(RandrAccess::Change);
    Check(bool(s.resources) && output_, "dummy hot unplug");
    XRRSetOutputPrimary(s.display, s.root, output_);
    Check(!s.trap->SyncAndGetError(), "simulate stale primary after unplug");
  }
 private:
  RROutput output_ = None;
};

bool ActiveSize(RROutput id, DisplayResolution expected) {
  RandrSession s(RandrAccess::Read);
  if (!s.resources || XRRGetOutputPrimary(s.display, s.root) != id) return false;
  auto out = s.GetOutput(id);
  if (!out || !out->crtc) return false;
  auto crtc = s.GetCrtc(out->crtc);
  const auto screen = CurrentScreen(s);
  return crtc && int(crtc->width) == expected.width && int(crtc->height) == expected.height &&
         screen.width == expected.width && screen.height == expected.height;
}

void OverrideMode(RROutput id, RRMode preferred) {
  RandrSession s(RandrAccess::Change);
  Check(bool(s.resources), "open hotplug policy client");
  auto out = s.GetOutput(id);
  Check(out && out->crtc && std::string(out->name) == "DUMMY1", "only override test sink");
  ModeState reset;
  reset.crtc = out->crtc;
  reset.outputs = {id};
  reset.mode = preferred;
  Check(SetCrtc(s, reset), "simulate delayed reversion of the virtual mode");
}

void ExerciseGuard(RROutput panel, const std::string& key, RRMode preferred, bool crash) {
  EvdiDisplay display;
  DisplayResolutionChange request{};
  request.display_key = key;
  request.viewport_scale = 1;
  request.virtual_follow = true;
  const auto resize = [&](DisplayResolution size, bool override_mode = false) {
    ++request.request_id;
    request.resolution = size;
    Check(display.Request(panel, request), "guard request");
    if (override_mode) {
      Wait([&] { return ActiveSize(display.Output(), size); }, "initial resize");
      std::this_thread::sleep_for(std::chrono::milliseconds(48));
      OverrideMode(display.Output(), preferred);
      Check(display.Poll() == EvdiDisplay::State::waiting, "do not acknowledge a transient mode");
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(6);
    auto state = display.Poll();
    while (state == EvdiDisplay::State::waiting && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      state = display.Poll();
    }
    return state;
  };
  for (auto size : {DisplayResolution{1690, 952}, {774, 952}, {1812, 952}, {2560, 1386}}) {
    Check(resize(size, size.width == 2560) == EvdiDisplay::State::ready &&
          display.Output() && ActiveSize(display.Output(), size), "stable guard response");
  }
  if (crash) _exit(0); // Deliberately bypass destructors to test socket EOF.
  const auto output = display.Output();
  OverrideMode(output, preferred);
  Wait([&] { return ActiveSize(output, {2560, 1386}); }, "recover a late override");
  Check(resize({1200, 800}) == EvdiDisplay::State::unchanged &&
        display.Output() == output && ActiveSize(output, {2560, 1386}),
        "failed resize keeps the previous virtual mode");
  Check(resize({1480, 904}) == EvdiDisplay::State::ready &&
        display.Output() == output && ActiveSize(output, {1480, 904}),
        "next resize still uses the same output");
  Check(display.Stop(), "guard stop");
}

// Explicit opt-in under a disposable Xorg dummy driver server. Nothing here
// will change an actual laptop panel. DUMMY1 stands in for the DRM connector.
void TestDummy() {
  evdi::Layout layout;
  const auto edid = evdi::MakeEdid({{1366, 758}}, 1);
  RROutput panel = 0, virtual_id = 0;
  RRMode preferred = None;
  std::string key;
  ModeState saved;
  {
    RandrSession s(RandrAccess::Read);
    Check(bool(s.resources), "open isolated Xorg");
    for (int i = 0; i < s.resources->noutput; ++i) {
      auto id = s.resources->outputs[i];
      auto out = s.GetOutput(id);
      Check(out && std::string(out->name).starts_with("DUMMY"), "refuse non-dummy server");
      if (std::string(out->name) == "DUMMY0") panel = id;
      if (std::string(out->name) == "DUMMY1") virtual_id = id;
    }
    Check(panel && virtual_id && s.Resolve(panel, "DUMMY0", saved, key), "resolve dummy source");
  }
  Check(!layout.Save(panel, "wrong-key") && layout.Save(panel, key), "check native display identity");
  {
    RandrSession s(RandrAccess::Change);
    auto info = s.GetOutput(virtual_id);
    Check(info && info->ncrtc && !info->crtc, "idle virtual CRTC");
    XRRAddOutputMode(s.display, virtual_id, saved.mode);
    // Keep the EDID's original timing available while the guard prunes
    // its own temporary modes, as happens with the real DRM connector.
    const evdi::Timing timing{{1690, 952}};
    XRRModeInfo base{};
    char name[] = "DUMMY-preferred-1690x952";
    base.name = name;
    base.nameLength = sizeof(name) - 1;
    base.width = timing.size.width;
    base.height = timing.size.height;
    base.dotClock = timing.Clock() * 10000;
    base.hSyncStart = base.width + timing.h_front;
    base.hSyncEnd = base.hSyncStart + timing.h_sync;
    base.hTotal = base.width + timing.h_blank;
    base.vSyncStart = base.height + timing.v_front;
    base.vSyncEnd = base.vSyncStart + timing.v_sync;
    base.vTotal = base.height + timing.v_blank;
    base.modeFlags = RR_HSyncPositive | RR_VSyncNegative;
    preferred = XRRCreateMode(s.display, s.root, &base);
    Check(preferred != None, "create simulated EDID preferred mode");
    XRRAddOutputMode(s.display, virtual_id, preferred);
    ModeState second;
    second.crtc = info->crtcs[0];
    second.mode = saved.mode;
    second.outputs = {virtual_id};
    Check(SetCrtc(s, second), "simulate hotplug");
    XRRChangeOutputProperty(s.display, virtual_id, XInternAtom(s.display, "EDID", False),
                            XA_INTEGER, 8, PropModeReplace, edid.data(), edid.size());
    Check(!s.trap->SyncAndGetError(), "publish virtual EDID");
  }
  Check(!layout.Discover(evdi::MakeEdid({{1366, 758}}, 2)), "ignore unrelated output");
  Check(layout.Discover(edid), "discover virtual output by EDID");
  for (auto size : {DisplayResolution{1366, 758}, {1472, 926}, {1920, 1080}, {1366, 758}}) {
    Check(layout.Apply({size}), "switch virtual layout");
    Check(layout.Verify(size), "confirm virtual screen");
  }
  Check(!layout.Restored() && layout.Restore() && layout.Restored(), "restore original desktop");
  ExerciseGuard(panel, key, preferred, false);
  Check(layout.Restored(), "guard corrected stale primary after unplug");
  {
    EvdiDisplay display;
    DisplayResolutionChange request{};
    request.display_key = key;
    request.request_id = 1;
    request.resolution = {1200, 800};
    Check(display.Request(panel, request), "no-frame request");
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    auto state = display.Poll();
    while (state == EvdiDisplay::State::waiting && std::chrono::steady_clock::now() < until) {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      state = display.Poll();
    }
    Check(state == EvdiDisplay::State::failed && !display.Output(), "never acknowledge missing frame");
    Check(display.Stop() && layout.Restored(), "restore after first-frame timeout");
  }
  Check(prctl(PR_SET_CHILD_SUBREAPER, 1) == 0, "wait for orphaned display guard");
  const pid_t child = fork();
  Check(child >= 0, "crash test fork");
  if (!child) ExerciseGuard(panel, key, preferred, true);
  int status = 0;
  Check(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status),
        "crash test parent");
  Check(waitpid(-1, &status, 0) > 0 && WIFEXITED(status) && !WEXITSTATUS(status),
        "guard restored desktop after parent exit");
  RandrSession s(RandrAccess::Read);
  auto active = s.GetOutput(panel);
  auto idle = s.GetOutput(virtual_id);
  Check(active && active->crtc == saved.crtc && s.GetCrtc(saved.crtc)->mode == saved.mode &&
        idle && !idle->crtc && XRRGetOutputPrimary(s.display, s.root) == panel, "panel restored");
  for (int i = 0; i < s.resources->nmode; ++i)
    Check(!std::string(s.resources->modes[i].name).starts_with("CrossDesk-EVDI-"), "no stale modes");
  XRRDeleteOutputMode(s.display, virtual_id, preferred);
  XRRDestroyMode(s.display, preferred);
  Check(!s.trap->SyncAndGetError(), "remove simulated preferred mode");
}
}  // namespace

int main(int argc, char** argv) {
  if (argc == 2 && std::string(argv[1]) == kEvdiGuardArgument) {
    DummyConnector driver;
    return evdi::Serve(driver);
  }
  TestMatch();
  TestEdid();
  TestFrames();
  if (argc == 2 && std::string(argv[1]) == "--dummy-layout") TestDummy();
  std::cout << "EVDI tests passed\n";
}
