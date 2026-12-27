/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-05
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _TRANSFER_NOTIFICATION_STATE_H_
#define _TRANSFER_NOTIFICATION_STATE_H_

#include <algorithm>
#include <cstdint>
#include <map>
#include <string>
#include <utility>

#include "transfer_rate.h"

namespace crossdesk::transfer_notification {

// Files for one device and direction share a queue. Parallel queues finish
// independently, so fast peers cannot shorten the slowest queue's estimate.
class RemainingTime {
 public:
  void Add(const std::string& remote, bool receiving, uint64_t bytes, TransferRates rates = {}) {
    if (!bytes) return;
    stalled_ |= rates.stalled;
    auto& queue = queues_[{remote, receiving}];
    queue.bits += bytes * 8.0;
    queue.bps += rates.eta_bps;
  }

  double Seconds() const {
    if (stalled_) return 0;
    double bits = 0, bps = 0, longest = 0;
    for (const auto& [_, queue] : queues_) {
      bits += queue.bits;
      bps += queue.bps;
      if (queue.bps > 0) longest = std::max(longest, queue.bits / queue.bps);
    }
    // DeskHub may have devices waiting for an available transfer slot.
    return bps > 0 ? std::max(longest, bits / bps) : 0;
  }

 private:
  struct Queue {
    double bits = 0, bps = 0;
  };
  std::map<std::pair<std::string, bool>, Queue> queues_;
  bool stalled_ = false;
};

struct Presentation {
  bool dismissed = false;
  bool result_seen = false;

  bool ShowNotification(bool browser_visible, bool result_presented) {
    // Hiding an active transfer is temporary. A result already presented in
    // the browser must not pop up again when that window closes.
    result_seen = result_seen || result_presented;
    return !dismissed && !result_seen && !browser_visible;
  }
};

}  // namespace crossdesk::transfer_notification

#endif
