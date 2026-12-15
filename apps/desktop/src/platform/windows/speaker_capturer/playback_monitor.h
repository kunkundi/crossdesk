/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-10
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _PLAYBACK_MONITOR_H_
#define _PLAYBACK_MONITOR_H_

#include <windows.h>
#include <wrl/wrappers/corewrappers.h>

#include <atomic>
#include <memory>
#include <thread>

namespace crossdesk {
struct PlaybackChanges;

class PlaybackMonitor {
 public:
  ~PlaybackMonitor() { Stop(); }
  bool Start(bool mute);
  void Stop();
  bool TakeDefaultChange();
  bool IsRunning() const { return running_.load(); }

 private:
  std::shared_ptr<PlaybackChanges> changes_;
  Microsoft::WRL::Wrappers::Event stop_;
  std::thread worker_;
  std::atomic<bool> running_{false};
};
}  // namespace crossdesk

#endif
