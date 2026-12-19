#include "camera_frames.h"
#include "mobile_camera.h"
#include <remote_action.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {
int failures = 0;
void Expect(bool condition, const char* what) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
  }
}

struct FakeClock {
  using time_point = std::chrono::steady_clock::time_point;
  using duration = time_point::duration;
  static inline time_point now_{};
  static time_point now() { return now_; }
  static void Advance(std::chrono::milliseconds delta) { now_ += delta; }
  static void Reset() { now_ = time_point{}; }
};

struct FakeTransport {
  using Peer = int;
  struct State {
    bool fail_control;
    int frame_result;
    std::vector<std::string> controls;
    std::vector<std::string> control_targets;
    std::vector<std::pair<uint32_t, uint32_t>> frames;
    std::vector<size_t> frame_sizes;
    std::vector<std::string> frame_targets;
    std::vector<uint8_t> last_frame;
    State() : fail_control(false), frame_result(0) {}
  };
  static inline State state;
  static void Reset() { state = State{}; }
  static bool SendControl(Peer, const std::string& target, const std::string& message) {
    state.controls.push_back(message);
    state.control_targets.push_back(target);
    return !state.fail_control;
  }
  static int SendFrame(Peer, const std::string& target, const crossdesk::mobile_controller::CameraFrame& frame) {
    state.frames.push_back({frame.width, frame.height});
    state.frame_sizes.push_back(frame.nv12.size());
    state.frame_targets.push_back(target);
    state.last_frame = frame.nv12;
    return state.frame_result;
  }
};

using Frame = crossdesk::mobile_controller::CameraFrame;
using Frames = crossdesk::mobile_controller::CameraFrames;
using Camera = crossdesk::mobile_controller::MobileCamera<Frames, FakeTransport, FakeClock>;

struct Observed {
  uint32_t request;
  bool capturing;
  bool sharing;
  std::string error;
};

std::vector<uint8_t> FrameBytes(uint32_t width, uint32_t height, uint8_t fill) {
  return std::vector<uint8_t>(size_t(width) * height * 3 / 2, fill);
}

crossdesk::RemoteAction Decode(const std::string& message) {
  crossdesk::RemoteAction action{};
  const bool parsed = action.from_json(message);
  Expect(parsed, "control message parses with wire codec");
  Expect(action.type == crossdesk::ControlType::camera_request, "control type is camera_request");
  return action;
}

Camera::Observer Recorder(std::vector<Observed>& events) {
  return [&events](uint32_t request, bool capturing, bool sharing, const char* error) {
    events.push_back({request, capturing, sharing, error ? error : ""});
  };
}

void TestFramesMailbox() {
  Frames frames;
  Frame out;
  std::vector<uint8_t> small = FrameBytes(4, 2, 0x21);
  Expect(!frames.Take(out), "empty mailbox has no frame");
  Expect(!frames.Push(nullptr, small.size(), 4, 2, 1), "reject null data");
  Expect(!frames.Push(small.data(), small.size() - 1, 4, 2, 1), "reject wrong byte count");
  Expect(!frames.Push(small.data(), small.size(), 3, 2, 1), "reject odd width");
  Expect(!frames.Push(small.data(), small.size(), 4, 3, 1), "reject odd height");
  Expect(!frames.Push(small.data(), small.size(), 0, 2, 1), "reject zero width");
  Expect(!frames.Push(small.data(), small.size(), 4098, 2, 1), "reject oversized dimension");
  Expect(!frames.Push(small.data(), 16 * 1024 * 1024 + 1, 4096, 4096, 1), "reject oversized bytes");
  Expect(frames.Push(small.data(), small.size(), 4, 2, 11), "accept valid 4x2 frame");
  std::vector<uint8_t> first = FrameBytes(6, 4, 0x11);
  std::vector<uint8_t> second = FrameBytes(6, 4, 0x22);
  Expect(frames.Push(first.data(), first.size(), 6, 4, 21), "accept first frame");
  Expect(frames.Push(second.data(), second.size(), 6, 4, 22), "accept second frame");
  Expect(frames.Take(out), "take latest frame");
  Expect(out.width == 6 && out.height == 4 && out.captured_us == 22, "take latest metadata");
  Expect(out.nv12 == second, "newest frame overwrote older frame");
  Expect(!frames.Take(out), "take consumes the slot");
  frames.Clear();
  Expect(!frames.Take(out), "clear empties the slot");

  // The capture thread only copies while the consumer swaps out the latest
  // complete frame; no torn frame or backlog is observed.
  std::atomic<bool> stop{false};
  std::atomic<int> produced{0};
  std::thread writer([&] {
    for (int i = 1; i <= 400; ++i) {
      std::vector<uint8_t> bytes = FrameBytes(8, 4, static_cast<uint8_t>(i));
      Expect(frames.Push(bytes.data(), bytes.size(), 8, 4, static_cast<uint64_t>(i)), "concurrent push");
      produced.store(i);
    }
    stop.store(true);
  });
  int taken = 0;
  while (!stop.load()) {
    Frame frame;
    if (frames.Take(frame)) {
      Expect(frame.width == 8 && frame.height == 4, "concurrent metadata");
      Expect(frame.nv12.size() == FrameBytes(8, 4, 0).size(), "concurrent size");
      const uint8_t value = frame.nv12.empty() ? 0 : frame.nv12[0];
      for (uint8_t byte : frame.nv12) {
        if (byte != value) {
          Expect(false, "concurrent frame is consistent");
          break;
        }
      }
      ++taken;
    }
  }
  writer.join();
  Frame last;
  while (frames.Take(last)) ++taken;
  Expect(taken > 0, "consumer observed at least one frame during concurrent pushes");
  Expect(!frames.Take(out) && Frames().Push(small.data(), small.size(), 4, 2, 0), "fresh mailbox independent");
}

