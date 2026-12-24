#include "evdi_frames.h"

#include <poll.h>

#include <cerrno>
#include <chrono>
#include <memory>
#include <new>
#include <system_error>

namespace crossdesk::evdi {
namespace {
constexpr int kBuffer = 1;
constexpr int kMaxSide = 4094;

int64_t Millis() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
}

struct Notifications {
  FrameApi::Mode mode{};
  bool changed = false;
  bool ready = false;
};
}  // namespace

bool FramePump::Start(FrameApi api, Device* device, int fd, const Edid& edid) {
  if (!device || fd < 0 || worker_.joinable()) return false;
  stop_ = false;
  error_ = nullptr;
  frame_.store({});
  last_check_ = Millis();
  try {
    worker_ = std::thread([this, api, device, fd, edid] {
      constexpr uint32_t area = kMaxSide * kMaxSide;
      api.connect(device, edid.data(), edid.size(), area, area * 60);
      const auto* error = Process(api, device, fd);
      // Disconnect also completes a pending vblank if RandR got stuck.
      if (error) error_ = error;
      api.disconnect(device);
    });
  } catch (const std::system_error&) {
    return false;
  }
  return true;
}

void FramePump::Stop() {
  stop_ = true;
  if (worker_.joinable()) worker_.join();
}

const char* FramePump::Check() {
  last_check_ = Millis();
  return error_.load();
}

const char* FramePump::Process(const FrameApi& api, Device* device, int fd) {
  Notifications events;
  FrameApi::Events handlers{};
  handlers.user = &events;
  handlers.mode = [](FrameApi::Mode mode, void* user) {
    auto& events = *static_cast<Notifications*>(user);
    events.mode = mode;
    events.changed = true;
  };
  handlers.ready = [](int id, void* user) {
    if (id == kBuffer) static_cast<Notifications*>(user)->ready = true;
  };

  std::unique_ptr<uint32_t[]> pixels;
  DisplayResolution size{};
  bool pending = false;
  const char* error = nullptr;
  while (!stop_) {
    // A stuck X request must not leave the desktop waiting for DRM's
    // ten-second commit timeout, even if the GUI is blocked in Xlib too.
    if (Millis() - last_check_ > 6000) {
      error = "RandR stopped responding, disconnected EVDI";
      break;
    }
    pollfd event{fd, POLLIN, 0};
    const auto n = poll(&event, 1, pixels && !pending ? 0 : 50);
    if (n < 0 && errno == EINTR) continue;
    if (n < 0 || (event.revents & (POLLERR | POLLHUP | POLLNVAL))) {
      error = "EVDI event descriptor failed";
      break;
    }
    if (event.revents & POLLIN) api.handle_events(device, &handlers);
    if (events.changed) {
      events.changed = false;
      const auto& mode = events.mode;
      if (mode.width <= 0 || mode.height <= 0 || mode.width > kMaxSide ||
          mode.height > kMaxSide || mode.bits != 32) {
        error = "unsupported EVDI scanout dimensions or pixel depth";
        break;
      }
      if (!(size == DisplayResolution{mode.width, mode.height})) {
        frame_.store({});
        if (pixels) api.unregister_buffer(device, kBuffer);
        size = {mode.width, mode.height};
        pixels.reset(new (std::nothrow) uint32_t[size.width * size.height]);
        if (!pixels) {
          error = "cannot allocate EVDI framebuffer";
          break;
        }
        // An outstanding request survives a modeset. Keep its buffer ID
        // and consume the queued update before asking for another one.
        api.register_buffer(device, {kBuffer, pixels.get(), size.width, size.height,
                                     size.width * 4, nullptr, 0});
      }
    }
    if (!pixels) continue;
    if (!pending) {
      events.ready = api.request_update(device, kBuffer);
      pending = true;
    }
    if (!events.ready) continue;
    events.ready = pending = false;
    // libevdi 1.x writes up to MAX_DIRTS (16) regardless of the input count.
    // GRABPIX completes the page flip even though X11 supplies the video.
    FrameApi::Rect rects[16];
    int count = 0;
    api.grab_pixels(device, rects, &count);
    if (count > 0) {
      frame_ = size;
    } else {
      // A grab may race the next modeset. Do not spin on a failed scanout.
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }
  if (pixels) api.unregister_buffer(device, kBuffer);
  return error;
}

}  // namespace crossdesk::evdi
