/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-23
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CAPTURE_BACKEND_POLICY_H_
#define _CAPTURE_BACKEND_POLICY_H_

#include <array>
#include <cstdint>

#include "screen_capture_method.h"

namespace crossdesk {

enum class CaptureStallAction { Wait, RefreshDxgi, SwitchBackend };

// A healthy DXGI desktop offers an idle frame every second. Allow two
// missed deliveries, then one refresh interval before changing backends.
// Keep the longer startup allowance for the first frame and other backends.
inline constexpr CaptureStallAction CheckCaptureStall(
    uint64_t now, uint64_t progress, uint64_t last_retry, bool dxgi,
    bool delivered, bool reset_pending) {
  if (!progress || now < progress || now < last_retry)
    return CaptureStallAction::Wait;
  if (dxgi && last_retry && progress <= last_retry)
    return now - last_retry >= 1000 ? CaptureStallAction::SwitchBackend
                                    : CaptureStallAction::Wait;
  if (now - progress < (dxgi && delivered ? 2000u : 3000u) ||
      (last_retry && now - last_retry < 3000))
    return CaptureStallAction::Wait;
  return dxgi && !reset_pending ? CaptureStallAction::RefreshDxgi
                                 : CaptureStallAction::SwitchBackend;
}

inline constexpr std::array<ScreenCaptureMethod, 3> WindowsCaptureBackendOrder(
    bool prefer_gdi = false) {
#ifdef CROSSDESK_WIN7
  // WGC needs Windows 10 1903+ and DXGI Desktop Duplication needs Windows 8+.
  // GDI is the only capture backend available on Windows 7.
  (void)prefer_gdi;
  return {ScreenCaptureMethod::Gdi, ScreenCaptureMethod::Gdi,
          ScreenCaptureMethod::Gdi};
#else
  if (prefer_gdi)
    return {ScreenCaptureMethod::Gdi, ScreenCaptureMethod::Dxgi,
            ScreenCaptureMethod::Wgc};
  return {ScreenCaptureMethod::Dxgi, ScreenCaptureMethod::Wgc,
          ScreenCaptureMethod::Gdi};
#endif
}

}  // namespace crossdesk

#endif
