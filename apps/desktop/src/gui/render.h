/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-04
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _RENDER_H_
#define _RENDER_H_

#include <memory>
#include <string>

namespace crossdesk {

class ConfigCenter;
class GuiApplication;
class UnattendedPower;
class X11Greeter;

// Stable application-facing facade. The Slint application and feature
// controllers remain private implementation details.
class Render {
public:
  Render();
  explicit Render(std::unique_ptr<ConfigCenter> config);
  ~Render();

  Render(const Render &) = delete;
  Render &operator=(const Render &) = delete;

  int Run(bool login_launch = false, const std::string& shortcut_token = {});
#if defined(__linux__) && !defined(__OHOS__)
  int RunX11Login(const X11Greeter& greeter);
  int ServeX11LoginProfile();
#endif
#ifdef _WIN32
  int RunUnattended(void* stop_event, UnattendedPower& power);
#endif

private:
  std::unique_ptr<GuiApplication> application_;
};

} // namespace crossdesk

#endif
