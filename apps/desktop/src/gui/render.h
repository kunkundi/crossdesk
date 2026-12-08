/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-04
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _RENDER_H_
#define _RENDER_H_

#include <memory>

namespace crossdesk {

class ConfigCenter;
class GuiApplication;
class UnattendedPower;

// Stable application-facing facade. The Slint application and feature
// controllers remain private implementation details.
class Render {
public:
  Render();
  explicit Render(std::unique_ptr<ConfigCenter> config);
  ~Render();

  Render(const Render &) = delete;
  Render &operator=(const Render &) = delete;

  int Run(bool login_launch = false);
#ifdef _WIN32
  int RunUnattended(void* stop_event, UnattendedPower& power);
#endif

private:
  std::unique_ptr<GuiApplication> application_;
};

} // namespace crossdesk

#endif
