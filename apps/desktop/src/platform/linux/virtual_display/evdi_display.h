/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-24
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _EVDI_DISPLAY_H_
#define _EVDI_DISPLAY_H_

#include <cstdint>
#include <display_resolution.h>

struct _XDisplay;

namespace crossdesk {

inline constexpr char kEvdiGuardArgument[] = "--linux-evdi-guard";
int RunEvdiGuard();

// The helper owns the DRM file and the rollback snapshot. Losing the GUI
// socket (including a SIGKILL) must bring the physical panel back.
class EvdiDisplay {
 public:
  EvdiDisplay() = default;
  ~EvdiDisplay();
  EvdiDisplay(const EvdiDisplay&) = delete;
  EvdiDisplay& operator=(const EvdiDisplay&) = delete;

  static bool Available(_XDisplay* display);
  bool Request(uint32_t source, const DisplayResolutionChange& change, bool extend = false);
  // "unchanged" rejects one resize after revalidating the previous virtual mode.
  enum class State { waiting, ready, unchanged, failed };
  State Poll();
  bool Stop();
  bool Active() const { return socket_ >= 0; }
  uint32_t Output() const { return output_; }

 private:
  int socket_ = -1;
  int child_ = -1;
  uint32_t output_ = 0;
  uint32_t request_ = 0;
  uint64_t heartbeat_ = 0;
};

}  // namespace crossdesk

#endif
