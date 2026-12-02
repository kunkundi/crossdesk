#include "pen_interaction.h"

#include <cmath>
#include <iostream>
#include <limits>
#include <vector>

namespace {

using namespace crossdesk;

bool Expect(bool condition, const char* message) {
  if (condition) return true;
  std::cerr << message << '\n';
  return false;
}

constexpr float kHalfPi = 1.57079632679f;
constexpr uint32_t kHover = pen_in_range;
constexpr uint32_t kContact = pen_in_range | pen_in_contact;

PenSample Sample(float x, float y, uint32_t flags, float pressure = 0.5f,
                 float roll = -1.0f) {
  return {x, y, pressure, kHalfPi, 0.0f, -1.0f, 0, flags, roll};
}

std::vector<uint32_t> Flags(const std::vector<PenFrame>& frames) {
  std::vector<uint32_t> result;
  for (const auto& frame : frames) result.push_back(frame.flags);
  return result;
}

}  // namespace

int main() {
  bool ok = true;
  const PenDisplayRect display{-1920, 0, 1920, 1080};
  constexpr uint32_t hover = pen_frame_in_range | pen_frame_update;
  constexpr uint32_t down =
      pen_frame_in_range | pen_frame_in_contact | pen_frame_down;
  constexpr uint32_t move =
      pen_frame_in_range | pen_frame_in_contact | pen_frame_update;
  constexpr uint32_t lift = pen_frame_in_range | pen_frame_up;

  // Coordinates map to pixel centres of a display left of the primary one.
  PenFrame corner = MakePenFrame(Sample(1.0f, 1.0f, kContact, 1.0f), display);
  ok &= Expect(corner.x == -1 && corner.y == 1079 && corner.pressure == 1024,
               "pen frame should map to the display's last pixel");
  ok &= Expect(MakePenFrame(Sample(0, 0, kContact, -1), display).pressure ==
                   kPenDefaultPressure &&
                   MakePenFrame(Sample(0, 0, kHover, 1), display).pressure == 0,
               "pressure should default only for unmeasured contact");

  int32_t tx = 0, ty = 0;
  PenTilt(kHalfPi, 0, tx, ty);
  ok &= Expect(tx == 0 && ty == 0, "an upright pen should not tilt");
  PenTilt(kHalfPi / 2, 0, tx, ty);
  ok &= Expect(tx == 45 && ty == 0, "a pen leaning right should tilt +x");
  PenTilt(kHalfPi / 2, kHalfPi, tx, ty);
  ok &= Expect(tx == 0 && ty == 45, "a pen leaning down should tilt +y");
  PenTilt(0.0f, kHalfPi * 2, tx, ty);
  ok &= Expect(tx == -89 && ty == 0, "a flat pen leaning left should tilt nearly -90");
  PenTilt(-1.0f, 0.0f, tx, ty);
  ok &= Expect(tx == 0 && ty == 0, "unknown angles should not tilt");

  // Barrel roll.
  const auto rolled = [&](float roll) {
    return MakePenFrame(Sample(0, 0, kContact, 0.5f, roll), display);
  };
  ok &= Expect(!rolled(-1.0f).has_rotation && rolled(-1.0f).rotation == 0,
               "an unknown roll should not report rotation");
  ok &= Expect(!rolled(std::nanf("")).has_rotation &&
                   !rolled(std::numeric_limits<float>::infinity()).has_rotation,
               "a non-finite roll should not report rotation");
  ok &= Expect(rolled(0.0f).has_rotation && rolled(0.0f).rotation == 0,
               "a zero roll should be 0 degrees");
  ok &= Expect(rolled(kHalfPi).rotation == 90 &&
                   rolled(kHalfPi * 2).rotation == 180 &&
                   rolled(kHalfPi * 3).rotation == 270,
               "quarter turns should map to 90/180/270 degrees");
  ok &= Expect(rolled(kHalfPi * 4).rotation == 0 &&
                   rolled(kHalfPi * 4 - 0.001f).rotation == 0 &&
                   rolled(kHalfPi * 5).rotation == 90 &&
                   rolled(kHalfPi * 8 + kHalfPi * 2).rotation == 180,
               "rolls at or beyond 2pi should wrap into 0..359");
  {
    PenInteraction rolling;
    std::vector<PenFrame> out;
    rolling.Apply("r", Sample(0.5f, 0.5f, kContact, 0.5f, kHalfPi), display, out);
    PenFrame again;
    rolling.Repeat(again);
    ok &= Expect(again.has_rotation && again.rotation == 90,
                 "repeat should keep the last rotation");
    out.clear();
    rolling.Apply("r", Sample(0.5f, 0.5f, kHover, 0.5f, -1.0f), display, out);
    ok &= Expect(out.size() == 2 && out[0].has_rotation &&
                     out[0].rotation == 90 && !out[1].has_rotation,
                 "a lift should keep the contact's rotation");
    out.clear();
    rolling.Apply("r", Sample(0.5f, 0.5f, kContact, 0.5f, kHalfPi * 3), display,
                  out);
    out.clear();
    rolling.Cancel(out);
    ok &= Expect(out.size() == 1 && out[0].has_rotation && out[0].rotation == 270,
                 "a cancel should keep the last rotation");
  }

  // Devices without hover (for example a 2018 iPad Pro) jump straight from
  // out of range to contact and back.
  PenInteraction pen;
  std::vector<PenFrame> frames;
  ok &= Expect(pen.Apply("a", Sample(0.5f, 0.5f, kContact), display, frames) &&
                   Flags(frames) == std::vector<uint32_t>{hover, down} &&
                   frames[0].pressure == 0 && frames[1].pressure == 512,
               "contact from out of range should enter range then touch down");
  frames.clear();
  ok &= Expect(pen.Apply("a", Sample(0.6f, 0.5f, kContact), display, frames) &&
                   Flags(frames) == std::vector<uint32_t>{move},
               "contact motion should update");
  const PenFrame last_contact = frames[0];
  frames.clear();
  ok &= Expect(pen.Apply("a", Sample(0.9f, 0.9f, 0), display, frames) &&
                   Flags(frames) ==
                       std::vector<uint32_t>{lift, pen_frame_update} &&
                   frames[0].x == last_contact.x &&
                   frames[0].y == last_contact.y && !pen.active() &&
                   pen.owner().empty(),
               "lifting out of range should lift at the last contact point");

  // Hover path.
  frames.clear();
  ok &= Expect(pen.Apply("a", Sample(0.1f, 0.1f, kHover), display, frames) &&
                   Flags(frames) == std::vector<uint32_t>{hover},
               "hover should enter range");
  frames.clear();
  pen.Apply("a", Sample(0.1f, 0.1f, kContact), display, frames);
  pen.Apply("a", Sample(0.2f, 0.1f, kHover), display, frames);
  ok &= Expect(Flags(frames) == std::vector<uint32_t>{down, lift, hover} &&
                   pen.active() && !pen.in_contact(),
               "contact to hover should lift then hover");

  // Ownership and cancellation.
  frames.clear();
  ok &= Expect(!pen.Apply("b", Sample(0.5f, 0.5f, kContact), display, frames) &&
                   frames.empty(),
               "another controller must not take an active pen");
  pen.Apply("a", Sample(0.3f, 0.3f, kContact), display, frames);
  frames.clear();
  PenFrame repeat;
  ok &= Expect(pen.Repeat(repeat) && repeat.flags == move &&
                   repeat.pressure == 512,
               "repeat should resend the current contact");
  ok &= Expect(!pen.Release("b", frames) && pen.Release("a", frames) &&
                   Flags(frames) ==
                       std::vector<uint32_t>{pen_frame_up | pen_frame_canceled} &&
                   !pen.active() && !pen.Repeat(repeat),
               "release should cancel only the owner's contact");
  frames.clear();
  ok &= Expect(pen.Apply("b", Sample(0.5f, 0.5f, kHover), display, frames) &&
                   pen.owner() == "b",
               "a released pen should be available to other controllers");
  frames.clear();
  pen.Apply("b", Sample(0.5f, 0.5f, kHover | pen_canceled), display, frames);
  ok &= Expect(Flags(frames) ==
                   std::vector<uint32_t>{pen_frame_update | pen_frame_canceled} &&
                   !pen.active(),
               "a sender cancel should end hover");
  frames.clear();
  ok &= Expect(pen.Apply("b", Sample(0.5f, 0.5f, 0), display, frames) &&
                   frames.empty() && pen.owner().empty(),
               "out-of-range samples without state should emit nothing");

  // Secure desktop fallback.
  PenMouseFallback fallback;
  std::vector<MouseFlag> mouse;
  fallback.Apply(Sample(0, 0, kHover), mouse);
  fallback.Apply(Sample(0, 0, kContact), mouse);
  fallback.Apply(Sample(0, 0, kContact), mouse);
  fallback.Apply(Sample(0, 0, 0), mouse);
  fallback.Apply(Sample(0, 0, 0), mouse);
  ok &= Expect(mouse == std::vector<MouseFlag>{MouseFlag::move, MouseFlag::move,
                                               MouseFlag::left_down,
                                               MouseFlag::move,
                                               MouseFlag::left_up} &&
                   !fallback.pressed(),
               "fallback should map contact to the left button");
  return ok ? 0 : 1;
}
