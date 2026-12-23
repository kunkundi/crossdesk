#include "runtime/gui_runtime.h"

namespace crossdesk {

void GuiRuntime::ResetRemoteServiceStatus(RemoteSession& props) {
  const bool interactive = props.connection_status_ == MiniRtcConnectionConnected &&
      props.stream_window_open_ && !props.view_only_ && !props.wall_managed_;
  const auto toolbar = interactive
      ? remote_display_settings_.GetToolbarPreferences(props.device_preference_key_)
      : ToolbarPreferences{};
  props.microphone_restore_pending_ = toolbar.microphone;
  {
    std::lock_guard lock(props.privacy_status_mutex_);
    props.privacy_status_ = {};
    props.privacy_status_received_ = false;
    props.privacy_desktop_available_ = true;
    props.privacy_request_ = {};
    props.privacy_restore_pending_ = toolbar.privacy_screen;
    props.privacy_status_tick_ = 0;
  }
  std::lock_guard lock(props.remote_version_mutex_);
  props.remote_service_available_.reset();
  props.remote_elevated_input_blocked_ = false;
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
  std::lock_guard lock(props.remote_version_mutex_);
  props.remote_service_available_ = status.available;
  props.remote_elevated_input_blocked_ = !status.available && status.elevated_input_blocked;
}

#if !defined(_WIN32)
void GuiRuntime::HandleWindowsServiceIntegration() {}
#endif

}  // namespace crossdesk
