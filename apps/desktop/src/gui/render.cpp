#include "render.h"

#include <memory>
#include <utility>

#include "application/gui_application.h"

namespace crossdesk {

Render::Render() : Render(nullptr) {}

Render::Render(std::unique_ptr<ConfigCenter> config)
    : application_(std::make_unique<GuiApplication>(std::move(config))) {}

Render::~Render() = default;

int Render::Run(bool login_launch, const std::string& shortcut_token) {
  return application_->Run(login_launch, shortcut_token);
}
#if defined(__linux__) && !defined(__OHOS__)
int Render::RunX11Login(const X11Greeter& greeter) {
  return application_->RunX11Login(greeter);
}
int Render::ServeX11LoginProfile() { return application_->ServeX11LoginProfile(); }
#endif
#ifdef _WIN32
int Render::RunUnattended(void* stop_event, UnattendedPower& power) {
  return application_->RunUnattended(stop_event, power);
}
#endif

} // namespace crossdesk
