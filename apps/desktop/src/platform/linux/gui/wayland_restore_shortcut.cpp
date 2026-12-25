#include "features/input/stream_restore_shortcut.h"

#include <X11/Xlib.h>
#include <systemd/sd-bus.h>

#include <chrono>
#include <map>
#include <string_view>

#include "local_shortcuts.h"

namespace crossdesk {

extern std::map<int, int> vkCodeToX11KeySym;

namespace {

constexpr auto kService = "org.freedesktop.portal.Desktop";
constexpr auto kPath = "/org/freedesktop/portal/desktop";
constexpr auto kGlobal = "org.freedesktop.portal.GlobalShortcuts";
constexpr auto kId = "restore";

// Leave the cursor inside the requested variant. The caller consumes just
// this field and returns from the signal handler.
bool FindOption(sd_bus_message* message, std::string_view name, const char* type) {
  if (sd_bus_message_enter_container(message, 'a', "{sv}") <= 0) return false;
  while (sd_bus_message_enter_container(message, 'e', "sv") > 0) {
    const char* key = nullptr;
    if (sd_bus_message_read(message, "s", &key) <= 0) return false;
    if (name == key) return sd_bus_message_enter_container(message, 'v', type) > 0;
    if (sd_bus_message_skip(message, "v") < 0 || sd_bus_message_exit_container(message) < 0)
      return false;
  }
  return false;
}

// Wayland compositors own global shortcuts, even for XWayland windows.
// Use a private connection so closing it also revokes pending requests and
// the session. Never block the UI waiting for a portal permission dialog.
class PortalRestoreShortcut final : public StreamRestoreShortcut {
 public:
  bool Start(int chord, const std::string& label) {
    const auto symbol = vkCodeToX11KeySym.find(chord & shortcuts::kKeyMask);
    if (symbol == vkCodeToX11KeySym.end()) return false;
    const int key = symbol->second;
    const char* name = XKeysymToString(key >= 'A' && key <= 'Z' ? key + ('a' - 'A') : key);
    if (!name) return false;
    if (chord & shortcuts::kCtrl) trigger_ += "CTRL+";
    if (chord & shortcuts::kAlt) trigger_ += "ALT+";
    if (chord & shortcuts::kShift) trigger_ += "SHIFT+";
    if (chord & shortcuts::kMeta) trigger_ += "LOGO+";
    trigger_ += name;
    label_ = label;
    if (sd_bus_open_user(&bus_) < 0) return false;
    return sd_bus_match_signal(bus_, nullptr, kService, nullptr, "org.freedesktop.portal.Request",
                               "Response", Response, this) >= 0 &&
           sd_bus_match_signal(bus_, nullptr, kService, nullptr, "org.freedesktop.portal.Session",
                               "Closed", Closed, this) >= 0 &&
           sd_bus_match_signal(bus_, nullptr, kService, kPath, kGlobal,
                               "Activated", Activated, this) >= 0 &&
           sd_bus_call_method_async(bus_, nullptr, kService, kPath, kGlobal, "CreateSession",
                                    RequestHandle, this, "a{sv}", 2,
                                    "session_handle_token", "s", "restore_session",
                                    "handle_token", "s", "restore_create") >= 0;
  }

  ~PortalRestoreShortcut() override { sd_bus_flush_close_unref(bus_); }

  State Poll() override {
    for (int i = 0; i < 32 && state_ == State::Waiting; ++i) {
      const int result = sd_bus_process(bus_, nullptr);
      if (result < 0) state_ = State::Unavailable;
      if (result <= 0) break;
    }
    if (!bound_ && std::chrono::steady_clock::now() > deadline_) return State::Unavailable;
    return state_;
  }

  std::string ActivationToken() const override { return token_; }

 private:
  static int RequestHandle(sd_bus_message* message, void* data, sd_bus_error*) {
    auto& self = *static_cast<PortalRestoreShortcut*>(data);
    const char* path = nullptr;
    if (sd_bus_message_read(message, "o", &path) > 0)
      self.request_ = path;
    else
      self.state_ = State::Unavailable;
    return 0;
  }

  static int Response(sd_bus_message* message, void* data, sd_bus_error*) {
    auto& self = *static_cast<PortalRestoreShortcut*>(data);
    if (self.request_ != sd_bus_message_get_path(message)) return 0;
    self.request_.clear();
    uint32_t result = 0;
    if (sd_bus_message_read(message, "u", &result) <= 0 || result || !self.Bind(message))
      self.state_ = State::Unavailable;
    return 0;
  }

  bool Bind(sd_bus_message* message) {
    const char* value = nullptr;
    if (session_.empty()) {
      // The portal specifies the session object path as a string variant.
      if (!FindOption(message, "session_handle", "s") ||
          sd_bus_message_read(message, "s", &value) <= 0) return false;
      session_ = value;
      return sd_bus_call_method_async(bus_, nullptr, kService, kPath, kGlobal, "BindShortcuts",
                                      RequestHandle, this, "oa(sa{sv})sa{sv}", session_.c_str(),
                                      1, kId, 2, "description", "s", label_.c_str(),
                                      "preferred_trigger", "s", trigger_.c_str(), "",
                                      1, "handle_token", "s", "restore_bind") >= 0;
    }
    // The user may approve an empty subset of the requested shortcuts.
    bound_ = FindOption(message, "shortcuts", "a(sa{sv})") &&
             sd_bus_message_enter_container(message, 'a', "(sa{sv})") > 0 &&
             sd_bus_message_enter_container(message, 'r', "sa{sv}") > 0 &&
             sd_bus_message_read(message, "s", &value) > 0 && std::string_view(value) == kId;
    return bound_;
  }

  static int Closed(sd_bus_message* message, void* data, sd_bus_error*) {
    auto& self = *static_cast<PortalRestoreShortcut*>(data);
    if (self.session_ == sd_bus_message_get_path(message)) self.state_ = State::Unavailable;
    return 0;
  }

  static int Activated(sd_bus_message* message, void* data, sd_bus_error*) {
    auto& self = *static_cast<PortalRestoreShortcut*>(data);
    const char *path = nullptr, *id = nullptr, *token = nullptr;
    uint64_t timestamp = 0;
    if (!self.bound_ || sd_bus_message_read(message, "ost", &path, &id, &timestamp) <= 0 ||
        self.session_ != path || std::string_view(id) != kId) return 0;
    if (FindOption(message, "activation_token", "s") && sd_bus_message_read(message, "s", &token) > 0)
      self.token_ = token;
    self.state_ = State::Triggered;
    return 0;
  }

  sd_bus* bus_ = nullptr;
  State state_ = State::Waiting;
  bool bound_ = false;
  const std::chrono::steady_clock::time_point deadline_ =
      std::chrono::steady_clock::now() + std::chrono::minutes(2);
  std::string label_, trigger_, request_, session_, token_;
};

}  // namespace

std::unique_ptr<StreamRestoreShortcut> RegisterWaylandRestoreShortcut(
    int chord, const std::string& label) {
  auto shortcut = std::make_unique<PortalRestoreShortcut>();
  if (shortcut->Start(chord, label)) return shortcut;
  return nullptr;
}

}  // namespace crossdesk
