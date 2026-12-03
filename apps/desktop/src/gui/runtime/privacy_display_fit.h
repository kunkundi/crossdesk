#pragma once

#include "common/privacy_display_mode.h"

namespace crossdesk {

// Compare only the display identity and its pixel mode. Window size, backing
// scale transitions and fullscreen state are deliberately absent.
struct ControllerDisplay {
  uintptr_t id = 0;
  DisplayResolution pixels{};
  bool operator==(const ControllerDisplay& other) const {
    return id == other.id && pixels == other.pixels;
  }
};

class PrivacyFitDisplay {
 public:
  bool Ready(const std::string& key, ControllerDisplay screen, uint64_t now) {
    if (key.empty() || !screen.id || !ValidDisplayResolution(screen.pixels)) return false;
    if (key != key_ || !(screen == screen_)) {
      key_ = key;
      screen_ = screen;
      stable_since_ = now;
      waiting_ = true;
    }
    if (!waiting_ || now - stable_since_ < 350) return false;
    waiting_ = false;
    return true;
  }
 private:
  std::string key_;
  ControllerDisplay screen_;
  uint64_t stable_since_ = 0;
  bool waiting_ = false;
};

}  // namespace crossdesk