void TestStartRequiresReadyBeforeSending() {
  FakeTransport::Reset();
  FakeClock::Reset();
  Camera camera;
  std::vector<Observed> events;
  camera.Start(1, "hostA", 7, Recorder(events));
  Expect(FakeTransport::state.controls.size() == 1, "start sends one camera_request");
  Expect(FakeTransport::state.control_targets[0] == "hostA", "request targets the remote id");
  auto action = Decode(FakeTransport::state.controls[0]);
  Expect(action.camera.request_id == 7, "request id is carried");
  Expect(action.camera.state == crossdesk::CameraState::ready, "request asks host for ready");
  Expect(camera.pending() && camera.request() == 7, "pending with request id");
  Expect(!camera.admitted() && !camera.sharing() && events.empty(), "not capturing or sharing before host reply");
  Expect(camera.pollDelayMs() == 100, "waiting polls slowly");

  std::vector<uint8_t> frame = FrameBytes(640, 480, 0x33);
  Expect(camera.PushFrame(7, frame.data(), frame.size(), 640, 480, 123), "camera may fill mailbox before reply");
  camera.Tick();
  Expect(FakeTransport::state.frames.empty(), "no frame is sent before camera_status ready");

  camera.Reply("hostB", {7, crossdesk::CameraState::ready});
  camera.Reply("hostA", {8, crossdesk::CameraState::ready});
  camera.Reply("hostA", {7, crossdesk::CameraState::busy});
  // The last reply is from the right target/id and is busy: it ends the request.
  camera.Tick();
  Expect(events.size() == 1 && events[0].request == 7 && !events[0].capturing &&
             !events[0].sharing && events[0].error == Camera::kBusyError,
         "busy reply reports busy error");
  Expect(FakeTransport::state.frames.empty(), "busy reply sends no frame");
  Expect(FakeTransport::state.controls.size() == 2, "busy finish sends off request");
  auto off = Decode(FakeTransport::state.controls[1]);
  Expect(off.camera.request_id == 7 && off.camera.state == crossdesk::CameraState::off,
         "terminal cleanup sends camera_request off");
  Expect(!camera.pending() && camera.request() == 0, "busy clears state");

  // Fresh run: wrong target/id replies are ignored, then ready is admitted.
  FakeTransport::Reset();
  FakeClock::Reset();
  events.clear();
  camera.Start(1, "hostA", 8, Recorder(events));
  std::vector<uint8_t> bytes = FrameBytes(640, 480, 0x44);
  camera.Reply("hostB", {8, crossdesk::CameraState::ready});
  camera.Reply("hostA", {7, crossdesk::CameraState::ready});
  camera.Tick();
  Expect(!camera.admitted() && FakeTransport::state.frames.empty() && events.empty(),
         "foreign source or stale id ready is ignored");
  camera.Reply("hostA", {8, crossdesk::CameraState::ready});
  camera.Tick();
  Expect(camera.admitted() && camera.pollDelayMs() == 10, "ready admits capture and switches poll rate");
  Expect(events.size() == 1 && events[0].request == 8 && events[0].capturing && !events[0].sharing &&
             events[0].error.empty(), "ready notifies capturing before any frame");
  Expect(FakeTransport::state.frames.empty(), "ready alone sends no stale frame");
  Expect(camera.PushFrame(8, bytes.data(), bytes.size(), 640, 480, 500), "push accepted while admitted");
  camera.Tick();
  Expect(FakeTransport::state.frames.size() == 1, "tick sends the latest frame");
  Expect(FakeTransport::state.frames[0].first == 640 && FakeTransport::state.frames[0].second == 480,
         "frame dimensions reach transport");
  Expect(FakeTransport::state.frame_sizes[0] == 640u * 480u * 3u / 2u, "frame is packed NV12");
  Expect(FakeTransport::state.frame_targets[0] == "hostA", "frame targets the controller request target");
  Expect(FakeTransport::state.last_frame == bytes, "frame bytes reach transport unchanged");
  Expect(events.size() == 2 && events[1].request == 8 && events[1].capturing && events[1].sharing &&
             events[1].error.empty(), "first sent frame notifies sharing");
  Expect(camera.sharing(), "sharing flag set after first frame");
  camera.Tick();
  Expect(FakeTransport::state.frames.size() == 1, "empty mailbox sends no duplicate frame");
  Expect(events.size() == 2, "sharing notification is emitted once");

  std::vector<uint8_t> newer = FrameBytes(640, 480, 0x55);
  Expect(camera.PushFrame(8, bytes.data(), bytes.size(), 640, 480, 600), "push older frame");
  Expect(camera.PushFrame(8, newer.data(), newer.size(), 640, 480, 601), "push newest frame");
  camera.Tick();
  Expect(FakeTransport::state.frames.size() == 2, "one tick sends one latest frame");
  Expect(FakeTransport::state.last_frame == newer, "single slot keeps only the newest frame");
  Expect(FakeTransport::state.control_targets[0] == "hostA", "control target preserved");

  // Full wire round trip for a status reply.
  crossdesk::RemoteAction status{};
  status.type = crossdesk::ControlType::camera_status;
  status.camera = {8, crossdesk::CameraState::unavailable};
  crossdesk::RemoteAction parsed{};
  Expect(parsed.from_json(status.to_json()), "camera_status serializes");
  Expect(parsed.type == crossdesk::ControlType::camera_status &&
             parsed.camera.request_id == 8 &&
             parsed.camera.state == crossdesk::CameraState::unavailable, "camera_status fields survive");
}

