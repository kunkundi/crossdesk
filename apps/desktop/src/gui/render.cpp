#include "render.h"

#include <memory>

#include "application/gui_application.h"

namespace crossdesk {

Render::Render() : application_(std::make_unique<GuiApplication>()) {}

Render::~Render() = default;

int Render::Run(bool login_launch) { return application_->Run(login_launch); }
#ifdef _WIN32
int Render::RunUnattended(void* stop_event, void* heartbeat) {
  return application_->RunUnattended(stop_event, heartbeat);
}
#endif

} // namespace crossdesk
