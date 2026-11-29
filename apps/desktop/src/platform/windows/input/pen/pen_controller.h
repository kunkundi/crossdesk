/*
 * Native Windows Ink pen injection through the synthetic pointer API
 * (CreateSyntheticPointerDevice / InjectSyntheticPointerInput, Windows 10
 * 1809+). The API is resolved at runtime so older systems keep working and
 * simply do not advertise pen support.
 */

#ifndef _WINDOWS_PEN_CONTROLLER_H_
#define _WINDOWS_PEN_CONTROLLER_H_

#include <Windows.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "device_controller.h"
#include "pen_interaction.h"

namespace crossdesk {

class PlatformPenController : public PenController {
 public:
  // Whether this system provides the synthetic pointer API.
  static bool Available();

  PlatformPenController();
  ~PlatformPenController() override;
  PlatformPenController(const PlatformPenController&) = delete;
  PlatformPenController& operator=(const PlatformPenController&) = delete;

  PenInputResult SendPenInput(const std::string& controller_id, const Pen& pen,
                              const DisplayInfo& display) override;
  bool ReleasePen(const std::string& controller_id) override;

 private:
  using Clock = std::chrono::steady_clock;

  PenInputResult InjectLocked(const std::vector<PenFrame>& frames);
  // Returns ERROR_SUCCESS or the injection error.
  DWORD InjectFrameLocked(const PenFrame& frame);
  // Best-effort end of whatever Windows last accepted, after a failure.
  void AbortInjectedLocked();
  void DestroyDeviceLocked();
  void Run();

  std::mutex mutex_;
  std::condition_variable wake_;
  bool stopping_ = false;
  PenInteraction interaction_;
  HANDLE device_ = nullptr;
  // The last frame Windows accepted; it defines the OS-side pen state.
  PenFrame injected_{};
  bool injected_active_ = false;
  Clock::time_point last_input_{};
  Clock::time_point last_injection_{};
  ULONGLONG last_failure_log_ = 0;
  std::thread worker_;
};

}  // namespace crossdesk

#endif