void TestFrameSendFailureAndInvalidPush() {
  FakeTransport::Reset();
  FakeClock::Reset();
  Camera camera;
  std::vector<Observed> events;
  camera.Start(1, "hostA", 9, Recorder(events));
  camera.Reply("hostA", {9, crossdesk::CameraState::ready});
  camera.Tick();
  events.clear();
  Expect(!camera.PushFrame(0, nullptr, 0, 640, 480, 0), "push without request rejected");
  Expect(!camera.PushFrame(8, nullptr, 0, 640, 480, 0), "push with stale request rejected");
  std::vector<uint8_t> odd = FrameBytes(641, 480, 1);
  Expect(!camera.PushFrame(9, odd.data(), odd.size(), 641, 480, 0), "push odd width rejected");
  std::vector<uint8_t> bytes = FrameBytes(640, 480, 0x66);
  Expect(!camera.PushFrame(9, bytes.data(), bytes.size() - 1, 640, 480, 0), "push wrong size rejected");
  FakeTransport::state.frame_result = -1;
  Expect(camera.PushFrame(9, bytes.data(), bytes.size(), 640, 480, 700), "push accepted then send fails");
  camera.Tick();
  Expect(events.size() == 1 && events[0].request == 9 && !events[0].capturing && !events[0].sharing &&
             events[0].error == Camera::kConnectionError, "send failure reports connection error");
  Expect(!camera.pending() && !camera.admitted() && !camera.sharing() && camera.request() == 0,
         "send failure resets state");
  Expect(!camera.PushFrame(9, bytes.data(), bytes.size(), 640, 480, 701), "push rejected after failure");
  Expect(Decode(FakeTransport::state.controls.back()).camera.state == crossdesk::CameraState::off,
         "send failure sends camera_request off");
}

