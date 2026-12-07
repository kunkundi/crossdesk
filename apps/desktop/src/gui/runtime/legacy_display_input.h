/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-07
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _LEGACY_DISPLAY_INPUT_H_
#define _LEGACY_DISPLAY_INPUT_H_

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <string>

#include "minirtc.h"

namespace crossdesk::gui_detail {

// Hosts predating per-packet display targeting inject into their selected
// capture. Serialize selection, mouse and keyboard on one reliable stream.
class LegacyDisplayInput {
 public:
  bool Select(MiniRtcPeerPtr* peer, int slot);
  int Send(MiniRtcPeerPtr* peer, const std::string& payload, bool text, bool hover);
  void Flush(MiniRtcPeerPtr* peer);
  void Reset();
  void DiscardPending() { pending_.clear(); }
  int Target() const { return target_; }
  bool Ready() const { return target_ >= 0 && awaiting_.load() == 0; }

  // Only this method is called on the receive thread.
  void Acknowledge(int64_t request, bool applied);

 private:
  struct Packet {
    std::string payload;
    bool hover;
  };
  int target_ = -1;
  int64_t sequence_ = 1;
  std::atomic<int64_t> awaiting_{0};  // Positive request ID, zero applied, negative failed.
  std::chrono::steady_clock::time_point deadline_{};
  std::deque<Packet> pending_;
};

}  // namespace crossdesk::gui_detail

#endif
