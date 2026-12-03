/*
 * Platform-neutral state tracking for native remote pen input.
 *
 * Controllers send pen *states* (see PenSample in remote_action.h). This file
 * turns consecutive states into an ordered sequence of pointer frames that
 * obey the synthetic pointer rules used by Windows: hover and contact are
 * entered and left through explicit down/up frames, an up frame reuses the
 * last contact position, and a cancel never leaves a contact behind.
 *
 * The pointer-flag sequence follows the publicly documented
 * InjectSyntheticPointerInput/InjectTouchInput contract; the design was
 * informed by Sunshine v0.23.1, but this is an independent implementation.
 */

#ifndef _PEN_INTERACTION_H_
#define _PEN_INTERACTION_H_

#include <remote_action.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace crossdesk {

enum PenFrameFlag : uint32_t {
  pen_frame_in_range = 1u << 0,
  pen_frame_in_contact = 1u << 1,
  pen_frame_down = 1u << 2,
  pen_frame_update = 1u << 3,
  pen_frame_up = 1u << 4,
  pen_frame_canceled = 1u << 5,
};

struct PenFrame {
  // Virtual-desktop pixel position.
  int32_t x = 0;
  int32_t y = 0;
  // 0..1024, only meaningful while in contact.
  uint32_t pressure = 0;
  // Degrees, -90..90. Positive x tilts the cap to the right, positive y
  // tilts it toward the bottom of the screen (toward the user).
  int32_t tilt_x = 0;
  int32_t tilt_y = 0;
  // Barrel roll in whole degrees, 0..359, increasing clockwise when looking
  // down the barrel from the cap toward the tip (same direction as
  // PenSample::roll). Only meaningful when has_rotation is set.
  uint32_t rotation = 0;
  bool has_rotation = false;
  bool barrel = false;
  bool eraser = false;
  uint32_t flags = 0;
};

// Display geometry in virtual-desktop pixels.
struct PenDisplayRect {
  int left = 0;
  int top = 0;
  int width = 0;
  int height = 0;
};

inline constexpr uint32_t kPenMaxPressure = 1024;
// Used when a sender could not measure pressure for a contact sample.
inline constexpr uint32_t kPenDefaultPressure = 512;

inline void PenTilt(float altitude, float azimuth, int32_t& tilt_x,
                    int32_t& tilt_y) {
  tilt_x = 0;
  tilt_y = 0;
  if (!(altitude >= 0) || !(azimuth >= 0)) return;
  constexpr double kPi = 3.14159265358979323846;
  // Angle between the barrel and the surface normal. A barrel lying exactly
  // flat has no meaningful projection, so stay one degree above the surface.
  const double from_normal =
      std::clamp(kPi / 2 - altitude, 0.0, kPi / 2 - kPi / 180);
  const double lean = std::sin(from_normal);
  const double up = std::cos(from_normal);
  const auto degrees = [&](double component) {
    const double value = std::atan2(lean * component, up) * 180.0 / kPi;
    return int32_t(std::lround(std::clamp(value, -90.0, 90.0)));
  };
  tilt_x = degrees(std::cos(azimuth));
  tilt_y = degrees(std::sin(azimuth));
}

// Converts a barrel roll in radians to whole degrees in 0..359, wrapping
// values at or beyond 2pi. Returns false for unknown (negative) or
// non-finite rolls.
inline bool PenRotation(float roll, uint32_t& degrees) {
  degrees = 0;
  if (!(roll >= 0) || !std::isfinite(roll)) return false;
  constexpr double kPi = 3.14159265358979323846;
  const double value = std::fmod(double(roll), 2 * kPi) * 180.0 / kPi;
  degrees = uint32_t(std::lround(value)) % 360;
  return true;
}

inline PenFrame MakePenFrame(const PenSample& sample,
                             const PenDisplayRect& display) {
  PenFrame frame;
  const auto axis = [](float value, int origin, int extent) {
    const double span = std::max(0, extent - 1);
    return int32_t(origin + std::lround(std::clamp(value, 0.0f, 1.0f) * span));
  };
  frame.x = axis(sample.x, display.left, display.width);
  frame.y = axis(sample.y, display.top, display.height);
  if (sample.flags & pen_in_contact) {
    frame.pressure =
        sample.pressure < 0
            ? kPenDefaultPressure
            : uint32_t(std::lround(std::clamp(sample.pressure, 0.0f, 1.0f) *
                                   kPenMaxPressure));
  }
  PenTilt(sample.altitude, sample.azimuth, frame.tilt_x, frame.tilt_y);
  frame.has_rotation = PenRotation(sample.roll, frame.rotation);
  frame.barrel = sample.flags & pen_barrel;
  frame.eraser = sample.flags & pen_eraser;
  return frame;
}

// Tracks the single native pen. Only one controller may own it while it is in
// range so concurrent controllers cannot interleave strokes. Not thread-safe.
class PenInteraction {
 public:
  bool active() const { return state_ != State::out; }
  bool in_contact() const { return state_ == State::contact; }
  const std::string& owner() const { return owner_; }