void TestHostRepliesStopCapture() {
  struct Case {
    crossdesk::CameraState state;
    const char* expectedError;
  };
  for (const Case& item : {Case{crossdesk::CameraState::unavailable, Camera::kUnavailableError},
                           Case{crossdesk::CameraState::off, ""}}) {
    FakeTransport::Reset();
    FakeClock::Reset();
    Camera camera;
    std::vector<Observed> events;
    camera.Start(1, "hostA", 11, Recorder(events));
    camera.Reply("hostA", {11, crossdesk::CameraState::ready});
    camera.Tick();
    events.clear();
    std::vector<uint8_t> bytes = FrameBytes(640, 480, 0x77);
    camera.Reply("hostA", {11, crossdesk::CameraState::busy});
    // Only the first status for a request is consumed; busy here terminates.
    (void)bytes;
    camera.Tick();
    Expect(events.size() == 1 && events[0].error == Camera::kBusyError,
           "busy status terminates an admitted camera");
    Expect(!camera.pending(), "busy clears admitted request");

    FakeTransport::Reset();
    FakeClock::Reset();
    events.clear();
    camera.Start(1, "hostA", 12, Recorder(events));
    camera.Reply("hostA", {12, item.state});
    camera.Tick();
    Expect(events.size() == 1 && events[0].request == 12 && !events[0].capturing &&
               !events[0].sharing && events[0].error == item.expectedError,
           "off/unavailable host status terminates with mapped error");
    Expect(!camera.pending() && FakeTransport::state.frames.empty(), "terminal host status never sends frames");
    Expect(FakeTransport::state.controls.size() == 2 &&
               Decode(FakeTransport::state.controls.back()).camera.state == crossdesk::CameraState::off,
           "terminal host status cleans up with off");
  }
}

void TestTimeouts() {
  // Host never answers camera_status ready: reply timeout (15 s).
  FakeTransport::Reset();
  FakeClock::Reset();
  Camera camera;
  std::vector<Observed> events;
  camera.Start(1, "hostA", 20, Recorder(events));
  FakeClock::Advance(std::chrono::milliseconds(14999));
  camera.Tick();
  Expect(camera.pending() && events.empty(), "reply timeout not reached early");
  FakeClock::Advance(std::chrono::milliseconds(1));
  camera.Tick();
  Expect(events.size() == 1 && events[0].request == 20 && events[0].error == Camera::kConnectionError,
         "missing host reply times out as connection error");
  Expect(!camera.pending(), "reply timeout clears state");
  Expect(FakeTransport::state.controls.size() == 2 &&
             Decode(FakeTransport::state.controls.back()).camera.state == crossdesk::CameraState::off,
         "reply timeout sends off");

  // Host admits capture but no frame arrives: first-frame timeout (3 s).
  FakeTransport::Reset();
  FakeClock::Reset();
  events.clear();
  camera.Start(1, "hostA", 21, Recorder(events));
  camera.Reply("hostA", {21, crossdesk::CameraState::ready});
  camera.Tick();
  Expect(camera.admitted() && events.size() == 1, "admitted before frame timeout");
  FakeClock::Advance(std::chrono::milliseconds(2999));
  camera.Tick();
  Expect(camera.pending() && events.size() == 1, "frame timeout not reached early");
  FakeClock::Advance(std::chrono::milliseconds(1));
  camera.Tick();
  Expect(events.size() == 2 && events[1].request == 21 && !events[1].capturing &&
             !events[1].sharing && events[1].error == Camera::kLocalError,
         "missing camera frames time out as local capture error");
  Expect(!camera.pending() && !camera.admitted(), "frame timeout clears state");

  // A frame refreshes the capture deadline.
  FakeTransport::Reset();
  FakeClock::Reset();
  events.clear();
  camera.Start(1, "hostA", 22, Recorder(events));
  camera.Reply("hostA", {22, crossdesk::CameraState::ready});
  camera.Tick();
  FakeClock::Advance(std::chrono::milliseconds(2500));
  std::vector<uint8_t> bytes = FrameBytes(640, 480, 0x12);
  Expect(camera.PushFrame(22, bytes.data(), bytes.size(), 640, 480, 10), "push before deadline");
  camera.Tick();
  FakeClock::Advance(std::chrono::milliseconds(2500));
  camera.Tick();
  Expect(camera.pending() && events.size() == 2 && events[1].sharing, "sent frame extends deadline");
  FakeClock::Advance(std::chrono::milliseconds(500));
  camera.Tick();
  Expect(events.size() == 3 && events[2].error == Camera::kLocalError, "stalled frames eventually time out");
}

