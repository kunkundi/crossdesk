#pragma once

#include <Windows.h>
#include <memory>

namespace crossdesk {

enum class PrivacyObservation { isolated, unavailable, different_output, switching };

// A missing source may be a sample from the middle of a mode change. Recheck
// under the fitter's mutex. Any observed extra/different output fails immediately.
template <typename Observe>
PrivacyObservation ObservePrivacyDisplay(HANDLE fit, Observe observe) {
  const auto first = observe();
  if (!fit || first != PrivacyObservation::unavailable) return first;
  const auto wait = WaitForSingleObject(fit, 0);
  if (wait == WAIT_TIMEOUT) return PrivacyObservation::switching;
  if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) return first;
  std::unique_ptr<void, decltype(&ReleaseMutex)> held(fit, ReleaseMutex);
  return observe();
}
}  // namespace crossdesk