  // Appends the frames that move the pen from its current state to |sample|.
  // Returns false when another controller owns the pen.
  bool Apply(const std::string& id, const PenSample& sample,
             const PenDisplayRect& display, std::vector<PenFrame>& frames) {
    if (id.empty()) return false;
    if (active() && owner_ != id) return false;
    if (sample.flags & pen_canceled) {
      Cancel(frames);
      return true;
    }
    PenFrame next = MakePenFrame(sample, display);
    const bool contact = sample.flags & pen_in_contact;
    const bool range = sample.flags & pen_in_range;
    owner_ = id;
    switch (state_) {
      case State::out:
        if (!range) {
          owner_.clear();
          return true;
        }
        // Enter range at the target position before touching down so the
        // cursor and hit testing are correct for the first contact.
        Emit(frames, next, pen_frame_in_range | pen_frame_update, true);
        if (contact)
          Emit(frames, next,
               pen_frame_in_range | pen_frame_in_contact | pen_frame_down, true);
        break;
      case State::hover:
        if (!range) {
          Leave(frames);
          return true;
        }
        if (contact)
          Emit(frames, next,
               pen_frame_in_range | pen_frame_in_contact | pen_frame_down, true);
        else
          Emit(frames, next, pen_frame_in_range | pen_frame_update, true);
        break;
      case State::contact:
        if (contact) {
          Emit(frames, next,
               pen_frame_in_range | pen_frame_in_contact | pen_frame_update,
               true);
          break;
        }
        // Lift at the last contact point, then hover at the new position.
        Lift(frames);
        if (range)
          Emit(frames, next, pen_frame_in_range | pen_frame_update, true);
        else
          Leave(frames);
        break;
    }
    state_ = !range ? State::out : contact ? State::contact : State::hover;
    if (state_ == State::out) owner_.clear();
    return true;
  }

  // Re-sends the current state so the OS does not time the interaction out.
  bool Repeat(PenFrame& frame) const {
    if (!active()) return false;
    frame = last_;
    frame.flags = pen_frame_in_range | pen_frame_update |
                  (in_contact() ? uint32_t(pen_frame_in_contact) : 0u);
    return true;
  }

  // Ends any interaction without completing it, for disconnects, timeouts,
  // display switches and injection failures.
  void Cancel(std::vector<PenFrame>& frames) {
    if (state_ == State::contact) {
      Emit(frames, last_, pen_frame_up | pen_frame_canceled, false);
    } else if (state_ == State::hover) {
      Emit(frames, last_, pen_frame_update | pen_frame_canceled, false);
    }
    Reset();
  }

  bool Release(const std::string& id, std::vector<PenFrame>& frames) {
    if (!active() || (!id.empty() && owner_ != id)) return false;
    Cancel(frames);
    return true;
  }

  // Forgets the state without emitting frames, for example when the
  // platform already discarded the interaction.
  void Reset() {
    state_ = State::out;
    owner_.clear();
  }

 private:
  enum class State { out, hover, contact };

  void Emit(std::vector<PenFrame>& frames, PenFrame frame, uint32_t flags,
            bool remember) {
    frame.flags = flags;
    if (!(flags & pen_frame_in_contact)) frame.pressure = 0;
    frames.push_back(frame);
    if (remember) last_ = frame;
  }

  void Lift(std::vector<PenFrame>& frames) {
    PenFrame up = last_;
    up.flags = pen_frame_in_range | pen_frame_up;
    up.pressure = 0;
    frames.push_back(up);
    last_ = up;
  }

  void Leave(std::vector<PenFrame>& frames) {
    PenFrame leave = last_;
    leave.flags = pen_frame_update;
    leave.pressure = 0;
    frames.push_back(leave);
    Reset();
  }

  State state_ = State::out;
  std::string owner_;
  PenFrame last_;
};

// Maps pen states to left-button mouse input where native pen injection is
// unavailable (secure desktops). Not thread-safe.
class PenMouseFallback {
 public:
  explicit PenMouseFallback(bool pressed = false) : pressed_(pressed) {}
  bool pressed() const { return pressed_; }

  void Apply(const PenSample& sample, std::vector<MouseFlag>& flags) {
    const bool contact =
        (sample.flags & pen_in_contact) && !(sample.flags & pen_canceled);
    if (!(sample.flags & pen_in_range) && !pressed_) return;
    if (contact && !pressed_) {
      flags.push_back(MouseFlag::move);
      flags.push_back(MouseFlag::left_down);
    } else if (!contact && pressed_) {
      flags.push_back(MouseFlag::left_up);
    } else {
      flags.push_back(MouseFlag::move);
    }
    pressed_ = contact;
  }

  void Reset() { pressed_ = false; }

 private:
  bool pressed_ = false;
};

}  // namespace crossdesk

#endif
