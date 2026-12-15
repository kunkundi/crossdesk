/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-14
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CLIPBOARD_WRITE_RECEIPT_H_
#define _CLIPBOARD_WRITE_RECEIPT_H_

#include <atomic>
#include <chrono>
#include <cstdint>

namespace crossdesk {

// A paste shortcut waits for the remote OS clipboard, not for the first read.
struct ClipboardWriteReceipt {
  enum class State { Pending, Applied, Rejected, TimedOut };
  ClipboardWriteReceipt(uint32_t request, uint64_t revision) : id(request), revision(revision) {}
  const uint32_t id;
  const uint64_t revision;
  std::atomic<State> state{State::Pending};
  std::chrono::steady_clock::time_point query_at =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
};

}  // namespace crossdesk

#endif
