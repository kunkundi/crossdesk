#include "pen_controller.h"

#include <algorithm>

#include "interactive_desktop.h"
#include "rd_log.h"
#include "windows_thread_dpi.h"

namespace crossdesk {
namespace {

// Mirrors POINTER_TYPE_INFO, whose SDK declaration depends on NTDDI_VERSION;
// the layout is fixed by the documented ABI.
struct PointerTypeInfo {
  POINTER_INPUT_TYPE type;
  union {
    POINTER_TOUCH_INFO touchInfo;
    POINTER_PEN_INFO penInfo;
  };
};

using CreateDevice = HANDLE(WINAPI*)(POINTER_INPUT_TYPE, ULONG, int);
using InjectInput = BOOL(WINAPI*)(HANDLE, const PointerTypeInfo*, UINT32);
using DestroyDevice = void(WINAPI*)(HANDLE);

constexpr int kPointerFeedbackDefault = 1;
// Windows cancels a synthetic interaction that stops updating for about a
// second, so an active pen is refreshed well within that.
constexpr auto kRepeatInterval = std::chrono::milliseconds(50);
// Controllers refresh an active pen at least every 100 ms. Longer silence
// means the controller vanished; end the stroke instead of leaving ink down.
constexpr auto kInputTimeout = std::chrono::milliseconds(1000);

struct SyntheticPointerApi {
  CreateDevice create = nullptr;
  InjectInput inject = nullptr;
  DestroyDevice destroy = nullptr;

  bool available() const { return create && inject && destroy; }