void TestStopAndRequestIsolation() {
  FakeTransport::Reset();
  FakeClock::Reset();
  Camera camera;
  std::vector<Observed> events;
  camera.Start(1, "hostA", 30, Recorder(events));
  camera.Reply("hostA", {30, crossdesk::CameraState::ready});
  camera.Tick();
  events.clear();
  std::vector<uint8_t> bytes = FrameBytes(640, 480, 0x88);
  Expect(camera.PushFrame(30, bytes.data(), bytes.size(), 640, 480, 1), "push active frame");
  camera.Stop();
  Expect(!camera.pending() && camera.request() == 0 && events.empty(), "stop is silent and clears state");
  Expect(Decode(FakeTransport::state.controls.back()).camera.request_id == 30 &&
             Decode(FakeTransport::state.controls.back()).camera.state == crossdesk::CameraState::off,
         "stop sends off for the active request");
  Expect(!camera.PushFrame(30, bytes.data(), bytes.size(), 640, 480, 2), "push rejected after stop");
  const size_t sent = FakeTransport::state.frames.size();
  camera.Tick();
  Expect(FakeTransport::state.frames.size() == sent, "stopped camera sends no frames");
  // Late status replies for the stopped request must not revive it.
  camera.Reply("hostA", {30, crossdesk::CameraState::ready});
  camera.Tick();
  Expect(!camera.pending() && !camera.admitted() && events.empty(), "late reply ignored after stop");

  FakeTransport::Reset();
  events.clear();
  camera.Start(1, "hostA", 31, Recorder(events));
  std::vector<uint8_t> fresh = FrameBytes(640, 480, 0x99);
  Expect(camera.PushFrame(31, fresh.data(), fresh.size(), 640, 480, 3), "new request accepts frames after ready");
  camera.Tick();
  Expect(FakeTransport::state.frames.empty(), "new request sends nothing before its ready");
  camera.Reply("hostA", {30, crossdesk::CameraState::ready});
  camera.Tick();
  Expect(!camera.admitted(), "stale request ready ignored for new request");
  camera.Reply("hostA", {31, crossdesk::CameraState::ready});
  camera.Tick();
  Expect(camera.admitted(), "new request admitted by its own ready");
  Expect(FakeTransport::state.frames.size() == 1 && FakeTransport::state.last_frame == fresh,
         "new request sends its own frame");
  // Starting a replacement request stops the previous one and sends off first.
  FakeTransport::Reset();
  events.clear();
  camera.Start(1, "hostA", 32, Recorder(events));
  Expect(FakeTransport::state.controls.size() == 2, "replacement sends off then ready");
  auto first = Decode(FakeTransport::state.controls[0]);
  auto second = Decode(FakeTransport::state.controls[1]);
  Expect(first.camera.request_id == 31 && first.camera.state == crossdesk::CameraState::off,
         "replacement stops old request first");
  Expect(second.camera.request_id == 32 && second.camera.state == crossdesk::CameraState::ready,
         "replacement requests ready with new id");
  Expect(events.empty(), "replacement emits no terminal event for the old request");
}

void TestInvalidStartAndControlFailure() {
  FakeTransport::Reset();
  FakeClock::Reset();
  Camera camera;
  std::vector<Observed> events;
  camera.Start(1, "", 40, Recorder(events));
  Expect(events.size() == 1 && events[0].request == 40 && !events[0].capturing &&
             events[0].error == Camera::kConnectionError, "empty target reports error");
  Expect(!camera.pending() && FakeTransport::state.controls.empty(), "empty target sends nothing");
  events.clear();
  camera.Start(0, "hostA", 41, Recorder(events));
  Expect(events.size() == 1 && events[0].request == 41 && events[0].error == Camera::kConnectionError,
         "null peer reports error");
  Expect(!camera.pending() && FakeTransport::state.controls.empty(), "null peer sends nothing");
  events.clear();
  camera.Start(1, "hostA", 0, Recorder(events));
  Expect(events.size() == 1 && events[0].request == 0 && events[0].error == Camera::kConnectionError,
         "zero request id reports error");
  Expect(!camera.pending() && FakeTransport::state.controls.empty(), "zero request id sends nothing");

  FakeTransport::Reset();
  FakeTransport::state.fail_control = true;
  events.clear();
  camera.Start(1, "hostA", 42, Recorder(events));
  Expect(events.size() == 1 && events[0].request == 42 && events[0].error == Camera::kConnectionError,
         "control send failure reports connection error");
  Expect(!camera.pending() && camera.request() == 0, "control send failure clears state");
}
}  // namespace

int main() {
  TestFramesMailbox();
  TestStartRequiresReadyBeforeSending();
  TestFrameSendFailureAndInvalidPush();
  TestHostRepliesStopCapture();
  TestTimeouts();
  TestStopAndRequestIsolation();
  TestInvalidStartAndControlFailure();
  if (failures) {
    std::fprintf(stderr, "%d camera native checks failed\n", failures);
    return 1;
  }
  std::printf("PASS: camera frame mailbox, MobileCamera protocol/state machine, timeouts and request isolation\n");
  return 0;
}
