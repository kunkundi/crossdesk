#include "runtime/gui_runtime.h"

namespace crossdesk {

void GuiRuntime::ResetRemoteServiceStatus(RemoteSession& props) {
  {
    std::lock_guard lock(props.privacy_status_mutex_);
    props.privacy_status_ = {};
    props.privacy_status_received_ = false;
    props.privacy_desktop_available_ = true;
    props.privacy_command_pending_ = false;
    props.privacy_status_tick_ = 0;
  }
  props.remote_service_status_received_ = false;
  props.remote_service_available_ = false;
  props.remote_interactive_stage_.clear();
}

void GuiRuntime::ApplyRemoteServiceStatus(RemoteSession& props,
                                          const ServiceStatus& status) {
  const std::string stage = status.interactive_stage;
  const bool blocked = stage == "lock-screen" || stage == "credential-ui" ||
                       stage == "secure-desktop";
  {
    std::lock_guard lock(props.privacy_status_mutex_);
    props.privacy_desktop_available_ = !blocked;
  }
  if (blocked || stage == "user-desktop") {
    std::lock_guard lock(props.display_resolution_mutex_);
    props.display_resolution_.SetDesktopAvailable(!blocked);
  }
  props.remote_service_status_received_ = true;
  props.remote_service_available_ = status.available;
  props.remote_interactive_stage_ = status.interactive_stage;
}

GuiRuntime::RemoteUnlockState GuiRuntime::GetRemoteUnlockState(
    const RemoteSession& props) const {
  if (!props.remote_service_status_received_) {
    return RemoteUnlockState::none;
  }
  if (!props.remote_service_available_) {
    return RemoteUnlockState::service_unavailable;
  }
  if (props.remote_interactive_stage_ == "credential-ui") {
    return RemoteUnlockState::credential_ui;
  }
  if (props.remote_interactive_stage_ == "lock-screen") {
    return RemoteUnlockState::lock_screen;
  }
  if (props.remote_interactive_stage_ == "secure-desktop") {
    return RemoteUnlockState::secure_desktop;
  }
  return RemoteUnlockState::none;
}

#if !defined(_WIN32)
void GuiRuntime::HandleWindowsServiceIntegration() {}
#endif

}  // namespace crossdesk