  static const SyntheticPointerApi& Get() {
    static const SyntheticPointerApi api = [] {
      SyntheticPointerApi result;
      HMODULE user32 = GetModuleHandleW(L"user32.dll");
      if (!user32) return result;
      result.create = reinterpret_cast<CreateDevice>(
          GetProcAddress(user32, "CreateSyntheticPointerDevice"));
      result.inject = reinterpret_cast<InjectInput>(
          GetProcAddress(user32, "InjectSyntheticPointerInput"));
      result.destroy = reinterpret_cast<DestroyDevice>(
          GetProcAddress(user32, "DestroySyntheticPointerDevice"));
      return result;
    }();
    return api;
  }
};

POINTER_FLAGS PointerFlags(uint32_t flags) {
  POINTER_FLAGS result = POINTER_FLAG_NONE;
  if (flags & pen_frame_in_range) result |= POINTER_FLAG_INRANGE;
  if (flags & pen_frame_in_contact) result |= POINTER_FLAG_INCONTACT;
  if (flags & pen_frame_down) result |= POINTER_FLAG_DOWN;
  if (flags & pen_frame_update) result |= POINTER_FLAG_UPDATE;
  if (flags & pen_frame_up) result |= POINTER_FLAG_UP;
  if (flags & pen_frame_canceled) result |= POINTER_FLAG_CANCELED;
  return result;
}

// Hover samples between two hover samples only move the cursor; inject the
// latest one. Every contact sample is kept so strokes retain full detail.
void DropRedundantHover(std::vector<PenFrame>& frames) {
  constexpr uint32_t hover = pen_frame_in_range | pen_frame_update;
  std::vector<PenFrame> kept;
  kept.reserve(frames.size());
  for (std::size_t index = 0; index < frames.size(); ++index) {
    if (frames[index].flags == hover && index + 1 < frames.size() &&
        frames[index + 1].flags == hover)
      continue;
    kept.push_back(frames[index]);
  }
  frames.swap(kept);
}

}  // namespace

bool PlatformPenController::Available() {
  return SyntheticPointerApi::Get().available();
}

PlatformPenController::PlatformPenController()
    : worker_([this] { Run(); }) {}

PlatformPenController::~PlatformPenController() {
  {
    std::lock_guard lock(mutex_);
    stopping_ = true;
  }
  wake_.notify_all();
  worker_.join();
  std::lock_guard lock(mutex_);
  std::vector<PenFrame> frames;
  interaction_.Cancel(frames);
  if (!frames.empty()) InjectLocked(frames);
  DestroyDeviceLocked();
}

PenInputResult PlatformPenController::SendPenInput(
    const std::string& controller_id, const Pen& pen,
    const DisplayInfo& display) {
  if (pen.sample_count == 0 || pen.sample_count > kMaxPenSamples ||
      display.width <= 0 || display.height <= 0)
    return PenInputResult::failed;
  const PenDisplayRect rect{display.left, display.top, display.width,
                            display.height};
  std::unique_lock lock(mutex_);
  std::vector<PenFrame> frames;
  for (std::size_t index = 0; index < pen.sample_count; ++index)
    if (!interaction_.Apply(controller_id, pen.samples[index], rect, frames))
      return PenInputResult::ignored;
  last_input_ = Clock::now();
  if (frames.empty()) return PenInputResult::applied;
  DropRedundantHover(frames);
  const auto result = InjectLocked(frames);
  lock.unlock();
  // Starts the repeat/timeout loop when the pen enters range.
  wake_.notify_all();
  return result;
}

bool PlatformPenController::ReleasePen(const std::string& controller_id) {
  std::lock_guard lock(mutex_);
  std::vector<PenFrame> frames;
  if (!interaction_.Release(controller_id, frames)) return true;
  // Even when the cancel cannot be injected the state is gone: without
  // repeats Windows ends the interaction itself shortly afterwards.
  if (!frames.empty()) InjectLocked(frames);
  return true;
}

PenInputResult PlatformPenController::InjectLocked(
    const std::vector<PenFrame>& frames) {
  const auto& api = SyntheticPointerApi::Get();
  if (!api.available()) return PenInputResult::failed;
  if (!IsCurrentSessionUnlocked()) {
    interaction_.Reset();
    return PenInputResult::desktop_unavailable;
  }
  ScopedInteractiveDesktop desktop;
  if (!desktop.Bind(L"") || !desktop.IsReceivingInput() ||
      _wcsicmp(desktop.name().c_str(), L"Default") != 0) {
    // Lock screens and UAC prompts need the service's mouse path.
    interaction_.Reset();
    return PenInputResult::desktop_unavailable;
  }
  ScopedWindowsPhysicalCoordinates physical_coordinates;
  if (!device_) {
    device_ = api.create(PT_PEN, 1, kPointerFeedbackDefault);
    if (!device_) {
      const DWORD error = GetLastError();
      LOG_WARN("CreateSyntheticPointerDevice(PT_PEN) failed, error={}", error);
      interaction_.Reset();
      return PenInputResult::failed;
    }
    LOG_INFO("Native pen input device created");
  }
  for (const auto& frame : frames) {
    const DWORD error = InjectFrameLocked(frame);
    if (error == ERROR_SUCCESS) continue;
    // The OS may have discarded the interaction (for example on a display
    // change). End what it accepted, then restart from out of range.
    AbortInjectedLocked();
    interaction_.Reset();
    // UIPI blocks input to more privileged windows; the mouse path may
    // still reach them through the service.
    return error == ERROR_ACCESS_DENIED ? PenInputResult::desktop_unavailable
                                        : PenInputResult::failed;
  }
  last_injection_ = Clock::now();
  return PenInputResult::applied;
}

void PlatformPenController::AbortInjectedLocked() {
  if (!injected_active_ || !device_) return;
  PenFrame cancel = injected_;
  cancel.pressure = 0;
  cancel.flags = (injected_.flags & pen_frame_in_contact)
                     ? (pen_frame_up | pen_frame_canceled)
                     : (pen_frame_update | pen_frame_canceled);
  InjectFrameLocked(cancel);
  injected_active_ = false;
}

DWORD PlatformPenController::InjectFrameLocked(const PenFrame& frame) {
  PointerTypeInfo info{};
  info.type = PT_PEN;
  POINTER_PEN_INFO& pen = info.penInfo;
  pen.pointerInfo.pointerType = PT_PEN;
  pen.pointerInfo.pointerFlags = PointerFlags(frame.flags);
  // Synthetic pointer locations are relative to the virtual screen's
  // top-left corner, not the primary display's origin (verified on a host
  // with a display left of the primary one).
  pen.pointerInfo.ptPixelLocation = {
      frame.x - GetSystemMetrics(SM_XVIRTUALSCREEN),
      frame.y - GetSystemMetrics(SM_YVIRTUALSCREEN)};
  // An eraser reports the inverted pen; the eraser flag marks its contact.
  pen.penFlags = (frame.barrel ? PEN_FLAG_BARREL : 0) |
                 (frame.eraser ? PEN_FLAG_INVERTED : 0);
  if (frame.eraser && (frame.flags & pen_frame_in_contact))
    pen.penFlags |= PEN_FLAG_ERASER;
  pen.penMask = PEN_MASK_PRESSURE | PEN_MASK_TILT_X | PEN_MASK_TILT_Y;
  pen.pressure = frame.pressure;
  pen.tiltX = frame.tilt_x;
  pen.tiltY = frame.tilt_y;
  // POINTER_PEN_INFO.rotation is documented as a clockwise twist in 0..359.
  // The sender's roll increases clockwise when looking from the cap toward
  // the tip, which is also how a user looks at a pen held over the screen,
  // so the value is passed through unchanged. The direction has not been
  // verified on hardware yet and may need to be inverted (360 - value).
  // Repeat, cancel and up frames copy the last frame, so they keep its
  // rotation; without a known roll the mask bit stays clear.
  if (frame.has_rotation) {
    pen.penMask |= PEN_MASK_ROTATION;
    pen.rotation = frame.rotation;
  }

  const auto& api = SyntheticPointerApi::Get();
  DWORD error = ERROR_SUCCESS;
  // Injections closer than about 0.1 ms apart report ERROR_NOT_READY; a
  // batched stroke retries the same frame briefly instead of dropping it.
  for (int attempt = 0; attempt < 50; ++attempt) {
    if (api.inject(device_, &info, 1)) {
      injected_ = frame;
      // In range (hovering or touching) until a leave or cancel frame.
      injected_active_ = (frame.flags & pen_frame_in_range) &&
                         !(frame.flags & pen_frame_canceled);
      return ERROR_SUCCESS;
    }
    error = GetLastError();
    if (error != ERROR_NOT_READY) break;
    std::this_thread::yield();
  }
  const ULONGLONG now = GetTickCount64();
  if (last_failure_log_ == 0 || now - last_failure_log_ >= 2000) {
    LOG_WARN("InjectSyntheticPointerInput failed, flags={:#x}, error={}",
             static_cast<unsigned>(pen.pointerInfo.pointerFlags), error);
    last_failure_log_ = now;
  }
  if (error == ERROR_INVALID_HANDLE) {
    DestroyDeviceLocked();
    injected_active_ = false;
  }
  return error != ERROR_SUCCESS ? error : ERROR_GEN_FAILURE;
}

void PlatformPenController::DestroyDeviceLocked() {
  if (!device_) return;
  SyntheticPointerApi::Get().destroy(device_);
  device_ = nullptr;
}

void PlatformPenController::Run() {
  std::unique_lock lock(mutex_);
  while (!stopping_) {
    if (!interaction_.active()) {
      last_injection_ = {};
      wake_.wait(lock, [this] { return stopping_ || interaction_.active(); });
      continue;
    }
    wake_.wait_for(lock, kRepeatInterval);
    if (stopping_ || !interaction_.active()) continue;
    const auto now = Clock::now();
    if (now - last_input_ >= kInputTimeout) {
      LOG_WARN("Remote pen input timed out; ending the active stroke");
      std::vector<PenFrame> frames;
      interaction_.Cancel(frames);
      InjectLocked(frames);
      continue;
    }
    PenFrame frame;
    if (now - last_injection_ >= kRepeatInterval && interaction_.Repeat(frame))
      InjectLocked({frame});
  }
}

}  // namespace crossdesk
