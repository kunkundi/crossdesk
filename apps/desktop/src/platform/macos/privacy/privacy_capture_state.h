/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-13
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */
#ifndef _PRIVACY_CAPTURE_STATE_H_
#define _PRIVACY_CAPTURE_STATE_H_

#include <chrono>
#include <cstdint>
#include <optional>
#include <vector>

namespace crossdesk {
struct MacPrivacyCaptureState {
  uint64_t revision = 0;
  uint64_t applied_revision = 0;
  std::chrono::steady_clock::time_point filter_deadline{};
  std::vector<uint32_t> excluded_windows;
  uint32_t cursor_window = 0;
  uint32_t display_off_target = 0;
  uint32_t follow_target = 0;
  uint32_t expected_display = 0;
  uint64_t requested_at = 0;
  uint64_t frame_revision = 0;
  uint32_t IsolatedTarget() const { return display_off_target ? display_off_target : follow_target; }
};
MacPrivacyCaptureState GetMacPrivacyCaptureState();
void RetryMacPrivacyCoverDiscovery(uint64_t revision, const std::vector<uint32_t>& missing);
std::optional<uint64_t> MacDisplayWindowCaptureRevision(bool privacy_engaged);
void InvalidateMacPrivacyCaptureFilter();
uint64_t RequestMacViewportCapture(uint32_t follow_target, uint32_t expected_display);
void NoteMacViewportFrame(uint64_t revision, uint32_t display, uint64_t display_time);
bool AcknowledgeMacPrivacyCapture(uint64_t revision);
}

#endif
