/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-10
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _LOCAL_OUTPUT_MUTE_H_
#define _LOCAL_OUTPUT_MUTE_H_

#include <windows.h>
#include <wrl/wrappers/corewrappers.h>

#include <atomic>
#include <thread>

namespace crossdesk {
class LocalOutputMute {
 public:
  ~LocalOutputMute() { Stop(); }
  bool Start();
  void Stop();
  bool IsRunning() const { return running_.load(); }

 private:
  Microsoft::WRL::Wrappers::Event stop_;
  std::thread worker_;
  std::atomic<bool> running_{false};
};
}  // namespace crossdesk

#endif
