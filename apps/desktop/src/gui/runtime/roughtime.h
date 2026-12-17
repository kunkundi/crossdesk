/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-15
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _ROUGHTIME_H_
#define _ROUGHTIME_H_

#include <atomic>
#include <cstdint>
#include <future>

namespace crossdesk {

enum class NetworkTimeStatus { System, Pending, Retry, Ready };

// Called on the GUI or unattended host loop. Network I/O runs off-thread.
class Roughtime {
 public:
  ~Roughtime();
  NetworkTimeStatus Poll(bool enabled);

 private:
  bool active_ = false;
  std::atomic<bool> cancelled_{false};
  std::future<bool> task_;
  int64_t next_ = 0;
  int retry_seconds_ = 5;
};

}  // namespace crossdesk

#endif
