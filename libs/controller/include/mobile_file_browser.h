/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-14
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _MOBILE_FILE_BROWSER_H_
#define _MOBILE_FILE_BROWSER_H_

#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace crossdesk::file_transfer { class Session; }

namespace crossdesk::mobile_controller {

// Client side of FileBrowser v1. All calls run on the connection's RTC queue.
// Mobile never serves directory requests or interprets a peer's local paths.
class MobileFileBrowser {
 public:
  using Send = std::function<bool(const std::string&)>;
  using Event = std::function<void(const std::string&)>;
  using Clock = std::chrono::steady_clock;
  MobileFileBrowser(file_transfer::Session& files, Send send, Event event);
  ~MobileFileBrowser();

  void SetSupported(bool supported);
  // The UI supplies a directory and optionally a child folder or selected file names.
  void Command(std::string_view request);
  static bool MayHandle(std::string_view bytes);
  void Handle(std::string_view bytes);
  void Tick(Clock::time_point now = Clock::now());
  void Pause();

 private:
  struct State;
  std::unique_ptr<State> state_;
};

}  // namespace crossdesk::mobile_controller

#endif
