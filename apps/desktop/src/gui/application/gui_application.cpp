#include "application/gui_application.h"
#include "application/login_launch_policy.h"

#include <SDL3/SDL.h>
#include <display_stream_id.h>
#include <openssl/rand.h>
#include <remote_action.h>
#include <slint.h>
#include <tinyfiledialogs.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <optional>
#include <random>
#include <set>
#include <shared_mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "crossdesk_ui.h"
#include "fa_solid_900.h"
#include "features/about/about_catalog.h"
#include "features/feedback/diagnostic_export.h"
#include "features/file_transfer/transfer_notification_layout.h"
#include "features/file_transfer/transfer_notification_state.h"
#include "features/file_transfer/file_browser_window.h"
#include "features/gallery/gallery_fullscreen_transition.h"
#include "features/gallery/gallery_window_state.h"
#include "features/gallery/gallery_workspace.h"
#include "features/gallery/preview_bandwidth.h"
#include "features/gallery/preview_resolution.h"
#include "features/input/display_drag.h"
#include "features/input/pointer_motion.h"
#include "relative_mouse_motion.h"
#include "features/input/stream_keyboard_focus.h"
#include "features/input/stream_restore_shortcut.h"
#include "drop_directory.h"
#include "filesystem_utf8.h"
#include "keyboard_layout_mode.h"
#include "localization.h"
#include "platform.h"
#ifndef __OHOS__
#include "platform/instance_activation.h"
#endif
#include "platform/native_cursor.h"
#include "platform/video_renderer.h"
#include "rendering/slint_video_presenter.h"
#include "rendering/video_geometry.h"
#include "rendering/video_frame_diagnostics.h"
#include "runtime/privacy_control_state.h"
#include "runtime/display_window_frame.h"
#if _WIN32
#include <windows.h>
#include <GL/gl.h>

#include "platform/path_backend.h"
#include "platform/windows/gui/desktop_shortcut.h"
#include "platform/windows/gui/folder_dialog.h"
#include "platform/windows/gui/slint_backend.h"
#include "platform/windows/gui/session_end_observer.h"
#include "platform/windows/gui/stream_file_drop.h"
#include "platform/windows/gui/stream_fullscreen.h"
#include "platform/windows/gui/stream_titlebar.h"
#include "platform/windows/gui/tray/win_tray.h"
#include "platform/windows/gui/window_fullscreen_shortcut.h"
#include "platform/windows/gui/window_icons.h"
#include "platform/windows/gui/window_taskbar.h"
#include "platform/windows/runtime_daemon.h"
#include "platform/windows/service/autostart_control.h"
#include "platform/windows/service/interactive_desktop.h"
#include "platform/windows/service/unattended_config.h"
#include "platform/windows/speaker_capturer/process_audio_loopback.h"
#elif defined(__APPLE__)
#include <CoreGraphics/CGEventSource.h>

#include "platform/macos/runtime_daemon.h"
#include "platform/macos/gui/tray/mac_tray.h"
#include "platform/macos/gui/video_frame_scheduler.h"
#include "platform/macos/gui/metal_video_renderer.h"
#include "platform/window_drag.h"
#elif defined(__OHOS__)
#include "platform/harmony/harmony_autostart.h"
#include "platform/harmony/gui/tray/harmony_tray.h"
#include "platform/harmony/gui/window_state.h"
#include "tools/file_transfer.h"
#elif (defined(__linux__) && !defined(__OHOS__))
#include <GL/gl.h>
#include <X11/XKBlib.h>
#include <X11/Xatom.h>
#include <X11/Xcursor/Xcursor.h>
#include <X11/Xlib.h>
#include <X11/extensions/Xrandr.h>
#include <unistd.h>

#include "platform/autostart_backend.h"
#include "platform/linux/common/wayland_portal_consent.h"
#include "platform/linux/common/x11_error_trap.h"
#include "platform/linux/gui/cuda_graphics.h"
#include "platform/linux/gui/tray/linux_tray.h"
#include "platform/linux/gui/wayland_activation.h"
#include "platform/linux/headless/headless_console.h"
#include "platform/linux/x11_session.h"
// Xlib defines Status as a macro, which collides with UpdateChecker::Status.
#undef Status
#endif
#include "rd_log.h"
#include "server_window_state.h"
#include "signal_server_settings.h"
#include <minirtc.h>
#include "ui/announcement_text.h"
#include "ui/model_update.h"
#include "ui/progress_text.h"
#include "ui/release_notes_text.h"
#include "ui/ui_localization.h"
#include "ui/ui_theme.h"
#include "update_checker.h"
#if CROSSDESK_HAS_UPDATER
#include "updater/update_controller.h"
#endif
#include "window_geometry.h"
#include "window_presentation.h"
#include "window_work_area.h"

namespace crossdesk {
namespace {

using namespace std::chrono_literals;

#if defined(__linux__) && !defined(__OHOS__)
bool IsInteractiveWaylandDesktop() {
  return IsWaylandSession() && !HeadlessConsole::Instance().active() &&
         !std::getenv("CROSSDESK_HEADLESS_ACTIVE");
}
#endif

std::optional<MouseFlag> PointerButtonFlag(int button, bool down) {
  using Button = slint::PointerEventButton;
  switch (static_cast<Button>(button)) {
    case Button::Left: return down ? MouseFlag::left_down : MouseFlag::left_up;
    case Button::Right: return down ? MouseFlag::right_down : MouseFlag::right_up;
    case Button::Middle: return down ? MouseFlag::middle_down : MouseFlag::middle_up;
    case Button::Back: return down ? MouseFlag::back_down : MouseFlag::back_up;
    case Button::Forward: return down ? MouseFlag::forward_down : MouseFlag::forward_up;
    default: return std::nullopt;  // Other has no unique physical button number.
  }
}

void RequestDisplayKeyFrame(gui_detail::RemoteSession& session, int display) {
  {
    std::lock_guard lock(session.remote_version_mutex_);
    if (session.wayland_share_ended_) return;
  }
  const auto& id = session.lan_session_ ? session.lan_session_->remote_id : session.remote_id_;
  const auto stream = session.displays_.Stream(display);
  if (stream.empty()) return;
  MiniRtcRequestRemoteVideoKeyFrame(session.peer_, id.data(), id.size(), stream.c_str());
}

int PrimaryFrameRefreshTarget(gui_detail::RemoteSession& session, bool expected, bool presented,
                              FirstFrameRetry::Clock::time_point now) {
  using State = gui_detail::RemoteSession::CaptureState;
  if (session.CapturePaused()) return -1;
  if (!expected && session.primary_video_expected_) session.received_display_ = -1;
  session.primary_video_expected_ = expected;
  const auto display = session.display_windows_.Poll(now);
  const bool resuming = session.capture_state_ == State::WaitingForFrame;
  const int target = resuming ? session.capture_display_.load() : display.pending;
  const int slot = target >= 0 ? target : display.current;
  const bool waiting = expected && (resuming || !presented || session.received_display_ != slot);
  return session.first_frame_retry_.Due(waiting, now) ? slot : -1;
}

bool IsPreciseScrollEvent([[maybe_unused]] const slint::Window& window) {
#ifdef __APPLE__
  return window.is_precise_scroll_event();
#else
  return false;
#endif
}

bool SupportsControlHandCursor([[maybe_unused]] const slint::Window& window) {
#if defined(_WIN32)
  return LoadCursorW(nullptr, IDC_HAND) != nullptr;
#elif defined(__linux__) && !defined(__OHOS__)
  // Match winit's pointer aliases, without using any move/grab fallback.
  constexpr const char* names[] = {"pointer", "hand2", "hand1", "hand",
                                  "pointing_hand"};
  if (window.wayland_surface()) {
    const char* theme = std::getenv("XCURSOR_THEME");
    for (const char* name : names) {
      if (auto* images = XcursorLibraryLoadImages(name, theme, 24)) {
        const bool available = images->nimage > 0;
        XcursorImagesDestroy(images);
        if (available) return true;
      }
    }
    return false;
  }
  std::unique_ptr<Display, decltype(&XCloseDisplay)> display{
      XOpenDisplay(nullptr), XCloseDisplay};
  if (!display) return false;
  for (const char* name : names) {
    const Cursor cursor = XcursorLibraryLoadCursor(display.get(), name);
    if (cursor != None) {
      XFreeCursor(display.get(), cursor);
      return true;
    }
  }
  return false;
#else
  // AppKit supplies pointingHandCursor; other adapters resolve pointer.
  return true;
#endif
}

std::optional<std::string> GenerateRandomPassword(std::string_view current) {
  constexpr std::string_view alphabet =
      "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
  constexpr auto unbiased_limit = 256 - 256 % alphabet.size();
  std::string password;
  do {
    password.clear();
    while (password.size() < 6) {
      unsigned char value;
      if (RAND_bytes(&value, sizeof(value)) != 1) {
        return std::nullopt;
      }
      // Reject the incomplete bucket so every character is equally likely.
      if (value < unbiased_limit) {
        password.push_back(alphabet[value % alphabet.size()]);
      }
    }
  } while (password == current ||
           password.find_first_not_of("0123456789") == std::string::npos);
  return password;
}

std::string CreatePasswordChangeRequestId(uint64_t sequence) {
  const auto timestamp = std::chrono::system_clock::now()
                             .time_since_epoch()
                             .count();
  std::random_device random;
  return std::to_string(timestamp) + "-" + std::to_string(random()) + "-" +
         std::to_string(sequence);
}

#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
bool HasNonEmptyEnvironmentVariable(const char* name) {
  const char* value = std::getenv(name);
  return value != nullptr && value[0] != '\0';
}

class ScopedUnsetEnvironmentVariable {
 public:
  explicit ScopedUnsetEnvironmentVariable(const char* name) : name_(name) {
    if (const char* value = std::getenv(name_)) {
      original_value_ = value;
    }
    unsetenv(name_);
  }

  ~ScopedUnsetEnvironmentVariable() {
    if (original_value_) {
      setenv(name_, original_value_->c_str(), 1);
    } else {
      unsetenv(name_);
    }
  }

  ScopedUnsetEnvironmentVariable(const ScopedUnsetEnvironmentVariable&) =
      delete;
  ScopedUnsetEnvironmentVariable& operator=(
      const ScopedUnsetEnvironmentVariable&) = delete;

 private:
  const char* name_;
  std::optional<std::string> original_value_;
};

bool X11SupportsWindowMove(Display* display) {
  if (!display) return false;
  const Atom supported = XInternAtom(display, "_NET_SUPPORTED", True);
  const Atom move_resize = XInternAtom(display, "_NET_WM_MOVERESIZE", True);
  if (supported == None || move_resize == None) return false;

  Atom type = None;
  int format = 0;
  unsigned long count = 0, remaining = 0;
  unsigned char* data = nullptr;
  const int result = XGetWindowProperty(display, DefaultRootWindow(display),
      supported, 0, 1024, False, XA_ATOM, &type, &format, &count, &remaining, &data);
  const auto* atoms = reinterpret_cast<const Atom*>(data);
  const bool found = result == Success && type == XA_ATOM && format == 32 &&
                     atoms && std::find(atoms, atoms + count, move_resize) != atoms + count;
  if (data) XFree(data);
  return found;
}

::Window X11GetActiveWindow(Display* display) {
  if (!display) {
    return 0;
  }

  const ::Window root = DefaultRootWindow(display);
  const Atom active_window_atom =
      XInternAtom(display, "_NET_ACTIVE_WINDOW", True);
  if (active_window_atom != None) {
    Atom actual_type = None;
    int actual_format = 0;
    unsigned long item_count = 0;
    unsigned long bytes_after = 0;
    unsigned char* data = nullptr;
    if (XGetWindowProperty(display, root, active_window_atom, 0, 1, False,
                           XA_WINDOW, &actual_type, &actual_format, &item_count,
                           &bytes_after, &data) == Success &&
        actual_type == XA_WINDOW && actual_format == 32 && item_count == 1 &&
        data) {
      const ::Window active_window = *reinterpret_cast<const ::Window*>(data);
      XFree(data);
      return active_window;
    }
    if (data) {
      XFree(data);
    }
  }

  ::Window focused_window = 0;
  int revert_to = RevertToNone;
  XGetInputFocus(display, &focused_window, &revert_to);
  return focused_window == None || focused_window == PointerRoot
             ? 0
             : focused_window;
}

std::optional<unsigned long> X11GetWindowProcessId(Display* display,
                                                   ::Window x11_window) {
  if (!display || !x11_window) {
    return std::nullopt;
  }

  const Atom process_id_atom = XInternAtom(display, "_NET_WM_PID", True);
  if (process_id_atom == None) {
    return std::nullopt;
  }

  Atom actual_type = None;
  int actual_format = 0;
  unsigned long item_count = 0;
  unsigned long bytes_after = 0;
  unsigned char* data = nullptr;
  const int status = XGetWindowProperty(
      display, x11_window, process_id_atom, 0, 1, False, XA_CARDINAL,
      &actual_type, &actual_format, &item_count, &bytes_after, &data);
  if (status != Success || actual_type != XA_CARDINAL || actual_format != 32 ||
      item_count != 1 || !data) {
    if (data) {
      XFree(data);
    }
    return std::nullopt;
  }

  const auto process_id = *reinterpret_cast<const unsigned long*>(data);
  XFree(data);
  return process_id;
}

bool X11GeometryMatches(const slint::Window& window, int x, int y, int width, int height) {
  const auto position = window.position();
  const auto size = window.size();
  constexpr int kGeometryTolerance = 4;
  return std::abs(x - position.x) <= kGeometryTolerance &&
         std::abs(y - position.y) <= kGeometryTolerance &&
         std::abs(width - static_cast<int>(size.width)) <= kGeometryTolerance &&
         std::abs(height - static_cast<int>(size.height)) <= kGeometryTolerance;
}

bool X11WindowMatches(Display* display, ::Window x11_window,
                      const slint::Window& slint_window) {
  if (!display || !x11_window) {
    return false;
  }

  XWindowAttributes attributes;
  if (!XGetWindowAttributes(display, x11_window, &attributes)) {
    return false;
  }

  int root_x = 0;
  int root_y = 0;
  ::Window child = 0;
  if (!XTranslateCoordinates(display, x11_window, DefaultRootWindow(display), 0,
                             0, &root_x, &root_y, &child)) {
    return false;
  }

  return X11GeometryMatches(slint_window, root_x, root_y, attributes.width, attributes.height);
}

::Window ActiveX11StreamWindow(Display* display, const slint::Window& window) {
  const auto active = X11GetActiveWindow(display);
  if (!X11WindowMatches(display, active, window) ||
      X11GetWindowProcessId(display, active) != static_cast<unsigned long>(getpid()))
    return 0;
  return active;
}

bool X11PointOnDisplay(Display* display, ::Window root, int x, int y) {
  XWindowAttributes bounds{};
  if (!XGetWindowAttributes(display, root, &bounds) ||
      x < 0 || y < 0 || x >= bounds.width || y >= bounds.height) return false;

  // The X screen can include gaps between outputs that have no physical display.
  std::unique_ptr<XRRScreenResources, decltype(&XRRFreeScreenResources)> resources(
      XRRGetScreenResourcesCurrent(display, root), XRRFreeScreenResources);
  if (!resources) return true;
  bool has_active_output = false;
  for (int i = 0; i < resources->ncrtc; ++i) {
    std::unique_ptr<XRRCrtcInfo, decltype(&XRRFreeCrtcInfo)> info(
        XRRGetCrtcInfo(display, resources.get(), resources->crtcs[i]), XRRFreeCrtcInfo);
    if (!info || !info->mode || !info->width || !info->height) continue;
    has_active_output = true;
    if (x >= info->x && y >= info->y &&
        x - info->x < static_cast<int>(info->width) &&
        y - info->y < static_cast<int>(info->height)) return true;
  }
  return !has_active_output;
}

std::string X11WindowTitle(Display* display, ::Window window) {
  if (!display || !window) return {};
  unsigned char* name = nullptr;
  unsigned long length = 0, remaining = 0;
  Atom type = None;
  int format = 0;
  XGetWindowProperty(display, window, XInternAtom(display, "_NET_WM_NAME", False),
                     0, 1024, False, XInternAtom(display, "UTF8_STRING", False),
                     &type, &format, &length, &remaining, &name);
  const std::string title = name && format == 8
      ? std::string(reinterpret_cast<char*>(name), length) : std::string{};
  if (name) XFree(name);
  return title;
}

bool X11ActivateWindow(Display* display, std::string_view title) {
  if (!display) return false;
  Atom type = None;
  int format = 0;
  unsigned long count = 0, remaining = 0;
  unsigned char* data = nullptr;
  const auto root = DefaultRootWindow(display);
  if (XGetWindowProperty(display, root, XInternAtom(display, "_NET_CLIENT_LIST", False),
                         0, 4096, False, XA_WINDOW, &type, &format, &count,
                         &remaining, &data) != Success || !data) {
    if (data) XFree(data);
    return false;
  }
  bool activated = false;
  if (type == XA_WINDOW && format == 32) {
    const auto* windows = reinterpret_cast<const ::Window*>(data);
    for (unsigned long i = 0; i < count; ++i) {
      if (X11GetWindowProcessId(display, windows[i]) !=
          static_cast<unsigned long>(getpid())) continue;
      if (X11WindowTitle(display, windows[i]) != title) continue;
      XEvent event{};
      event.xclient.type = ClientMessage;
      event.xclient.window = windows[i];
      event.xclient.message_type = XInternAtom(display, "_NET_ACTIVE_WINDOW", False);
      event.xclient.format = 32;
      event.xclient.data.l[0] = 1;
      event.xclient.data.l[1] = CurrentTime;
      activated = XSendEvent(display, root, False,
                             SubstructureRedirectMask | SubstructureNotifyMask,
                             &event) != 0;
      XFlush(display);
      break;
    }
  }
  XFree(data);
  return activated;
}

#endif

#if _WIN32
HICON LoadSlintTrayIcon() {
  HMODULE module = GetModuleHandleW(nullptr);
  HICON icon = reinterpret_cast<HICON>(
      LoadImageW(module, L"IDI_ICON1", IMAGE_ICON, 0, 0, LR_DEFAULTSIZE));
  return icon ? icon : LoadIconW(nullptr, IDI_APPLICATION);
}
#endif

slint::SharedString UiText(std::string_view value) {
  return slint::SharedString(value);
}

slint::SharedString LocalDateTime(int64_t seconds) {
  const auto timestamp = static_cast<std::time_t>(seconds);
  std::tm local{};
#ifdef _WIN32
  if (localtime_s(&local, &timestamp) != 0) return {};
#else
  if (!localtime_r(&timestamp, &local)) return {};
#endif
  char date[32]{};
  std::strftime(date, sizeof(date), "%Y-%m-%d %H:%M", &local);
  return UiText(date);
}

std::vector<std::string> ReservedGroupNames(int language) {
  return {localization::Literal("全部设备", language),
          localization::Literal("未分组", language)};
}

const char* GroupNameErrorMessage(gallery::Workspace::GroupNameError error) {
  using Error = gallery::Workspace::GroupNameError;
  switch (error) {
    case Error::kOk: return nullptr;
    case Error::kEmpty: return "请输入分组名称";
    case Error::kTooLong: return "分组名称过长";
    case Error::kReserved: return "不能使用系统保留分组名称";
    case Error::kDuplicate: return "分组名称已存在";
    case Error::kNotFound: return "此分组已更名或删除，请重新选择。";
  }
  return "保存失败，请重试";
}

slint::SharedString TrustFingerprint(std::string fingerprint) {
  for (size_t i = 8; i < fingerprint.size(); i += 9) fingerprint.insert(i, " ");
  return UiText(fingerprint);
}

ui::TrustedDeviceEntry TrustRow(const TrustedDevices::Device& device,
                               const std::string& remote = {}) {
  auto id = device.device_id;
  if (id.rfind("C-", 0) == 0) id.erase(0, 2);
  return {UiText(remote), UiText(device.public_key),
      UiText(device.name.empty() ? id : device.name), UiText(id), {}};
}

void RegisterFontAwesome(slint::Window& window) {
  if (const auto error = window.window_handle().register_font_from_data(
          fa_solid_900_ttf, fa_solid_900_ttf_len)) {
    LOG_ERROR("Failed to register Font Awesome for Slint window: {}",
              error->data());
  }
}

std::string FormatPeerId(const char* id) {
  if (!id) {
    return {};
  }
  std::string compact(id);
  if (compact.size() != 9) {
    return compact;
  }
  compact.insert(3, " ");
  compact.insert(7, " ");
  return compact;
}

std::string FormatRemotePeerIdInput(std::string_view input) {
  std::string digits = gallery::Workspace::NormalizeId(std::string(input));
  digits.erase(std::remove_if(digits.begin(), digits.end(),
                              [](unsigned char c) {
                                return c < '0' || c > '9';
                              }),
               digits.end());
  if (digits.size() > 9) {
    digits.resize(9);
  }
  if (digits.size() > 3) {
    digits.insert(3, " ");
  }
  if (digits.size() > 7) {
    digits.insert(7, " ");
  }
  return digits;
}

std::string CompactPeerId(std::string id) {
  return gallery::Workspace::NormalizeId(id);
}

std::string Trim(std::string value) {
  const auto first =
      std::find_if_not(value.begin(), value.end(),
                       [](unsigned char ch) { return std::isspace(ch) != 0; });
  const auto last =
      std::find_if_not(value.rbegin(), value.rend(), [](unsigned char ch) {
        return std::isspace(ch) != 0;
      }).base();
  if (first >= last) {
    return {};
  }
  return std::string(first, last);
}

std::optional<int> ParsePort(const slint::SharedString& text) {
  const std::string value(text);
  int port = 0;
  const auto [end, error] =
      std::from_chars(value.data(), value.data() + value.size(), port);
  if (error != std::errc{} || end != value.data() + value.size() || port <= 0 ||
      port > 65535) {
    return std::nullopt;
  }
  return port;
}

std::string ConnectionStatusText(MiniRtcConnectionStatus status, int language) {
  switch (status) {
    case MiniRtcConnectionConnected:
      return localization::p2p_connected[language];
    case MiniRtcConnectionConnecting:
      return localization::p2p_connecting[language];
    case MiniRtcConnectionGathering:
      return localization::p2p_gathering[language];
    case MiniRtcConnectionDisconnected:
      return localization::p2p_disconnected[language];
    case MiniRtcConnectionNoSuchTransmissionId:
      return localization::no_such_id[language];
    case MiniRtcConnectionIncorrectPassword:
      return localization::reinput_password[language];
    case MiniRtcConnectionClosed:
      return localization::p2p_closed[language];
    case MiniRtcConnectionRemoteUnavailable:
      return localization::device_offline[language];
    case MiniRtcConnectionProxyRelayUnavailable:
      return localization::proxy_relay_unavailable[language];
    case MiniRtcConnectionFailed:
    default:
      return localization::p2p_failed[language];
  }
}

const char* PlatformLabel(HostPlatform platform) {
  const char* name = "—";
  switch (platform) {
    case HostPlatform::Windows: name = "Windows"; break;
    case HostPlatform::MacOS: name = "macOS"; break;
    case HostPlatform::Linux: name = "Linux"; break;
    case HostPlatform::IOS: name = "iOS"; break;
    case HostPlatform::Android: name = "Android"; break;
    case HostPlatform::HarmonyOS: name = "HarmonyOS"; break;
    default: break;
  }
  return name;
}

std::string PlatformVersion(HostPlatform platform, const std::string& version) {
  const auto* name = PlatformLabel(platform);
  if (platform == HostPlatform::Unknown && version.empty()) return "—";
  return std::string(name) + " / " + (version.empty() ? "—" : version);
}

std::string FormatResolution(int width, int height) {
  return std::to_string(width) + " × " + std::to_string(height);
}

std::string FormatBitrate(uint32_t bits_per_second) {
  char text[48];
  if (bits_per_second < 1000) {
    std::snprintf(text, sizeof(text), "%u bps", bits_per_second);
  } else if (bits_per_second < 1000000) {
    std::snprintf(text, sizeof(text), "%u kbps", bits_per_second / 1000);
  } else {
    std::snprintf(text, sizeof(text), "%.1f Mbps", bits_per_second / 1000000.0);
  }
  return text;
}

std::string FormatLossRate(float loss_rate) {
  if (loss_rate < 0.01f) {
    return "0%";
  }
  char text[24];
  std::snprintf(text, sizeof(text), "%.0f%%", loss_rate * 100.0f);
  return text;
}

uint32_t DecodeFirstUtf8CodePoint(const std::string& text) {
  if (text.empty()) {
    return 0;
  }
  const auto* bytes = reinterpret_cast<const unsigned char*>(text.data());
  if (bytes[0] < 0x80) {
    return bytes[0];
  }
  if ((bytes[0] & 0xE0) == 0xC0 && text.size() >= 2) {
    return ((bytes[0] & 0x1F) << 6) | (bytes[1] & 0x3F);
  }
  if ((bytes[0] & 0xF0) == 0xE0 && text.size() >= 3) {
    return ((bytes[0] & 0x0F) << 12) | ((bytes[1] & 0x3F) << 6) |
           (bytes[2] & 0x3F);
  }
  if ((bytes[0] & 0xF8) == 0xF0 && text.size() >= 4) {
    return ((bytes[0] & 0x07) << 18) | ((bytes[1] & 0x3F) << 12) |
           ((bytes[2] & 0x3F) << 6) | (bytes[3] & 0x3F);
  }
  return 0;
}

int SlintKeyToWindowsVk(const std::string& text) {
  const uint32_t key = DecodeFirstUtf8CodePoint(text);
  if (const int vk = UsTypingKey(key).vk) return vk;
  if (key >= 0xF704 && key <= 0xF71B) {
    return 0x70 + static_cast<int>(key - 0xF704);
  }

  switch (key) {
    case 0x08:
      return 0x08;
    case 0x09:
    case 0x19:
      return 0x09;
    case 0x0A:
    case 0x0D:
      return 0x0D;
    case 0x1B:
      return 0x1B;
    case 0x7F:
      return 0x2E;
    case 0x10:
      return 0xA0;
    case 0x15:
      return 0xA1;
#ifdef __APPLE__
    // Slint reports Command as Control and Control as Meta on macOS.
    // Match native capture before the per-session Ctrl/Command swap.
    case 0x11:
      return 0x5B;
    case 0x16:
      return 0x5C;
    case 0x17:
      return 0xA2;
    case 0x18:
      return 0xA3;
#else
    case 0x11:
      return 0xA2;
    case 0x16:
      return 0xA3;
    case 0x17:
      return 0x5B;
    case 0x18:
      return 0x5C;
#endif
    case 0x12:
      return 0xA4;
#if defined(__linux__) && !defined(__OHOS__)
    case 0xF749:  // Right Alt in the Linux Slint runtime.
#endif
    case 0x13:
      return 0xA5;
    case 0x14:
      return 0x14;
    case 0x20:
      return 0x20;
    case 0xF700:
      return 0x26;
    case 0xF701:
      return 0x28;
    case 0xF702:
      return 0x25;
    case 0xF703:
      return 0x27;
    case 0xF727:
      return 0x2D;
    case 0xF729:
      return 0x24;
    case 0xF72B:
      return 0x23;
    case 0xF72C:
      return 0x21;
    case 0xF72D:
      return 0x22;
    case 0xF72F:
      return 0x91;
    case 0xF730:
      return 0x13;
    case 0xF731:
      return 0x2C;
    case 0xF734:
      return 0xB2;
    case 0xF735:
      return 0x5D;
    case 0xF748:
      return 0xA6;
    default:
      return -1;
  }
}

int WindowShortcut(const std::string& text, bool control, bool alt, bool shift, bool meta) {
  const int vk = SlintKeyToWindowsVk(text);
  if (IsKeyboardModifier(vk)) return 0;
#ifdef __APPLE__
  // Slint calls Command "control" and the physical Control key "meta".
  std::swap(control, meta);
#endif
  const int chord = vk <= 0 || vk > shortcuts::kKeyMask
                        ? -1 : vk | shortcuts::Modifiers(control, alt, shift, meta);
#ifdef __APPLE__
  return MacWindowShortcut(chord);
#else
  return chord;
#endif
}

struct WindowDragState {
  bool active = false;
  bool use_global_pointer = false;
  float pointer_start_x = 0;
  float pointer_start_y = 0;
  float last_local_x = 0;
  float last_local_y = 0;
  float global_to_physical_scale = 1;
  slint::PhysicalPosition window_start;
  slint::PhysicalPosition last_target;
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
  std::unique_ptr<Display, decltype(&XCloseDisplay)> x11_display{nullptr,
                                                              XCloseDisplay};
  slint::Timer pointer_timer;
#endif

  bool ReadGlobalPointer(float* x, float* y) {
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
    const char* driver = SDL_GetCurrentVideoDriver();
    if (driver && std::strcmp(driver, "x11") == 0) {
      // Slint can dispatch motion before SDL pumps its XInput2 events, and
      // pointer warps do not emit raw motion at all. Query X11 directly so
      // dragging never depends on SDL's cached global pointer position.
      if (!x11_display) {
        x11_display.reset(XOpenDisplay(nullptr));
      }
      if (!x11_display) {
        return false;
      }
      ::Window root, child;
      int root_x, root_y, local_x, local_y;
      unsigned int buttons;
      if (!XQueryPointer(x11_display.get(), DefaultRootWindow(x11_display.get()),
                         &root, &child, &root_x, &root_y, &local_x, &local_y,
                         &buttons)) {
        return false;
      }
      *x = static_cast<float>(root_x);
      *y = static_cast<float>(root_y);
      return true;
    }
#endif
    SDL_GetGlobalMouseState(x, y);
    return true;
  }
};

bool CanUseGlobalPointerPosition() {
  const char* driver = SDL_GetCurrentVideoDriver();
  if (driver == nullptr) {
    return false;
  }
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
  // Wayland deliberately does not expose global pointer coordinates or allow
  // clients to position top-level windows.
  return std::strcmp(driver, "wayland") != 0;
#else
  return true;
#endif
}

#ifndef __OHOS__
using ScreenPoint = std::pair<int, int>;

std::optional<ScreenPoint> RemoteFilePoint(gui_detail::RemoteSession& session, VideoPoint position) {
  std::lock_guard lock(session.remote_version_mutex_);
  const int index = session.selected_display_;
  if (index < 0 || index >= static_cast<int>(session.display_info_list_.size())) return {};
  const auto& d = session.display_info_list_[index];
  if (d.width <= 0 || d.height <= 0) return {};
  return ScreenPoint{d.left + std::clamp(static_cast<int>(position.x * d.width), 0, d.width - 1),
                     d.top + std::clamp(static_cast<int>(position.y * d.height), 0, d.height - 1)};
}

struct DragPoint {
  int x, y;
#ifdef __linux__
  ::Window root_child;
#endif
};

std::optional<DragPoint> DragScreenPoint(const slint::Window& window, float x, float y,
                                         [[maybe_unused]] WindowDragState& drag) {
  // Winit can deliver a captured release after CursorLeft with (-1, -1)
  // instead of a final CursorMoved. Never treat that sentinel as a folder.
#if defined(__APPLE__)
  int sx, sy;
  if (MacFileDragScreenPoint(window.appkit_view(), x, y, sx, sy)) return DragPoint{sx, sy};
#elif defined(_WIN32)
  POINT point{std::lround(x * window.scale_factor()), std::lround(y * window.scale_factor())};
  if ((x == -1 && y == -1) ? GetCursorPos(&point) : ClientToScreen(window.win32_hwnd(), &point))
    return DragPoint{point.x, point.y};
#elif defined(__linux__)
  if (window.wayland_surface()) return {};
  auto& display = drag.x11_display;
  if (!display) display.reset(XOpenDisplay(nullptr));
  if (!display) return {};
  int sx, sy;
  ::Window child;
  if (x == -1 && y == -1) {
    ::Window root;
    int local_x, local_y;
    unsigned buttons;
    if (XQueryPointer(display.get(), DefaultRootWindow(display.get()), &root, &child,
                      &sx, &sy, &local_x, &local_y, &buttons)) return DragPoint{sx, sy, child};
    return {};
  }
  ScopedX11ErrorTrap trap(display.get());
  const auto active = ActiveX11StreamWindow(display.get(), window);
  if (active && XTranslateCoordinates(display.get(), active, DefaultRootWindow(display.get()),
      std::lround(x * window.scale_factor()), std::lround(y * window.scale_factor()), &sx, &sy, &child) &&
      !trap.FinishAfterReply())
    return DragPoint{sx, sy, child};
#endif
  return {};
}

// An implicit grab delivers events to the source window even outside it.
// Resolve the topmost native window once per event, including on release.
struct DisplayDragTarget {
  bool external = false;
#if defined(_WIN32)
  HWND top = nullptr;
  POINT client{};
#elif defined(__APPLE__)
  std::int64_t top = 0;
  ScreenPoint screen;
#elif defined(__linux__)
  std::string title;
  int left = 0, top = 0, width = 0, height = 0, local_x = 0, local_y = 0;
#endif

  DisplayDragTarget(DragPoint point, [[maybe_unused]] WindowDragState& drag) {
    const int x = point.x, y = point.y;
#if defined(_WIN32)
    client = {x, y};
    top = GetAncestor(WindowFromPoint(client), GA_ROOT);
    DWORD pid = 0;
    if (top && GetWindowThreadProcessId(top, &pid)) external = pid != GetCurrentProcessId();
    if (top && !external && !ScreenToClient(top, &client)) top = nullptr;
#elif defined(__APPLE__)
    screen = {x, y};
    top = MacDisplayDragWindow(x, y, external);
#elif defined(__linux__)
    auto* display = drag.x11_display.get();
    if (!display || !point.root_child) return;
    ScopedX11ErrorTrap trap(display);
    const auto root = DefaultRootWindow(display);
    // Both screen-coordinate queries already returned the root's child.
    ::Window child = point.root_child;
    while (child) {
      const auto current = child;
      if (!XTranslateCoordinates(display, root, current, x, y, &local_x, &local_y, &child)) break;
      const auto pid = X11GetWindowProcessId(display, current);
      if (!pid) continue;
      external = *pid != static_cast<unsigned long>(getpid());
      XWindowAttributes attributes{};
      if (!external && XGetWindowAttributes(display, current, &attributes)) {
        title = X11WindowTitle(display, current);
        left = x - local_x;
        top = y - local_y;
        width = attributes.width;
        height = attributes.height;
      }
      break;
    }
    if (trap.FinishAfterReply()) {
      external = false;
      width = 0;
    }
#endif
  }

  std::optional<VideoPoint> LocalPoint(const slint::Window& window,
                                       [[maybe_unused]] const slint::SharedString& name) const {
#if defined(_WIN32)
    if (top && top == window.win32_hwnd())
      return VideoPoint{client.x / window.scale_factor(), client.y / window.scale_factor()};
#elif defined(__APPLE__)
    VideoPoint point{};
    if (MacDisplayDragPosition(window.appkit_view(), top, screen.first, screen.second, point.x, point.y))
      return point;
#elif defined(__linux__)
    if (width && !window.wayland_surface() && title == std::string_view(name) &&
        X11GeometryMatches(window, left, top, width, height))
      return VideoPoint{local_x / window.scale_factor(), local_y / window.scale_factor()};
#endif
    return {};
  }
};

std::optional<VideoPoint> FileDropPosition(const slint::Window& window) {
  float x = 0, y = 0;
#if defined(_WIN32)
  POINT point{};
  if (!GetCursorPos(&point) || !ScreenToClient(window.win32_hwnd(), &point)) return {};
  x = point.x / window.scale_factor();
  y = point.y / window.scale_factor();
#elif defined(__APPLE__)
  if (!MacFileDropPosition(window.appkit_view(), x, y)) return {};
#elif defined(__linux__)
  if (window.wayland_surface()) return {};
  std::unique_ptr<Display, decltype(&XCloseDisplay)> display(XOpenDisplay(nullptr), XCloseDisplay);
  if (!display) return {};
  ::Window current = DefaultRootWindow(display.get()), root, child;
  int rx, ry, cx, cy;
  unsigned int buttons;
  for (;;) {
    if (!XQueryPointer(display.get(), current, &root, &child, &rx, &ry, &cx, &cy, &buttons))
      return {};
    if (X11GetWindowProcessId(display.get(), current) == static_cast<unsigned long>(getpid())) break;
    if (!child) return {};
    current = child;
  }
  x = cx / window.scale_factor();
  y = cy / window.scale_factor();
#else
  return {};
#endif
  return VideoPoint{x, y};
}
#endif

#if defined(_WIN32) || defined(__APPLE__)
auto StreamKeyboardTarget(const slint::Window& window, const std::shared_ptr<std::atomic<bool>>& dragging) {
#if defined(_WIN32)
  return [hwnd = window.win32_hwnd(), dragging] {
    if (!hwnd || GetForegroundWindow() != hwnd) return false;
    if (*dragging) {
      // The keyboard hook runs on another thread. Check the source thread's grab.
      GUITHREADINFO info{sizeof(GUITHREADINFO)};
      if (GetGUIThreadInfo(GetWindowThreadProcessId(hwnd, nullptr), &info) && info.hwndCapture == hwnd)
        return true;
    }
    POINT point{};
    return GetCursorPos(&point) && GetAncestor(WindowFromPoint(point), GA_ROOT) == hwnd;
  };
#else
  return [view = window.appkit_view(), dragging] {
    return IsMacStreamKeyboardTarget(view) || (*dragging && IsStreamWindowActive(view) &&
        CGEventSourceButtonState(kCGEventSourceStateCombinedSessionState, kCGMouseButtonLeft));
  };
#endif
}
#endif

std::optional<VideoPoint> StreamPointerPosition(const slint::Window& window) {
#if defined(_WIN32)
  const HWND hwnd = window.win32_hwnd();
  POINT point{};
  if (!hwnd || GetForegroundWindow() != hwnd || !GetCursorPos(&point) ||
      !ScreenToClient(hwnd, &point)) return {};
  const float scale = window.scale_factor();
  return VideoPoint{point.x / scale, point.y / scale};
#elif defined(__APPLE__)
  VideoPoint point{};
  if (GetMacStreamPointerPosition(window.appkit_view(), point.x, point.y)) return point;
  return {};
#elif defined(__linux__) && !defined(__OHOS__)
  if (window.wayland_surface()) return {};
  std::unique_ptr<Display, decltype(&XCloseDisplay)> display(XOpenDisplay(nullptr), XCloseDisplay);
  const auto active = ActiveX11StreamWindow(display.get(), window);
  ::Window root, child;
  int root_x, root_y, client_x, client_y;
  unsigned int buttons;
  if (!active || !XQueryPointer(display.get(), active, &root, &child, &root_x, &root_y,
                               &client_x, &client_y, &buttons)) return {};
  const float scale = window.scale_factor();
  return VideoPoint{client_x / scale, client_y / scale};
#else
  return {};
#endif
}

// Place the native cursor in the stream's client area so Slint hit-tests its
// controls at the same position as the scaled video cursor. A video edge exit
// can also land outside the window if the destination is on a display.
bool PlaceStreamControlPointer(const slint::Window& window, float x, float y,
                               bool edge_exit = false) {
#if defined(_WIN32)
  const HWND hwnd = window.win32_hwnd();
  if (!hwnd || GetForegroundWindow() != hwnd) return false;
  RECT client{};
  POINT current{};
  if (!GetClientRect(hwnd, &client) || IsRectEmpty(&client) || !GetCursorPos(&current) ||
      GetAncestor(WindowFromPoint(current), GA_ROOT) != hwnd ||
      !ScreenToClient(hwnd, &current) || !PtInRect(&client, current)) return false;
  const float scale = window.scale_factor();
  POINT target{std::lround(x * scale), std::lround(y * scale)};
  if (!edge_exit) {
    target.x = std::clamp(target.x, client.left, client.right - 1);
    target.y = std::clamp(target.y, client.top, client.bottom - 1);
  }
  if (!ClientToScreen(hwnd, &target)) return false;
  const bool valid_target = edge_exit ? MonitorFromPoint(target, MONITOR_DEFAULTTONULL) != nullptr
                                     : GetAncestor(WindowFromPoint(target), GA_ROOT) == hwnd;
  return valid_target && SetCursorPos(target.x, target.y) && GetCursorPos(&current) &&
         current.x == target.x && current.y == target.y;
#elif defined(__APPLE__)
  return edge_exit ? PlaceMacStreamEdgePointer(window.appkit_view(), x, y)
                   : PlaceMacStreamControlPointer(window.appkit_view(), x, y);
#elif defined(__linux__) && !defined(__OHOS__)
  if (window.wayland_surface()) return false;
  std::unique_ptr<Display, decltype(&XCloseDisplay)> display(XOpenDisplay(nullptr), XCloseDisplay);
  const auto active = ActiveX11StreamWindow(display.get(), window);
  if (!active) return false;
  const auto size = window.size();
  if (!size.width || !size.height) return false;
  const float scale = window.scale_factor();
  int px = std::lround(x * scale);
  int py = std::lround(y * scale);
  if (edge_exit) {
    const auto screen_root = DefaultRootWindow(display.get());
    int screen_x, screen_y;
    ::Window child;
    if (!XTranslateCoordinates(display.get(), active, screen_root, px, py,
                               &screen_x, &screen_y, &child) ||
        !X11PointOnDisplay(display.get(), screen_root, screen_x, screen_y)) return false;
    XWarpPointer(display.get(), active, screen_root, 0, 0, 0, 0, screen_x, screen_y);
  } else {
    px = std::clamp(px, 0, static_cast<int>(size.width) - 1);
    py = std::clamp(py, 0, static_cast<int>(size.height) - 1);
    XWarpPointer(display.get(), active, active, 0, 0, 0, 0, px, py);
  }
  ::Window root, child;
  int root_x, root_y, client_x, client_y;
  unsigned int buttons;
  return XQueryPointer(display.get(), active, &root, &child, &root_x, &root_y,
                       &client_x, &client_y, &buttons) && client_x == px && client_y == py;
#else
  return false;
#endif
}

int ExtensionSlot(const std::vector<DisplayInfo>& displays) {
  return !displays.empty() && displays.back().name == kCrossDeskVirtualDisplayName
      ? int(displays.size() - 1) : -1;
}

ViewportFollow ControllerViewport(const DisplayResolutionInfo& info) {
#if defined(__APPLE__) || defined(_WIN32) || (defined(__linux__) && !defined(__OHOS__))
  return info.viewport_follow;
#else
  return ViewportFollow::none;
#endif
}

struct ControllerDesktop {
  DisplayResolution mode;
  float scale = 1.0f;
  std::vector<DisplayResolution> viewport_modes;
  int viewport_scale = 0;
};

template <typename Window>
ControllerDesktop ControllerDisplayTarget([[maybe_unused]] const Window& stream,
                                          [[maybe_unused]] bool supports_vdd,
                                          [[maybe_unused]] bool logical_window) {
  ControllerDesktop desktop;
#if defined(__APPLE__) || defined(_WIN32) || (defined(__linux__) && !defined(__OHOS__))
  if (logical_window || supports_vdd) {
    const auto& native = stream.window();
    const float scale = native.scale_factor();
    if (!ValidDesktopScale(scale)) return {};
    const float title_height = [&] {
      if constexpr (requires { stream.get_windowed_titlebar_height(); })
        return stream.get_windowed_titlebar_height();
      else
        return stream.get_video_area_top();
    }();
#ifdef __APPLE__
    if (!MacStreamViewportModes(native.appkit_view(), title_height, logical_window, desktop.viewport_modes)) return {};
#elif defined(_WIN32)
    const auto hwnd = native.win32_hwnd();
    if (!hwnd || IsIconic(hwnd)) return {};
    MONITORINFO monitor{sizeof(MONITORINFO)};
    if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor)) {
      const auto add = [&](RECT area, float title) {
        const float density = logical_window ? 1.0f : scale;
        DisplayResolution mode{int(std::lround((area.right - area.left) / scale * density)) & ~1,
                               int(std::lround(((area.bottom - area.top) / scale - title) * density)) & ~1};
        if (ValidVirtualFollowResolution(mode)) desktop.viewport_modes.push_back(mode);
      };
      add(monitor.rcMonitor, 0);
      add(monitor.rcWork, title_height);
    }
#else
    // The Slint video rectangle works on both X11 and Wayland. Only a
    // Windows VDD needs additional pixel sizes for its initial mode table.
    if (supports_vdd) {
      const auto display = window_work_area::DisplayOf(native);
      const float density = scale / window_work_area::DesktopScale(display, scale);
      SDL_Rect bounds{};
      const auto add = [&](float title) {
        DisplayResolution mode{int(std::lround(bounds.w * density)) & ~1,
                               int(std::lround(bounds.h * density - title * scale)) & ~1};
        if (ValidVirtualFollowResolution(mode) &&
            (desktop.viewport_modes.empty() || desktop.viewport_modes.back() != mode))
          desktop.viewport_modes.push_back(mode);
      };
      if (SDL_GetDisplayBounds(display, &bounds)) add(0);
      if (SDL_GetDisplayUsableBounds(display, &bounds)) add(title_height);
    }
#endif
    // Slint supplies logical lengths. Only Windows VDD expects backing pixels.
    desktop.scale = logical_window ? 1.0f : scale;
    desktop.viewport_scale = logical_window ? (scale >= 1.5f ? 2 : 1) : 0;
    const auto size = [&](float points) {
      return int(std::lround(points * desktop.scale)) & ~1;
    };
    desktop.mode = {size(stream.get_video_area_width()), size(stream.get_video_area_height())};
    if (!ValidVirtualFollowResolution(desktop.mode)) return {};
    if (supports_vdd && desktop.viewport_modes.empty()) desktop.viewport_modes.push_back(desktop.mode);
    return desktop;
  }
#endif
#if defined(__APPLE__)
  // Hosts limited to physical modes should also match the screen containing
  // the fullscreen window. AppKit already excluded the camera housing.
  if (stream.get_fullscreen_enabled()) {
    desktop.scale = stream.window().scale_factor();
    if (!ValidDesktopScale(desktop.scale)) return {};
    desktop.mode = {int(std::lround(stream.get_video_area_width() * desktop.scale)),
                    int(std::lround(stream.get_video_area_height() * desktop.scale))};
  } else {
    desktop.mode = MacPrimaryDesktopResolution(desktop.scale);
  }
  return desktop;
#else
  const auto display = SDL_GetPrimaryDisplay();
  if (!display) return {};
  const auto* mode = SDL_GetCurrentDisplayMode(display);
  if (!mode) return {};
  desktop.mode = {mode->w, mode->h};
#ifdef _WIN32
  const float scale = SDL_GetDisplayContentScale(display);
  if (ValidDesktopScale(scale)) desktop.scale = scale;
#endif
  return desktop;
#endif
}

void SendDisplayResolution(gui_detail::RemoteSession& session, const DisplayResolutionChange& change) {
  RemoteAction action{};
  action.type = ControlType::display_resolution;
  action.resolution_change = change;
  if (!session.displays_.Stamp(action)) return;
  const auto message = action.to_json();
  const int result = MiniRtcSendReliableDataFrame(session.peer_, message.data(), message.size(),
                                                  session.control_data_label_.c_str());
  if (result != 0) {
    LOG_WARN("Display resolution: request={} slot={} send failed, ret={}",
             change.request_id, change.display_id, result);
    std::lock_guard lock(session.display_resolution_mutex_);
    if (auto* display = session.display_resolution_.RequestedDisplay(change))
      display->RetryableFailure(SDL_GetTicks());
  }
}

// The host can confirm a mode before the replacement video reaches this window.
// Keep the notice independent of the request so another resize can start at once.
struct StreamResizeNotice {
  uint32_t request_id = 0;
  uint64_t deadline = 0;
  uint64_t next_check = 0;
  DisplayResolution target;
  bool fresh_frame = false;
  bool native = false;
  std::future<bool> content;
  bool accept_readback = false;

  void ClearFrame() {
    fresh_frame = false;
    // Let an obsolete readback finish off-thread. Destroying a running
    // std::async future here would block the window during the next resize.
    accept_readback = false;
  }

  void Reset(uint32_t id = 0) {
    request_id = id;
    deadline = 0;
    ClearFrame();
  }

  void Sync(const DisplayResolutionState::Display& display, const DisplayResolutionInfo& info,
            uint64_t now) {
    const auto& request = display.requested;
    if (!display.automatic || !display.follow || display.failed || request.display_id != info.display_id)
      return Reset();
    if (display.pending) {
      if (request_id != request.request_id) {
        Reset(request.request_id);
        target = request.resolution;
      }
      return;
    }
    if (!request_id) return;
    if (request_id != request.request_id || info.current != request.resolution ||
        info.virtual_follow != request.virtual_follow) return Reset();
    if (!deadline) {
      deadline = now + 5000;  // Bound the wait for a stalled stream or a genuinely dark desktop.
      next_check = now + 300;
    }
    if (now >= deadline) Reset();
  }

  static bool Matches(DisplayResolution frame, DisplayResolution target) {
    // Retina and bandwidth adaptation change the pixel count. Allow for NV12
    // rounding to an even size when comparing the two aspect ratios.
    return frame.width > 0 && frame.height > 0 &&
           std::abs(int64_t(frame.width) * target.height - int64_t(frame.height) * target.width)
               <= 2LL * std::max(target.width, target.height);
  }

  static bool HasContent(const std::vector<uint8_t>& nv12, DisplayResolution size) {
    if (size.width <= 0 || size.height <= 0 || nv12.size() < size_t(size.width) * size.height)
      return false;
    // A valid capture can still be black during a display handover. Sample
    // the luma plane, allowing for video-range black (16) and codec noise.
    for (int y = 1; y < 32; y += 2)
      for (int x = 1; x < 48; x += 2)
        if (nv12[size_t(y * size.height / 32) * size.width + x * size.width / 48] > 24)
          return true;
    return false;
  }

  void Presented(const SlintVideoPresenter<>::Frame& frame,
                 const SlintVideoPresenter<>::PresentResult& result, bool native_video) {
    // The GL upload acknowledgement can arrive without a new size.
    const DisplayResolution size = result.width > 0 ? DisplayResolution{result.width, result.height}
                                                    : DisplayResolution{frame.width, frame.height};
    native = native_video;
    fresh_frame = Matches(size, target) &&
        (native || (frame.nv12 && HasContent(*frame.nv12, {frame.width, frame.height})));
    if (!fresh_frame) accept_readback = false;
  }

  void CheckFrame(uint64_t now, const std::string& id, const std::shared_ptr<VideoRenderer>& renderer) {
    if (content.valid()) {
      if (content.wait_for(0ms) != std::future_status::ready) return;
      if (content.get() && accept_readback) return Reset();
    }
    if (now < next_check || !fresh_frame) return;
    if (!native) return Reset();
    fresh_frame = false;
    next_check = now + 200;
    accept_readback = true;
    // Never read a native texture back on the UI thread or on every frame.
    content = std::async(std::launch::async, [renderer, id, target = target] {
      std::vector<uint8_t> nv12;
      DisplayResolution size;
      return renderer->CopyLatestNv12(id, &nv12, &size.width, &size.height) &&
             Matches(size, target) && HasContent(nv12, size);
    });
  }
};

#if defined(__OHOS__)
void ConfigureHarmonyStreamTitlebar(const auto& component) {
  const auto weak = slint::ComponentWeakHandle(component);
  SetHarmonyTitlebarOverlay(component->window(), {
      .layout = [weak]() -> HarmonyTitlebarOverlay::Layout {
        auto window = weak.lock();
        if (!window) return {};
        return {(*window)->get_windows_tabs_width(), (*window)->get_video_area_top(),
                (*window)->template global<ui::UiTheme>().get_dark()};
      },
      .resize = [weak](float height, float buttons_width) {
        if (auto window = weak.lock()) {
          (*window)->set_client_titlebar_height(height);
          (*window)->set_native_buttons_width(buttons_width);
        }
      }});
}
#endif

template <typename Component>
bool PositionWindowAtCenter(const Component& component, const slint::Window& anchor,
                            window_work_area::WindowFit& fit, float width, float height) {
  const auto display = window_work_area::DisplayOf(anchor);
  const auto area = window_work_area::Query(display, anchor.scale_factor());
  if (!area) {
#if defined(_WIN32)
    return CenterWindowOnMonitor(component->window(), anchor, width, height);
#else
    return false;
#endif
  }
  fit.Remember(display, *area);
  fit.Fit(component, *area, {width, height}, &anchor);
  return window_work_area::CanPosition(component->window());
}

// A paused title-bar drag can span several work-area checks. Leave the frame
// and the saved normal size alone until the native move/resize loop exits.
template <typename Component>
bool UpdateStreamWindowFit(const Component& component, window_work_area::WindowFit& fit,
                           std::optional<window_work_area::Size> preferred = std::nullopt) {
  bool move_finished = false;
#if defined(_WIN32)
  const auto move = PollWindowsStreamMove(component);
  if (move == WindowsStreamMove::Active) return false;
  move_finished = move != WindowsStreamMove::Idle;
  // A border resize that crosses monitors takes precedence over the saved size.
  if (move == WindowsStreamMove::Resized) preferred.reset();
#endif
  const auto& window = component->window();
  if (const auto area = fit.Changed(window, move_finished)) {
    fit.Fit(component, *area, preferred ? *preferred : window_work_area::CurrentSize(window));
  }
  return true;
}

bool CanDragDisplayTabs([[maybe_unused]] const slint::Window& window) {
#if defined(__OHOS__)
  return false;
#else
  return CanUseGlobalPointerPosition() && window_work_area::CanPosition(window);
#endif
}

SDL_DisplayID PickAlternateDisplay(const slint::Window& anchor) {
  if (!CanDragDisplayTabs(anchor)) return 0;
  const auto current = window_work_area::DisplayOf(anchor);
  int count = 0;
  auto* displays = SDL_GetDisplays(&count);
  SDL_DisplayID alternate = 0;
  for (int i = 0; displays && i < count; ++i) {
    if (displays[i] && displays[i] != current) {
      alternate = displays[i];
      break;
    }
  }
  SDL_free(displays);
  return alternate;
}

#if defined(__APPLE__)
template <typename Component>
MacTabPointer NativeTabPointer(const Component& component) {
  return [weak = slint::ComponentWeakHandle(component)](
      int tab, MacTabEvent event, float x, float y, bool inside) {
    auto window = weak.lock();
    if (!window) return false;
    using Kind = slint::PointerEventKind;
    const auto kind = event == MacTabEvent::Down ? Kind::Down :
                      event == MacTabEvent::Move ? Kind::Move :
                      event == MacTabEvent::Up ? Kind::Up : Kind::Cancel;
    (*window)->invoke_tab_pointer(tab, kind, x, y, inside);
    return (*window)->get_tab_dragging();
  };
}
#endif

// SDL display bounds use desktop coordinates (points on macOS).
struct TabPointer {
  SDL_Point point{};
  bool over_window = false;
  bool over_titlebar = false;
};

std::optional<TabPointer> ReadTabPointer(const ui::StreamWindow& stream,
                                        [[maybe_unused]] WindowDragState& drag) {
  const auto& window = stream.window();
  if (!CanDragDisplayTabs(window)) return {};
  TabPointer result;
  auto& point = result.point;
#if defined(__APPLE__)
  if (!MacFileDragScreenPoint(window.appkit_view(), -1, -1, point.x, point.y)) return {};
  const auto hit = MacDisplayTabHit(window.appkit_view(), point.x, point.y,
                                    stream.get_windowed_titlebar_height());
  result.over_window = hit != MacTabHit::Outside;
  result.over_titlebar = hit == MacTabHit::Titlebar;
#elif defined(_WIN32)
  POINT cursor{};
  if (!GetCursorPos(&cursor)) return {};
  point = {static_cast<int>(cursor.x), static_cast<int>(cursor.y)};
  const HWND hwnd = window.win32_hwnd();
  result.over_window = hwnd && GetAncestor(WindowFromPoint(cursor), GA_ROOT) == hwnd;
  result.over_titlebar = result.over_window && ScreenToClient(hwnd, &cursor) &&
      cursor.y < stream.get_windowed_titlebar_height() * window.scale_factor();
#else
  float x, y;
  if (!drag.ReadGlobalPointer(&x, &y)) return {};
  point = {int(std::lround(x)), int(std::lround(y))};
  const auto pos = window.position();
  const auto size = window.size();
  result.over_window = point.x >= pos.x && point.x < pos.x + int(size.width) &&
                       point.y >= pos.y && point.y < pos.y + int(size.height);
#if defined(__linux__) && !defined(__OHOS__)
  // An overlapping pop-out (or another app) must not count as the main window.
  if (result.over_window && drag.x11_display) {
    auto* display = drag.x11_display.get();
    const auto root = DefaultRootWindow(display);
    ::Window child = root;
    result.over_window = false;
    while (child) {
      const auto current = child;
      int local_x, local_y;
      if (!XTranslateCoordinates(display, root, current, point.x, point.y,
                                 &local_x, &local_y, &child)) break;
      if (current != root && X11GetWindowProcessId(display, current) == static_cast<unsigned long>(getpid())) {
        result.over_window = X11WindowTitle(display, current) == std::string(stream.get_session_title());
        break;
      }
    }
  }
#endif
  result.over_titlebar = result.over_window &&
      point.y < pos.y + stream.get_windowed_titlebar_height() * window.scale_factor();
#endif
  return result;
}

template <typename WindowHandle>
void DragWindow(WindowHandle& component, int phase, float mouse_x,
                float mouse_y, WindowDragState& state) {
  if (phase == 1) {
#if defined(__APPLE__)
    // Let AppKit run the native move loop. This preserves macOS window
    // snapping, Spaces, multi-display, and high-DPI behavior without manually
    // updating the window position for every pointer event.
    if (!StartNativeWindowDrag()) {
      LOG_WARN("Unable to start native macOS window drag");
    }
    state.active = false;
    return;
#endif
    auto& window = component->window();
    state.active = true;
    state.last_local_x = mouse_x;
    state.last_local_y = mouse_y;
    state.window_start = window.position();
    state.last_target = state.window_start;
    state.use_global_pointer =
        CanUseGlobalPointerPosition() &&
        state.ReadGlobalPointer(&state.pointer_start_x, &state.pointer_start_y);
    if (state.use_global_pointer) {
#if defined(__APPLE__)
      // Cocoa reports global pointer positions in logical screen points,
      // while Slint/winit accepts physical window positions.
      state.global_to_physical_scale = window.scale_factor();
#else
      state.global_to_physical_scale = 1.0f;
#endif
    }
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
    if (state.use_global_pointer && state.x11_display) {
      // Moving the window can leave consecutive pointer events at identical
      // local coordinates, so Slint need not emit another TouchArea::moved.
      // Follow the global pointer throughout the drag, including those moves.
      state.pointer_timer.start(
          slint::TimerMode::Repeated, std::chrono::milliseconds(16),
          [weak = slint::ComponentWeakHandle(component), &state] {
            if (auto window = weak.lock()) {
              DragWindow(*window, 2, 0, 0, state);
            } else {
              state.active = false;
              state.pointer_timer.stop();
            }
          });
    }
#endif
    return;
  }
  if (phase == 0) {
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
    state.pointer_timer.stop();
    if (state.use_global_pointer && state.x11_display) {
      DragWindow(component, 2, mouse_x, mouse_y, state);
    }
#endif
    state.active = false;
    return;
  }
  if (!state.active || phase != 2) {
    return;
  }

  auto& window = component->window();
  if (state.use_global_pointer) {
    float pointer_x = 0;
    float pointer_y = 0;
    if (!state.ReadGlobalPointer(&pointer_x, &pointer_y)) {
      return;
    }
    const int delta_x = static_cast<int>(std::lround(
        (pointer_x - state.pointer_start_x) * state.global_to_physical_scale));
    const int delta_y = static_cast<int>(std::lround(
        (pointer_y - state.pointer_start_y) * state.global_to_physical_scale));
    const slint::PhysicalPosition target(slint::Point<int32_t>{
        state.window_start.x + delta_x, state.window_start.y + delta_y});
    if (target.x != state.last_target.x || target.y != state.last_target.y) {
      window.set_position(target);
      state.last_target = target;
    }
    return;
  }

  // Retain the previous behavior for backends without global pointer access.
  const float scale = window.scale_factor();
  const auto position = window.position();
  const int delta_x =
      static_cast<int>(std::lround((mouse_x - state.last_local_x) * scale));
  const int delta_y =
      static_cast<int>(std::lround((mouse_y - state.last_local_y) * scale));
  if (delta_x != 0 || delta_y != 0) {
    window.set_position(slint::PhysicalPosition(
        slint::Point<int32_t>{position.x + delta_x, position.y + delta_y}));
  }
  state.last_local_x = mouse_x;
  state.last_local_y = mouse_y;
}

struct CursorTexture {
  std::weak_ptr<const CapturedCursorImage> pixels;
  slint::Image image;
  float bitmap_scale = 1.f;
  bool centered_hotspot = false;

  ui::CursorDisplaySize DisplaySize(gui_detail::RemoteSession& session, int slot,
                                    RemoteCursorShape shape) const {
    // Hosts report application cursors as default_cursor. Brush tips are
    // centered on the stroke, while the standard arrow points from its tip.
    if (shape != RemoteCursorShape::default_cursor || !centered_hotspot) return {};
    const auto bitmap = pixels.lock();
    if (!bitmap) return {};
    std::lock_guard lock(session.remote_version_mutex_);
    if (slot < 0 || slot >= static_cast<int>(session.display_info_list_.size())) return {};
    const auto& display = session.display_info_list_[slot];
    // The host reports desktop coordinates in points on Retina displays.
    // Encoded frame resolution can change independently of this extent.
    const float width = display.width * bitmap->scale_factor;
    const float height = display.height * bitmap->scale_factor;
    if (!std::isfinite(width) || !std::isfinite(height) ||
        width < bitmap->width || height < bitmap->height) return {};
    return {width, height};
  }
};

CursorTexture MakeCursorTexture(const std::shared_ptr<const CapturedCursorImage>& bitmap) {
  slint::SharedPixelBuffer<slint::Rgba8Pixel> pixels(bitmap->width, bitmap->height);
  std::memcpy(pixels.begin(), bitmap->rgba.data(), bitmap->rgba.size());
  constexpr float kVisibleEdge = 21.f;  // Logical height of the fallback arrow.
  const auto metrics = MeasureCursorBitmap(*bitmap, kVisibleEdge);
  return {bitmap, slint::Image(std::move(pixels)), 1.f / metrics.pixels_per_logical_unit,
          metrics.centered_hotspot};
}

void* NativeCursorWindow([[maybe_unused]] slint::Window& window) {
#if defined(__APPLE__)
  return window.appkit_view();
#elif defined(_WIN32)
  return window.win32_hwnd();
#else
  return nullptr;
#endif
}

template <class Window>
void SyncWindowCursor(Window& window, void* handle, const CapturedCursorImage* bitmap, uint64_t id) {
  if (!handle) return;
  NativeCursorSpec spec;
  if (window->get_native_cursor_wants_transparent()) {
    spec.mode = NativeCursorMode::Transparent;
  } else if (window->get_native_cursor_wants_bitmap() && bitmap) {
    spec.mode = NativeCursorMode::Bitmap;
    spec.image_id = id;
    spec.bitmap = bitmap;
    spec.scale = window->get_remote_cursor_draw_scale();
    // A native cursor would clamp an enlarged brush and misrepresent the
    // stroke. Let the video overlay draw it at full size in that case.
    float native_scale = spec.scale;
#if defined(_WIN32)
    native_scale *= window->window().scale_factor();
#endif
    if (window->get_remote_cursor_display().width > 0 &&
        std::max(bitmap->width, bitmap->height) * native_scale > kMaxNativeCursorExtent)
      spec.mode = NativeCursorMode::Transparent;
  }
  if (spec.mode != NativeCursorMode::System) {
    const auto bounds = window->get_remote_cursor_frame();
    spec.bounds = {bounds.x, bounds.y, bounds.width, bounds.height};
  }
  const auto mode = ApplyNativeStreamCursor(handle, spec);
  window->set_native_cursor_active(mode == NativeCursorMode::Bitmap);
  window->set_native_cursor_transparent(mode == NativeCursorMode::Transparent);
}

}  // namespace

struct GuiApplication::StreamView {
  explicit StreamView(std::shared_ptr<RemoteSession> props)
      : session(std::move(props)), renderer(CreateVideoRenderer()),
        presenter(renderer, session->remote_id_) {}

  std::shared_ptr<RemoteSession> session;
  bool waiting_for_peer = false;
  bool retry_requested = false;
  bool prompt_on_retry = false;
  bool recovery_audio = false;
  int restore_display = -1;
  std::chrono::steady_clock::time_point recovery_deadline{};
  KeyboardMappingDraft mapping;
  bool device_mapping = false;
  bool reset_mapping = false;
  std::shared_ptr<VideoRenderer> renderer;
  SlintVideoPresenter<> presenter;
  std::shared_ptr<slint::VectorModel<slint::SharedString>> display_model =
      std::make_shared<slint::VectorModel<slint::SharedString>>();
  std::shared_ptr<slint::VectorModel<slint::SharedString>> display_tab_model =
      std::make_shared<slint::VectorModel<slint::SharedString>>();
  std::shared_ptr<slint::VectorModel<slint::SharedString>> resolution_model =
      std::make_shared<slint::VectorModel<slint::SharedString>>();
  DisplayResolutionInfo resolution_choices;
  StreamResizeNotice resize_notice;
  struct ViewportPoll {
    uint64_t next = 0;
    DisplayResolution size;
    int scale = 0;
  };
  ViewportPoll viewport;
  struct DisplayWindow {
    explicit DisplayWindow(std::shared_ptr<gui_detail::DisplayWindowFrame> frame)
        : frame(std::move(frame)), presenter(this->frame->renderer, this->frame->stream) {
      presenter.PrepareWindow(window, [weak = std::weak_ptr(this->frame)] {
        if (auto frame = weak.lock()) frame->MarkDirty();
      });
    }
    ViewportPoll viewport;
    slint::ComponentHandle<ui::DisplayWindow> window = ui::DisplayWindow::create();
    std::shared_ptr<gui_detail::DisplayWindowFrame> frame;
    gui_detail::DisplayWindowFrame::Presenter presenter;
    window_work_area::WindowFit fit;
    FirstFrameRetry first_frame_retry;
    FirstFrameRetry::Clock::time_point visible_since = FirstFrameRetry::Clock::now();
#if defined(__APPLE__)
    bool titlebar_ready = false;
#elif defined(__linux__) && !defined(__OHOS__)
    WindowDragState drag;
#endif
    std::weak_ptr<const CapturedCursorImage> cursor_pixels;
    void* native_cursor_window = nullptr;
    SDL_DisplayID target_display = 0;
    window_work_area::Size target_size{};
    int position_attempts = 0;

    void PlaceOnDisplay(SDL_DisplayID target, window_work_area::Size size,
                        const slint::Window& anchor) {
      // Refit after creation and the target display's DPI change have settled.
      target_size = size;
      target_display = target;
      position_attempts = target ? 2 : 0;
      if (!fit.CenterOnDisplay(window, target, size)) {
        position_attempts = 0;
        PositionWindowAtCenter(window, anchor, fit, size.width, size.height);
      }
    }

    void DetachCursor() {
      if (auto* handle = std::exchange(native_cursor_window, nullptr)) ClearNativeStreamCursor(handle);
    }
    void Hide() {
      frame->visible = false;
      presenter.Detach();
      DetachCursor();
      window->hide();
    }
  };
  std::map<int, DisplayWindow> display_windows;
  bool HasVisibleVideo() const {
    return Visible() || std::any_of(display_windows.begin(), display_windows.end(),
        [](const auto& entry) { return entry.second.frame->visible.load(); });
  }
  bool creating_display = false;
  uint64_t create_display_error_until = 0;
  std::vector<int> tab_displays;  // Visible tab index to negotiated display slot.
  struct PendingDetach {
    int slot = -1;
    int replacement = -1;
    SDL_DisplayID target_display = 0;
  };
  std::optional<PendingDetach> detach_after_switch;
  int pending_dock = -1;
  std::vector<int> subscribed_displays;
  uint64_t subscription_revision = 0;
  std::chrono::steady_clock::time_point retry_display_subscription{};

  CursorImageCache<CursorTexture> cursor_textures;
  CursorTexture stream_cursor;
  std::shared_ptr<const CapturedCursorImage> native_cursor_bitmap;
  uint64_t native_cursor_image_id = 0;
  void* native_cursor_window = nullptr;
  std::optional<int> confirmed_frame_rate;
  std::shared_ptr<slint::VectorModel<ui::NetworkStatsRow>> stats_model =
      std::make_shared<slint::VectorModel<ui::NetworkStatsRow>>();
  WindowDragState drag;
#ifndef __OHOS__
  struct FileDrag {
    ScreenPoint origin;
    VideoPoint press;
    bool requested = false, outside = false, handed_off = false;
    std::optional<std::vector<std::string>> paths;
    FileBrowser::DropTarget drop_target;
    std::chrono::steady_clock::time_point release_deadline;
  };
  std::shared_ptr<FileDrag> file_drag;
#endif
  StreamCursorMode cursor_mode = StreamCursorMode::Remote;
  RelativeMouseMotion game_motion;
  bool game_exit_requested = false;
  std::chrono::steady_clock::time_point restore_warning_until{};
  enum class SensitivityCapture { Ready, Active, Unavailable, Handoff, HandoffInside, WarpedEdge };
  SensitivityCapture sensitivity_capture = SensitivityCapture::Ready;
  std::optional<VideoEdge> sensitivity_exit_edge;
  PointerMotion sensitivity_motion;
  std::string endpoint;
  unsigned endpoint_window_number = 1;
  ConfigCenter::StreamWindowSize normal_size{1280, 720};
  window_work_area::WindowFit fit;
  int position_attempts = 2;
#if defined(_WIN32)
  WindowsStreamFullscreen windows_fullscreen;
  WindowsFileDrop windows_file_drop;
#endif
#if defined(__APPLE__)
  int chrome_attempts = 30;
  std::vector<slint::SharedString> titlebar_labels;
  std::vector<slint::SharedString> titlebar_full_names;
  slint::SharedString titlebar_open_label;
  slint::SharedString titlebar_open_help;
  bool titlebar_can_open = false;
  int titlebar_selection = -1;
#endif
  std::future<std::shared_ptr<unlock::SavedPassword>> unlock_lookup;
  std::string lookup_nonce;
  std::future<bool> unlock_saved;
  bool was_visible = false;
  slint::ComponentHandle<ui::StreamWindow> window = ui::StreamWindow::create();

  bool Visible() const {
    return window->window().is_visible() && !window->window().is_minimized();
  }

  enum class PrivacyAction { Toggle, Relock, Restore };
  void SendPrivacy(PrivacyAction request) {
    const bool relock = request == PrivacyAction::Relock;
    const auto& props = session;
    if (!props->peer_ || props->closing_ || props->view_only_ ||
        (!relock && !props->control_mouse_) ||
        props->connection_status_.load() != MiniRtcConnectionConnected) return;
    RemoteAction action{};
    action.type = ControlType::privacy_command;
    {
      std::lock_guard lock(props->privacy_status_mutex_);
      const auto& status = props->privacy_status_;
      auto& command = props->privacy_request_;
      const uint64_t now = SDL_GetTicks();
      const auto controls = GetPrivacyControlState(
          status, props->privacy_status_received_, command.pending,
          now - props->privacy_status_tick_, now - command.tick);
      if (!props->PrivacyAvailable() ||
          !(relock ? controls.can_lock : controls.can_toggle)) return;
      // A host update can race the UI tick. Restoration must never toggle an
      // already active screen off or override a local unlock.
      if (request == PrivacyAction::Restore &&
          (!props->privacy_restore_pending_ || !controls.can_restore ||
           props->privacy_unlock_notice_ || props->wall_managed_)) return;
      props->privacy_restore_pending_ = false;
      action.pc.flag = relock ? PrivacyCommandFlag::lock
          : controls.active ? PrivacyCommandFlag::disable : PrivacyCommandFlag::enable;
      action.pc.block_local_input = true;
      command = {true, now, status.revision, std::nullopt};
      if (request == PrivacyAction::Toggle) command.preference = !controls.active;
    }
    const auto message = action.to_json();
    if (MiniRtcSendReliableDataFrame(props->peer_, message.data(), message.size(),
                                    props->control_data_label_.c_str()) != 0) {
      std::lock_guard lock(props->privacy_status_mutex_);
      props->privacy_request_ = {};
      if (!relock) props->privacy_status_received_ = false;
      LOG_WARN("Privacy command send failed");
    }
  }

  bool Fullscreen() const {
#if defined(__APPLE__)
    return IsStreamWindowFullscreen(window->window().appkit_view());
#else
    return window->window().is_fullscreen();
#endif
  }

  static std::pair<bool, bool> ApplyMacWindowState(const ui::StreamWindow& stream) {
    const auto& native = stream.window();
#if defined(__APPLE__)
    const bool fullscreen = IsStreamWindowFullscreen(native.appkit_view());
    const bool maximized = !fullscreen && native.is_maximized();
#else
    const bool fullscreen = native.is_fullscreen();
    const bool maximized = native.is_maximized();
#endif
    stream.set_fullscreen_enabled(fullscreen);
    stream.set_window_maximized(maximized);
    return {fullscreen, maximized};
  }

  void ObserveWindowState() {
    const auto& native = window->window();
#if defined(__APPLE__)
    if (IsStreamWindowFullscreenTransitioning(native.appkit_view())) return;
    const auto [fullscreen, maximized] = ApplyMacWindowState(*window);
#else
    const bool fullscreen = Fullscreen();
    const bool maximized = native.is_maximized();
#endif
#if defined(_WIN32)
    if (window->get_windows_titlebar() && native.win32_hwnd() &&
        !ConfigureWindowsStreamTitlebar(window))
      window->set_windows_titlebar(false);
    if (!window->get_windows_titlebar()) ConfigureWindowsNativeTitlebar(window);
    window->set_fullscreen_top_padding(
        windows_fullscreen.Update(native.win32_hwnd(), fullscreen));
#endif
#if !defined(__APPLE__)
    window->set_fullscreen_enabled(fullscreen);
    window->set_window_maximized(maximized);
#endif
    if (position_attempts > 0 || !Visible() || fullscreen || maximized) return;
    const window_work_area::Size preferred{float(normal_size.width), float(normal_size.height)};
    if (!UpdateStreamWindowFit(window, fit, preferred)) return;
    if (fit.preferred.KeepPreferred(window_work_area::CurrentSize(native))) return;
    const auto size = native.size();
    const float scale = native.scale_factor();
    if (!(scale > 0)) return;
    // Save logical client dimensions so moving between displays with different
    // backing scales does not change the apparent size on the next connection.
    const int width = std::lround(size.width / scale);
    const int height = std::lround(size.height / scale);
    if (width >= 640 && height >= 360) normal_size = {width, height};
  }

  void SaveSize(ConfigCenter& config) {
    if (position_attempts > 0) return;  // The window closed before its first show.
    ObserveWindowState();
    if (config.SetStreamWindowSize(session->device_preference_key_, normal_size) != 0)
      LOG_WARN("Could not save control window size");
  }

  void UpdateNativeCursorWindow() {
    if constexpr (!kHasNativeStreamCursor) return;
    void* handle = Visible() ? NativeCursorWindow(window->window()) : nullptr;
    if (native_cursor_window != handle) {
      DetachNativeCursor();
      native_cursor_window = handle;
    }
  }

  void SyncNativeCursor() {
    SyncWindowCursor(window, native_cursor_window, native_cursor_bitmap.get(), native_cursor_image_id);
  }

  std::optional<VideoBounds> VideoFrame() const {
    if (!window->get_has_frame()) return std::nullopt;
    const auto frame = window->get_video_frame();
    if (!(frame.width > 0 && frame.height > 0)) return std::nullopt;
    return VideoBounds{frame.x, frame.y, frame.x + frame.width, frame.y + frame.height};
  }

  bool DisplayDragReady(int slot) const {
    if (slot < 0) return false;
    if (slot == session->selected_display_) {
      return Visible() && window->get_has_frame() && window->get_status_text().empty() &&
          !window->get_local_input_active() && !window->get_game_mode_enabled() &&
          !window->get_fullscreen_transitioning();
    }
    auto it = display_windows.find(slot);
    if (it == display_windows.end()) return false;
    const auto& target = it->second.window;
    return target->window().is_visible() && !target->window().is_minimized() &&
        target->get_control_enabled() && target->get_display_status().empty() && target->get_has_frame();
  }

  bool WaitingForSensitivityReentry() const {
    return sensitivity_capture == SensitivityCapture::Handoff ||
           sensitivity_capture == SensitivityCapture::HandoffInside ||
           sensitivity_capture == SensitivityCapture::WarpedEdge;
  }

  void DetachNativeCursor() {
    if (auto* handle = std::exchange(native_cursor_window, nullptr))
      ClearNativeStreamCursor(handle);
    window->set_native_cursor_active(false);
    window->set_native_cursor_transparent(false);
  }

  ~StreamView() {
#ifndef __OHOS__
    if (sensitivity_capture == SensitivityCapture::Active)
      window->window().set_relative_mouse_capture(false);
#endif
    for (auto& [_, display] : display_windows) display.Hide();
    session->display_windows_.Reset();
    DetachNativeCursor();
    session->SetVideoRenderer(nullptr);
#if defined(__APPLE__)
    ReleaseMacStreamFullscreenPresentation(window->window().appkit_view());
#endif
    presenter.Detach();
    window->hide();
  }
};

struct GuiApplication::SlintUi {
  wol::Diagnostics wake_diagnostics;
  std::string wake_server;
  power::BatchKeys batch_keys;
  power::Endpoint power_target;
  std::string power_key;
  struct PowerItem {
    power::Endpoint target;
    std::string key, request;
    bool proxy;
    int status = 355;
  };
  std::vector<PowerItem> power_batch;
  std::vector<int> batch_status;
  power::Clock::time_point batch_expires{};
  std::chrono::steady_clock::time_point wake_refresh{};
  slint::Timer pointer_timer;
  std::optional<RemoteAction> pending_move;
  std::weak_ptr<RemoteSession> move_session;
  std::chrono::steady_clock::time_point next_pointer_send{};
#if _WIN32
  SessionEndObserver session_end;
  WindowsStreamFullscreen wall_fullscreen;
#endif
  gallery::Workspace gallery;
  std::filesystem::path gallery_path;
  std::vector<std::string> gallery_ids;
  std::set<std::string> gallery_hidden_active_ids;
  struct GroupEditor {
    std::string id;
    std::shared_ptr<slint::VectorModel<ui::DeviceGroupOption>> options =
        std::make_shared<slint::VectorModel<ui::DeviceGroupOption>>();
  };
  GroupEditor group_editors[2];
  // Snapshot while the import picker is open; never includes credentials.
  std::shared_ptr<slint::VectorModel<ui::GalleryRecentDevice>> gallery_recent_model =
      std::make_shared<slint::VectorModel<ui::GalleryRecentDevice>>();
  std::string gallery_focus, gallery_auth_id, gallery_requested_auth,
      gallery_control_id;
  std::chrono::steady_clock::time_point gallery_synced{};
  std::chrono::steady_clock::time_point gallery_network_synced{};
  std::shared_ptr<slint::VectorModel<ui::GalleryNetworkDevice>> gallery_network_model =
      std::make_shared<slint::VectorModel<ui::GalleryNetworkDevice>>();
  gallery::WindowState connection_window, gallery_window;
  window_work_area::WindowFit window_fit[2];
#if defined(__APPLE__)
  std::optional<CGRect> followed_frame[2];
#endif
  gallery::FullscreenTransition gallery_transition;
  int restore_ticks[2] = {};
  bool gallery_shown = false;
  std::optional<slint::PhysicalSize> observed_gallery_size;
  struct Preview {
    std::weak_ptr<RemoteSession> session;
    uint64_t sequence = 0;
    bool stale = true;
    slint::Image image;
    CursorTexture cursor;

    void UpdateCursor(RemoteSession& props, int display, bool use_remote_cursor, ui::GalleryTile& tile) {
      const int legacy = props.legacy_display_input_.Target();
      if (display < 0 || display != props.selected_display_ || (legacy >= 0 && legacy != display)) return;
      CursorState state{};
      std::shared_ptr<const CapturedCursorImage> bitmap;
      {
        std::lock_guard lock(props.remote_cursor_state_mutex_);
        if (!props.remote_cursor_state_received_) return;
        state = props.remote_cursor_state_;
        if (use_remote_cursor && state.image_id) {
          if (const auto* image = props.cursor_images_.Find(state.image_id)) bitmap = *image;
        }
      }
      const auto position = HostCursorPositionFor(state, bool(bitmap));
      if (position.display_id != display) return;
      tile.host_cursor.valid = true;
      tile.host_cursor.x = position.x;
      tile.host_cursor.y = position.y;
      tile.cursor_shape = use_remote_cursor ? static_cast<int>(state.shape) : 0;
      if (!bitmap) return;
      if (cursor.pixels.lock() != bitmap) cursor = MakeCursorTexture(bitmap);
      tile.cursor_image = cursor.image;
      tile.cursor_scale = cursor.bitmap_scale;
      tile.cursor_display = cursor.DisplaySize(props, display, state.shape);
      tile.cursor_hotspot_x = bitmap->hotspot_x;
      tile.cursor_hotspot_y = bitmap->hotspot_y;
    }
  };
  std::unordered_map<std::string, Preview> gallery_previews;
  struct PendingPreview {
    std::shared_ptr<RemoteSession> props;
    PreviewSubscription demand;
    bool needs_sync = false;
    bool primary_visible = false;
    bool primary_presented = false;
  };
  std::vector<PendingPreview> gallery_pending_previews;
  std::vector<gallery::PreviewBandwidthDemand> gallery_bandwidth_demands;
  gallery::PreviewBandwidthAllocator gallery_bandwidth_allocator;
  struct BatchOperation {
    std::string id, action, file;
    // Only explicit add-device requests carry credentials; never persisted.
    std::optional<std::string> password;
    bool remember_password = false;
    enum class State { Queued, Running, AwaitingPassword, Finished };
    State state = State::Queued;
    uint32_t file_id = 0;
    std::weak_ptr<RemoteSession> session;
    std::chrono::steady_clock::time_point started{};
  };
  // Transient concurrency control only; completed operations are discarded.
  std::vector<BatchOperation> batch_operations;
  std::string saved_window_signature;
  std::chrono::steady_clock::time_point window_saved{};
  std::shared_ptr<slint::VectorModel<ui::GalleryTile>> gallery_model =
      std::make_shared<slint::VectorModel<ui::GalleryTile>>();
  std::shared_ptr<slint::VectorModel<ui::GalleryActionDevice>> gallery_selected_model =
      std::make_shared<slint::VectorModel<ui::GalleryActionDevice>>();
  int input_display = -1;  // Detached window owning input, or -1 for the main view.
  int queued_tab_display = -1;
  bool window_toggle_requested = false;
  int view_only_toggle_key = 0;
  struct HiddenStream {
    std::weak_ptr<RemoteSession> session;
    std::unique_ptr<StreamRestoreShortcut> shortcut;
    int chord = 0;
    std::chrono::steady_clock::time_point minimize_deadline{};
    bool minimized = false;
    bool restore_requested = false;
#ifdef __APPLE__
    std::chrono::steady_clock::time_point retry_at = std::chrono::steady_clock::time_point::max();
#endif
  } hidden_stream;
  int pointer_display = -1;  // Target of the last sent position, also used for forced button-up.
  std::optional<DisplayDrag> display_drag;
  // Native hooks may outlive a focus change. Give each owner its own flag.
  std::shared_ptr<std::atomic<bool>> drag_capture;
  void EndDisplayDrag() {
    if (drag_capture) *drag_capture = false;
    display_drag.reset();
  }
  int PointerDisplay(const RemoteSession& session) const {
    if (!session.display_input_supported_) return -1;
    if (input_display >= 0 || !gallery_control_id.empty() ||
        !session.display_windows_.RoutesByDisplay())
      return input_display;
    const int selected = session.selected_display_.load();
    return selected < kMaxResolutionDisplays ? selected : -1;
  }
  bool DisplayDragCurrent(const RemoteSession& session, int target) const {
    return display_drag && display_drag->Current(PointerDisplay(session), session.displays_.Revision()) &&
        session.display_windows_.Unchanged(display_drag->source, display_drag->layout_generation) &&
        session.display_windows_.Unchanged(target, display_drag->layout_generation);
  }
  float pointer_x = 0, pointer_y = 0;
  std::set<int> pressed_mouse_buttons;
  PointerMotion pointer_motion;
  uint64_t announcement_version = UINT64_MAX;
  std::string announcement_selected_id, announcement_selected_revision;
  // Share the window shell and dialogs, but keep each component's UI state and
  // native window independent. Only the wall instance ever uses gallery mode.
  slint::ComponentHandle<ui::MainWindow> main = ui::MainWindow::create();
  slint::ComponentHandle<ui::MainWindow> wall = ui::MainWindow::create();
  auto& Window(bool gallery) { return gallery ? wall : main; }
  shortcuts::Settings shortcut_drafts[2];
  void SetShortcutDraft(bool gallery, const shortcuts::Settings& settings) {
    shortcut_drafts[gallery] = settings;
    const auto active = settings.Active();
    std::vector<ui::ShortcutBinding> rows;
    for (int i = 0; i < shortcuts::Count; ++i)
      rows.push_back({UiText(shortcuts::Label(settings.bindings[i])), active[i] != 0, shortcuts::Available(i)});
    Window(gallery)->set_shortcut_bindings(
        std::make_shared<slint::VectorModel<ui::ShortcutBinding>>(rows));
  }

  std::shared_ptr<slint::VectorModel<ui::ReleaseNoteBlock>>
      release_note_blocks_model =
          std::make_shared<slint::VectorModel<ui::ReleaseNoteBlock>>();
  std::string confirming_update;
  std::map<std::string, StreamView> streams;
  std::map<std::string, std::chrono::steady_clock::time_point> next_auto_reconnect;
  bool releasing_input = false;
  bool gallery_video_focused = false;
  bool gallery_previous_mouse_control = false;
  std::shared_ptr<slint::VectorModel<ui::RecentConnection>> recent_model =
      std::make_shared<slint::VectorModel<ui::RecentConnection>>();
  struct TransferNotification {
    std::chrono::steady_clock::time_point completed_at{};
    RemoteSession::FileTransferInfo info;
    transfer_notification::Presentation presentation;
  };
  std::map<uint32_t, TransferNotification> transfer_notifications;
  std::optional<slint::ComponentHandle<ui::FileTransferNotification>> transfer_window;
  std::vector<uint32_t> visible_transfer_ids;
  std::string transfer_details_peer;
  std::chrono::steady_clock::time_point next_transfer_sync{};
  bool transfers_pending = false;
  std::optional<slint::ComponentHandle<ui::ClipboardFileNotification>> clipboard_notification;
  uint64_t clipboard_notification_id = 0;
  SDL_DisplayID clipboard_notification_display = 0;
  std::map<std::string, std::unique_ptr<FileBrowserWindow>> file_browsers;
  SDL_DisplayID transfer_display = 0;
  std::shared_ptr<slint::VectorModel<ui::ControllerEntry>> controller_model =
      std::make_shared<slint::VectorModel<ui::ControllerEntry>>();
  std::vector<std::string> controller_ids;
  std::string trusted_device_signature;
  std::shared_ptr<slint::VectorModel<ui::TrustedDeviceEntry>> trusted_device_model =
      std::make_shared<slint::VectorModel<ui::TrustedDeviceEntry>>();
  std::shared_ptr<slint::VectorModel<ui::TrustedDeviceEntry>> trust_candidate_model =
      std::make_shared<slint::VectorModel<ui::TrustedDeviceEntry>>();
  std::string connection_dialog_remote_id;
  bool connection_password_initialized = false;
  bool connection_dialog_gallery = false;
  bool portable_service_dialog_initialized = false;
  std::string recent_model_signature;
  gallery::PreviewResolutionDebouncer recent_preview_resolution;
  gallery::PreviewResolution recent_preview_size;
  std::unordered_map<std::string, slint::Image> recent_preview_images;
  std::optional<std::string> recent_group_filter;
  std::vector<std::string> recent_filter_groups;
  slint::Timer timer;
  std::shared_ptr<void> file_dialog_lifetime = std::make_shared<int>(0);
  bool file_dialog_open = false;
#if _WIN32
  struct WindowsPathDialog {
    bool gallery;
    WindowsPathKind kind;
    std::stop_source stop;
    std::future<std::string> result;
  };
  std::optional<WindowsPathDialog> path_dialog;

  bool StartPathDialog(bool gallery, WindowsPathKind kind,
                       const std::string& title, const std::string& initial) {
    const HWND owner = Window(gallery)->window().win32_hwnd();
    if (!owner) return false;
    try {
      std::stop_source stop;
      std::packaged_task<std::string()> select(
          [owner, kind, title, initial, token = stop.get_token()] {
            return ChooseWindowsPath(owner, kind, title, initial, token);
          });
      // Discarding the future on shutdown must never wait for the shell.
      auto result = select.get_future();
      std::thread(std::move(select)).detach();
      path_dialog.emplace(gallery, kind, std::move(stop), std::move(result));
      file_dialog_open = true;
      return true;
    } catch (const std::system_error& error) {
      LOG_WARN("Failed to start the Windows file dialog: {}", error.what());
      return false;
    }
  }
#endif
  std::chrono::steady_clock::time_point system_proxy_checked{};
  std::future<int> proxy_check;
  bool proxy_check_gallery = false;
  int proxy_check_revision = 0;
  std::string proxy_check_target;
  std::future<feedback::ExportResult> diagnostic_export;
  std::string diagnostic_saved_path;
  WindowDragState main_drag, gallery_drag;
  int main_native_titlebar_attempts = 30;
  int gallery_native_titlebar_attempts = 0;
  int localized_language = -1;
  LoginLaunchTrayPolicy login_launch_tray;
  slint::Timer video_timer;
#if defined(__APPLE__)
  bool keychain_preparation_started = false;
  std::future<bool> keychain_preparation;
  MacVideoFrameScheduler video_scheduler;
#endif
#ifndef __OHOS__
  std::unique_ptr<platform::InstanceActivationReceiver> activation_receiver;
#endif
#if _WIN32
  std::string shortcut_token;
  std::string shortcut_target;
  std::chrono::steady_clock::time_point shortcut_deadline{};
  std::unique_ptr<WinTray> tray;
  WindowFullscreenShortcut window_shortcut;
#elif defined(__APPLE__)
  std::unique_ptr<MacTray> tray;
#elif defined(__OHOS__)
  std::unique_ptr<HarmonyTray> tray;
#elif (defined(__linux__) && !defined(__OHOS__))
  std::unique_ptr<LinuxTray> tray;
  Display* x11_focus_display = nullptr;
  bool native_titlebar_move = false;

  // Keep the portal probe and keyring I/O off the UI thread. Both windows
  // share one pending operation, including retries after partial cleanup.
  struct PortalSettingsResult {
    bool ok;
    std::optional<PortalRememberSupport> support;
  };
  std::future<PortalSettingsResult> portal_settings;

  void UpdatePortalSettings(std::optional<ui::PortalAction> action = {}, bool enable = false) {
    if (portal_settings.valid() || !IsInteractiveWaylandDesktop()) return;
    try {
      portal_settings = std::async(std::launch::async, [action, enable]() -> PortalSettingsResult {
        if (!action) return {true, QueryPortalRememberSupport()};
        if (*action == ui::PortalAction::ForgetAll) return {ForgetAllPortalPermissions(), {}};
        const auto scope = *action == ui::PortalAction::Sharing
            ? PortalScope::Sharing : PortalScope::Keyboard;
        return {SetRememberPortalPermission(scope, enable), {}};
      });
      for (auto& window : {main, wall}) window->set_portal_pending(true);
    } catch (const std::system_error&) {
      for (auto& window : {main, wall}) window->set_portal_error(true);
    }
  }

  void PollPortalSettings() {
    if (!portal_settings.valid() || portal_settings.wait_for(0ms) != std::future_status::ready) return;
    PortalSettingsResult result{};
    try {
      result = portal_settings.get();
    } catch (const std::exception&) {
      // Never include keyring or portal diagnostics in logs.
    }
    for (auto& window : {main, wall}) {
      if (result.support) {
        window->set_portal_supported(result.support->sharing);
        window->set_portal_keyboard_supported(result.support->keyboard);
        window->set_portal_view_only(result.support->view_only);
      }
      window->set_portal_error(!result.ok || PortalStorageFailed());
      window->set_remember_sharing(
          RememberPortalPermission(PortalScope::Sharing, window->get_portal_supported()));
      window->set_remember_keyboard(
          RememberPortalPermission(PortalScope::Keyboard, window->get_portal_keyboard_supported()));
      window->set_portal_pending(false);
    }
  }

  void ConfigureLinuxTitlebar(const auto& window, bool custom) const {
    window->set_custom_titlebar(custom);
    window->template global<ui::LinuxTitlebarStyle>().set_native_move(native_titlebar_move);
  }

  int main_activation_attempts = 0;
  std::string main_activation_token;
  std::chrono::steady_clock::time_point last_x11_activation_poll{};
#endif

  ~SlintUi() {
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
    if (x11_focus_display) {
      XCloseDisplay(x11_focus_display);
    }
#endif
  }
};

GuiApplication::GuiApplication(std::unique_ptr<ConfigCenter> config) {
  config_center_ = std::move(config);
}
GuiApplication::~GuiApplication() {
#if defined(__linux__) && !defined(__OHOS__)
  crossdesk_set_wayland_keyboard_observer(nullptr, nullptr);
#endif
}

int GuiApplication::Run(bool login_launch, [[maybe_unused]] const std::string& shortcut_token) {
#ifndef __OHOS__
  // Publish the GUI endpoint before configuration/media initialization, so a
  // second launch can queue activation even while this window is starting.
  auto activation_receiver =
      std::make_unique<platform::InstanceActivationReceiver>();
  std::string activation_error;
  activation_receiver->Start(activation_error);
#endif
  path_manager_ = std::make_unique<PathManager>("CrossDesk");
  if (!path_manager_) {
    return -1;
  }
  exec_log_path_ = path_manager_->GetLogPath();
  dll_log_path_ = PathToUtf8(exec_log_path_);
  InitializeLogger();
#ifdef _WIN32
  RecoverVbCableDefaults(false);
  RecoverVbCableDefaults(true);
  session_microphone_defaults_.Recover();
#endif
#ifndef __OHOS__
  if (!activation_error.empty()) LOG_WARN("{}", activation_error);
#endif
  cache_path_ = PathToUtf8(path_manager_->GetCachePath());
  announcements_.SetStorageDirectory(path_manager_->GetCachePath() /
                                     "announcement_reads");
  if (!config_center_)
    config_center_ = std::make_unique<ConfigCenter>(path_manager_->GetCachePath() / "config.ini");
#if defined(__linux__) && !defined(__OHOS__)
  if (config_center_->IsIpDirectOnly() &&
      (HeadlessConsole::Instance().active() || std::getenv("CROSSDESK_HEADLESS_ACTIVE"))) {
    auto& console = HeadlessConsole::Instance();
    console.SetLanguage(static_cast<int>(config_center_->GetLanguage()));
    const auto message = console.Text("console_ip_only_unsupported");
    console.Notify(message);
    LOG_ERROR("{}", message);
    return -1;
  }
#endif
#ifdef _WIN32
  if (SupportsServiceAutostart() && SharedHostIdentity::Configured()) {
    // User-session features attach after unlock; the persistent host keeps
    // its transport, capture and input across this transition.
    if (IsUnattendedEnabled() && !IsCurrentSessionUserDesktopActive()) {
      LOG_INFO("Waiting for the unlocked user desktop before attaching GUI features");
      do {
        Sleep(250);
      } while (IsUnattendedEnabled() && !IsCurrentSessionUserDesktopActive());
    }
    std::string identity_error;
    if (!AttachExistingGuiIdentity(!login_launch, identity_error)) {
      // Startup has already retried transient I/O. A new process would reset
      // the retry budget and hide a persistent failure.
      platform::WindowsRuntimeDaemon::Instance().Shutdown(false);
      if (!login_launch) {
        const int language = static_cast<int>(config_center_->GetLanguage());
        const auto text = localization::WindowsText(
            localization::windows_shared_identity_failed[language] + "\n\n" + identity_error +
            "\n\n" + localization::windows_shared_identity_retry[language]);
        MessageBoxW(nullptr, text.c_str(), L"CrossDesk",
                    MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
      }
      return -1;
    }
  }
#endif
  InitializeTrustedDevices(path_manager_->GetConfigPath() / "trusted-devices");
  if (trusted_devices_ && !unattended_host_)
    power_.policy.Load(path_manager_->GetConfigPath() / "power", trusted_devices_->PublicKey());
  power_endpoint_ = power_.policy.Ready();
  wake_.Load(path_manager_->GetConfigPath() / "wake");
#if defined(__linux__) && !defined(__OHOS__)
  if (IsInteractiveWaylandDesktop())
    InitializePortalConsent(path_manager_->GetConfigPath() / "wayland");
#endif
#ifdef __APPLE__
  StartMacPermissionMigration(false);
#endif

  LOG_INFO("CrossDesk version: {} (Slint UI)", CROSSDESK_VERSION);

  strncpy(signal_server_ip_self_, config_center_->GetSignalServerHost().c_str(),
          sizeof(signal_server_ip_self_) - 1);
  const int signal_port = config_center_->GetSignalServerPort();
  if (signal_port > 0 && signal_port <= 65535) {
    std::snprintf(signal_server_port_self_, sizeof(signal_server_port_self_),
                  "%d", signal_port);
  }

#if defined(__linux__) && !defined(__OHOS__)
  try {
    if (!InitializeSettings()) return -1;
    if (login_launch && !HeadlessConsole::Instance().active())
      x11_desktop_ = X11DesktopAgent::Attach(X11LoginBinding());
  } catch (const std::system_error&) {
    // Credential I/O errors are logged by SettingsManager. Exit cleanly rather
    // than initializing a new identity or crashing with an uncaught exception.
    return -1;
  }
#elif defined(__APPLE__)
  if (!InitializeSettings()) {
    // Retrying the same inaccessible identity directory would loop on login.
    platform::MacRuntimeDaemon::Instance().Shutdown(false);
    if (!login_launch) {
      const auto message = localization::Literal(
          "无法加载或保存设备身份。请检查以下目录及其读写权限，然后重新打开 CrossDesk。",
          static_cast<int>(config_center_->GetLanguage())) + "\n\n" + cache_path_;
      SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "CrossDesk", message.c_str(), nullptr);
    }
    return -1;
  }
#else
  if (!InitializeSettings()) return -1;
#endif
#ifdef _WIN32
  // Older credential caches and trust stores are available after settings initialization.
  std::string autostart_migration_error;
  MigrateServiceAutostart(true, autostart_migration_error);
  // Upgrade an already-enabled standalone host before the GUI opens its peer.
  // Until an identity is attached the GUI can still run on its own identity,
  // e.g. before its first connection has obtained a device ID.
  if (SupportsServiceAutostart() && IsUnattendedEnabled() && !shared_identity_) {
    std::string error;
    if (!SetGuiAutostart(true, error)) {
      LOG_WARN("Could not upgrade the unattended host: {}", error);
      // A pre-existing, armed machine identity still owns the network peer.
      if (IsUnattendedEnabled() && SharedHostIdentity::Configured()) return -1;
    }
  }
#endif
#if defined(__linux__) && !defined(__OHOS__)
  HeadlessConsole::Instance().BindServers([this](const auto& line) { return ServerCommand(line); });
  HeadlessConsole::Instance().BindSettings(
      config_center_.get(), [this] {
        std::lock_guard<std::mutex> lock(password_change_mutex_);
        return server_switching_ || HasActiveSession() || password_change_pending_ || credential_recovery_in_progress_;
      }, [this](SettingEffect effect) {
        ApplySettingsFromConfig(effect == SettingEffect::reconnect);
      });
#endif
#ifdef __APPLE__
  if (login_launch) SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");
#endif
  if (!InitializeSDL()) {
    return -1;
  }
#if _WIN32
  const auto backend = ConfigureWindowsSlintBackend(config_center_->GetSlintBackend());
  if (!backend.success) {
    LOG_ERROR("{}", backend.diagnostic);
    SDL_Quit();
    return -1;
  }
  LOG_INFO("Slint backend: {}; {}", backend.backend, backend.diagnostic);
#endif
  InitializeModules();
  update_checker_ = std::make_unique<UpdateChecker>(CROSSDESK_VERSION,
      [this] { return CheckUpdateViaProxy(config_center_->GetUpdateProxy()); });
#if CROSSDESK_HAS_UPDATER
  updater_ = std::make_unique<updater::Controller>(path_manager_->GetCachePath());
#endif
  InitializeUi();
#ifdef _WIN32
  ui_->shortcut_token = shortcut_token;
  if (!autostart_migration_error.empty()) {
    const auto& reason = localization::Literal(autostart_migration_error, localization_language_index_);
    const auto& retry = localization::Literal("Startup settings will be retried on the next launch",
                                              localization_language_index_);
    ui_->main->set_autostart_warning(UiText(
        (reason.empty() ? autostart_migration_error : reason) + " " + retry));
  }
#endif
  InitializeLan();
#ifndef __OHOS__
  ui_->activation_receiver = std::move(activation_receiver);
#endif
  // Configure the initial geometry before the native window becomes visible.
  // Subsequent ticks only acknowledge that placement and its resolved DPI.
  RestoreWindowGeometry(true);

  // The native tray icon is managed outside Slint, so Slint cannot count it
  // when deciding whether the last hidden window should stop the event loop.
  // Keep the loop alive until the tray's explicit Exit action requests quit.
#if defined(_WIN32) || defined(__APPLE__) || defined(__linux__)
  const bool tray_supported = ui_->tray != nullptr;
#else
  const bool tray_supported = false;
#endif
  const bool minimized_to_tray =
      login_launch && tray_supported && MinimizeMainWindowToTray();
  if (ui_->login_launch_tray.Begin(login_launch, tray_supported,
                                   minimized_to_tray,
                                   std::chrono::steady_clock::now()) ==
      LoginLaunchTrayPolicy::Action::kShowMainWindow) {
    PresentInitialMainWindow();
  }
#if defined(__linux__) && !defined(__OHOS__)
  if (IsInteractiveWaylandDesktop()) devices_.PreauthorizeWayland();
#endif
  UpdateTickInterval();
  slint::run_event_loop(slint::EventLoopMode::RunUntilQuit);
  Cleanup();
#ifdef _WIN32
  if (stop_service_on_tray_exit_) {
    // A reconnect may have queued a service start. Finish it before the final stop.
    session_cleanup_queue_.Stop();
    while (!StopInstalledServiceForTrayExit()) {
      const auto message = localization::GetTrayServiceStopError(localization_language_index_);
      if (MessageBoxW(nullptr, message, L"CrossDesk",
                      MB_RETRYCANCEL | MB_ICONERROR | MB_SETFOREGROUND) != IDRETRY) break;
    }
  }
#endif
  return 0;
}

void GuiApplication::InitializeLogger() { InitLogger(exec_log_path_); }

bool GuiApplication::InitializeSettings() {
  try {
    settings_.Load();
  } catch (const std::system_error& error) {
    LOG_ERROR("Cannot initialize device identities in '{}': {} ({})",
              cache_path_, error.what(), error.code().value());
    return false;
  } catch (...) {
    LOG_ERROR("Cannot read or initialize device identities in '{}'. Existing credentials were preserved.",
              cache_path_);
    return false;
  }
  settings_.UpgradeHistory();
  settings_.SelectHistoryServer();
  settings_.ApplyPreviewPreference();
  ReloadRecentConnections();
  if (!remote_display_settings_.Load(
          path_manager_->GetCachePath() / "remote_display_resolutions.json"))
    LOG_WARN("Could not load remembered remote display settings");
  localization_language_index_ =
      localization::detail::ClampLanguageIndex(language_button_value_);
  localization_language_ =
      static_cast<ConfigCenter::LANGUAGE>(language_button_value_);
  SyncPrivacyScreenSettings();
  return true;
}

bool GuiApplication::InitializeSDL() {
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
  // Standard Wayland top-level windows cannot choose an absolute screen
  // position. Use the session's XWayland compatibility server for the GUI so
  // auxiliary windows such as the controlled-side status window can be
  // placed deterministically. Capture and input still detect the surrounding
  // Wayland session through XDG_SESSION_TYPE and continue to use the portal.
  const char* requested_video_driver = std::getenv("SDL_VIDEODRIVER");
  const bool video_driver_allows_x11 =
      requested_video_driver == nullptr || requested_video_driver[0] == '\0' ||
      std::strcmp(requested_video_driver, "x11") == 0;
  use_xwayland_gui_ = IsWaylandSession() &&
                      HasNonEmptyEnvironmentVariable("DISPLAY") &&
                      video_driver_allows_x11;
  if (use_xwayland_gui_) {
    setenv("SDL_VIDEODRIVER", "x11", 1);
    LOG_INFO(
        "Wayland session detected; using XWayland for positioned GUI "
        "windows while retaining Wayland portal capture and input");
  }
#endif
  // SDL disables the screensaver by default. A background remote desktop app
  // should leave automatic display sleep under the user's system settings.
#ifndef __OHOS__
  SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "1");
#endif
  if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO)) {
    LOG_ERROR("SDL initialization failed: {}", SDL_GetError());
    return false;
  }
#ifdef _WIN32
  // Slint owns the visible windows. SDL needs a window of its own to take
  // ownership of the Win32 clipboard. SDL_Quit destroys it with the video driver.
  if (!SDL_CreateWindow("CrossDesk Clipboard", 1, 1, SDL_WINDOW_HIDDEN)) {
    LOG_WARN("Failed to create clipboard owner window: {}", SDL_GetError());
  }
#endif
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
  const char* active_video_driver = SDL_GetCurrentVideoDriver();
  // Keep native decorations for windows created directly on Wayland.
  use_x11_custom_titlebar_ =
      active_video_driver != nullptr &&
      std::strcmp(active_video_driver, "x11") == 0;
#endif

  if (const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(0)) {
    screen_width_ = mode->w;
    screen_height_ = mode->h;
  }
  clipboard_.Initialize(config_center_->IsClipboardSyncEnabled());
  return true;
}

void GuiApplication::InitializeModules() {
  if (modules_inited_) {
    return;
  }
  devices_.Initialize();
  CreateConnectionPeer();
  modules_inited_ = true;
}

void GuiApplication::InitializeUi() {
#if defined(__linux__) && !defined(__OHOS__)
  crossdesk_set_wayland_keyboard_observer(
      [](void* context, uint64_t surface, uint32_t seat, WaylandKeyEvent kind,
         uint32_t value, uint64_t order) {
        static_cast<KeyboardController*>(context)->ObserveWaylandKey(
            surface, seat, kind, value, order);
      },
      &keyboard_);
#endif
#if defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  // The first component fixes the backend for the lifetime of this process.
  const char* requested_slint_backend = std::getenv("SLINT_BACKEND");
  if (requested_slint_backend && *requested_slint_backend) {
    LOG_INFO("Using requested Slint backend: {}", requested_slint_backend);
  } else {
    auto preference = config_center_->GetSlintBackend();
#ifdef __APPLE__
    // Prefer the bundled Skia (Metal) renderer on macOS.
    if (preference == SlintBackendPreference::automatic) preference = SlintBackendPreference::gpu;
#endif
    if (preference != SlintBackendPreference::automatic) {
      const char* backend = SlintBackendName(preference);
      if (setenv("SLINT_BACKEND", backend, 1) == 0) {
        LOG_INFO("Using Slint backend: {}", backend);
      } else {
        LOG_WARN("Unable to select Slint backend: {}", backend);
      }
    }
  }
#endif
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
  // Detect the desktop session before temporarily hiding Wayland variables
  // for the XWayland GUI backend below.
  const bool is_wayland_session = IsWaylandSession();
  LogLinuxGraphicsStartup(SDL_GetCurrentVideoDriver(), use_xwayland_gui_);
  // Winit prefers Wayland whenever WAYLAND_DISPLAY/WAYLAND_SOCKET is present.
  // Hide them only while Slint selects its process-wide window backend, then
  // restore the environment before the rest of the application starts.
  std::optional<ScopedUnsetEnvironmentVariable> wayland_display_guard;
  std::optional<ScopedUnsetEnvironmentVariable> wayland_socket_guard;
  if (use_xwayland_gui_) {
    wayland_display_guard.emplace("WAYLAND_DISPLAY");
    wayland_socket_guard.emplace("WAYLAND_SOCKET");
  }
  // Match crossdesk.desktop even when the Debian launcher runs crossdesk-bin.
  // Set this before creating any windows so X11 and Wayland share the same id.
  slint::set_xdg_app_id("crossdesk");
#endif
  ui_ = std::make_unique<SlintUi>();
#ifdef _WIN32
  // The probe runs in a different process. Identify the actual main window's
  // GL renderer on its first draw after Windows has shown the HWND.
  const auto main_error = ui_->main->window().set_rendering_notifier(
      [weak = slint::ComponentWeakHandle(ui_->main), logged = false](
          slint::RenderingState state, slint::GraphicsAPI api) mutable {
        if (logged || state != slint::RenderingState::AfterRendering ||
            api != slint::GraphicsAPI::NativeOpenGL) return;
        const auto main = weak.lock();
        if (!main || !IsWindowVisible((*main)->window().win32_hwnd())) return;
        logged = true;
        const auto* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
        const auto* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
        LOG_INFO("Slint main window first draw after show: renderer={}, OpenGL={}",
                 renderer ? renderer : "unknown", version ? version : "unknown");
      });
#elif defined(__linux__) && !defined(__OHOS__)
  // Query Slint's current context once. A separate GL probe can select a
  // different GPU on hybrid desktops.
  const auto main_error = ui_->main->window().set_rendering_notifier(
      [logged = false](slint::RenderingState state, slint::GraphicsAPI api) mutable {
        if (logged || state != slint::RenderingState::AfterRendering) return;
        logged = true;
        if (api != slint::GraphicsAPI::OpenGL && api != slint::GraphicsAPI::OpenGLES) {
          LOG_INFO("Linux graphics: Slint main window first draw, graphics API={}",
                   static_cast<int>(api));
          return;
        }
        const auto gl_string = [](GLenum key) {
          const auto* value = reinterpret_cast<const char*>(glGetString(key));
          return value ? value : "unknown";
        };
        LOG_INFO("Linux graphics: Slint main window first draw, vendor={}, "
                 "renderer={}, OpenGL={}",
                 gl_string(GL_VENDOR), gl_string(GL_RENDERER), gl_string(GL_VERSION));
      });
  if (main_error == slint::SetRenderingNotifierError::Unsupported) {
    LOG_INFO("Linux graphics: Slint backend does not support first draw "
             "notifications (e.g. software rendering)");
  } else if (main_error) {
    LOG_WARN("Linux graphics: Slint main window rendering notifier already set");
  }
#else
  const auto main_error = ui_->main->window().set_rendering_notifier(
      [](slint::RenderingState, slint::GraphicsAPI) {});
#endif
  // The software backend does not support rendering notifiers or transforms.
  const auto wall_error = ui_->wall->window().set_rendering_notifier(
      [](slint::RenderingState, slint::GraphicsAPI) {});
  ui_->main->set_scale_supported(main_error != slint::SetRenderingNotifierError::Unsupported);
  ui_->wall->set_scale_supported(wall_error != slint::SetRenderingNotifierError::Unsupported);
  ApplyWindowThemes();
  shortcuts::native_fullscreen = config_center_->LocalShortcuts()[shortcuts::Fullscreen];
  keyboard_.SetLocalShortcutHandler([this](shortcuts::Action action) {
    if (action == shortcuts::Fullscreen) {
      if (!focus_on_stream_window_ || !ui_->gallery_control_id.empty()) return false;
      devices_.RequestFullscreenToggle();
      return true;
    }
    auto* view = FindStreamView(controlled_remote_id_);
    if (!view) return false;
    if (action == shortcuts::CycleCursor) {
      if (!focus_on_stream_window_ || !ui_->gallery_control_id.empty() || ui_->releasing_input ||
          view->window->get_local_input_active()) return false;
      const auto next = view->cursor_mode == StreamCursorMode::Hidden ? StreamCursorMode::Local
          : view->cursor_mode == StreamCursorMode::Local ? StreamCursorMode::Remote : StreamCursorMode::Hidden;
      return SelectStreamCursorMode(*view, next);
    }
    if (action == shortcuts::ToggleWindow) {
      if (!focus_on_stream_window_ || ui_->input_display >= 0 || !ui_->gallery_control_id.empty() ||
          view->window->get_local_input_active() || ui_->releasing_input) return false;
      ui_->window_toggle_requested = true;
      return true;
    }
    if (action == shortcuts::PreviousTab || action == shortcuts::NextTab)
      return QueueDisplayTab(*view, action == shortcuts::NextTab ? 1 : -1);
    if (action != shortcuts::ExitGame || !focus_on_stream_window_ || ui_->input_display >= 0 ||
        !ui_->gallery_control_id.empty() || !view->window->get_game_mode_enabled()) return false;
    // SyncPointerShift can drain the keyboard in the middle of a button
    // press. Finish that input before releasing the captured mouse.
    view->game_exit_requested = true;
    return true;
  });
  drain_keyboard_ = std::make_shared<std::function<void()>>([this] {
    if (exit_ || !start_keyboard_capturer_ || !keyboard_capturer_is_started_) return;
#if defined(__linux__) && !defined(__OHOS__)
    SyncXWaylandWindowActivation();
#else
    if (ui_->gallery_control_id.empty()) {
      if (auto* stream = FindStreamView(controlled_remote_id_))
        SetStreamKeyboardFocus(*stream, true, ui_->input_display);
    } else {
      SyncStreamKeyboardFocus();
    }
#endif
    if (start_keyboard_capturer_ && focus_on_stream_window_)
      devices_.DrainCapturedKeyboardInput();
  });
  auto wake_keyboard = [weak = std::weak_ptr(drain_keyboard_)] {
    slint::invoke_from_event_loop([weak] {
      if (const auto drain = weak.lock()) (*drain)();
    });
  };
#ifdef _WIN32
  ui_->window_shortcut.SetKeyboardWakeup(std::move(wake_keyboard));
#else
  devices_.SetKeyboardWakeup(std::move(wake_keyboard));
#endif
#if defined(__linux__) && !defined(__OHOS__)
  // Headless sessions already report the corrections in the log.
  if (!HeadlessConsole::Instance().active() && !std::getenv("CROSSDESK_HEADLESS_ACTIVE"))
#endif
  {
    std::string details;
    for (const auto& correction : config_center_->TakeInvalidStartingBitrates()) {
      if (!details.empty()) details += "\n";
      details += correction.key + " = ";
      if (!correction.entered.empty()) details += correction.entered + " → ";
      details += std::to_string(correction.fallback_bps) + " bps";
    }
    ui_->main->set_config_warning(UiText(details));
  }
  for (const auto& window : {ui_->main, ui_->wall}) {
    window->set_ip_direct_enabled(config_center_->IsIpDirectEnabled());
    window->set_update_server_host(kUpdateServerHost);
  }
  ui_->main->set_lan_mode(config_center_->GetConnectionMode() ==
                          ConfigCenter::CONNECTION_MODE::DIRECT_IP);
#if defined(__APPLE__)
  keyboard_.MonitorMacDeadKeys([this](bool held) {
    if (!ui_ || exit_ || ui_->releasing_input || controlled_remote_id_.empty() ||
        (keyboard_capturer_is_started_ && !keyboard_capturer_uses_window_events_) ||
        privacy_.Snapshot().input_blocked) return false;
    if (!ui_->gallery_control_id.empty()) {
      if (!SyncGalleryInputFocus()) return false;
    } else {
      auto* view = FindStreamView(controlled_remote_id_);
      const int slot = ui_->input_display;
      if (!view || (slot >= 0 && !view->display_windows.contains(slot)) ||
          !AcceptStreamInput(*view, slot) || !UpdateStreamKeyboardCapture(*view)) return false;
    }
    MappedTypingKeys keys;
    return held || !TranslatesLayoutKeys(CurrentKeyboardLayoutMode(keys));
  });
#elif defined(_WIN32)
  ui_->session_end.Start();
  ui_->window_shortcut.SetLockKeyHandler(
      [this](HWND target, int key, bool down, bool repeat) {
        if (!ui_ || exit_ || !target || target != GetForegroundWindow() ||
            controlled_remote_id_.empty() || privacy_.Snapshot().input_blocked)
          return false;
        if ((!down || repeat) && !keyboard_.HasWindowPress(key)) return false;
        if (!ui_->gallery_control_id.empty()) {
          if (ui_->gallery_transition.Active() || target != ui_->wall->window().win32_hwnd())
            return false;
        } else {
          // The native hook owns both edges while active.
          if (keyboard_capturer_is_started_ && !keyboard_capturer_uses_window_events_)
            return false;
          auto* view = FindStreamView(controlled_remote_id_);
          const int slot = ui_->input_display;
          if (!view || (slot >= 0 && !view->display_windows.contains(slot))) return false;
          const auto& window = slot < 0 ? view->window->window()
                                        : view->display_windows.at(slot).window->window();
          if (target != window.win32_hwnd() || !AcceptStreamInput(*view, slot) ||
              !UpdateStreamKeyboardCapture(*view)) return false;
        }
        if (!repeat) keyboard_.SendKeyCommand(key, down);
        return true;
      });
  if (!ui_->window_shortcut.Start([this](HWND target, int chord) {
        if (!ui_ || exit_ || !target || target != GetForegroundWindow()) return false;
        const auto bindings = config_center_->LocalShortcuts();
        const bool toggle = chord == bindings[shortcuts::ToggleWindow];
        if (!toggle && chord != bindings[shortcuts::Fullscreen]) return false;
        for (auto& [_, view] : ui_->streams) {
          if (view.Visible() && target == view.window->window().win32_hwnd())
            return RequestWindowShortcut(view, toggle ? shortcuts::ToggleWindow : shortcuts::Fullscreen);
        }
        return false;
      }, [this](const MSG& release) { devices_.ObserveWindowKeyRelease(release); })) {
    LOG_WARN("Could not install the window keyboard message hook");
  }
#endif
  const auto last_presented = config_center_->GetLastPresentedRelease();
  ui_->main->set_release_welcome_pending(
      last_presented.empty() || IsNewerVersion(last_presented, CROSSDESK_VERSION));
#if defined(__APPLE__)
  SetMacStreamImmersiveFullscreen(config_center_->IsMacosImmersiveFullscreenEnabled());
  ui_->video_scheduler.Start([this](double queued_ms) {
    for (auto& [_, view] : ui_->streams)
      if (view.Visible() && view.session->frame_dirty_)
        view.session->video_latency_->RecordFrameWake(queued_ms);
    PresentPendingVideoFrame();
  });
  std::atomic_store_explicit(&video_frame_wakeup_,
      std::make_shared<const std::function<void()>>(
          ui_->video_scheduler.Notifier()), std::memory_order_release);
#else
  // Wake the event loop as decoded frames arrive, including on high-rate
  // streams. The timer also handles redraws when no new frames arrive.
  std::atomic_store_explicit(&video_frame_wakeup_,
      std::make_shared<const std::function<void()>>(
          [this] { RequestVideoPresent(); }), std::memory_order_release);
#endif
  // Keep the native Windows frame. On some OpenGL drivers winit's undecorated
  // window draws at the caption inset while mouse events use the client origin.
#if defined(__linux__) && !defined(__OHOS__)
  // COSMIC ignores position changes on mapped XWayland windows. Let winit
  // initiate the move on its own X connection so it can release the grab.
  if (use_xwayland_gui_) {
    if (!ui_->x11_focus_display) ui_->x11_focus_display = XOpenDisplay(nullptr);
    ui_->native_titlebar_move = X11SupportsWindowMove(ui_->x11_focus_display);
  }
  ui_->ConfigureLinuxTitlebar(ui_->main, use_x11_custom_titlebar_);
  ui_->ConfigureLinuxTitlebar(ui_->wall, use_x11_custom_titlebar_);
  // Set this only at startup so dismissing the notice lasts until exit.
  ui_->main->set_wayland_notice_open(is_wayland_session);
#endif
  ui_->main->set_release_note_blocks(ui_->release_note_blocks_model);
  RegisterFontAwesome(ui_->main->window());
  ui_->main->set_recent_connections(ui_->recent_model);
  LoadHistoryWorkspace();
  ui_->wall->set_gallery_tiles(ui_->gallery_model);
  ui_->wall->set_gallery_selected_devices(ui_->gallery_selected_model);
  ui_->wall->set_gallery_network_devices(ui_->gallery_network_model);
  ui_->wall->set_gallery_mode(true);
  ui_->wall->set_release_note_blocks(ui_->release_note_blocks_model);
  ui_->wall->set_update_open(false);
  RegisterFontAwesome(ui_->wall->window());
  // The first DeskHub window is 960 x 720 logical pixels including its titlebar.
  // Slint sizes the client area, which excludes native window decorations.
  auto default_gallery_size =
      slint::LogicalSize(slint::Size<float>{960.0f, 720.0f});
#if defined(_WIN32)
  default_gallery_size =
      WindowsGalleryClientSize(ui_->wall->window(), default_gallery_size);
#elif defined(__APPLE__)
  default_gallery_size.height -= MainWindowInitialPositionYOffset();
#endif
  ui_->gallery_window.wall_size = default_gallery_size;
  try {
    std::ifstream file(std::filesystem::path(cache_path_) / "deskhub.json.window");
    if (file) {
      const auto saved = nlohmann::json::parse(file);
      const int width = std::clamp(
          saved.value("width", int(default_gallery_size.width)), 640, 7680);
      const int height = std::clamp(
          saved.value("height", int(default_gallery_size.height)), 486, 4320);
      ui_->gallery_window.wall_size =
          slint::LogicalSize(slint::Size<float>{float(width), float(height)});
      ui_->gallery_window.wall_fullscreen = saved.value("fullscreen", false);
      ui_->gallery_window.wall_maximized = saved.value("maximized", false);
#if defined(__APPLE__)
      // Older state used Slint's cached zoom flag, which could misclassify the
      // fixed-size connection window as maximized. Keep its geometry/fullscreen
      // state, but only trust the maximized flag written by the native check.
      if (saved.value("version", 1) < 2)
        ui_->gallery_window.wall_maximized = false;
#endif
      if (saved.contains("wall_x"))
        ui_->gallery_window.wall_position =
            slint::LogicalPosition({saved.at("wall_x").get<float>(),
                                    saved.at("wall_y").get<float>()});
      if (saved.contains("connection_x"))
        ui_->connection_window.connection_position =
            slint::LogicalPosition({saved.at("connection_x").get<float>(),
                                    saved.at("connection_y").get<float>()});
      ui_->gallery_window.position_scale = saved.value("wall_position_scale", 0.0f);
      ui_->connection_window.position_scale = saved.value("connection_position_scale", 0.0f);
      const float tile_width = saved.value("tile_width", 216.0f);
      if (std::isfinite(tile_width))
        // The rendered grid constrains the restored width to available space.
        ui_->wall->set_gallery_tile_width(std::max(tile_width, 184.0f));
      const float focus_rail_height = saved.value("focus_rail_height", 70.875f);
      if (std::isfinite(focus_rail_height))
        ui_->wall->set_gallery_focus_rail_height(std::max(focus_rail_height, 54.0f));
    }
  } catch (...) {
    LOG_WARN("Could not restore DeskHub window state");
  }
  ui_->connection_window.BeginRestore();
  ResetSettingsUi();
  ResetSettingsUi(true);
  ui_->main->set_controllers(ui_->controller_model);
  ui_->main->on_controller_selected([this](int index) {
    if (index >= 0 && index < static_cast<int>(ui_->controller_ids.size()))
      selected_server_remote_id_ = ui_->controller_ids[index];
  });
  ui_->main->on_send_controller_file([this](slint::SharedString id) {
    OpenFileManager(std::string(id));
  });
  ui_->main->on_disconnect_controller([this](slint::SharedString id) {
    CloseServerController(std::string(id));
  });
  ui_->main->on_disconnect_all_controllers([this] {
    const auto ids = ui_->controller_ids;
#if defined(__linux__) && !defined(__OHOS__)
    if (x11_desktop_) {
      x11_desktop_->DisconnectAll();
      for (const auto& id : ids)
        if (id.starts_with("lan/")) CloseServerController(id);
      return;
    }
#endif
    for (const auto& id : ids) CloseServerController(id);
  });
  BindMainCallbacks();
  BindWakeCallbacks();
  BindMainCallbacks(true);
  InitializeSystemTray();
  UpdateLocalization();
  SyncMainWindow();
}

void GuiApplication::PresentInitialMainWindow() {
  if (!ui_) {
    return;
  }
  ui_->login_launch_tray.Cancel();
  ui_->main->show();
#if _WIN32
  ConfigureWindowsWindowIcons(ui_->main->window().win32_hwnd());
#elif defined(__APPLE__)
  ConfigureMainWindowChrome(ui_->main->window().appkit_view());
  PrepareNativeFileDialog();
#endif
}

void GuiApplication::ShowMainWindow(const std::string& activation_token) {
#if !defined(__linux__) || defined(__OHOS__)
  (void)activation_token;
#endif
  if (!ui_) {
    return;
  }
  ui_->login_launch_tray.Cancel();
  if (!ui_->main->window().is_visible()) {
#if defined(__APPLE__)
    // Reapply the temporary position after remapping, without fitting the
    // fixed window to a narrow remote work area.
    ui_->followed_frame[0].reset();
    const bool restore = !mac_follow_.windows.Following();
#else
    constexpr bool restore = true;
#endif
    if (restore) {
      ui_->connection_window.BeginRestore();
      RestoreWindowGeometry(true);
    }
  }
  ui_->main->show();
  ui_->main->window().set_minimized(false);
#if _WIN32
  const HWND window = ui_->main->window().win32_hwnd();
  ConfigureWindowsWindowIcons(window);
  ShowWindow(window, IsIconic(window) ? SW_RESTORE : SW_SHOW);
  SetForegroundWindow(window);
#endif
#if defined(__APPLE__)
  ConfigureMainWindowChrome(ui_->main->window().appkit_view());
  MacActivateWindow(ui_->main->window().appkit_view());
  // A window restored from the tray may only obtain its NSWindow after the
  // callback returns, so let the regular UI tick configure it.
  ui_->main_native_titlebar_attempts = 30;
#elif defined(__linux__) && !defined(__OHOS__)
  // Mapping/unminimizing through Slint is asynchronous. Retry native lookup
  // after the window manager has updated its client list and geometry.
  ui_->main_activation_attempts = 30;
  ui_->main_activation_token = activation_token;
#endif
}

void GuiApplication::InitializeSystemTray() {
#if defined(_WIN32) || defined(__APPLE__) || defined(__linux__)
  if (!ui_) {
    return;
  }
  auto show_window = [this] { ShowMainWindow(); };
  auto hide_window = [this] {
    if (ui_) {
      ui_->main->hide();
    }
  };
  auto open_settings = [this, show_window] {
    if (!ui_) {
      return;
    }
    show_window();
    ui_->main->set_settings_open(true);
  };
  auto exit_app = [this] {
#if _WIN32
    stop_service_on_tray_exit_ = SupportsServiceAutostart();
    platform::WindowsRuntimeDaemon::Instance().Shutdown(false);
#endif
    exit_ = true;
  };
#if _WIN32
  ui_->tray = std::make_unique<WinTray>(
      std::move(show_window), std::move(hide_window),
      std::move(open_settings), std::move(exit_app), LoadSlintTrayIcon(),
      L"CrossDesk", localization_language_index_);
#elif defined(__APPLE__)
  ui_->tray = std::make_unique<MacTray>(
      std::move(show_window), std::move(hide_window), std::move(open_settings),
      std::move(exit_app), "CrossDesk", localization_language_index_);
#elif defined(__OHOS__)
  ui_->tray = std::make_unique<HarmonyTray>(
      std::move(show_window), std::move(hide_window), std::move(open_settings),
      std::move(exit_app), "CrossDesk", localization_language_index_);
#elif (defined(__linux__) && !defined(__OHOS__))
  ui_->tray = std::make_unique<LinuxTray>(
      std::move(show_window), std::move(hide_window),
      std::move(open_settings), std::move(exit_app), "CrossDesk",
      localization_language_index_);
#endif
#endif
}

bool GuiApplication::MinimizeMainWindowToTray() {
  if (!ui_) {
    return false;
  }
#if defined(_WIN32) || defined(__APPLE__) || defined(__linux__)
  return ui_->tray && ui_->tray->MinimizeToTray();
#else
  return false;
#endif
}

void GuiApplication::ApplyWindowThemes() {
  const auto preference = config_center_->GetThemePreference();
#if defined(__APPLE__)
  SetMacApplicationTheme(preference);
#endif
  ui_theme::Apply(ui_->main, preference);
  ui_theme::Apply(ui_->wall, preference);
  for (const auto& [_, stream] : ui_->streams) {
    ui_theme::Apply(stream.window, preference);
    for (const auto& [_, display] : stream.display_windows)
      ui_theme::Apply(display.window, preference);
  }
  for (const auto& [_, browser] : ui_->file_browsers)
    browser->SetTheme(preference);
  if (ui_->transfer_window) ui_theme::Apply(*ui_->transfer_window, preference);
  if (ui_->clipboard_notification) ui_theme::Apply(*ui_->clipboard_notification, preference);
}

void GuiApplication::ResetSettingsUi(bool gallery_window) {
  if (!ui_) {
    return;
  }
#if _WIN32
  if (ui_->path_dialog && ui_->path_dialog->kind == WindowsPathKind::receive_folder &&
      ui_->path_dialog->gallery == gallery_window) {
    CancelWindowsPathDialog();
  }
#endif
  auto& main = ui_->Window(gallery_window);
  ui_->SetShortcutDraft(gallery_window, config_center_->LocalShortcutSettings());
  main->set_language_index(language_button_value_);
  main->set_theme_index(static_cast<int>(config_center_->GetThemePreference()));
  main->set_slint_backend_index(static_cast<int>(config_center_->GetSlintBackend()));
  main->set_codec_index(video_encode_format_button_value_);
  main->set_network_mode_index(config_center_->IsIpDirectOnly() ? 1 :
                               config_center_->IsIpDirectEnabled() ? 2 : 0);
  main->set_can_change_ip_only(CanChangeIpOnlyPolicy());
  main->set_settings_save_error("");
  try {
    const bool listen_all = lan_ ? lan_->identity().listen_all()
                                 : lan::Identity::ReadListenAll(LanDirectory());
    main->set_lan_listen_all(listen_all);
    main->set_lan_listen_all_draft(listen_all);
  } catch (const std::exception& error) {
    main->set_settings_save_error(
        main->global<ui::LanStrings>().invoke_error_message(UiText(error.what())));
  }
  main->set_roughtime_enabled(config_center_->IsRoughtimeEnabled());
  main->set_force_relay_enabled(config_center_->IsForceRelay());
  ResetServerDraft(gallery_window);
#ifdef _WIN32
  // The machine setting can also be changed by the CLI or another admin.
  enable_autostart_ = config_center_->IsEnableAutostart();
  main->set_vb_cable_setup_visible(true);
  main->set_capture_all_audio_outputs_available(ProcessAudioLoopback::IsSupported());
  main->set_capture_all_audio_outputs(config_center_->IsCaptureAllAudioOutputsEnabled());
  RefreshVbCableEndpoint();
#endif
  main->set_autostart_enabled(enable_autostart_);
  main->set_keep_awake_index(static_cast<int>(config_center_->GetKeepAwakeMode()));
#if defined(__OHOS__)
  main->set_autostart_system_managed(true);
#endif
  main->set_daemon_enabled(enable_daemon_);
  main->set_save_remote_previews(config_center_->IsSaveRemotePreviews());
  main->set_confirm_file_transfer_close(config_center_->ConfirmFileTransferClose());
#if CROSSDESK_HAS_UPDATER
  const bool updates_supported = updater_ && updater_->Supported();
  main->set_auto_download_updates_supported(updates_supported);
  main->set_auto_install_updates_supported(updates_supported && updater::Controller::kSupportsIdleInstall);
  main->set_auto_download_updates(config_center_->AutoDownloadUpdates());
  main->set_auto_install_updates(main->get_auto_install_updates_supported() &&
                                 config_center_->AutoInstallUpdates());
#endif
  main->set_desktop_realtime_rate_control(config_center_->IsDesktopRealtimeRateControlEnabled());
  main->set_clipboard_sync_enabled(config_center_->IsClipboardSyncEnabled());
  main->set_pause_video_when_minimized(config_center_->IsPauseVideoWhenMinimized());
  main->set_mute_local_audio_available(SpeakerCapturer::SupportsMutedOutput());
  main->set_mute_local_audio(config_center_->IsMuteLocalAudio());
#ifndef __OHOS__
  main->set_auto_switch_microphone_input_available(true);
  main->set_auto_switch_microphone_input(config_center_->AutoSwitchMicrophoneInput());
#endif
  main->set_privacy_on_connect_enabled(
      config_center_->IsEnablePrivacyScreen());
  main->set_privacy_local_unlock_allowed(config_center_->IsPrivacyLocalUnlockAllowed());
#ifdef __APPLE__
  main->set_auto_virtual_display_available(true);
  main->set_auto_virtual_display(config_center_->IsAutoVirtualDisplay());
  main->set_immersive_fullscreen_available(true);
  main->set_immersive_fullscreen(config_center_->IsMacosImmersiveFullscreenEnabled());
#endif
  main->set_lock_on_disconnect_enabled(config_center_->IsLockOnDisconnect());
  main->set_trusted_devices_only(config_center_->IsTrustedDevicesOnly());
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  main->set_privacy_setting_available(!IsWaylandSession());
  const auto mode = config_center_->GetPrivacyScreenMode();
  const auto& modes = kPrivacyScreenModes;
  const auto selected = std::find(std::begin(modes), std::end(modes), mode);
  main->set_privacy_mode_index(selected == std::end(modes) ? 0 : static_cast<int>(selected - modes));
  main->set_lock_on_disconnect_available(true);
#else
  main->set_privacy_setting_available(false);
  main->set_lock_on_disconnect_available(false);
#endif
#if defined(__OHOS__)
  // The sandbox default is not the system desktop. Show the actual receive
  // location until a public directory has been selected and authorized.
  main->set_file_save_path(UiText(file_transfer_save_path_buf_[0]
      ? std::string(file_transfer_save_path_buf_)
      : FileReceiver().OutputDir().string()));
#else
  main->set_file_save_path(file_transfer_save_path_buf_);
#endif
  const auto proxy = config_center_->GetProxySettings();
  main->set_proxy_mode_index(static_cast<int>(proxy.mode));
  main->set_system_proxy_display(UiText(proxy.mode == ProxyMode::System ? proxy.url : ""));
  main->set_legacy_proxy_available(proxy.mode == ProxyMode::SignalingOnly);
  main->set_signaling_proxy(UiText(proxy.url));
  main->set_proxy_username(UiText(proxy.username));
  main->set_proxy_password("");
  main->set_proxy_has_password(!proxy.credential.empty());

  main->set_self_host_settings_error("");
  main->set_gallery_resolution_index(ui_->gallery.stream_settings.resolution);
  main->set_gallery_frame_rate_index(ui_->gallery.stream_settings.FrameRateIndex());
  main->set_gallery_resolution_draft(ui_->gallery.stream_settings.resolution);
  main->set_gallery_frame_rate_draft(ui_->gallery.stream_settings.FrameRateIndex());
  main->set_gallery_bandwidth_index(ui_->gallery.stream_settings.BandwidthIndex());
  main->set_gallery_bandwidth_draft(ui_->gallery.stream_settings.BandwidthIndex());
  main->set_gallery_settings_error("");
}

void GuiApplication::BindMainCallbacks(bool gallery_window) {
  auto* main = ui_->Window(gallery_window).operator->();
  main->on_gallery_pointer([this, main](slint::PointerEventButton button,
                                 slint::PointerEventKind kind, float x,
                                 float y) {
    if (SyncGalleryInputFocus())
      SendPointerInput(static_cast<int>(button), static_cast<int>(kind), x, y,
                       main->get_gallery_pointer_shift());
  });
  main->on_gallery_scroll([this, main](float dx, float dy, float x, float y) {
    if (SyncGalleryInputFocus())
      SendScrollInput(dx, dy, x, y, main->get_gallery_pointer_shift(),
                      IsPreciseScrollEvent(main->window()));
  });
  main->on_gallery_key([this](slint::SharedString text, bool pressed,
                             bool ctrl, bool alt, bool shift, bool meta) {
    if (pressed && !ui_->gallery_control_id.empty()) {
      const int binding = config_center_->LocalShortcuts()[shortcuts::ReleaseGallery];
      const int chord = WindowShortcut(std::string(text), ctrl, alt, shift, meta);
      // Older clients accepted either Control or Meta for the default release.
      const bool legacy = binding == shortcuts::kDefaults[shortcuts::ReleaseGallery] &&
          (chord == (shortcuts::kCtrl | shortcuts::kShift | 0x1B) ||
           chord == (shortcuts::kMeta | shortcuts::kShift | 0x1B));
      if (binding && (binding == chord || legacy)) {
        ReleaseControl();
        return;
      }
    }
    if (SyncGalleryInputFocus()) SendKeyInput(std::string(text), pressed, ctrl, alt, shift, meta);
  });
  main->on_open_gallery([this] { ShowGalleryWindow(); });
  main->on_connection_mode_changed([this, main](bool lan_mode) {
    if (!IdConnectionsAllowed()) return;
    const auto mode = lan_mode ? ConfigCenter::CONNECTION_MODE::DIRECT_IP
                               : ConfigCenter::CONNECTION_MODE::DEVICE_ID;
    if (config_center_->SetConnectionMode(mode) != 0) {
      LOG_WARN("Could not save connection mode preference");
      main->set_offline_warning(UiText(
          localization::Literal("无法保存连接模式，下次启动可能不会恢复当前模式。", localization_language_index_)));
    }
  });
  main->on_toggle_gallery_fullscreen(
      [this] { ToggleGalleryFullscreen(); });
  main->on_gallery_action(
      [this, main](slint::SharedString action, slint::SharedString value) {
        GalleryAction(std::string(action), std::string(value),
                      main->get_gallery_mode());
      });
  main->on_gallery_swap([this, main](slint::SharedString source,
                                     slint::SharedString target) {
    if (!main->get_gallery_mode()) return true;
    auto updated = ui_->gallery;
    if (!updated.SwapPositions(std::string(source), std::string(target),
                               ui_->gallery_ids))
      return true;
    if (!updated.Save(ui_->gallery_path)) return false;
    ui_->gallery = std::move(updated);
    ui_->gallery_synced = {};
    SyncGallery();
    return true;
  });
  main->on_gallery_add_device(
      [this](slint::SharedString id, slint::SharedString password,
             slint::SharedString group, bool remember) {
        return AddGalleryDevice(std::string(id), std::string(password),
                                std::string(group), remember);
      });
  main->on_gallery_add_ip(
      [this](slint::SharedString endpoint, slint::SharedString password,
             slint::SharedString group, bool remember) {
        return AddGalleryDevice(std::string(endpoint), std::string(password),
                                std::string(group), remember, true);
      });
  main->on_gallery_import_recent([this](slint::SharedString group) {
    return ImportGalleryRecent(std::string(group));
  });
  main->on_device_group_action(
      [this, main](slint::SharedString action, slint::SharedString value) {
        DeviceGroupAction(std::string(action), std::string(value),
                          main->get_gallery_mode());
      });
  main->on_device_group_save([this, main](slint::SharedString group) {
    return SaveDeviceGroups(std::string(group), main->get_gallery_mode());
  });
  main->on_recent_group_selected([this](int index) {
    if (index == 1) ui_->recent_group_filter = "";
    else if (index >= 2 && index - 2 < int(ui_->recent_filter_groups.size()))
      ui_->recent_group_filter = ui_->recent_filter_groups[index - 2];
    else ui_->recent_group_filter.reset();
    SyncMainWindow();
  });
  main->on_recent_direction_selected([this] { SyncMainWindow(); });
  main->on_rename_group(
      [this, main](slint::SharedString old_name, slint::SharedString new_name) {
        return RenameGroup(std::string(old_name), std::string(new_name),
                           main->get_gallery_mode());
      });
  main->on_delete_group([this](slint::SharedString name) {
    return DeleteGroup(std::string(name));
  });
  main->on_delete_announcement([this](slint::SharedString id,
                                          slint::SharedString revision) {
    const auto parse = [](const slint::SharedString& value)
        -> std::optional<int64_t> {
      const std::string_view text(value.data());
      int64_t number = 0;
      const auto result =
          std::from_chars(text.data(), text.data() + text.size(), number);
      if (result.ec != std::errc{} ||
          result.ptr != text.data() + text.size() || number <= 0)
        return std::nullopt;
      return number;
    };
    const auto announcement_id = parse(id);
    const auto announcement_revision = parse(revision);
    if (!announcement_id || !announcement_revision) return;
    announcements_.Dismiss(*announcement_id, *announcement_revision);
    SyncAnnouncements();
  });
  main->on_refresh_announcements([this] { announcements_.Refresh(); });
  main->on_read_all_announcements([this] {
    announcements_.ReadAll();
    SyncAnnouncements();
  });
  main->on_open_announcement_link([this](slint::SharedString link) {
    const std::string url(link);
    if (announcement_text::IsWebUrl(url)) OpenUrl(url);
  });
  main->on_load_more_announcements([this] {
    announcements_.LoadMore();
    SyncAnnouncements();
  });
  main->on_open_announcement([this](slint::SharedString id,
                                         slint::SharedString revision) {
    const auto snapshot = announcements_.Get();
    for (const auto& item : snapshot.items) {
      if (std::to_string(item["id"].get<int64_t>()) != id.data() ||
          std::to_string(item["revision"].get<int64_t>()) != revision.data())
        continue;
      ui_->announcement_selected_id = id.data();
      ui_->announcement_selected_revision = revision.data();
      ui_->announcement_version = UINT64_MAX;
      announcements_.Read(item["id"], item["revision"]);
      SyncAnnouncements();
      break;
    }
  });
  main->window().on_close_requested([this, main] {
    // Only sessions exclusive to DeskHub end when its window closes.
    if (main->get_gallery_mode()) CloseGalleryWindow();
    else MinimizeMainWindowToTray();
    return slint::CloseRequestResponse::HideWindow;
  });
  main->on_main_title_drag([this, main](int phase, float x, float y) {
    if (ui_) {
      DragWindow(ui_->Window(main->get_gallery_mode()), phase, x, y,
                 main->get_gallery_mode() ? ui_->gallery_drag : ui_->main_drag);
    }
  });
  main->on_minimize_main_window([this, main] {
    if (ui_) {
      main->window().set_minimized(true);
    }
  });
  main->on_close_main_window([this, main] {
    if (!ui_) {
      return;
    }
    if (main->get_gallery_mode()) CloseGalleryWindow();
    else MinimizeMainWindowToTray();
    main->hide();
  });
  main->on_copy_local_id([this] {
    if (server_switching_ || !client_id_[0]) return false;
    if (!SDL_SetClipboardText(client_id_)) {
      LOG_WARN("Copy local id failed: {}", SDL_GetError());
      return false;
    }
    return true;
  });
  main->on_is_invite([](slint::SharedString input) {
    return !TemporaryPassword::Normalize(std::string_view(input)).empty();
  });
  main->on_parse_invite_uses([](slint::SharedString value) {
    const std::string_view text(value);
    int uses = 0;
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, uses);
    return result.ec == std::errc{} && result.ptr == end && uses > 0 &&
           uses <= TemporaryPassword::max_uses ? uses : 0;
  });
  main->on_manage_invite([this, main](slint::SharedString action, int minutes, int uses) {
    ManageInvite(main->get_lan_mode(), std::string(action), minutes, uses);
    SyncTemporaryPassword();
  });
  main->on_copy_password([this](slint::SharedString password) {
    return !server_switching_ && !password.empty() && clipboard_.SetLocalTextWithoutSync(std::string(password));
  });
  main->on_signal_reconnect_requested([this](bool register_device) {
    if (!server_switching_ && (!HasRegistration() ||
        (managed_host_frontend_ && config_center_->IsSelfHosted() && !client_id_[0]))) {
      SwitchServer(config_center_->ActiveServer());
      return;
    }
#ifdef _WIN32
    if (DetachedHostFrontend() && service_host_in_other_session_) {
      offline_warning_text_ = localization::host_other_session[localization_language_index_];
      show_offline_warning_window_ = true;
      return;
    }
#endif
    LOG_INFO("Signal reconnect requested from the status bar");
    if (ForceSignalReconnect(register_device) != 0) {
      LOG_WARN("Signal reconnect could not be started");
      offline_warning_text_ = localization::host_reconnect_failed[localization_language_index_];
      show_offline_warning_window_ = true;
    }
  });
  main->on_toggle_password_visibility([this, main] {
    show_password_ = !show_password_;
    main->set_password_visible(show_password_);
  });
  main->on_reset_password([this, main](slint::SharedString value) {
    const std::string password(value);
    if (!main->get_lan_mode()) return RequestPasswordChange(password);
    if (!lan::ValidPassword(password)) return false;
    if (!LanAvailable()) return true;  // The initialization error is shown on the main view.
    try {
      lan_error_.clear();
      lan_->SetPassword(password);
      main->set_lan_password_pending(lan_->password_pending());
    } catch (const std::exception& error) {
      lan_error_ = error.what();
    }
    return true;
  });
  main->on_refresh_password([this] {
    const auto password = GenerateRandomPassword(password_saved_);
    if (!password) {
      LOG_ERROR("Could not generate a random password");
      offline_warning_text_ = localization::failed[localization_language_index_];
      show_offline_warning_window_ = true;
      return;
    }
    RequestPasswordChange(*password);
  });
  main->on_lan_select_address([this, main](slint::SharedString address) {
    if (!LanAvailable()) {
      main->set_lan_endpoint_error(UiText(lan_error_.empty() ? "Busy" : lan_error_));
      return false;
    }
    try {
      lan_->identity().SelectAddress(std::string(address));
      const auto port =
          UiText(std::to_string(lan_->PortFor(std::string(address))));
      main->set_lan_listener_ip(address);
      main->set_lan_listener_ipv6(std::string(address).find(':') !=
                                  std::string::npos);
      main->set_lan_listener_port(port);
      main->set_lan_local_port(port);
      main->set_lan_port_dirty(false);
      main->set_lan_endpoint_error("");
      return true;
    } catch (const std::exception& error) {
      main->set_lan_endpoint_error(UiText(error.what()));
      return false;
    }
  });
  main->on_lan_configure([this, main](slint::SharedString address,
                                      slint::SharedString port) {
    if (!LanAvailable()) {
      main->set_lan_endpoint_error(UiText(lan_error_.empty() ? "Busy" : lan_error_));
      return false;
    }
    try {
      const auto port_number = lan::ParsePort(std::string(port));
      lan_->Configure(std::string(address), port_number);
      const auto normalized_port = UiText(std::to_string(port_number));
      main->set_lan_listener_ip(address);
      main->set_lan_listener_ipv6(std::string(address).find(':') !=
                                  std::string::npos);
      main->set_lan_listener_port(normalized_port);
      main->set_lan_local_port(normalized_port);
      main->set_lan_port_dirty(false);
      lan_error_.clear();
      main->set_lan_endpoint_error("");
      return true;
    } catch (const std::exception& error) {
      main->set_lan_endpoint_error(UiText(error.what()));
      return false;
    }
  });
  main->on_lan_reset_password([this] {
    if (LanAvailable()) {
      lan_error_.clear();
      lan_->ResetPassword();
    }
  });
  main->on_lan_copy_text([this](slint::SharedString value) {
    if (!SDL_SetClipboardText(std::string(value).c_str())) {
      lan_error_ = "Cannot copy text";
      return false;
    }
    return true;
  });
  main->on_lan_prepare_connect([this, main, gallery_window](slint::SharedString endpoint, bool use_saved_password) {
    if (ui_->Window(!gallery_window)->get_lan_open() || lan_connecting_)
      return UiText("Busy");
    try {
      const auto [address, port] = lan::ParseEndpoint(Trim(std::string(endpoint)), 52888);
      if (!LanAvailable()) return UiText(lan_error_.empty() ? "Busy" : lan_error_);
      lan_expected_key_.clear();
      lan_saved_password_ = false;
      main->set_lan_key_change("");
      main->set_lan_prompt_endpoint(UiText(lan::FormatEndpoint(address, port)));
      main->set_lan_remote_address(UiText(address));
      main->set_lan_remote_port(UiText(std::to_string(port)));
      main->set_lan_retry_after(lan_->RetryAfter(address, port));
      // History is newest first. Match both address and port, and only use
      // the latest matching record when an endpoint has been reused.
      for (const auto& [_, recent] : recent_connections_) {
        if (recent.lan.address != address ||
            recent.lan.port != port)
          continue;
        lan_expected_key_ = recent.lan.fingerprint;
        const auto origin = gallery_window ? Thumbnail::ConnectionOrigin::Background
                                           : Thumbnail::ConnectionOrigin::Foreground;
        const auto password = use_saved_password && recent.remember_password
            ? thumbnail_->LoadConnectionPassword(recent.remote_id, origin, lan_expected_key_) : "";
        if (lan_expected_key_.empty())
          lan_expected_key_ = PowerTarget(recent.remote_id).pin;
        if (!password.empty()) {
          lan_saved_password_ = true;
          main->set_lan_access_password(UiText(password));
          main->set_lan_remember_password(true);
        }
        break;
      }
      lan_error_.clear();
      main->set_lan_message("");
      return slint::SharedString{};
    } catch (const std::exception& error) {
      return UiText(error.what());
    }
  });
  main->on_lan_cancel_connect([this, main] {
    if (lan_ && lan_connecting_) lan_->Close(lan_connecting_);
    lan_connecting_.reset();
    main->set_lan_connecting(false);
    lan_error_.clear();
    main->set_lan_message("");
  });
  main->on_lan_connect([this, main](slint::SharedString address,
                              slint::SharedString port,
                              slint::SharedString password, bool remember, bool view_only) {
    try {
      ConnectLan(std::string(address), lan::ParsePort(std::string(port)),
                 std::string(password), remember,
                 {.background = main->get_gallery_mode(), .view_only = view_only,
                  .purpose = main->get_lan_files_only() ? RemoteSession::SessionPurpose::FileTransfer
                                                        : RemoteSession::SessionPurpose::Desktop});
      if (lan_connecting_) main->set_lan_key_change("");
    } catch (const std::exception& error) {
      lan_error_ = error.what();
    }
    main->set_lan_connecting(lan_connecting_ != nullptr);
    main->set_lan_message(UiText(lan_error_));
  });
  const auto connect = [this, main](slint::SharedString id) {
    ConnectFromUi(std::string(id), main->get_connect_view_only());
  };
  main->on_connect_requested(connect);
  main->on_format_remote_id([](slint::SharedString value) {
    return UiText(FormatRemotePeerIdInput(std::string_view(value)));
  });
  main->on_recent_connect(connect);
#ifdef _WIN32
  main->on_recent_create_shortcut([this, main](slint::SharedString id) {
    const std::string remote_id(id);
    const auto row = std::find_if(recent_connections_.begin(), recent_connections_.end(),
        [&](const auto& entry) { return entry.second.remote_id == remote_id; });
    bool created = false;
    if (thumbnail_ && !server_switching_ && row != recent_connections_.end()) {
      const auto token = thumbnail_->CreateShortcutToken(row->second);
      created = !token.empty() && thumbnail_->ResolveShortcut(token, recent_connections_) == remote_id &&
          platform::CreateDesktopShortcut(settings_.RecentConnectionDisplayName(row->second), token);
    }
    main->set_offline_warning(UiText(localization::Literal(
        created ? "已创建桌面快捷方式。" : "无法创建桌面快捷方式。", localization_language_index_)));
  });
#endif
  main->on_recent_file_transfer([this](slint::SharedString id) {
    RequestFileTransfer(std::string(id), false);
  });
  main->on_recent_view_only(
      [this](slint::SharedString id) { ConnectFromUi(std::string(id), true); });
  main->on_recent_disconnect([this](slint::SharedString id) {
    const std::string remote_id(id);
    if (auto props = FindRemoteSession(remote_id);
        props && props->connection_status_ == MiniRtcConnectionConnected &&
        !props->closing_) {
      DisconnectSession(props->remote_id_);
      SyncMainWindow();
    }
  });
  main->on_recent_edit_alias(
      [this](slint::SharedString id, slint::SharedString alias) {
        const std::string remote_id(id);
        const std::string trimmed = Trim(std::string(alias));
        if (trimmed.empty()) {
          settings_.EraseRecentConnectionAlias(remote_id);
        } else {
          settings_.SetRecentConnectionAlias(remote_id, trimmed);
        }
        settings_.SaveRecentConnectionAliases();
        reload_recent_connections_ = true;
        ui_->gallery_synced = {};
      });
  main->on_save_recent_password([this](slint::SharedString id, bool lock_screen,
                                       slint::SharedString input, bool blank) -> slint::SharedString {
    const auto error = [this](const char* message) {
      return UiText(localization::Literal(message, localization_language_index_));
    };
    const std::string remote_id(id);
    const auto row = std::find_if(recent_connections_.begin(), recent_connections_.end(),
        [&](const auto& entry) {
          return entry.second.remote_id == remote_id && entry.second.controller_id.empty();
        });
    if (!thumbnail_ || row == recent_connections_.end())
      return error("无法保存密码，请检查系统凭据库后重试。");
    if (blank && (!lock_screen || row->second.platform != HostPlatform::Windows))
      return error("此设备暂不支持自动解锁。");
    unlock::Password password;
    password.blank = blank;
    password.text.assign(input.data(), input.size());
    if (lock_screen) {
      if ((row->second.platform != HostPlatform::Windows && row->second.platform != HostPlatform::Linux &&
           row->second.platform != HostPlatform::Unknown) ||
          !unlock::EditPassword(thumbnail_->UnlockHistoryKey(remote_id), password))
        return error("无法保存密码，请检查系统凭据库后重试。");
    } else {
      if (!row->second.lan.address.empty() && !lan::ValidPassword(password.text))
        return error("访问密码必须为 6 位英文字母或数字，区分大小写。");
      if (password.text.empty() || password.text.size() > 6 ||
          password.text.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz") != std::string::npos)
        return error("请输入 1–6 位英文字母或数字密码");
      const auto result = thumbnail_->EditConnectionPassword(remote_id, password.text);
      if (result == Thumbnail::PasswordEditResult::MissingFingerprint)
        return error("请先通过此域名连接并勾选「保存密码」，以确认设备身份。");
      if (result != Thumbnail::PasswordEditResult::Saved)
        return error("无法保存密码，请检查系统凭据库后重试。");
      ReloadRecentConnections();
    }
    return {};
  });
  main->on_recent_delete([this, main](slint::SharedString id) {
    const std::string remote_id(id);
    const auto connection = std::find_if(
        recent_connections_.begin(), recent_connections_.end(),
        [&](const auto& entry) { return entry.second.remote_id == remote_id; });
    if (connection != recent_connections_.end()) {
      if (connection->second.controller_id.empty() && power_.policy.Ready()) {
        power_.Cancel(remote_id);
        if (!power_.policy.Forget(remote_id, Thumbnail::IsLanRecordId(remote_id) ? "lan" :
                                  PowerServer())) {
          main->set_connection_input_error(UiText(localization::Literal("原设置已保留。", localization_language_index_)));
          return;
        }
      }
      if (connection->second.controller_id.empty() &&
          !wake_.Remove(config_center_->ActiveServer().Key(), remote_id)) {
        main->set_connection_input_error(UiText(localization::Literal("原设置已保留。", localization_language_index_)));
        return;
      }
      if (thumbnail_->DeleteThumbnail(connection->first) != 0) return;
#ifdef _WIN32
      // A presence probe can outlive its history row before a session exists.
      if (!connection->second.shortcut_nonce.empty() && !FindRemoteSession(remote_id))
        CancelPendingConnection(remote_id);
#endif
      if (auto session = FindRemoteSession(remote_id);
          session && !session->lan_session_ && !session->was_connected_) {
        if (session->rejoin_ || pending_reconnects_.count(remote_id))
          DisconnectSession(remote_id);
        std::memset(session->remote_password_, 0, sizeof(session->remote_password_));
        session->remember_password_ = false;
      }
      if (ui_->gallery.HasAssignments(remote_id) && !ui_->gallery.Contains(remote_id)) {
        auto updated = ui_->gallery;
        updated.Forget(remote_id);
        if (updated.Save(ui_->gallery_path)) ui_->gallery = std::move(updated);
      }
      settings_.EraseRecentConnectionAlias(remote_id);
      settings_.SaveRecentConnectionAliases();
      reload_recent_connections_ = true;
    }
  });
  main->on_browse_save_path([this, main, gallery_window] {
    const auto& title =
        localization::file_transfer_save_path[localization_language_index_];
#if _WIN32
    if (exit_ || ui_->file_dialog_open) return;
    if (ui_->StartPathDialog(gallery_window, WindowsPathKind::receive_folder,
                             title, std::string(main->get_file_save_path())))
      main->set_receive_folder_pending(true);
#else
    (void)gallery_window;
    const char* folder = tinyfd_selectFolderDialog(
        title.c_str(),
        file_transfer_save_path_buf_[0] ? file_transfer_save_path_buf_
                                        : nullptr);
    if (folder) {
      main->set_file_save_path(folder);
    }
#endif
  });
  BindTrustedDeviceCallbacks(gallery_window);
  main->on_check_proxy([this, main] {
    if (ui_->proxy_check.valid()) return;
    const auto mode = static_cast<ProxyMode>(main->get_proxy_mode_index());
    auto endpoint = mode == ProxyMode::System ? FixedSystemProxy() :
        ConfigCenter::NormalizeNetworkProxy(std::string(main->get_signaling_proxy()));
    if (!endpoint || endpoint->empty()) {
      main->set_proxy_check_result(UiText((mode == ProxyMode::System ? localization::proxy_system_missing :
          localization::network_proxy_invalid)[localization_language_index_]));
      return;
    }
    const auto current = config_center_->GetProxySettings();
    const std::string user = mode == ProxyMode::Manual ? std::string(main->get_proxy_username()) : "";
    std::string password = mode == ProxyMode::Manual ? std::string(main->get_proxy_password()) : "";
    if (!user.empty() && password.empty() && current.username == user && current.url == *endpoint &&
        !config_center_->GetProxyPassword(current, password)) {
      main->set_proxy_check_result(UiText(localization::network_proxy_invalid[localization_language_index_]));
      return;
    }
    const bool self_hosted = main->get_self_hosted_enabled();
    const auto host = self_hosted ? std::string(main->get_server_host()) : config_center_->GetDefaultServerHost();
    const int port = self_hosted ? ParsePort(main->get_server_port()).value_or(0) :
        mode == ProxyMode::SignalingOnly ? config_center_->GetDefaultSignalServerPort() : ConfigCenter::PublicProxySignalPort();
    if (mode == ProxyMode::System) main->set_system_proxy_display(UiText(*endpoint));
    MiniRtcSignalServerAddress parsed{};
    if (MiniRtcParseSignalServerAddress(host.data(), host.size(), &parsed) != 0 || port < 1 || port > 65535) {
      main->set_proxy_check_result(UiText(localization::proxy_unreachable[localization_language_index_]));
      return;
    }
    ui_->proxy_check_target = std::string(parsed.host) + ":" + std::to_string(parsed.port ? parsed.port : port);
    ui_->proxy_check_gallery = main->get_gallery_mode();
    ui_->proxy_check_revision = main->get_proxy_draft_version();
    ui_->main->set_proxy_check_pending(true);
    ui_->Window(true)->set_proxy_check_pending(true);
    main->set_proxy_check_result("");
    ui_->proxy_check = std::async(std::launch::async, [url = *endpoint, user, password = std::move(password), host, port] {
      const MiniRtcNetworkProxy proxy{sizeof(proxy), MiniRtcNetworkProxyVersion, url.c_str(), user.c_str(), password.c_str()};
      return MiniRtcCheckNetworkProxy(&proxy, host.c_str(), port);
    });
  });
  main->on_reset_shortcuts([this, gallery_window] {
    ui_->SetShortcutDraft(gallery_window, {});
  });
  main->on_toggle_shortcut([this, gallery_window](int index) {
    if (index < 0 || index >= shortcuts::Count) return 1;
    auto draft = ui_->shortcut_drafts[gallery_window];
    draft.disabled.flip(index);
    if (shortcuts::Conflict(draft.Active())) return 2;
    ui_->SetShortcutDraft(gallery_window, draft);
    return 0;
  });
  main->on_record_shortcut([this, gallery_window](int index, slint::SharedString text,
                                                  bool ctrl, bool alt, bool shift, bool meta) {
    if (index < 0 || index >= shortcuts::Count) return 1;
    const auto chord = WindowShortcut(std::string(text), ctrl, alt, shift, meta);
    if (!chord) return -1;  // Modifier only, keep recording.
    if (chord == 0x1B) return 0;  // Escape cancels this edit.
    const int value = chord == 0x08 ? 0 : chord;
    if (!shortcuts::Valid(static_cast<shortcuts::Action>(index), value)) return 1;
    auto draft = ui_->shortcut_drafts[gallery_window];
    if (!value || !draft.bindings[index]) draft.disabled.reset(index);
    draft.bindings[index] = value;
    if (shortcuts::Conflict(draft.Active())) return 2;
    ui_->SetShortcutDraft(gallery_window, draft);
    return 0;
  });
  main->on_save_settings([this, main] {
    return SaveSettingsFromUi(main->get_gallery_mode());
  });
  main->on_cancel_settings([this, main] {
    ResetSettingsUi(main->get_gallery_mode());
  });
#if defined(__linux__) && !defined(__OHOS__)
  main->on_portal_action([this, main](ui::PortalAction action, bool enable) {
    if (!main->get_settings_open()) return;
    // Incoming control can begin between paint and click. Never trust the
    // enabled state alone or apply a queued draft after disconnection.
    if (enable && action == ui::PortalAction::Keyboard && !main->get_portal_keyboard_supported())
      return;
    if (enable && (!main->get_portal_supported() || !main->get_portal_local() ||
                   !CanGrantLocalPermission())) return;
    ui_->UpdatePortalSettings(action, enable);
  });
#endif
#if defined(__OHOS__)
  main->on_refresh_autostart_status([] { RefreshHarmonyAutostartStatus(); });
#endif
  main->on_select_server([this, gallery_window](int index) {
    SelectDraftServer(gallery_window, index);
  });
  main->on_edit_server([this, gallery_window](int index) {
    EditDraftServer(gallery_window, index);
  });
  main->on_save_self_hosted_settings([this, gallery_window] {
    return ValidateSelfHostedSettingsFromUi(gallery_window);
  });
  main->on_remove_server([this, main, gallery_window] {
    auto& draft = server_drafts_[gallery_window];
    const int index = main->get_server_edit_index();
    if (index <= 0 || index >= static_cast<int>(draft.size()) ||
        draft[index].Key() == config_center_->ActiveServer().Key()) return;
    const int selected = main->get_server_index();
    draft.erase(draft.begin() + index);
    server_draft_dirty_[gallery_window] = true;
    RefreshServerDraft(gallery_window, selected == index ? -1 : selected - (selected > index));
  });
  main->on_cancel_self_hosted_settings([this, main, gallery_window] {
    SelectDraftServer(gallery_window, main->get_server_index());
  });
  main->on_server_action([this](int action) {
    const auto& change = server_switch_;
    if (!action) return CancelServerSwitch();
    if (change.state != SwitchState::Confirm && change.state != SwitchState::Rejected) return;
    const auto choice = action == 2 ? SwitchAction::Register :
        change.state == SwitchState::Confirm || change.action == SwitchAction::Reuse
            ? SwitchAction::Reuse : SwitchAction::Select;
    SwitchServer(change.target, choice, change.expected_id);
  });
  main->on_cancel_update([this] {
#if CROSSDESK_HAS_UPDATER
    const auto& latest = update_checker_->latest();
    if (updater_ && latest) updater_->Defer(latest->update_envelope);
    if (updater_ && updater_->busy() && !updater_->downloading_in_background()) updater_->Cancel();
#endif
  });
  main->on_open_manual_download([this] {
    const auto& latest = update_checker_->latest();
    OpenUrl(latest && !latest->download_url.empty() ? latest->download_url
                                                   : "https://crossdesk.cn");
  });
  main->on_open_download([this, main] {
#if CROSSDESK_HAS_UPDATER
    const auto& latest = update_checker_->latest();
    if (updater_ && updater_->busy()) return;
    if (updater_ && latest && updater_->Available(latest->update_envelope, latest->version)) {
      // A manual choice, including dismissing the confirmation, takes
      // precedence over this launch's idle timer.
      updater_->Defer(latest->update_envelope);
      ui_->confirming_update = latest->update_envelope;
      main->set_about_open(false);
      main->set_update_open(true);
      main->set_update_confirm_open(true);
      return;
    }
#endif
    main->invoke_open_manual_download();
  });
  main->on_confirm_update([this, main] {
    if (!main->get_update_confirm_open()) return;
    for (const auto& window : {ui_->main, ui_->wall})
      window->set_update_confirm_open(false);
#if CROSSDESK_HAS_UPDATER
    const auto& latest = update_checker_->latest();
    if (!updater_ || updater_->busy() || !latest || !update_checker_->update_available() ||
        ui_->confirming_update != latest->update_envelope ||
        !updater_->Available(latest->update_envelope, latest->version)) return;
    updater_->Start(latest->update_envelope, config_center_->GetUpdateProxy());
    // Disable both windows immediately, before the next polling tick.
    for (const auto& window : {ui_->main, ui_->wall}) {
      window->set_update_download_state(ui::UpdateDownloadState::Idle);
      window->set_update_install_busy(updater_->busy());
      window->set_update_install_failed(
          updater_->state() == updater::Controller::State::Failed);
      window->set_update_install_status("");
    }
#endif
  });
  about::Populate(ui_->Window(gallery_window));
  main->on_open_about_link([this](slint::SharedString url) {
    const std::string link(url);
    if (link.starts_with("https://")) OpenUrl(link);
  });
  main->on_open_website([this] { OpenUrl("https://crossdesk.cn"); });
  main->on_prepare_vb_cable([this] {
#ifdef _WIN32
    std::lock_guard lock(incoming_microphone_mutex_);
    StartVbCableSetupLocked();
#endif
  });
  main->on_open_feedback_github([this, main] {
    if (!OpenUrl("https://github.com/kunkundi/crossdesk/issues/new/choose")) {
      main->set_feedback_succeeded(false);
      main->set_feedback_status(UiText(localization::Literal(
          "无法打开浏览器，请访问 GitHub 项目页面。", localization_language_index_)));
    }
  });
  main->on_copy_diagnostics([this](bool failure) {
    const auto text = DiagnosticReport(failure);
    if (text.empty()) return false;
    return SDL_SetClipboardText(text.c_str());
  });
  main->on_export_diagnostic_logs([this, gallery_window] { ExportDiagnosticLogs(gallery_window); });
  main->on_open_afdian_sponsor([this] {
    OpenUrl("https://afdian.com/a/kunkundi");
  });
  main->on_open_github_sponsor([this] {
    OpenUrl("https://github.com/sponsors/kunkundi");
  });
  main->on_open_kofi_sponsor([this] {
    OpenUrl("https://ko-fi.com/kunkundi");
  });
  main->on_dismiss_release_welcome([this] {
    ui_->main->set_release_welcome_open(false);
    // Retry if the initial write failed while the dialog was on screen.
    if (config_center_->GetLastPresentedRelease() != CROSSDESK_VERSION &&
        config_center_->SetLastPresentedRelease(CROSSDESK_VERSION) != 0) {
      LOG_WARN("Could not persist the displayed release version");
    }
  });
  main->on_check_for_updates([this] {
    update_checker_->RequestCheck();
    SyncMainWindow();
  });
  main->on_connection_cancel([this] {
    DisconnectSession(ui_->connection_dialog_remote_id);
    re_enter_remote_id_ = true;
    show_connection_status_window_ = false;
  });
  main->on_connection_retry([this] {
    const auto id = ui_->connection_dialog_remote_id;
    const auto props = FindRemoteSession(id);
    const auto error = reconnect_errors_.find(id);
    if (error == reconnect_errors_.end() && (!props || !props->join_error_)) return;
    const auto mode = error != reconnect_errors_.end() ? error->second.mode
        : RemoteSession::StartMode{.background = ui_->connection_dialog_gallery && !props->FilesOnly(),
                                   .view_only = props->view_only_.load(),
                                   .load_saved_password = props->used_saved_password_,
                                   .purpose = props->purpose_};
    ConnectTo(id, props && !mode.load_saved_password ? props->remote_password_ : "",
              props && props->remember_password_,
              true, mode);
    SyncConnectionDialog();
  });
  main->on_connection_acknowledge([this] {
    const auto& id = ui_->connection_dialog_remote_id;
    const auto props = FindRemoteSession(id);
    if (reconnect_errors_.count(id) ||
        (props && (props->files_unsupported_ || props->join_error_ || props->connection_status_ == MiniRtcConnectionNoSuchTransmissionId ||
                   props->connection_status_ == MiniRtcConnectionRemoteUnavailable))) {
      DisconnectSession(id);
      re_enter_remote_id_ = true;
    }
    show_connection_status_window_ = false;
  });
  main->on_connection_submit_password([this](slint::SharedString value,
                                             bool remember) {
    const auto props = FindRemoteSession(ui_->connection_dialog_remote_id);
    const std::string password(value);
    const bool temporary = !TemporaryPassword::Normalize(password).empty();
    if (!props || password.empty() || (password.size() > 6 && !temporary)) {
      return;
    }
    if (!props->connection_auth_.Begin(password)) return;
    ui_->connection_password_initialized = false;
    std::memset(props->remote_password_, 0, sizeof(props->remote_password_));
    std::memcpy(props->remote_password_, password.data(), password.size());
    props->remember_password_ = remember && !temporary;
    props->rejoin_ = true;
    if (props->recovery_from_) show_connection_status_window_ = false;
    need_to_rejoin_ = true;
  });
  main->on_open_permissions([this, main] {
#ifdef __APPLE__
    mac_permission_dialog_dismissed_ = false;
    mac_permission_dialog_requested_ = true;
    show_request_permission_window_ = true;
    RefreshMacPermissionStatus(true);
    if (main->get_gallery_mode()) ShowMainWindow();
#endif
  });
  main->on_dismiss_permissions([this] {
#ifdef __APPLE__
    mac_permission_dialog_dismissed_ = true;
    mac_permission_dialog_requested_ = false;
    show_request_permission_window_ = false;
#endif
  });
  main->on_retry_permission_migration([this] {
#ifdef __APPLE__
    StartMacPermissionMigration(true);
#endif
  });
  main->on_request_screen_recording_permission([this] {
#ifdef __APPLE__
    OpenScreenRecordingPreferences();
    mac_screen_recording_permission_requested_ = true;
    RefreshMacPermissionStatus(true);
#endif
  });
  main->on_install_virtual_microphone([this] {
#ifdef __APPLE__
    OpenMacMicrophoneInstaller();
#endif
  });
  main->on_request_accessibility_permission([this] {
#ifdef __APPLE__
    OpenAccessibilityPreferences();
    mac_accessibility_permission_requested_ = true;
    RefreshMacPermissionStatus(true);
#endif
  });
  main->on_open_portable_service([this] {
#if _WIN32 && CROSSDESK_PORTABLE
    if (portable_service_install_state_.load(std::memory_order_acquire) ==
        PortableServiceInstallState::installing) return;
    JoinPortableWindowsServiceInstallThread();
    portable_service_prompt_checked_ = false;
    CheckPortableWindowsService();
    portable_service_needs_repair_ =
        portable_service_needs_repair_ || portable_service_installed_;
    portable_service_install_state_.store(PortableServiceInstallState::idle,
                                          std::memory_order_release);
    show_portable_service_install_window_ = true;
    ShowMainWindow();
#endif
  });
  main->on_install_portable_service([this, main] {
#if _WIN32 && CROSSDESK_PORTABLE
    portable_service_do_not_remind_ = false;
    main->set_portable_service_do_not_remind(false);
    if (main->get_gallery_mode()) ui_->main->show();
    StartPortableWindowsServiceInstall();
#endif
  });
  main->on_cancel_portable_service([this, main] {
#if _WIN32 && CROSSDESK_PORTABLE
    if (portable_service_install_state_.load(std::memory_order_acquire) ==
        PortableServiceInstallState::installing) {
      return;
    }
    portable_service_do_not_remind_ =
        main->get_portable_service_do_not_remind();
    if (portable_service_do_not_remind_ && !portable_service_needs_repair_) {
      portable_service_prompt_suppressed_ = true;
      config_center_->SetPortableServicePromptSuppressed(true);
      show_portable_service_prompt_suppressed_window_ = true;
    }
    show_portable_service_install_window_ = false;
#endif
  });
  main->on_acknowledge_portable_service([this] {
#if _WIN32 && CROSSDESK_PORTABLE
    show_portable_service_install_window_ = false;
    portable_service_installed_ =
        portable_service_install_state_.load(std::memory_order_acquire) ==
        PortableServiceInstallState::succeeded;
    JoinPortableWindowsServiceInstallThread();
#endif
  });
  main->on_acknowledge_portable_service_suppressed([this] {
#if _WIN32 && CROSSDESK_PORTABLE
    show_portable_service_prompt_suppressed_window_ = false;
#endif
  });
}

bool GuiApplication::SaveClipboardSyncSetting(bool enabled) {
  if (config_center_->IsClipboardSyncEnabled() == enabled) return true;
  if (config_center_->SetClipboardSyncEnabled(enabled) != 0) return false;
  clipboard_.SetSyncEnabled(enabled);
  RefreshHostCapabilities();
  for (const auto& window : {ui_->main, ui_->wall})
    window->set_clipboard_sync_enabled(enabled);
  for (auto& [_, view] : ui_->streams) {
    view.window->set_clipboard_globally_enabled(enabled);
    view.window->set_clipboard_save_error("");
  }
  return true;
}

void GuiApplication::BindKeyboardMapping(StreamView& view) {
  view.window->on_mapping_command([this, &view](slint::SharedString action, int row, int index) {
    auto& w = view.window;
    auto& draft = view.mapping;
    const std::string op(action);
    const auto error = [&] {
      w->set_mapping_error(UiText(localization::Literal("保存失败，请重试", localization_language_index_)));
    };
    std::string platform, device;
    {
      std::lock_guard lock(view.session->remote_version_mutex_);
      if (view.session->remote_platform_ == HostPlatform::Unknown) return;
      platform = view.session->MappingScope(false);
      device = view.session->MappingScope(true);
    }
    w->set_mapping_error("");
    if (op == "open" || op == "reset") {
      draft = {};
      draft.local_mac = ClientPlatform() == HostPlatform::MacOS;
      draft.remote_mac = platform == "macos";
      const bool cross = draft.local_mac != draft.remote_mac;
      draft.default_swap = cross && config_center_->IsSwapMacosCtrlCmd();
      auto saved = config_center_->KeyboardMapping(platform);
      auto override_profile = config_center_->KeyboardMapping(device);
      view.device_mapping = override_profile.has_value();
      view.reset_mapping = op == "reset" && view.device_mapping;
      if (op == "reset" && !view.device_mapping) {
        draft.profile.swap = cross;
      } else {
        if (!view.reset_mapping && override_profile) saved = override_profile;
        draft.profile.Decode(saved.value_or(""));
      }
      const auto names = [](auto keys, bool mac, bool linux_host) {
        std::vector<slint::SharedString> labels;
        for (auto key : keys)
          labels.push_back(UiText(linux_host && key == 91 ? "Super" : KeyboardMappingDraft::Name(key, mac)));
        return std::make_shared<slint::VectorModel<slint::SharedString>>(std::move(labels));
      };
      w->set_mapping_sources(names(draft.Sources(), draft.local_mac, ClientPlatform() == HostPlatform::Linux));
      w->set_mapping_targets(names(draft.Targets(), draft.remote_mac, platform == "linux"));
      const auto left = localization::Literal("左 {0}", localization_language_index_);
      const auto right = localization::Literal("右 {0}", localization_language_index_);
      std::vector<slint::SharedString> sources;
      for (auto key : draft.ReplacementSources())
        sources.push_back(UiText(draft.SourceName(key, draft.local_mac, ClientPlatform() == HostPlatform::Linux,
                                                  left, right)));
      w->set_mapping_from_keys(std::make_shared<slint::VectorModel<slint::SharedString>>(std::move(sources)));
      w->set_mapping_to_keys(names(draft.ReplacementTargets(), draft.remote_mac, platform == "linux"));
      w->set_mapping_cross(cross);
      w->set_mapping_open(true);
    } else if (op == "save") {
      const auto& scope = view.device_mapping ? device : platform;
      if (config_center_->SetKeyboardMapping(scope, view.reset_mapping
              ? std::nullopt : std::optional(draft.profile.Encode())) != 0) return error();
      std::shared_lock sessions(remote_sessions_mutex_);
      for (const auto& [id, session] : remote_sessions_) {
        if (!session) continue;
        std::lock_guard lock(session->remote_version_mutex_);
        if (session->MappingScope(false) == platform) session->LoadKeyboardMapping(*config_center_);
      }
      w->set_mapping_open(false);
      return;
    } else {
      if (op == "preset" && index == KeyboardMappingDraft::Custom) {
        w->set_mapping_preset(index);
        return;
      }
      const bool ok = op == "preset" ? draft.SelectPreset(index)
                    : op == "key" ? draft.SelectKey(row, index)
                    : draft.EditReplacement(op, row, index);
      if (!ok && op == "source") {
        w->set_mapping_error(UiText(localization::Literal("这个本地按键已有替代规则", localization_language_index_)));
        return;
      }
      if (!ok) return error();
      view.reset_mapping = false;
    }
    w->set_mapping_device(view.device_mapping && !view.reset_mapping);
    std::vector<ui::KeyReplacement> replacements;
    for (auto rule : draft.Replacements()) {
      ui::KeyReplacement item{};
      item.source = rule.source;
      item.target = rule.target;
      item.enabled = rule.enabled;
      replacements.push_back(item);
    }
    w->set_mapping_can_add(draft.profile.rules.size() < KeyboardProfile::kLimit);
    w->set_mapping_replacements(std::make_shared<slint::VectorModel<ui::KeyReplacement>>(std::move(replacements)));
    w->set_mapping_preset(int(draft.Layout()));
    w->set_mapping_selected(std::make_shared<slint::VectorModel<int>>(
        std::vector<int>{draft.Selection(0), draft.Selection(1), draft.Selection(2)}));
  });
}

void GuiApplication::BindStreamCallbacks(StreamView& view) {
  BindKeyboardMapping(view);
  auto& stream = view.window;
  stream->on_select_cursor_mode([this, &view](int index) {
    SelectStreamCursorMode(view, static_cast<StreamCursorMode>(index));
  });
  stream->set_session_unlock_can_save(unlock::VaultAvailable());
  stream->on_submit_session_unlock([this, &view](slint::SharedString text, bool remember, bool blank) {
    if (text.size() > 1024) return;
    auto password = std::make_shared<unlock::Password>();
    password->blank = blank;
    password->text.assign(text.data(), text.size());
    SubmitSessionUnlock(view.session, std::move(password), remember);
  });
  stream->on_cancel_session_unlock([&view] {
    auto& state = view.session->unlock_;
    std::lock_guard lock(state.mutex);
    state.to_save.reset();
    state.saved.reset();
    state.step = unlock::Step::done;
    state.notice.clear();
  });
#if defined(__APPLE__)
  stream->on_fullscreen_video_inset([&view](float width, float height) {
    return StreamWindowVideoTransitionInset(view.window->window().appkit_view(), width, height);
  });
#endif
#ifndef __OHOS__
  stream->set_sensitivity_capture_enabled(true);
  stream->on_toggle_game_mode([this, &view] {
    if (view.window->get_game_mode_enabled()) {
      EndGameMouse(view);
      return;
    }
    if (!view.session->relative_mouse_supported_ || !AcceptStreamInput(view)) return;
    ReleasePressedMouseButtons();
    view.window->invoke_reset_pressed_input();
    ResetPointerMotion();
    view.window->set_game_mode_enabled(true);
  });
  stream->on_capture_game_mouse([this, &view](float x, float y) {
    if (!AcceptStreamInput(view) || !view.window->get_game_mode_enabled() ||
        !view.session->relative_mouse_supported_) return;
    // Capture begins over the actual video, even with custom desktop pointer gain.
    if (!MapRemotePointer(*view.session, x, y, false)) return;
    FlushPointerMove();
    if (!view.window->window().set_relative_mouse_capture(true)) {
      EndGameMouse(view);
      view.window->invoke_show_drop_error(UiText(localization::Literal(
          "无法捕获游戏鼠标", localization_language_index_)));
      return;
    }
    view.game_motion = {};
    view.window->set_game_mouse_active(true);
  });
#endif
  stream->on_pointer_left_video([&view] {
    using Capture = StreamView::SensitivityCapture;
    if (view.sensitivity_capture == Capture::Unavailable ||
        view.sensitivity_capture == Capture::HandoffInside) {
      view.sensitivity_capture = Capture::Ready;
      view.sensitivity_motion = {};
    }
  });
  stream->on_native_cursor_changed([&view] { view.SyncNativeCursor(); });
  stream->on_place_control_pointer([&view](float x, float y) {
    return PlaceStreamControlPointer(view.window->window(), x, y);
  });
  stream->set_clipboard_globally_enabled(config_center_->IsClipboardSyncEnabled());
  stream->set_clipboard_enabled(view.session->clipboard_sync_enabled_.load());
  stream->on_toggle_clipboard([this, &view] {
    if (view.session->view_only_ || !config_center_->IsClipboardSyncEnabled()) return;
    const auto& device = view.session->device_preference_key_;
    const bool enabled = !view.session->clipboard_sync_enabled_.load();
    if (config_center_->SetDeviceClipboardSyncEnabled(device, enabled) != 0) {
      view.window->set_clipboard_save_error(UiText(
          localization::Literal("保存失败，请重试", localization_language_index_)));
      return;
    }
    clipboard_.SetDeviceSyncEnabled(device, enabled);
    for (auto& [_, other] : ui_->streams) {
      if (other.session->device_preference_key_ == device) {
        other.window->set_clipboard_enabled(enabled);
        other.window->set_clipboard_save_error("");
      }
    }
  });
  stream->set_mouse_sensitivity_percent(config_center_->GetMouseSensitivityPercent());
  stream->set_wheel_sensitivity_percent(
      config_center_->GetWheelSensitivityPercent(view.session->device_preference_key_));
  stream->on_save_input_sensitivity([this, &view](int mouse, int wheel) {
    auto& window = view.window;
    const int old_mouse = config_center_->GetMouseSensitivityPercent();
    const auto& device = view.session->device_preference_key_;
    const int old_wheel = config_center_->GetWheelSensitivityPercent(device);
    if (mouse == old_mouse && wheel == old_wheel) return;
    if (config_center_->SetInputSensitivity(device, mouse, wheel) != 0) {
      window->set_mouse_sensitivity_percent(old_mouse);
      window->set_wheel_sensitivity_percent(old_wheel);
      window->set_sensitivity_error(UiText(localization::Literal(
          "保存失败，请重试", localization_language_index_)));
      return;
    }
    for (auto& [_, other] : ui_->streams) {
      if (mouse != old_mouse) other.window->set_mouse_sensitivity_percent(mouse);
      if (other.session->device_preference_key_ == device) {
        other.window->set_wheel_sensitivity_percent(wheel);
        other.window->set_sensitivity_error("");
      }
    }
    if (mouse != old_mouse) ResetPointerMotion();
  });
  stream->set_invert_wheel(config_center_->IsWheelInverted(view.session->device_preference_key_));
  stream->on_save_invert_wheel([this, &view](bool inverted) {
    const auto& device = view.session->device_preference_key_;
    if (config_center_->SetWheelInverted(device, inverted) != 0) {
      view.window->set_invert_wheel(config_center_->IsWheelInverted(device));
      view.window->set_sensitivity_error(UiText(localization::Literal(
          "保存失败，请重试", localization_language_index_)));
      return;
    }
    for (auto& [_, other] : ui_->streams) {
      if (other.session->device_preference_key_ != device) continue;
      other.window->set_invert_wheel(inverted);
      other.window->set_sensitivity_error("");
    }
  });
#ifdef _WIN32
  stream->set_global_keyboard_hook_visible(true);
  stream->set_global_keyboard_hook(config_center_->IsGlobalKeyboardHookEnabled());
  stream->on_save_global_keyboard_hook([this, &view](bool enabled) {
    if (config_center_->SetGlobalKeyboardHook(enabled) != 0) {
      view.window->set_global_keyboard_hook(config_center_->IsGlobalKeyboardHookEnabled());
      view.window->set_sensitivity_error(UiText(localization::Literal(
          "保存失败，请重试", localization_language_index_)));
      return;
    }
    for (auto& [_, other] : ui_->streams) {
      other.window->set_global_keyboard_hook(enabled);
      other.window->set_sensitivity_error("");
    }
  });
#endif
  stream->on_dismiss_remote_update([&view] {
    std::lock_guard lock(view.session->remote_version_mutex_);
    view.session->remote_update_dismissed_ = true;
  });
  const auto close_window = [this, &view] {
    const auto& props = view.session;
    if (props->wall_managed_) {
      if (ui_->gallery_control_id.empty() && controlled_remote_id_ == props->remote_id_)
        ReleaseControl();
      if (microphone_target_ == props) StopMicrophone();
      props->stream_window_open_ = false;
    } else if (FindRemoteSession(props->remote_id_) == props) {
      if (!props->recovery_from_) {
        if (view.window->get_disconnect_lock_pending()) return;
        if (view.window->invoke_load_disconnect_lock() && TryRequestDisconnectLock(view)) return;
      }
      DisconnectSession(props->remote_id_);
    }
  };
  stream->window().on_close_requested([close_window] {
    close_window();
    // The next UI tick detaches the renderer and native chrome before hiding.
    return slint::CloseRequestResponse::KeepWindowShown;
  });
  stream->on_close_stream_window(close_window);
  stream->on_stream_title_drag([&view](int phase, float x, float y) {
    DragWindow(view.window, phase, x, y, view.drag);
  });
  stream->on_minimize_stream_window([&view] {
    view.ObserveWindowState();
#if defined(__APPLE__)
    MinimizeMacStreamWindow(view.window->window().appkit_view());
#else
    view.window->window().set_minimized(true);
#endif
  });
  stream->on_toggle_maximize_stream_window([&view] {
    view.ObserveWindowState();
    auto& window = view.window->window();
    const bool maximize = !window.is_maximized();
    view.window->set_window_maximized(maximize);
    window.set_maximized(maximize);
  });
  stream->on_open_display_window([this, &view](int tab) {
    OpenDisplayWindowForTab(view, tab, PickAlternateDisplay(view.window->window()));
  });
  stream->on_tab_drag([this, &view](int tab, bool drop) {
    HandleDisplayTabDrag(view, -1, tab, drop);
  });
  stream->on_create_virtual_display([&view] {
    auto& session = *view.session;
    if (!session.peer_ || session.closing_ || session.view_only_ || !session.control_mouse_ ||
        session.connection_status_ != MiniRtcConnectionConnected || view.window->get_modal_visible() ||
        view.window->get_create_display_label().empty()) return;
    RemoteAction action{};
    action.type = ControlType::create_virtual_display;
    const auto now = SDL_GetTicks();
    {
      std::lock_guard lock(session.remote_version_mutex_);
      auto& request = session.virtual_display_;
      if (!request.available || request.id || session.fixed_display_) return;
      if (++session.next_virtual_display_request_ == 0) ++session.next_virtual_display_request_;
      request.result.reset();
      request.id = action.virtual_display_request = session.next_virtual_display_request_;
      // Windows may need to wait for the host to approve driver installation.
      request.deadline = now + (session.remote_platform_ == HostPlatform::Windows ? 150000 : 20000);
    }
    view.create_display_error_until = 0;
    const auto message = action.to_json();
    if (MiniRtcSendReliableDataFrame(session.peer_, message.data(), message.size(),
                                     session.control_data_label_.c_str()) != 0) {
      std::lock_guard lock(session.remote_version_mutex_);
      if (session.virtual_display_.id == action.virtual_display_request)
        session.virtual_display_.result = -1;
    }
  });
  stream->on_switch_display([this, &view](int tab) {
    if (tab >= 0 && size_t(tab) < view.tab_displays.size())
      SwitchStreamDisplay(view, view.tab_displays[tab]);
  });
  stream->on_send_shortcut([this, &view](slint::SharedString shortcut) {
    const auto& props = view.session;
    if (!props->peer_ || props->closing_ || props->view_only_ || !props->control_mouse_ ||
        view.window->get_modal_visible() || props->connection_status_ != MiniRtcConnectionConnected)
      return;
    const std::string_view name(shortcut.data(), shortcut.size());
    {
      std::lock_guard lock(props->remote_version_mutex_);
      if (props->remote_platform_ != HostPlatform::Windows ||
          (name == "Ctrl+Alt+Del" && props->remote_service_available_ != true))
        return;
    }
    const auto send = [&](const RemoteAction& action, const std::string& channel) {
      const auto message = action.to_json();
      if (MiniRtcSendReliableDataFrame(props->peer_, message.data(), message.size(),
                                      channel.c_str()) == 0) return true;
      view.window->invoke_show_drop_error(UiText(localization::Literal(
          "指令发送失败，请重试", localization_language_index_)));
      return false;
    };
    RemoteAction action{};
    if (name == "Win") {
      if (privacy_.Snapshot().input_blocked || !AcceptStreamInput(view)) return;
      // This is an explicit remote Windows key, independent of local modifier swapping.
      action.type = ControlType::keyboard;
      action.k = {0x5B, 0x5B, true, KeyFlag::key_down};
      if (send(action, props->keyboard_label_)) {
        action.k.flag = KeyFlag::key_up;
        send(action, props->keyboard_label_);
      }
    } else if (name == "Ctrl+Alt+Del" || name == "Win+L") {
      action.type = ControlType::service_command;
      action.c.flag = name == "Ctrl+Alt+Del" ? ServiceCommandFlag::send_sas
                                              : ServiceCommandFlag::lock_workstation;
      send(action, props->control_data_label_);
    }
  });
  stream->on_toggle_privacy([&view] { view.SendPrivacy(StreamView::PrivacyAction::Toggle); });
  stream->on_lock_privacy([&view] { view.SendPrivacy(StreamView::PrivacyAction::Relock); });
  stream->on_dismiss_privacy_unlock([&view] {
    std::lock_guard lock(view.session->privacy_status_mutex_);
    view.session->privacy_unlock_notice_ = false;
  });
  stream->on_toggle_mouse_control([this, &view] {
    const auto& props = view.session;
    if (!props->connection_established_) {
      return;
    }
    SetSessionViewOnly(props, props->control_mouse_);
    SetStreamKeyboardFocus(view, true);
  });
  stream->on_change_video_settings([&view](int quality, int frame_rate_index,
                                          int preference) {
    const auto& props = view.session;
    if (!props->peer_ ||
        props->connection_status_.load() != MiniRtcConnectionConnected)
      return;
    RemoteAction action{};
    action.type = ControlType::video_settings;
    if (frame_rate_index < 0 || frame_rate_index >= int(kVideoFrameRates.size())) return;
    action.vs = {quality, kVideoFrameRates[frame_rate_index], preference};
    if (!ValidVideoSettings(action.vs) ||
        (action.vs.frame_rate > 60 && !props->high_frame_rate_supported_))
      return;
    {
      std::lock_guard lock(props->video_settings_mutex_);
      if (!props->video_settings_supported_) return;
      action.vs.request_id = props->video_settings_.request_id + 1;
      const auto message = action.to_json();
      if (MiniRtcSendReliableDataFrame(props->peer_, message.data(), message.size(),
                                props->control_data_label_.c_str()) != 0)
        return;
      props->video_settings_ = action.vs;
      props->video_settings_pending_ = true;
      props->video_settings_failed_ = false;
      props->video_settings_request_tick_ = SDL_GetTicks();
    }
  });
  const auto change_resolution = [this, &view](bool follow, std::optional<DisplayResolution> fixed = {}) {
    const auto& props = view.session;
    const auto& choices = view.resolution_choices;
    if (!props->peer_ || props->closing_ || props->view_only_ ||
        props->connection_status_ != MiniRtcConnectionConnected ||
        choices.display_id != props->selected_display_ || choices.modes.empty()) return;
    DisplayResolutionChange change;
    {
      std::lock_guard lock(props->display_resolution_mutex_);
      auto& state = props->display_resolution_;
      const auto* info = state.Find(props->selected_display_);
      if (!info || !state.desktop_available || *info != choices) return;
      auto& display = state.StateFor(*info);
      if (display.pending) return;
      if (!follow && !fixed) fixed = FixedDisplayMode(*info, display.physical_mode);
      if (follow || (!info->virtual_follow && info->current == *fixed)) {
        const bool saved = remote_display_settings_.RememberResolution(
            props->device_preference_key_, info->CurrentPreference(), follow);
        if (!saved) LOG_WARN("Could not save remote display resolution");
        display.SetPreference(follow, saved);
        view.viewport = {};
        return;
      }
      if (!state.Begin(*info, *fixed, SDL_GetTicks())) return;
      change = display.requested;
    }
    view.window->set_remote_resolution_enabled(false);
    SendDisplayResolution(*props, change);
  };
  stream->on_change_follow_controller_window([change_resolution](bool follow) {
    change_resolution(follow);
  });
  stream->on_change_remote_resolution([&view, change_resolution](int index) {
    const auto& modes = view.resolution_choices.modes;
    if (index < 0 || index >= int(modes.size())) return;
    change_resolution(false, modes[index]);
  });
  stream->on_change_remote_scale([this, &view](int index) {
    const auto& props = view.session;
    const auto& choices = view.resolution_choices;
    if (!props->peer_ || props->closing_ || props->view_only_ ||
        props->connection_status_ != MiniRtcConnectionConnected ||
        choices.display_id != props->selected_display_ ||
        index < 0 || index >= int(choices.scale_percentages.size())) return;
    DisplayResolutionChange change;
    {
      std::lock_guard lock(props->display_resolution_mutex_);
      auto& state = props->display_resolution_;
      const int percent = choices.scale_percentages[index];
      if (percent == choices.ScalePercent()) {
        // Re-selecting a verified level also allows retrying a failed save.
        const auto* current = state.Find(choices.display_id);
        if (!current || *current != choices || !state.desktop_available) return;
        auto& display = state.StateFor(*current);
        if (display.pending) return;
        if (display.requested.scale_percent) display.failed = false;
        display.scale_checked = true;
        display.scale_save_failed = !remote_display_settings_.RememberScale(
            props->device_preference_key_, *current);
        return;
      }
      if (!state.BeginScale(choices, percent, SDL_GetTicks())) return;
      change = state.StateFor(choices).requested;
    }
    view.window->set_remote_resolution_enabled(false);
    SendDisplayResolution(*props, change);
  });
  stream->on_toggle_audio([this, &view] {
    const auto& props = view.session;
    if (!props->connection_established_) {
      return;
    }
    props->resume_audio_after_wall_ = false;
    if (props->audio_capture_button_pressed_)
      MuteRemoteAudio(props);
    else
      UnmuteRemoteAudio(props);
    SyncAudioPlayback();
    SaveToolbarPreference(*props, &ToolbarPreferences::audio, props->audio_capture_button_pressed_);
  });
  stream->on_toggle_microphone([this, &view] { ToggleMicrophone(view.session); });
  stream->on_select_file([this, &view] {
    OpenFileManager(view.session->remote_id_);
  });
#ifndef __OHOS__
  struct DropBatch {
    int x, y;
    std::vector<std::string> paths;
  };
  auto drop = [this, window = slint::ComponentWeakHandle(stream), id = view.session->remote_id_,
               pending = std::weak_ptr<DropBatch>{}]
      (std::optional<VideoPoint> position, std::vector<std::string> paths) mutable {
        const auto target = window.lock();
        const auto session = FindRemoteSession(id);
        if (!session || session->recovery_from_ || !target ||
            (*target)->get_modal_visible() || (*target)->get_fullscreen_transitioning() ||
            !session->stream_window_open_ || session->view_only_ ||
            session->closing_ ||
            session->connection_status_ != MiniRtcConnectionConnected)
          return;
        const auto& stream = *target;
        const auto local = position ? position : FileDropPosition(stream->window());
        if (!local) return;
        const float y = local->y - stream->get_video_area_top();
        if (stream->invoke_is_local_control_area(local->x, y)) return;
        std::optional<VideoPoint> point;
        {
          std::lock_guard lock(session->video_frame_mutex_);
          point = MapVideoPoint(local->x, y, stream->get_video_area_width(),
              stream->get_video_area_height(), session->video_width_, session->video_height_,
              stream->window().scale_factor());
        }
        if (!point) return;
        const auto message = UiText(localization::Literal(
            "无法发送到此位置，请在文件管理器中选择目标目录。", localization_language_index_));
        const auto remote = RemoteFilePoint(*session, *point);
        if (!remote) { stream->invoke_show_drop_error(message); return; }
        const auto [screen_x, screen_y] = *remote;
        // Winit delivers one event per path. Resolve the destination once for
        // all paths in this native drop, independent of later pointer motion.
        auto batch = pending.lock();
        if (position || !batch || batch->x != screen_x || batch->y != screen_y) {
          batch = std::make_shared<DropBatch>(DropBatch{screen_x, screen_y, {}});
          if (!position) pending = batch;
          slint::invoke_from_event_loop([this, window, session, batch, message, position] {
            if (session->closing_ || session->view_only_ || !session->stream_window_open_ || !window.lock() ||
                FindRemoteSession(session->remote_id_) != session) return;
#ifdef _WIN32
            if (position) {
              const auto target = window.lock();
              if (!target || !ConfirmWindowsFileDrop((*target)->window().win32_hwnd(),
                      localization::Literal("发送到远端", localization_language_index_), batch->paths) ||
                  session->closing_ || session->view_only_ || !session->stream_window_open_ ||
                  session->connection_status_ != MiniRtcConnectionConnected ||
                  FindRemoteSession(session->remote_id_) != session) return;
            }
#endif
            const auto error = [window, message] {
              slint::invoke_from_event_loop([window, message] {
                if (const auto target = window.lock()) (*target)->invoke_show_drop_error(message);
              });
            };
            if (!transfers_.CopyToPoint(session->remote_id_, std::move(batch->paths),
                                        batch->x, batch->y, error)) error();
          });
        }
        for (auto& path : paths) batch->paths.emplace_back(std::move(path));
      };
  stream->window().on_file_dropped([drop](const slint::SharedString& path) mutable {
    drop(std::nullopt, {std::string(path)});
  });
#ifdef _WIN32
  view.windows_file_drop = [window = slint::ComponentWeakHandle(stream), drop]
      (POINT point, std::vector<std::string> paths) mutable {
    if (const auto target = window.lock()) {
      const auto scale = (*target)->window().scale_factor();
      if (scale > 0) drop(VideoPoint{point.x / scale, point.y / scale}, std::move(paths));
    }
  };
#endif
#endif
  stream->on_toggle_stats([&view] {
    view.session->net_traffic_stats_button_pressed_ =
        !view.session->net_traffic_stats_button_pressed_;
  });
  stream->on_toggle_fullscreen([this, &view] {
#if defined(__APPLE__)
    if (IsStreamWindowFullscreenTransitioning(view.window->window().appkit_view())) return;
#endif
    EndSensitivityCapture(view);
    view.sensitivity_capture = StreamView::SensitivityCapture::Ready;
    view.ObserveWindowState();
    const bool fullscreen = !view.window->get_fullscreen_enabled();
    SetStreamFullscreen(view, fullscreen);
    SaveToolbarPreference(*view.session, &ToolbarPreferences::fullscreen, fullscreen);
  });
  stream->on_load_disconnect_lock([this, &view] {
    return remote_display_settings_.GetToolbarPreferences(view.session->device_preference_key_).lock_remote;
  });
  stream->on_save_disconnect_lock([this, &view](bool enabled) {
    SaveToolbarPreference(*view.session, &ToolbarPreferences::lock_remote, enabled);
  });
  stream->on_lock_and_disconnect([this, &view] { TryRequestDisconnectLock(view); });
  stream->on_retry_connection([&view] { view.retry_requested = true; });
  stream->on_disconnect([this, &view] {
    if (FindRemoteSession(view.session->remote_id_) == view.session)
      DisconnectSession(view.session->remote_id_);
  });
  stream->on_pointer_input([this, &view](slint::PointerEventButton button,
                                        slint::PointerEventKind kind, float x,
                                        float y) {
    if (kind == slint::PointerEventKind::Cancel) {
#ifndef __OHOS__
      view.file_drag.reset();
#endif
      // Pointer capture can end while the same window still owns the keyboard.
      if (ui_->input_display < 0 && ui_->gallery_control_id.empty() &&
          controlled_remote_id_ == view.session->remote_id_) {
        ReleasePressedMouseButtons(view.window->get_game_mouse_active());
      }
      return;
    }
    const auto mouse_button = static_cast<int>(button);
    const bool relative = view.window->get_game_mouse_active();
    const bool accepted = AcceptStreamInput(view);
#ifndef __OHOS__
    const auto drag_position = view.sensitivity_capture == StreamView::SensitivityCapture::Active
        ? view.sensitivity_motion.Position() : VideoPoint{x, y};
    if (accepted && HandleDisplayDrag(view, mouse_button, static_cast<int>(kind), drag_position)) return;
    if (accepted && HandleFileDrag(view, mouse_button, static_cast<int>(kind), drag_position)) return;
#endif
    bool send = false;
    if (accepted && relative) {
      send = kind != slint::PointerEventKind::Move && FlushGameMouseMotion(view);
    } else if (accepted && view.sensitivity_capture == StreamView::SensitivityCapture::Active) {
      send = kind != slint::PointerEventKind::Move && FlushSensitivityCapture(view);
#ifndef __OHOS__
      // The last raw delta can cross the edge during the physical up. The
      // newly restored absolute input surface will not receive a second up.
      if (!send && kind == slint::PointerEventKind::Up && button == slint::PointerEventButton::Left &&
          view.sensitivity_capture != StreamView::SensitivityCapture::Active) {
        view.file_drag.reset();
        ReleasePressedMouseButtons(false, mouse_button);
        view.window->invoke_set_remote_button(button, false);
      }
#endif
    } else if (accepted) {
      send = kind == slint::PointerEventKind::Up ||
          PrepareSensitivityCapture(view, {x, y}, kind == slint::PointerEventKind::Down);
    }
    if (send) {
      SendPointerInput(mouse_button, static_cast<int>(kind), x, y,
                       view.window->get_pointer_shift(), relative);
#ifndef __OHOS__
      if (kind == slint::PointerEventKind::Down && button == slint::PointerEventButton::Left &&
          !relative && !view.window->get_game_mode_enabled() && ui_->pressed_mouse_buttons.size() == 1 &&
          ui_->pressed_mouse_buttons.count(mouse_button) && transfers_.SupportsDragSources(view.session->remote_id_) &&
          SupportsFolderHitTesting() && CanUseGlobalPointerPosition()) {
        if (auto origin = RemoteFilePoint(*view.session, {ui_->pointer_x, ui_->pointer_y})) {
          view.file_drag = std::make_shared<StreamView::FileDrag>();
          view.file_drag->origin = *origin;
          view.file_drag->press = drag_position;
          keyboard_.TakeEscapePress();
        }
      }
#endif
    }
    // A down over a letterbox or an inactive window never starts a remote drag.
    if (kind == slint::PointerEventKind::Down &&
        (!accepted || !ui_->pressed_mouse_buttons.count(mouse_button))) {
      view.window->invoke_set_remote_button(button, false);
    }
  });
  stream->on_scroll_input([this, &view](float dx, float dy, float x, float y) {
    const bool relative = view.window->get_game_mouse_active();
    if (!AcceptStreamInput(view)) return;
    const bool send = relative ? FlushGameMouseMotion(view)
        : view.sensitivity_capture == StreamView::SensitivityCapture::Active
            ? FlushSensitivityCapture(view)
            : !view.WaitingForSensitivityReentry();
    if (send)
      SendScrollInput(dx, dy, x, y, view.window->get_pointer_shift(),
                      IsPreciseScrollEvent(view.window->window()), relative);
  });
  stream->on_key_input([this, &view](slint::SharedString text, bool pressed,
                              bool control, bool alt, bool shift, bool meta) {
    // View-only sessions have no captured keyboard or remote input path.
    if (!view.session->control_mouse_ || view.session->view_only_) {
      const int chord = WindowShortcut(std::string(text), control, alt, shift, meta);
      if (chord <= 0) return;
      if (!pressed) {
        if (ui_->view_only_toggle_key && controlled_remote_id_ == view.session->remote_id_ &&
            (chord & shortcuts::kKeyMask) == ui_->view_only_toggle_key) {
          ui_->view_only_toggle_key = 0;
          ui_->window_toggle_requested = true;
        }
        return;
      }
      const auto& bindings = config_center_->LocalShortcuts();
      if (chord == bindings[shortcuts::ToggleWindow]) {
        SetStreamKeyboardFocus(view, true);
        if (focus_on_stream_window_ && ui_->gallery_control_id.empty() &&
            ui_->input_display < 0 && controlled_remote_id_ == view.session->remote_id_)
          ui_->view_only_toggle_key = chord & shortcuts::kKeyMask;
        return;
      }
      if (chord == bindings[shortcuts::PreviousTab] || chord == bindings[shortcuts::NextTab]) {
        SetStreamKeyboardFocus(view, true);
        QueueDisplayTab(view, chord == bindings[shortcuts::NextTab] ? 1 : -1);
      }
#if !defined(_WIN32) && !defined(__APPLE__)
      if (chord == bindings[shortcuts::Fullscreen]) RequestWindowShortcut(view, shortcuts::Fullscreen);
#endif
      return;
    }
#ifndef __OHOS__
    if (pressed && text == slint::platform::key_codes::Escape) CancelFileDrag(view, true);
#endif
    if (!AcceptStreamInput(view) || !UpdateStreamKeyboardCapture(view)) return;
    SendKeyInput(std::string(text), pressed, control, alt, shift, meta);
  });
  stream->on_keyboard_focus_changed([this, &view](bool focused) {
    SetStreamKeyboardFocus(view, focused);
  });
  stream->on_keyboard_pointer_changed([this, &view] { UpdateStreamKeyboardCapture(view); });
}

void GuiApplication::UpdateTickInterval() {
  const auto visible = [](const auto& window) {
    return window->window().is_visible() && !window->window().is_minimized();
  };
  const bool active = exit_ || visible(ui_->main) || visible(ui_->wall) ||
      !ui_->streams.empty() || !ui_->file_browsers.empty() ||
      !ui_->batch_operations.empty() || show_connection_status_window_ ||
      !session_cleanup_tasks_.empty() || !controller_cleanup_tasks_.empty() ||
      connection_peer_cleanup_.valid() || HasActiveSession();
  // Tray actions, instance activation and incoming LAN requests are polled here.
  const auto interval = active ? 16ms : 100ms;
  if (ui_->timer.interval() != interval)
    ui_->timer.start(slint::TimerMode::Repeated, interval, [this] { Tick(); });
}

void GuiApplication::Tick() {
#if _WIN32
  if (ui_) {
    ui_->session_end.Start();  // Retry a transient native-window creation failure.
    if (ui_->session_end.Ending()) exit_ = true;
    if (ui_->session_end.ConsumeResume()) devices_.OnSystemResume();
  }
#endif
  if (exit_) {
    UpdateTickInterval();
    BeginShutdown();
    if (ShutdownDrained()) slint::quit_event_loop();
    return;
  }
  if (ui_->proxy_check.valid() && ui_->proxy_check.wait_for(0ms) == std::future_status::ready) {
    const int code = ui_->proxy_check.get();
    auto& window = ui_->Window(ui_->proxy_check_gallery);
    ui_->main->set_proxy_check_pending(false);
    ui_->Window(true)->set_proxy_check_pending(false);
    if (window->get_settings_open() && window->get_proxy_draft_version() == ui_->proxy_check_revision) {
      std::string result = (code == MiniRtcProxyWssReady ? localization::proxy_ready :
          localization::proxy_unreachable)[localization_language_index_];
      if (code > 0) result += " (CONNECT HTTP " + std::to_string(code) + ")";
      if (code == MiniRtcProxyCertificateFailed) result += " (TLS)";
      if (code == MiniRtcProxyTimeout) result += " (15 s)";
      if (code <= -1000) result += " (SOCKS5 " + std::to_string(-1000 - code) + ")";
      window->set_proxy_check_result(UiText(result + " · " + ui_->proxy_check_target));
    }
  }
  PollDiagnosticExport();
#if defined(__linux__) && !defined(__OHOS__)
  ui_->PollPortalSettings();
#endif
#ifdef _WIN32
  PollWindowsPathDialog();
  TickLocalHost();
  TickHostTrustUpdate();
#endif
  TickLan();
  TickControllerTrust();
  const bool input_was_failed = microphone_input_failed_;
  TickMicrophone();
  if (microphone_input_failed_ && !input_was_failed) {
    auto& window = ui_->Window(ui_->wall->window().is_visible());
    if (window->get_offline_warning().empty())
      window->set_offline_warning(UiText(
          localization::microphone_input_switch_failed[localization_language_index_]));
  }
  auto& lan_dialog = ui_->Window(ui_->wall->get_lan_open());
  if (LanAvailable()) {
    const auto address = lan_->identity().settings().value("address", "");
    ui_->main->set_lan_listen_all(lan_->identity().listen_all());
    ui_->main->set_lan_password_pending(lan_->password_pending());
    ui_->main->set_lan_listening(lan_->listening());
    if (lan_connecting_ && lan_connecting_->authorized) {
      lan_dialog->set_lan_open(false);
      lan_connecting_.reset();
    } else if (lan_connecting_ && lan_connecting_->closing) {
      const auto& observed = lan_connecting_->observed_host_key;
      if (!observed.empty()) {
        lan_dialog->set_lan_key_change(
            UiText(lan_expected_key_ + "\n↓\n" + observed));
        lan_dialog->set_lan_access_password("");
        lan_expected_key_ = observed;
        lan_saved_password_ = false;
        lan_error_ = "HostKeyChanged";
      }
      lan_connecting_.reset();
    }
    lan_dialog->set_lan_connecting(lan_connecting_ != nullptr);
    int retry_after = 0;
    if (lan_dialog->get_lan_open()) {
      try {
        retry_after = lan_->RetryAfter(
            std::string(lan_dialog->get_lan_remote_address()),
            lan::ParsePort(std::string(lan_dialog->get_lan_remote_port())));
      } catch (const std::exception&) {
        // An incomplete address has no cooldown; input validation handles it.
      }
    }
    lan_dialog->set_lan_retry_after(retry_after);
    if (auto password = lan_->TakeNewPassword(); !password.empty())
      ui_->main->set_lan_new_password(UiText(password));
    const auto& available_interfaces = lan_->interfaces();
    const auto previous = ui_->main->get_lan_interfaces();
    bool changed = !previous || previous->row_count() != available_interfaces.size();
    for (size_t i = 0; !changed && i < available_interfaces.size(); ++i)
      changed = std::string_view(previous->row_data(i).value()) !=
                available_interfaces[i].address;
    if (changed) {
      std::vector<slint::SharedString> addresses;
      addresses.reserve(available_interfaces.size());
      std::vector<slint::SharedString> labels;
      labels.reserve(available_interfaces.size());
      for (const auto& network_interface : available_interfaces) {
        const auto& ip = network_interface.address;
        addresses.push_back(UiText(ip));
        labels.push_back(
            UiText(ip.find(':') == std::string::npos ? ip : "[" + ip + "]"));
      }
      ui_->main->set_lan_interface_labels(
          std::make_shared<slint::VectorModel<slint::SharedString>>(
              std::move(labels)));
      ui_->main->set_lan_interfaces(
          std::make_shared<slint::VectorModel<slint::SharedString>>(std::move(addresses)));
    }
    // Keep the current displayed address while it remains available, including
    // when a previously missing preferred address returns during a port edit.
    const auto previous_address = std::string(ui_->main->get_lan_listener_ip());
    auto display_address = previous_address.empty() ? address : previous_address;
    int interface_index = -1;
    for (size_t i = 0; i < available_interfaces.size(); ++i)
      if (available_interfaces[i].address == display_address) {
        interface_index = static_cast<int>(i);
        break;
      }
    if (interface_index < 0) {
      interface_index = available_interfaces.empty() ? -1 : 0;
      display_address = interface_index == 0
          ? available_interfaces.front().address : "";
    }
    const auto port =
        UiText(std::to_string(lan_->PortFor(display_address)));
    if (previous_address != display_address) {
      // A disappearing address must not transfer its unfinished port edit to
      // another interface. Explicit selection commits the old edit first.
      if (!previous_address.empty() && ui_->main->get_lan_port_dirty()) {
        ui_->main->set_lan_access_warning_endpoint(UiText(previous_address));
        ui_->main->set_lan_access_warning("Selected LAN interface is unavailable");
      }
      ui_->main->set_lan_port_dirty(false);
      ui_->main->set_lan_endpoint_error("");
      ui_->main->set_lan_local_port(port);
    }
    ui_->main->set_lan_listener_ip(UiText(display_address));
    ui_->main->set_lan_listener_ipv6(display_address.find(':') !=
                                     std::string::npos);
    ui_->main->set_lan_listener_port(port);
    ui_->main->set_lan_interface_index(interface_index);
    ui_->main->set_lan_interface_draft_index(interface_index);
    if (!ui_->main->get_lan_port_editing() && !ui_->main->get_lan_port_dirty())
      ui_->main->set_lan_local_port(port);
    ui_->main->set_lan_listener_error(UiText(
        display_address.empty() && !lan_->identity().listen_all()
                                ? "Selected LAN interface is unavailable"
                                : lan_->ListenerError(display_address)));
    // Show failures one address at a time, without interrupting edits or another
    // dialog. A working listener must not clear another address's error.
    if (ui_->main->get_lan_mode() && ui_->main->get_can_show_release_welcome() &&
        !ui_->main->get_lan_port_editing() && !ui_->main->get_lan_port_dirty()) {
      if (auto issue = lan_->TakeListenerWarning()) {
        ui_->main->set_lan_access_warning_endpoint(
            UiText(lan::FormatEndpoint(issue->address, issue->port)));
        ui_->main->set_lan_access_warning(UiText(issue->error));
      }
    }
  }
  const auto lan_message = lan_error_.rfind("ConnectionFailed", 0) == 0
                               ? std::string("ConnectionFailed")
                               : lan_error_;
  lan_dialog->set_lan_message(UiText(lan_message));
  HandleSessionCleanup();
  HandlePasswordChangeResult();
  HandleCredentialRecovery();
  TickServerSwitch();
#if CROSSDESK_HAS_DEVICE_CLI
  TickDeviceCli();
#endif
#if defined(__linux__) && !defined(__OHOS__)
  SyncX11Desktop();
#endif
  if (!HasRegistration() && (managed_host_frontend_ || IdConnectionsAllowed())
#if defined(__linux__) && !defined(__OHOS__)
      && !x11_desktop_
#endif
  ) {
    signal_connection_indicator_.Reset();
    CreateConnectionPeer();
  }
  TickSignalReconnect();
#if defined(__linux__) && !defined(__OHOS__)
  HeadlessConsole::Instance().Poll(
      signal_connected_.load(),
      [this](const std::string& password) { RequestPasswordChange(password); },
      [this] {
        const auto password = GenerateRandomPassword(password_saved_);
        if (password) RequestPasswordChange(*password);
        else HeadlessConsole::Instance().NotifyKey("console_random_failed");
      },
      [this] { exit_ = true; });
#endif

  auto clipboard_update = ClipboardController::LocalUpdate::Poll;
  SDL_Event event;
#if defined(__APPLE__)
  // Slint's winit backend owns the macOS AppKit event loop. SDL_PollEvent()
  // implicitly pumps Cocoa events, so calling it from this Slint timer would
  // re-enter winit's event handler and abort the process. Only drain events
  // that are already in SDL's queue; clipboard changes are polled below and
  // tray/window actions use direct Slint callbacks on macOS.
  while (SDL_PeepEvents(&event, 1, SDL_GETEVENT, SDL_EVENT_FIRST,
                        SDL_EVENT_LAST) > 0) {
#else
  while (SDL_PollEvent(&event)) {
#endif
    if (event.type == SDL_EVENT_QUIT) {
      exit_ = true;
#ifndef __OHOS__
#ifdef _WIN32
    } else if (event.type == SDL_EVENT_AUDIO_DEVICE_ADDED) {
      RefreshVbCableEndpoint();
      if (!event.adevice.recording || !virtual_microphone_.ReceivingGeneration())
        RecoverVbCableDefaults(event.adevice.recording);
      if (event.adevice.recording) session_microphone_defaults_.Refresh();
#endif
    } else if (event.type == SDL_EVENT_AUDIO_DEVICE_REMOVED) {
#ifdef _WIN32
      RefreshVbCableEndpoint();
#endif
      HandleMicrophoneDeviceRemoved(event.adevice.which);
#endif
    } else if (event.type == SDL_EVENT_CLIPBOARD_UPDATE) {
#ifdef __OHOS__
      // Harmony's pasteboard reports content changes without an SDL owner.
      clipboard_update = ClipboardController::LocalUpdate::ExternalChange;
#else
      if (!event.clipboard.owner)
        clipboard_update = ClipboardController::LocalUpdate::ExternalChange;
      else if (clipboard_update == ClipboardController::LocalUpdate::Poll)
        clipboard_update = ClipboardController::LocalUpdate::Check;
#endif
    }
  }
  // Focus can change before the clipboard notification from the other app.
  SyncGalleryInputFocus();
  clipboard_.HandleLocalUpdate(clipboard_update);
  clipboard_.ApplyPendingRemoteText();
  ProcessAutomationRequests();
#ifndef __OHOS__
  std::string activation_token;
  bool activation_requested =
      ui_->activation_receiver && ui_->activation_receiver->TakeRequest(&activation_token);
#ifdef __APPLE__
  if (ui_->tray) {
    // Winit has finished ordering pre-existing windows by the first Slint tick.
    ui_->tray->CreatePendingStatusItem();
    const auto reopen = ui_->tray->TakeReopenRequest();
    if (reopen == MacTray::ReopenRequest::MainWindow) activation_requested = true;
    if (reopen == MacTray::ReopenRequest::Dock && !activation_requested)
      ShowWindowForDockReopen();
  }
#endif
  if (activation_requested) ShowMainWindow(activation_token);
#endif
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
  if (ui_->main_activation_attempts > 0) {
    --ui_->main_activation_attempts;
    const auto& window = ui_->main->window();
    if (window.wayland_surface()) {
      if (platform::ActivateWaylandWindow(window.wayland_display(),
              window.wayland_surface(), ui_->main_activation_token))
        ui_->main_activation_attempts = 0;
    } else {
      if (!ui_->x11_focus_display) ui_->x11_focus_display = XOpenDisplay(nullptr);
      if (X11ActivateWindow(ui_->x11_focus_display, "CrossDesk"))
        ui_->main_activation_attempts = 0;
    }
    if (ui_->main_activation_attempts == 0) ui_->main_activation_token.clear();
  }
  if (ui_->tray) {
    ui_->tray->ProcessEvents();
  }
#elif defined(_WIN32)
  if (ui_->tray) {
    ui_->tray->ProcessEvents();
  }
#endif
  if (ui_->login_launch_tray.pending()) {
    bool tray_ready_now = false;
#if defined(_WIN32) || defined(__APPLE__)
    tray_ready_now = ui_->tray && ui_->tray->IsReady();
#endif
    const auto poll_time = std::chrono::steady_clock::now();
    if (ui_->login_launch_tray.Poll(poll_time, tray_ready_now) ==
        LoginLaunchTrayPolicy::Action::kRetryMinimizeToTray) {
      if (ui_->login_launch_tray.CompleteRetry(MinimizeMainWindowToTray(),
                                               poll_time) ==
          LoginLaunchTrayPolicy::Action::kShowMainWindow) {
        LOG_WARN(
            "System tray did not become ready during login startup; showing "
            "main window");
        PresentInitialMainWindow();
      }
    }
  }
  const auto now = std::chrono::steady_clock::now();

  if (!unattended_host_ && now - ui_->system_proxy_checked >= 30s) {
    ui_->system_proxy_checked = now;
    const auto active = config_center_->GetProxySettings();
    if (active.mode == ProxyMode::System && !HasActiveSession() && !config_center_->IsIpDirectOnly()
#ifdef _WIN32
        && (!managed_host_frontend_ || (pending_local_config_.is_null() && !local_host_status_.config_dirty))
#endif
        ) {
      const auto current = FixedSystemProxy();
      if (current && *current != active.url &&
          config_center_->SetProxySettings({ProxyMode::System, *current}) == 0) {
        if (PublishSharedIdentity(true)) ApplySettingsFromConfig(true);
        else config_center_->SetProxySettings(active);
      }
    }
  }
  if (now - last_rejoin_check_time_ >= 1s) {
    last_rejoin_check_time_ = now;
    PollPendingIdJoins();
    if (need_to_rejoin_) HandlePendingRejoins();
  }

#ifdef __APPLE__
  if (!ui_->keychain_preparation_started && ui_->main->window().is_visible() &&
      !ui_->main->window().is_minimized()) {
    ui_->keychain_preparation_started = true;
    std::vector<std::string> remembered;
    for (const auto& [_, record] : recent_connections_)
      if (record.remember_password && record.controller_id.empty()) remembered.push_back(record.remote_id);
    ui_->keychain_preparation = std::async(std::launch::async,
        [store = thumbnail_, cache = cache_path_, ids = std::move(remembered)] {
          return store->PrepareMacKeychain(cache, ids);
        });
  }
  if (ui_->keychain_preparation.valid() && ui_->keychain_preparation.wait_for(0ms) ==
      std::future_status::ready && ui_->keychain_preparation.get())
    reload_recent_connections_ = true;
#endif
  const bool was_reloading_recent_connections = reload_recent_connections_;
  HandleRecentConnections();
  if (was_reloading_recent_connections && !reload_recent_connections_) {
    ui_->recent_model_signature.clear();
    ui_->recent_preview_images.clear();
  }
  HandleConnectionStatusChange();
#ifdef _WIN32
  TickRecentShortcut();
#endif
  TickPower();
  TickWake();
  HandlePendingPresenceProbe();
  HandlePresenceProbeTimeout();
  HandlePrivacy();
  if (privacy_settings_changed_) {
    for (const auto& window : {ui_->main, ui_->wall})
      window->set_privacy_local_unlock_allowed(config_center_->IsPrivacyLocalUnlockAllowed());
    privacy_settings_changed_ = false;
  }
  HandleScreenLock();
  HandleWindowsServiceIntegration();
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
  SyncXWaylandWindowActivation();
#else
  SyncStreamKeyboardFocus();
#endif
  auto* focused_stream = focus_on_stream_window_ ? FindStreamView(controlled_remote_id_) : nullptr;
#ifdef _WIN32
  // Another window may receive the up after taking mouse capture without
  // changing keyboard focus. Repair only buttons confirmed physically up.
  using Button = slint::PointerEventButton;
  const auto recover_release = [&](Button button, int vk) {
    const int id = static_cast<int>(button);
    if (!ui_->pressed_mouse_buttons.count(id) || GetCapture() ||
        GetAsyncKeyState(vk) < 0 || !IsDesktopReceivingInput(GetThreadDesktop(GetCurrentThreadId())))
      return;
    const bool main_stream = focused_stream && ui_->input_display < 0;
    FlushPointerMove();
    ReleasePressedMouseButtons(main_stream && focused_stream->window->get_game_mouse_active(), id);
    if (main_stream) focused_stream->window->invoke_set_remote_button(button, false);
  };
  if (!ui_->pressed_mouse_buttons.empty()) {
    recover_release(Button::Right, GetSystemMetrics(SM_SWAPBUTTON) ? VK_LBUTTON : VK_RBUTTON);
    recover_release(Button::Back, VK_XBUTTON1);
    recover_release(Button::Forward, VK_XBUTTON2);
  }
#endif
  if (focused_stream) {
    UpdateStreamKeyboardCapture(*focused_stream);
#ifndef __OHOS__
    const auto& drag = focused_stream->file_drag;
    if (drag && ((drag->drop_target.valid() && now >= drag->release_deadline) ||
        (focused_stream->sensitivity_capture != StreamView::SensitivityCapture::Active &&
         keyboard_.TakeEscapePress()))) CancelFileDrag(*focused_stream, true);
#endif
  }
  if (devices_.TakeFullscreenToggle() && focused_stream && ui_->gallery_control_id.empty()) {
    if (ui_->input_display < 0) {
      focused_stream->window->invoke_toggle_fullscreen();
    } else {
      focused_stream->display_windows.at(ui_->input_display).window->invoke_toggle_fullscreen();
    }
  }
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  MappedTypingKeys mapped_keys;
  const auto layout = start_keyboard_capturer_ ? CurrentKeyboardLayoutMode(mapped_keys)
                                               : KeyboardLayoutMode::Physical;
  devices_.SetKeyboardLayoutMode(layout, mapped_keys);
#endif
  keyboard_.FlushPendingPaste();
  devices_.UpdateInteractions(WindowFullscreenKeyDown(),
                              !ui_->gallery_control_id.empty() && !controlled_remote_id_.empty() &&
                                  !ui_->gallery_transition.Active());
  SyncStreamWindowShortcut();
  // Switching releases pressed input. Finish draining the keyboard batch first.
  if (const int slot = std::exchange(ui_->queued_tab_display, -1); slot >= 0) {
    if (auto* view = FindStreamView(controlled_remote_id_);
        view && !view->detach_after_switch && view->pending_dock < 0 && !view->window->get_modal_visible())
      SwitchStreamDisplay(*view, slot);
  }
  // Let newly captured input cancel a delayed file paste before replay.
  keyboard_.FlushFilePaste();
  if (devices_.TakeLocalMuteFailure())
    ui_->main->set_offline_warning(UiText(localization::mute_local_audio_failed[localization_language_index_]));
  ShareLocalCursorState();

  CloseDisconnectedSessions();
  UpdateLocalization();
  SyncMainWindow();
  SyncGallery();
  SyncConnectionDialog();
  SyncPlatformDialogs();
  // A background or obstructed launch must not consume the first presentation.
  if (ui_->main->get_release_welcome_pending() &&
      ui_->main->window().is_visible() &&
      !ui_->main->window().is_minimized() &&
      ui_->main->get_can_show_release_welcome() &&
      !ui_->file_dialog_open && !HasActiveSession()) {
    ui_->main->set_release_welcome_open(true);
    ui_->main->set_release_welcome_pending(false);
    if (config_center_->SetLastPresentedRelease(CROSSDESK_VERSION) != 0) {
      LOG_WARN("Could not persist the displayed release version");
    }
  }
  SyncStreamWindows();
  SyncSessionVideoStats();
  SyncFileSessions();
  UpdateVideoFrameScheduler();
  SyncIncomingControllers();
  SyncTrustedDevices();
  for (auto it = ui_->file_browsers.begin(); it != ui_->file_browsers.end();) {
    if (!it->second->Tick()) it = ui_->file_browsers.erase(it);
    else {
      if (it->second->Visible())
        it->second->SetPeerName(SessionDisplayName(it->first));
      ++it;
    }
  }
  SyncClipboardNotification();
  SyncFileTransferNotifications();
  // Process queued connection requests and transfer updates before deciding
  // whether an automatic installation can start or commit on this tick.
  PollUpdateCheck();
#if defined(__APPLE__)
  // Native hide/show may complete after its callback. Re-evaluate after all
  // session windows have been synchronized, including the last session close.
  if (ui_->tray) ui_->tray->SyncDockVisibility();
#endif
  UpdateTickInterval();
}

#if CROSSDESK_HAS_UPDATER
bool GuiApplication::IdleForUpdate() {
  if (exit_ || server_switching_ || lan_connecting_ || show_connection_status_window_ ||
      !ui_->batch_operations.empty() || ui_->transfers_pending || ui_->file_dialog_open ||
      ui_->diagnostic_export.valid() || !session_cleanup_tasks_.empty() ||
      !controller_cleanup_tasks_.empty() || connection_peer_cleanup_.valid() ||
      SessionWorkPending()) return false;
  for (const auto& window : {ui_->main, ui_->wall}) {
    if (window->get_settings_open() || window->get_update_confirm_open() ||
        window->get_connection_dialog_open() || window->get_lan_open()) return false;
  }
  {
    std::shared_lock lock(connection_status_mutex_);
    for (const auto& [_, status] : connection_status_)
      if (status == MiniRtcConnectionGathering) return false;
  }
#ifdef _WIN32
  // The background host can own a connection that has no GUI mirror yet.
  if (managed_host_frontend_ &&
      (!local_host_ || !local_host_->Connected() || !local_status_deadline_ ||
       !local_host_status_.values.value("update_idle", false))) return false;
#endif
  const auto clipboard = clipboard_.NotificationSnapshot();
  return !clipboard || clipboard->transfer.status != file_transfer::ReceiveStatus::Receiving;
}
#endif

void GuiApplication::PollUpdateCheck() {
  const bool checked = update_checker_->Poll();
#if CROSSDESK_HAS_UPDATER
  if (updater_) {
    // The event loop is running and initialization has completed.
    static bool startup_confirmed = false;
    if (!startup_confirmed) {
      updater_->ConfirmStartup();
      startup_confirmed = true;
    }
    const auto& latest = update_checker_->latest();
    const bool can_install = update_checker_->update_available() && latest &&
        updater_->Available(latest->update_envelope, latest->version);
    const bool install = updater::Controller::kSupportsIdleInstall && can_install &&
        config_center_->AutoInstallUpdates() &&
        (update_checker_->status() == UpdateChecker::Status::Available ||
         updater_->installing_when_idle());
    const bool scheduled = updater_->ScheduleAutomatic(
        can_install ? &latest->update_envelope : nullptr,
        {config_center_->AutoDownloadUpdates(), install, install && IdleForUpdate(),
         ui_->main->get_update_confirm_open() || ui_->wall->get_update_confirm_open()},
        [this] { return config_center_->GetUpdateProxy(); });
    bool allow_commit = true;
#ifdef _WIN32
    // Wait for the service host to observe the maintenance lock. It cannot
    // take new connections while the GUI exits and Windows requests UAC.
    if (updater_->installing_when_idle() && managed_host_frontend_)
      allow_commit = local_host_status_.values.value("update_maintenance", false);
#endif
    if (updater_->Poll(allow_commit)) {
      exit_ = true;
      BeginShutdown();
      return;
    }
    const bool retrying = updater_->state() == updater::Controller::State::WaitingToRetry;
    const bool failed = updater_->state() == updater::Controller::State::Failed;
    const int language = localization::detail::ClampLanguageIndex(localization_language_index_);
    const int progress = updater_->progress();
    auto download_state = ui::UpdateDownloadState::Idle;
    std::string status;
    if (updater_->verifying()) {
      download_state = ui::UpdateDownloadState::Verifying;
      status = localization::update_verifying[language];
    } else if (updater_->state() == updater::Controller::State::Downloading && progress < 100) {
      download_state = ui::UpdateDownloadState::Downloading;
      const bool background = updater_->downloading_in_background() || updater_->installing_when_idle();
      status = (background ? localization::update_downloading[language]
                           : localization::update_downloading_manual[language]) +
               " " + std::to_string(progress) + "%";
    } else if (updater_->busy()) {
      status = localization::update_preparing[language];
    } else if (updater_->state() == updater::Controller::State::Downloaded && can_install) {
      // Receiving 100% of the bytes is not sufficient. The worker must have
      // verified and published the package before offering installation.
      download_state = ui::UpdateDownloadState::Downloaded;
      status = localization::update_downloaded[language];
      if (scheduled) status += " " + localization::auto_install_updates_hint[language];
    } else if (retrying) {
      download_state = ui::UpdateDownloadState::WaitingToRetry;
      status = std::to_string(progress) + "% · " + localization::update_download_retry[language] +
               " " + FormatCountdown(updater_->retry_remaining().count());
    } else if (scheduled) {
      status = localization::auto_install_updates_hint[language];
    } else if (failed) {
      status = (can_install ? localization::update_install_failed[language]
                            : localization::update_install_failed_manual[language]) +
               "\n" + updater_->error();
    }
    for (const auto& main : {ui_->main, ui_->wall}) {
      if (checked && (!can_install || ui_->confirming_update != latest->update_envelope))
        main->set_update_confirm_open(false);
      main->set_update_download_progress(progress);
      main->set_update_download_state(download_state);
      main->set_update_install_available(can_install);
      main->set_update_install_busy(updater_->busy());
      main->set_update_install_failed(failed);
      main->set_update_install_status(UiText(status));
    }
  }
#endif
  // The first tick runs after show()/event-loop startup. Poll never waits for
  // networking and all application/model changes remain on this UI thread.
  if (!checked ||
      (update_checker_->status() != UpdateChecker::Status::Available &&
       update_checker_->status() != UpdateChecker::Status::UpToDate)) {
    return;
  }
  const auto& info = *update_checker_->latest();
  latest_version_ = "v" + info.version;
  release_name_ = info.release_name;
  release_notes_ = info.release_notes;
  release_date_ = info.release_date;
  update_available_ = update_checker_->update_available();
  std::vector<ui::ReleaseNoteBlock> blocks;
  for (const auto& parsed : release_notes_text::Parse(release_notes_)) {
    ui::ReleaseNoteBlock block;
    block.content = parsed.content;
    block.section_gap = parsed.section_gap;
    blocks.push_back(std::move(block));
  }
  ui_->release_note_blocks_model->set_vector(std::move(blocks));
}

void GuiApplication::ShareLocalCursorState() {
  constexpr auto kCursorEchoSuppressionInterval = 300ms;
  constexpr auto kCursorStateHeartbeatInterval = 500ms;
  constexpr auto kCursorPositionShareInterval = 16ms;
  constexpr float kCursorPositionEpsilon = 0.00005f;

  struct Controller {
    std::string id;
    uint64_t epoch;
    bool supports_bitmap;
  };
  std::vector<Controller> connected_controllers;
  {
    std::shared_lock lock(connection_status_mutex_);
    connected_controllers.reserve(connection_status_.size());
    for (const auto& [remote_id, status] : connection_status_) {
      if (UsesHostMirror(remote_id) || file_controllers_.contains(remote_id)) continue;
      if (status == MiniRtcConnectionConnected) {
        const auto epoch = controller_connection_epochs_.find(remote_id);
        if (epoch != controller_connection_epochs_.end())
          connected_controllers.push_back({remote_id, epoch->second,
                                           cursor_image_controllers_.contains(remote_id)});
      }
    }
  }
  if (!is_server_mode_ || connected_controllers.empty()) {
    cursor_delivery_states_.clear();
    return;
  }

  CursorState sampled{};
  std::shared_ptr<const CapturedCursorImage> bitmap;
  const bool needs_bitmap = std::any_of(connected_controllers.begin(), connected_controllers.end(),
                                       [](const auto& controller) { return controller.supports_bitmap; });
  const bool sample_ok = cursor_state_provider_.Sample(
      devices_.display_info_list(), selected_display_, &sampled, needs_bitmap ? &bitmap : nullptr);
  if (!sample_ok) {
    sampled.render_mode = CursorRenderMode::unknown;
    if (sampled.hidden_reason == CursorHiddenReason::unspecified) {
      sampled.hidden_reason = CursorHiddenReason::sampling_failed;
    }
  } else if (sampled.render_mode == CursorRenderMode::legacy) {
    // Providers without platform-specific presentation metadata only need to
    // sample visible/shape; normalize that common case once for every peer.
    sampled.render_mode = sampled.visible ? CursorRenderMode::separate
                                          : CursorRenderMode::hidden;
    sampled.hidden_reason = sampled.visible ? CursorHiddenReason::unspecified
                                            : CursorHiddenReason::system_hidden;
  }

  const std::string* encoded_image = nullptr;
  if (sample_ok && sampled.visible && sampled.render_mode == CursorRenderMode::separate && bitmap) {
    if (last_captured_cursor_image_ != bitmap) {
      last_captured_cursor_image_ = bitmap;
      last_captured_cursor_image_id_ = CursorImageId(*bitmap);
    }
    const auto id = last_captured_cursor_image_id_;
    if (!encoded_cursor_images_.Touch(id))
      encoded_cursor_images_.Insert(id, EncodeCursorImage(*bitmap, id));
    encoded_image = encoded_cursor_images_.Find(id);
    if (!encoded_image->empty()) sampled.image_id = id;
  }

  const auto now = std::chrono::steady_clock::now();

  std::unordered_map<std::string, std::chrono::steady_clock::time_point>
      last_input_times;
  {
    std::lock_guard lock(remote_pointer_input_mutex_);
    for (const auto& controller : connected_controllers) {
      const auto& remote_id = controller.id;
      const auto input_it = last_remote_pointer_input_time_.find(remote_id);
      if (input_it != last_remote_pointer_input_time_.end()) {
        last_input_times.emplace(remote_id, input_it->second);
      }
    }
  }

  std::unordered_set<std::string> connected_ids;
  for (const auto& controller : connected_controllers) connected_ids.insert(controller.id);
  std::erase_if(cursor_delivery_states_, [&](const auto& entry) {
    return connected_ids.find(entry.first) == connected_ids.end();
  });

  struct CursorRecipient {
    std::string remote_id;
    bool include_position = true;
    uint64_t image_id = 0;
  };
  std::vector<CursorRecipient> recipients;
  for (const auto& [remote_id, epoch, supports_bitmap] : connected_controllers) {
    auto& delivery = cursor_delivery_states_[remote_id];
    if (delivery.connection_epoch != epoch) {
      delivery = {};
      delivery.connection_epoch = epoch;
    }
    const auto input_it = last_input_times.find(remote_id);
    const bool suppress_position =
        input_it != last_input_times.end() &&
        input_it->second != std::chrono::steady_clock::time_point{} &&
        now - input_it->second < kCursorEchoSuppressionInterval;
    delivery.feedback_pending =
        delivery.feedback_pending || suppress_position;

    const auto image_id = supports_bitmap ? sampled.image_id : 0;
    const CursorState& previous = delivery.last_sent;
    const bool shape_changed =
        image_id != previous.image_id ||
        !delivery.has_sent || sampled.render_mode != previous.render_mode ||
        sampled.hidden_reason != previous.hidden_reason ||
        (sample_ok &&
         (sampled.visible != previous.visible || sampled.shape != previous.shape ||
          std::abs(sampled.visual_offset_x - previous.visual_offset_x) >
              kCursorPositionEpsilon ||
          std::abs(sampled.visual_offset_y - previous.visual_offset_y) >
              kCursorPositionEpsilon));
    // Preserve sub-point cursor motion. At 10x client zoom, the old roughly
    // one-logical-pixel threshold became several visible phone points.
    const bool position_changed =
        sample_ok &&
        (!delivery.has_sent || sampled.position_valid != previous.position_valid ||
         sampled.display_id != previous.display_id ||
         (sampled.position_valid && previous.position_valid &&
          (std::abs(sampled.x - previous.x) > kCursorPositionEpsilon ||
           std::abs(sampled.y - previous.y) > kCursorPositionEpsilon)));
    const bool position_update_due =
        position_changed &&
        (delivery.last_sent_time.time_since_epoch().count() == 0 ||
         now - delivery.last_sent_time >= kCursorPositionShareInterval);
    const bool heartbeat_due =
        delivery.last_sent_time.time_since_epoch().count() == 0 ||
        now - delivery.last_sent_time >= kCursorStateHeartbeatInterval;
    // Position feedback waits for a good sample and the echo-suppression
    // interval. Appearance changes and heartbeats are independent of both.
    const bool include_position = sample_ok && !suppress_position;
    if (shape_changed || heartbeat_due ||
        (include_position && (delivery.feedback_pending || position_update_due))) {
      recipients.push_back({remote_id, include_position, image_id});
    }
  }
  if (recipients.empty()) return;

  sampled.seq = ++cursor_state_sequence_;
  for (const auto& recipient : recipients) {
    auto& delivery = cursor_delivery_states_[recipient.remote_id];
    CursorState outgoing = sampled;
    outgoing.image_id = recipient.image_id;
    if (!sample_ok) {
      // Explicitly report unknown to new receivers, but retain the last
      // presentation for peers that only understand visible/shape.
      outgoing = delivery.has_sent ? delivery.last_sent : CursorState{};
      if (!delivery.has_sent) {
        outgoing.visible = true;
        outgoing.shape = RemoteCursorShape::default_cursor;
      }
      outgoing.seq = sampled.seq;
      outgoing.image_id = 0;
      outgoing.render_mode = sampled.render_mode;
      outgoing.hidden_reason = sampled.hidden_reason;
    }
    outgoing.position_update = recipient.include_position;
    if (!recipient.include_position) {
      // Keep legacy receivers at their last acknowledged position as well.
      // New receivers honor position_update=false and leave their optimistic
      // local position untouched.
      outgoing.position_valid =
          delivery.has_sent && delivery.last_sent.position_valid;
      outgoing.x = delivery.has_sent ? delivery.last_sent.x : 0.5f;
      outgoing.y = delivery.has_sent ? delivery.last_sent.y : 0.5f;
      outgoing.display_id = delivery.has_sent
                                ? delivery.last_sent.display_id
                                : -1;
    }

    if (outgoing.image_id != 0 && !delivery.sent_images.Find(outgoing.image_id)) {
      const int result = SendControllerData(recipient.remote_id, encoded_image->data(),
                                            encoded_image->size(), kCursorImageStream);
      if (result == 0) {
        delivery.sent_images.Insert(outgoing.image_id, true);
        LOG_DEBUG("Sent cursor image: id={}, bytes={}", outgoing.image_id, encoded_image->size());
      } else {
        LOG_WARN("Send cursor image failed, ret={}", result);
        outgoing.image_id = 0;
      }
    }

    RemoteAction action{};
    action.type = ControlType::cursor_state;
    action.cs = outgoing;
    const std::string message = action.to_json();
    const int result = SendControllerData(recipient.remote_id, message.c_str(),
                                          message.size(), mouse_label_.c_str());
    if (result != 0) {
      LOG_WARN("Send cursor state failed, ret={}", result);
      continue;
    }

    if (!delivery.has_sent ||
        delivery.last_sent.render_mode != outgoing.render_mode ||
        delivery.last_sent.hidden_reason != outgoing.hidden_reason) {
      LOG_INFO("Send cursor presentation: mode={}, reason={}",
               static_cast<int>(outgoing.render_mode),
               static_cast<int>(outgoing.hidden_reason));
    }
    delivery.last_sent = outgoing;
    delivery.has_sent = true;
    if (recipient.include_position) {
      delivery.feedback_pending = false;
    }
    delivery.last_sent_time = now;
  }
}

void GuiApplication::ManageInvite(bool direct, const std::string& operation, int minutes, int uses) {
  if (operation == "issue" &&
      (!TemporaryPassword::ValidDuration(minutes) || !TemporaryPassword::ValidUses(uses))) return;
  if (operation != "issue" && operation != "revoke" && operation != "status") return;
  if (direct) {
    if (!LanAvailable()) return;
    try {
      if (operation == "revoke") lan_->RevokeInvite();
      else if (operation == "issue") lan_->IssueInvite(minutes, uses);
    } catch (const std::exception&) {
      ui_->main->set_invite_dialog_open(false);
      offline_warning_text_ = localization::Literal("临时密码操作失败，请确认连接正常且服务支持临时密码。",
                                                    localization_language_index_);
      show_offline_warning_window_ = true;
    }
    return;
  }
  if (!IdConnectionsAllowed() || !HasRegistration() || !signal_connected_) return;
  auto& state = cloud_invite_;
  const auto& action = operation;
  nlohmann::json request{{"type", "device_invite"}, {"action", action}};
  {
    std::lock_guard lock(state.mutex);
    if (!state.request.empty() && state.action != "status") return;
    if (state.device != client_id_ || state.host != params_.signal_server_ip ||
        state.port != params_.signal_server_port) return;
    state.action = action;
    state.request = CreatePasswordChangeRequestId(++state.sequence);
    state.sent = TemporaryPassword::Clock::now();
    state.wall_sent = TemporaryPassword::WallClock::now();
    request["request_id"] = state.request;
    if (action == "revoke") request["invite_id"] = state.active.id;
    if (action == "issue") {
      // Older servers already support these two reusable durations.
      if (uses == 1 && minutes == 10) {
        request["mode"] = "once";
      } else if (uses != TemporaryPassword::unlimited) {
        // A distinct mode makes older servers reject unsupported quotas.
        request["mode"] = "limited";
        request["max_uses"] = uses;
        request["duration_minutes"] = minutes;
      } else if (minutes == 5 || minutes == 10)
        request["mode"] = minutes == 5 ? "five" : "ten";
      else {
        request["mode"] = "timed";
        request["duration_minutes"] = minutes;
      }
    }
  }
  const auto wire = request.dump();
  if (SendRegistrationMessage(wire.data(), wire.size()) != 0) {
    std::lock_guard lock(state.mutex);
    state.request.clear();
    state.error = action != "status";
  }
}

void GuiApplication::SyncTemporaryPassword() {
  const auto& main = ui_->main;
  const bool online = IdConnectionsAllowed() && HasRegistration() && signal_connected_ && client_id_[0];
  const bool direct = main->get_lan_mode();
  TemporaryPassword invite;
  bool pending = false;
  bool query_status = false;
  if (online && !invite_was_online_) refresh_cloud_invite_ = true;
  invite_was_online_ = online;
  {
    auto& state = cloud_invite_;
    std::lock_guard lock(state.mutex);
    if (state.device != client_id_ || state.host != params_.signal_server_ip ||
        state.port != params_.signal_server_port) {
      state.device = client_id_;
      state.host = params_.signal_server_ip;
      state.port = params_.signal_server_port;
      state.active = {};
      state.request.clear();
      state.error = false;
      refresh_cloud_invite_ = true;
    }
    if (!state.request.empty() && (!online || TemporaryPassword::Clock::now() - state.sent > std::chrono::seconds(10))) {
      state.error = state.action != "status";
      if (state.error) refresh_cloud_invite_ = true;
      state.request.clear();
    }
    if (state.error) {
      main->set_invite_dialog_open(false);
      offline_warning_text_ = localization::Literal("临时密码操作失败，请确认连接正常且服务支持临时密码。",
                                                    localization_language_index_);
      show_offline_warning_window_ = true;
      state.error = false;
    }
    if (!state.active.Remaining()) state.active = {};
    // Keep a reconnect refresh queued until any issue or revoke has finished.
    query_status = online && state.request.empty() && refresh_cloud_invite_.exchange(false);
    if (!online || query_status) state.confirmed = false;
    if (!direct) {
      invite = state.active;
      pending = !state.request.empty() && state.action != "status";
      if (!state.confirmed) invite.code.clear();
    }
  }
  if (query_status) ManageInvite(false, "status");
  if (direct && lan_) invite = lan_->invite();
  const int seconds = invite.Remaining();
  const bool available = direct ? LanAvailable() && lan_->listening() : online;
  main->set_invite_available(available);
  if (!available) main->set_invite_dialog_open(false);
  main->set_invite_pending(pending);
  main->set_invite_id(UiText(seconds ? invite.id : ""));
  const std::string display = seconds && invite.code.size() == 8
      ? invite.code.substr(0, 4) + "-" + invite.code.substr(4) : "";
  main->set_invite_code(UiText(display));
  if (seconds) {
    const auto tr = [this](const char* key) { return localization::Literal(key, localization_language_index_); };
    auto status = tr("可重复");
    if (invite.remaining_uses > 0) {
      status = tr("剩余 {0} 次");
      const auto placeholder = status.find("{0}");
      if (placeholder != std::string::npos)
        status.replace(placeholder, 3, std::to_string(invite.remaining_uses));
    }
    main->set_invite_status(UiText(status));
    main->set_invite_countdown(UiText(FormatCountdown(seconds)));
  }
}

bool GuiApplication::RequestPasswordChange(const std::string &password) {
  if (server_switching_) return false;
  if (!IdConnectionsAllowed()) return false;
#ifdef _WIN32
  if (managed_host_frontend_) {
    if (password.size() != 6 || password.find_first_not_of(
        "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz") != std::string::npos)
      return false;
    if (!SendLocalHostCommand({{"op", "password"}, {"password", password}})) {
      offline_warning_text_ = service_host_in_other_session_
          ? localization::host_other_session[localization_language_index_]
          : localization::signal_disconnected[localization_language_index_];
      show_offline_warning_window_ = true;
    }
    return true;
  }
#endif
  const auto notify = [](const std::string& message) {
#if defined(__linux__) && !defined(__OHOS__)
    HeadlessConsole::Instance().NotifyKey(message.c_str());
#else
    (void)message;
#endif
  };
  if (password.size() != 6 ||
      password.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz") !=
          std::string::npos) {
    notify("console_password_invalid");
    return false;
  }

  if (!HasRegistration() || !signal_connected_) {
#if CROSSDESK_HAS_DEVICE_CLI
    if (device_operation_ == device_cli::Operation::Password) {
      FinishDeviceCommand(device_cli::Code::Offline);
      return true;
    }
#endif
    offline_warning_text_ =
        localization::signal_disconnected[localization_language_index_];
    show_offline_warning_window_ = true;
    notify("console_password_offline");
    return true;
  }

  std::string request_id;
  {
    std::lock_guard<std::mutex> lock(password_change_mutex_);
    if (password_change_pending_) {
      notify("console_password_pending");
      return true;
    }
    request_id =
        CreatePasswordChangeRequestId(++next_password_change_request_id_);
    password_change_pending_ = true;
    password_change_result_ready_ = false;
    password_change_succeeded_ = false;
    password_change_result_uncertain_ = false;
    password_change_recovery_ = false;
    password_change_requested_at_ = std::chrono::steady_clock::now();
    pending_password_change_request_id_ = request_id;
    pending_local_password_ = password;
    password_change_error_.clear();
  }

  const bool self_hosted = config_center_->IsSelfHosted();
  const std::string server_host =
      self_hosted ? config_center_->GetSignalServerHost()
                  : config_center_->GetDefaultServerHost();
  const int server_port =
      self_hosted ? config_center_->GetSignalServerPort()
                  : config_center_->GetDefaultSignalServerPort();
  const std::string pending_identity = std::string(client_id_) + "@" + password;
  if (!settings_.StagePendingPasswordChange(
          pending_identity, self_hosted, server_host, server_port, request_id)) {
    std::lock_guard<std::mutex> lock(password_change_mutex_);
    password_change_pending_ = false;
    pending_password_change_request_id_.clear();
    pending_local_password_.clear();
    password_change_error_.clear();
#if CROSSDESK_HAS_DEVICE_CLI
    if (device_operation_ == device_cli::Operation::Password) {
      FinishDeviceCommand(device_cli::Code::Storage);
      return true;
    }
#endif
    offline_warning_text_ = localization::failed[localization_language_index_];
    show_offline_warning_window_ = true;
    LOG_ERROR("Could not durably stage password change");
    notify("console_password_stage_failed");
    return true;
  }

  const nlohmann::json request = {{"type", "change_password"},
                                {"request_id", request_id},
                                {"new_password", password}};
  const std::string message = request.dump();
  if (SendRegistrationMessage(message.data(), message.size()) != 0) {
    {
      std::lock_guard<std::mutex> lock(password_change_mutex_);
      password_change_pending_ = false;
      pending_password_change_request_id_.clear();
      pending_local_password_.clear();
    }
    const bool cleared = settings_.ClearPendingPasswordChange();
    if (!cleared) {
      LOG_WARN("Could not clear unsent pending password change");
    }
#if CROSSDESK_HAS_DEVICE_CLI
    if (device_operation_ == device_cli::Operation::Password) {
      FinishDeviceCommand(cleared ? device_cli::Code::Offline : device_cli::Code::Storage);
      return true;
    }
#endif
    offline_warning_text_ =
        localization::signal_disconnected[localization_language_index_];
    show_offline_warning_window_ = true;
    notify("console_password_send_failed");
  } else {
    notify("console_password_submitted");
  }
  return true;
}

void GuiApplication::HandlePasswordChangeResult() {
  if (managed_host_frontend_ || !IdConnectionsAllowed()) return;
  bool succeeded = false;
  bool uncertain = false;
  std::string error;

  {
    std::lock_guard<std::mutex> lock(password_change_mutex_);
    if (password_change_pending_ && !password_change_result_ready_ &&
        std::chrono::steady_clock::now() - password_change_requested_at_ >=
            std::chrono::seconds(10)) {
      password_change_result_ready_ = true;
      password_change_succeeded_ = false;
      password_change_result_uncertain_ = true;
      password_change_error_ = "Server did not respond";
    }

    if (!password_change_result_ready_) {
      return;
    }

    succeeded = password_change_succeeded_;
    uncertain = password_change_result_uncertain_;
    error = password_change_error_;
    password_change_pending_ = false;
    password_change_result_ready_ = false;
    password_change_succeeded_ = false;
    password_change_result_uncertain_ = false;
    password_change_recovery_ = false;
    pending_password_change_request_id_.clear();
    pending_local_password_.clear();
    password_change_error_.clear();
  }

  if (!succeeded) {
#if defined(__linux__) && !defined(__OHOS__)
    HeadlessConsole::Instance().NotifyKey(
        uncertain ? "console_password_uncertain" : "console_password_rejected");
#endif
    if (uncertain) {
      LOG_WARN("Password change outcome is unknown; re-authenticating");
    } else {
      LOG_WARN("Password change failed");
      if (!settings_.ClearPendingPasswordChange()) {
        LOG_WARN("Could not clear rejected pending password change");
      }
    }
#if CROSSDESK_HAS_DEVICE_CLI
    if (device_operation_ == device_cli::Operation::Password) {
      FinishDeviceCommand(uncertain ? device_cli::Code::Timeout : device_cli::Code::Rejected);
    } else
#endif
    {
      offline_warning_text_ = localization::failed[localization_language_index_];
      if (!error.empty()) {
        offline_warning_text_ += ": " + error;
      }
      show_offline_warning_window_ = true;
    }
    if (uncertain && HasRegistration()) {
      CloseConnectionPeer();
    }
    return;
  }

  const bool promoted = settings_.PromotePendingPasswordChange();
#if CROSSDESK_HAS_DEVICE_CLI
  if (device_operation_ == device_cli::Operation::Password)
    FinishDeviceCommand(promoted ? device_cli::Code::Ok : device_cli::Code::Recovery);
#endif
  if (!promoted) {
    // The pending credential was persisted before the request was sent, so it
    // remains sufficient for recovery even when promotion cannot be written.
    LOG_WARN("Password changed on server; pending recovery record retained");
  }

  LOG_INFO("Password changed successfully");
#if defined(__linux__) && !defined(__OHOS__)
  HeadlessConsole::Instance().NotifyKey("console_password_confirmed");
#endif
  if (HasRegistration()) {
    CloseConnectionPeer();
  }
}

void GuiApplication::HandleCredentialRecovery() {
  if (managed_host_frontend_ || !IdConnectionsAllowed()) return;
  CredentialRecoveryAction action;
  {
    std::lock_guard<std::mutex> lock(password_change_mutex_);
    action = std::exchange(credential_recovery_action_, CredentialRecoveryAction::Idle);
    if (action == CredentialRecoveryAction::RetryActive) {
      credential_recovery_attempt_pending_ = false;
    }
  }

  if (action == CredentialRecoveryAction::ResumePending) {
    // Key authentication proves device ownership, not which password committed.
    // Replay the durable request and promote only its successful server reply.
    const bool self_hosted = config_center_->IsSelfHosted();
    std::string request_id;
    const auto identity = settings_.PendingPasswordChangeIdentity(self_hosted,
        self_hosted ? config_center_->GetSignalServerHost() : config_center_->GetDefaultServerHost(),
        self_hosted ? config_center_->GetSignalServerPort() : config_center_->GetDefaultSignalServerPort(),
        &request_id);
    const auto at = identity.find('@');
    if (!HasRegistration() || !signal_connected_ || at == std::string::npos || request_id.empty() ||
        identity.substr(0, at) != client_id_) return;
    const auto password = identity.substr(at + 1);
    {
      std::lock_guard lock(password_change_mutex_);
      if (password_change_pending_) return;
      password_change_pending_ = true;
      password_change_result_ready_ = false;
      password_change_succeeded_ = false;
      password_change_result_uncertain_ = false;
      password_change_recovery_ = true;
      password_change_requested_at_ = std::chrono::steady_clock::now();
      pending_password_change_request_id_ = request_id;
      pending_local_password_ = password;
      password_change_error_.clear();
    }
    const auto message = nlohmann::json{{"type", "change_password"},
        {"request_id", request_id}, {"new_password", password}}.dump();
    if (SendRegistrationMessage(message.data(), message.size()) != 0) {
      std::lock_guard lock(password_change_mutex_);
      password_change_result_ready_ = true;
      password_change_result_uncertain_ = true;
      password_change_error_ = "Password recovery connection unavailable";
    }
    return;
  }

  if (action == CredentialRecoveryAction::RetryActive) {
    LOG_INFO("Pending credential was not accepted; retrying active credential");
    if (HasRegistration()) {
      CloseConnectionPeer();
    }
    return;
  }

  if (action == CredentialRecoveryAction::PromotePending) {
#if defined(__linux__) && !defined(__OHOS__)
    HeadlessConsole::Instance().NotifyKey("console_password_recovered");
#endif
    if (!settings_.PromotePendingPasswordChange()) {
      LOG_WARN("Recovered credential is active but promotion remains pending");
    } else {
      LOG_INFO("Recovered password change with pending credential");
    }
  } else if (action == CredentialRecoveryAction::ClearPending) {
#if defined(__linux__) && !defined(__OHOS__)
    HeadlessConsole::Instance().NotifyKey("console_password_retained");
#endif
    if (!settings_.ClearPendingPasswordChange()) {
      LOG_WARN("Active credential recovered but pending record could not be "
               "cleared");
    } else {
      LOG_INFO("Password change was not committed; retained active credential");
    }
  } else {
    return;
  }

  std::lock_guard<std::mutex> lock(password_change_mutex_);
  credential_recovery_in_progress_ = false;
  credential_recovery_attempt_pending_ = false;
}

void GuiApplication::UpdateLocalization() {
  const int language =
      localization::detail::ClampLanguageIndex(localization_language_index_);
  if (!ui_ || ui_->localized_language == language) {
    return;
  }
  const auto& locale = localization::GetSupportedLanguages()[language].code;
#if _WIN32
  ConfigureWindowsSlintFontFallback(locale);
  const bool available = SupportsServiceAutostart();
  for (const auto& main : {ui_->main, ui_->wall}) {
    main->set_autostart_available(available);
  }
#elif defined(__linux__) && !defined(__OHOS__)
  if (platform::SupportsX11LoginAutostart()) {
    for (const auto& main : {ui_->main, ui_->wall}) {
      main->set_service_autostart_hint(UiText(localization::Literal(
          "开启后可用本机 ID 和连接密码远控 X11 登录界面。使用本账号登录 X11 桌面后，画面和控制会自动恢复。", language)));
    }
  }
#endif
  about::SetInstalledReleaseNotes(ui_->main, locale);
  ui_localization::ApplyMainWindowStrings(ui_->main, language);
  ui_localization::ApplyServerStrings(ui_->main, language);
  ui_localization::ApplyStreamWindowStrings(ui_->main, language);
  ui_localization::ApplyMainWindowStrings(ui_->wall, language);
  ui_localization::ApplyStreamWindowStrings(ui_->wall, language);
#if defined(__linux__) && !defined(__OHOS__)
  if (IsWaylandSession()) {
    for (const auto& window : {ui_->main, ui_->wall})
      window->set_privacy_mode_options(std::make_shared<slint::VectorModel<slint::SharedString>>());
  }
#endif
  for (auto& [_, view] : ui_->streams) {
    view.window->set_fullscreen_shortcut_label(UiText(
        shortcuts::Label(config_center_->LocalShortcuts()[shortcuts::Fullscreen])));
    ui_localization::ApplyStreamWindowStrings(view.window, language, config_center_->LocalShortcuts());
    for (auto& [slot, display] : view.display_windows) {
      ui_localization::ApplyStreamWindowStrings(display.window, language);
#if defined(__APPLE__)
      display.titlebar_ready = false;
#endif
    }
  }
  for (auto& [_, browser] : ui_->file_browsers)
    browser->UpdateActionLabels(language);
  ui_->localized_language = language;
}

void GuiApplication::SyncAnnouncements() {
  if (IdConnectionsAllowed() && signal_connected_) {
    announcements_.Configure(params_.signal_server_ip,
                             params_.signal_server_port, client_id_);
  }
  const auto request = announcements_.TakePendingRequest();
  if (!request.is_null()) {
    const auto payload = request.dump();
    if (!IdConnectionsAllowed() || !HasRegistration() ||
        SendRegistrationMessage(payload.data(), payload.size()) != 0)
      announcements_.Failed(request["request_id"]);
  }
  if (ui_->announcement_version == announcements_.Version()) return;
  const auto state = announcements_.Get();
  ui_->announcement_version = state.version;
  for (const auto& main : {ui_->main, ui_->wall}) {
    main->set_announcement_unread(state.unread);
    main->set_announcement_total(state.total);
    main->set_announcement_loading(state.loading);
    main->set_announcement_failed(state.failed);
    main->set_announcement_read_save_failed(state.read_save_failed);
    main->set_announcement_delete_failed(state.delete_failed);
    main->set_announcement_loaded(state.loaded);
    std::vector<ui::AnnouncementItem> rows;
    bool selected_found = false;
    for (const auto& item : state.items) {
      ui::AnnouncementItem row;
      const auto id = std::to_string(item["id"].get<int64_t>());
      const auto revision = std::to_string(item["revision"].get<int64_t>());
      row.id = UiText(id);
      row.revision = UiText(revision);
      row.title = UiText(item["title"].get<std::string>());
      row.date = LocalDateTime(item["updated_at"].get<int64_t>());
      row.read = item["read"].get<bool>();
      if (id == ui_->announcement_selected_id &&
          revision == ui_->announcement_selected_revision) {
        selected_found = true;
        main->set_announcement_selected_id(row.id);
        main->set_announcement_selected_revision(row.revision);
        main->set_announcement_selected_title(row.title);
        main->set_announcement_selected_body(
            announcement_text::Format(item["body"].get<std::string>()));
        main->set_announcement_selected_date(row.date);
        main->set_announcement_selected_read(row.read);
      }
      rows.push_back(std::move(row));
    }
    if (!selected_found) {
      ui_->announcement_selected_id.clear();
      main->set_announcement_selected_id("");
      main->set_announcement_selected_revision("");
      main->set_announcement_selected_body(slint::StyledText{});
    }
    main->set_announcements(
        std::make_shared<slint::VectorModel<ui::AnnouncementItem>>(
            std::move(rows)));
  }
}

void GuiApplication::SyncMainWindow() {
  if (!ui_) {
    return;
  }
  SyncTemporaryPassword();
  SyncAnnouncements();
#if _WIN32
  ConfigureWindowsWindowIcons(ui_->main->window().win32_hwnd());
  ConfigureWindowsNativeTitlebar(ui_->main);
  ConfigureWindowsNativeTitlebar(ui_->wall);
#endif
#if defined(__APPLE__)
  if (ui_->main_native_titlebar_attempts > 0) {
    if (ConfigureMainWindowChrome(ui_->main->window().appkit_view())) {
      ui_->main_native_titlebar_attempts = 0;
    } else {
      --ui_->main_native_titlebar_attempts;
    }
  }
  if (ui_->gallery_native_titlebar_attempts > 0) {
    if (ConfigureMainWindowChrome(ui_->wall->window().appkit_view(), true))
      ui_->gallery_native_titlebar_attempts = 0;
    else
      --ui_->gallery_native_titlebar_attempts;
  }
#endif
  if (re_enter_remote_id_) {
    ui_->main->invoke_reset_remote_id();
    re_enter_remote_id_ = false;
  }
  SyncServerControls();
  ui_->main->set_local_id(server_switching_ ? slint::SharedString{} : UiText(FormatPeerId(client_id_)));
  ui_->main->set_local_password(server_switching_ ? "" : password_saved_);
  ui_->main->set_password_visible(show_password_);
  {
    std::lock_guard<std::mutex> lock(password_change_mutex_);
    ui_->main->set_password_change_pending(password_change_pending_);
  }
  SyncIpOnlyPolicyUi();
  const bool signal_online = IdConnectionsAllowed() && signal_connected_.load();
  auto time_status = network_time_;
  bool server_restarting = signal_status_ == MiniRtcSignalServerRestarting;
#ifdef _WIN32
  auto host_presence = ui::HostPresence::Unused;
  if (managed_host_frontend_) {
    const bool host_attached = local_host_ && local_host_->Connected() && local_host_status_.values.contains("online");
    const auto online = host_attached ? std::optional<bool>(signal_online) : service_host_online_;
    if (host_attached && !signal_online) {
      const auto host_time = static_cast<NetworkTimeStatus>(local_host_status_.values.value("network_time", 0));
      if (host_time == NetworkTimeStatus::Pending || host_time == NetworkTimeStatus::Retry)
        time_status = host_time;
    }
    if (!host_attached) server_restarting = online && !*online && service_host_restarting_;
    host_presence = !online ? ui::HostPresence::Checking
                            : *online ? ui::HostPresence::Online : ui::HostPresence::Offline;
  }
#endif
  const bool identity_rejected = CanRegisterDevice();
  const bool signal_reconnecting = signal_connection_indicator_.Update(signal_online);
  slint::SharedString time_message;
  if (time_status == NetworkTimeStatus::Pending)
    time_message = UiText(localization::roughtime_pending[localization_language_index_]);
  else if (time_status == NetworkTimeStatus::Retry)
    time_message = UiText(localization::roughtime_retry[localization_language_index_]);
  for (const auto& main : {ui_->main, ui_->wall}) {
#if defined(__OHOS__)
    // Only the operating system owns this setting. Never bind it to the local
    // saved checkbox or wait for an ArkTS request in this 16 ms GUI tick.
    switch (GetHarmonyAutostartStatus()) {
      case HarmonyAutostartStatus::checking: main->set_autostart_status(ui::AutostartStatus::Checking); break;
      case HarmonyAutostartStatus::enabled: main->set_autostart_status(ui::AutostartStatus::Enabled); break;
      case HarmonyAutostartStatus::disabled: main->set_autostart_status(ui::AutostartStatus::Disabled); break;
      case HarmonyAutostartStatus::unsupported: main->set_autostart_status(ui::AutostartStatus::Unsupported); break;
      case HarmonyAutostartStatus::failed: main->set_autostart_status(ui::AutostartStatus::Failed); break;
    }
#endif
#ifdef _WIN32
    main->set_host_presence(host_presence);
#elif defined(__linux__) && !defined(__OHOS__)
    // The login service can receive connections but cannot originate
    // desktop joins. Keep its presence separate from the GUI's own peer.
    main->set_host_presence(!x11_desktop_ ? ui::HostPresence::Unused
                           : x11_desktop_->Online() ? ui::HostPresence::Online
                                                    : ui::HostPresence::Offline);
    main->set_id_outgoing_unavailable(x11_desktop_
        ? UiText(localization::x11_login_id_busy[localization_language_index_])
        : slint::SharedString{});
#endif
    main->set_network_time_status(time_message);
    main->set_signal_connected(signal_online);
    main->set_identity_rejected(identity_rejected);
    main->set_signal_reconnecting(signal_reconnecting);
    main->set_server_restarting(IdConnectionsAllowed() && server_restarting);
    main->set_signal_tls_error(signal_status_ ==
                                    MiniRtcSignalTlsCertError);
    main->set_update_available(update_available_);
    switch (update_checker_->status()) {
      case UpdateChecker::Status::Idle:
        main->set_update_check_status(ui::UpdateCheckStatus::Idle);
        break;
      case UpdateChecker::Status::Checking:
        main->set_update_check_status(ui::UpdateCheckStatus::Checking);
        break;
      case UpdateChecker::Status::UpToDate:
        main->set_update_check_status(ui::UpdateCheckStatus::UpToDate);
        break;
      case UpdateChecker::Status::Available:
        main->set_update_check_status(ui::UpdateCheckStatus::Available);
        break;
      case UpdateChecker::Status::Failed:
        main->set_update_check_status(ui::UpdateCheckStatus::Failed);
        break;
      case UpdateChecker::Status::CertificateError:
        main->set_update_check_status(ui::UpdateCheckStatus::CertificateError);
        break;
    }
    main->set_current_version(CROSSDESK_VERSION);
    main->set_latest_version(UiText(latest_version_));
    main->set_release_name(UiText(release_name_));
    main->set_release_date(UiText(release_date_));
    main->set_settings_session_active(HasActiveSession() || server_switching_);
#if defined(__linux__) && !defined(__OHOS__)
    if (main->get_settings_open() && main->get_portal_supported())
      main->set_portal_local(CanGrantLocalPermission());
#endif
  }
  if (show_offline_warning_window_) {
    ui_->main->set_offline_warning(UiText(offline_warning_text_));
    show_offline_warning_window_ = false;
  }
  if (password_save_warning_) {
    const auto window = ui_->Window(ui_->wall->window().is_visible());
    if (window->get_offline_warning().empty() && password_save_warning_.exchange(false))
      window->set_offline_warning(UiText(localization::Literal(
          "无法保存密码，请检查系统凭据库后重试。", localization_language_index_)));
  }

  // Keep this filter separate from DeskHub's current group, keyed by name so
  // adding/removing groups does not silently select a different one by index.
  const auto tr_group = [this](const char* zh) {
    return UiText(localization::Literal(zh, localization_language_index_).c_str());
  };
  std::vector<slint::SharedString> recent_groups{
      tr_group("全部设备"),
      tr_group("未分组")};
  const bool lan_mode = ui_->main->get_lan_mode();
  const bool incoming = ui_->main->get_recent_incoming();
  int recent_group_index = 0;
  if (ui_->recent_group_filter) {
    if (ui_->recent_group_filter->empty()) recent_group_index = 1;
    else {
      const auto found = std::find(ui_->gallery.groups.begin(),
                                  ui_->gallery.groups.end(), *ui_->recent_group_filter);
      if (found == ui_->gallery.groups.end()) ui_->recent_group_filter.reset();
      else recent_group_index = int(found - ui_->gallery.groups.begin()) + 2;
    }
  }
  ui_->recent_filter_groups = ui_->gallery.groups;
  for (const auto& group : ui_->recent_filter_groups)
    recent_groups.push_back(UiText(group));
  const auto old_recent_groups = ui_->main->get_recent_groups();
  bool recent_groups_changed = !old_recent_groups ||
      old_recent_groups->row_count() != recent_groups.size();
  if (!recent_groups_changed)
    for (size_t i = 0; i < recent_groups.size(); ++i)
      recent_groups_changed |= old_recent_groups->row_data(i) != recent_groups[i];
  if (recent_groups_changed) {
    ui_->main->set_recent_groups(
        std::make_shared<slint::VectorModel<slint::SharedString>>(recent_groups));
    for (const auto& window : {ui_->main, ui_->wall}) {
      if (!window->get_rename_group_open()) continue;
      const std::string target(window->get_rename_group_target());
      if (!target.empty() && !ui_->gallery.HasGroup(target)) {
        window->invoke_invalidate_group_rename(tr_group(
            GroupNameErrorMessage(gallery::Workspace::GroupNameError::kNotFound)));
      }
    }
  }
  ui_->main->set_recent_group_index(recent_group_index);

  // Derive group labels from the shared workspace, including devices with
  // multiple memberships. No separate grouping metadata is stored in history.
  std::unordered_map<std::string, std::string> group_labels;
  for (const auto& member : ui_->gallery.members) {
    if (member.group.empty()) continue;
    auto& label = group_labels[member.id];
    if (!label.empty()) label += " · ";
    label += member.group;
  }
  const auto card_state = [this](const std::string& id) {
    const auto props = FindRemoteSession(id);
    const bool connected = props && props->connection_status_ == MiniRtcConnectionConnected &&
                           !props->closing_;
    return std::array<bool, 3>{connected, connected && props->FilesOnly(),
                               props && !props->closing_ && props->view_only_};
  };
  const auto preview_size = ui_->recent_preview_resolution.Update(
      gallery::PreviewResolution::Viewport(
          ui_->main->get_recent_preview_width(),
          ui_->main->get_recent_preview_height(),
          ui_->main->window().scale_factor()),
      gallery::PreviewResolutionDebouncer::Clock::now());
  const bool save_previews = config_center_->IsSaveRemotePreviews();
  if (!(preview_size == ui_->recent_preview_size) || !save_previews) {
    ui_->recent_preview_size = preview_size;
    ui_->recent_preview_images.clear();
  }
  const auto matches_view = [&](const Thumbnail::RecentConnection& connection) {
    const bool is_lan = connection.incoming_lan || !connection.lan.address.empty();
    return lan_mode == is_lan && incoming == !connection.controller_id.empty() &&
           (incoming ||
            ui_->gallery.MatchesGroup(connection.remote_id, ui_->recent_group_filter));
  };
  std::ostringstream signature_builder;
  signature_builder << save_previews << '\n'
                    << preview_size.width << ':' << preview_size.height << '\n'
                    << lan_mode << ':' << incoming << '\n'
                    << bool(ui_->recent_group_filter) << '\0'
                    << ui_->recent_group_filter.value_or("") << '\n';
  for (const auto& [key, connection] : recent_connections_) {
    if (!matches_view(connection)) continue;
    signature_builder << key << '\0' << connection.remote_id << '\0'
                      << connection.lan.address << ':' << connection.lan.port << '\0'
                      << connection.remote_host_name << '\0'
                      << static_cast<int>(connection.platform) << '\0'
                      << settings_.RecentConnectionDisplayName(connection) << '\0';
    if (incoming) {
      signature_builder << connection.controller_id << '\0' << connection.connected_at << '\n';
      continue;
    }
    const auto online = device_presence_cache_.GetOnline(connection.remote_id);
    signature_builder << group_labels[connection.remote_id] << '\0'
                      << online.has_value() << online.value_or(false) << '\0';
    for (const bool flag : card_state(connection.remote_id)) signature_builder << flag;
    signature_builder << '\n';
  }
  const std::string signature = signature_builder.str();
  if (ui_->recent_model_signature == signature) {
    return;
  }
  ui_->recent_model_signature = signature;

  std::vector<ui::RecentConnection> model;
  model.reserve(recent_connections_.size());
  for (const auto& [_, connection] : recent_connections_) {
    if (!matches_view(connection)) continue;
    // Slint-generated scalar fields have no defaults. With no image,
    // has_thumbnail must remain false so the remote platform is rendered.
    ui::RecentConnection item{};
    item.remote_id = UiText(connection.remote_id);
    item.host_name = UiText(connection.remote_host_name);
    item.display_name = UiText(settings_.RecentConnectionDisplayName(connection));
    // Count UTF-8 leading bytes to keep the last eight code points of a long name.
    const char* const name_begin = item.display_name.begin();
    const char* suffix = item.display_name.end();
    int suffix_length = 0;
    while (suffix != name_begin && suffix_length < 8) {
      --suffix;
      if ((static_cast<unsigned char>(*suffix) & 0xC0) != 0x80) ++suffix_length;
    }
    if (suffix != name_begin) item.name_suffix = suffix;
    item.platform = UiText(HostPlatformName(connection.platform));
    item.lan = lan_mode;
    item.incoming = incoming;
    if (incoming) {
      item.source = UiText(connection.controller_id);
      item.last_connected = LocalDateTime(connection.connected_at);
      model.push_back(std::move(item));
      continue;
    }
#ifdef _WIN32
    item.shortcut_available = Thumbnail::SupportsShortcut(connection);
#endif
    item.group_names = UiText(group_labels[connection.remote_id]);
    if (item.lan)
      item.endpoint = UiText(lan::FormatEndpoint(connection.lan.address,
                                                 connection.lan.port));
    const auto online = item.lan ? std::nullopt : device_presence_cache_.GetOnline(connection.remote_id);
    item.online = online.value_or(false);
    item.presence_known = online.has_value();
    const auto [connected, files_only, view_only] = card_state(connection.remote_id);
    item.connected = connected;
    item.files_only = files_only;
    item.view_only = view_only;
    if (save_previews && !connection.image_path.empty()) {
      const auto path = connection.image_path.string();
      auto cached = ui_->recent_preview_images.find(path);
      if (cached == ui_->recent_preview_images.end()) {
        std::vector<unsigned char> rgba;
        int image_width = 0, image_height = 0;
        if (thumbnail_->DecodeImage(connection.image_path, preview_size.width,
                                    preview_size.height, &rgba, &image_width,
                                    &image_height)) {
          slint::SharedPixelBuffer<slint::Rgba8Pixel> pixels(image_width,
                                                           image_height);
          std::memcpy(pixels.begin(), rgba.data(), rgba.size());
          cached = ui_->recent_preview_images.emplace(
              path, slint::Image(std::move(pixels))).first;
        }
      }
      if (cached != ui_->recent_preview_images.end()) {
        item.thumbnail = cached->second;
        item.has_thumbnail = true;
      }
    }
    model.push_back(std::move(item));
  }
  // LoadThumbnail already orders connections by last update time. Keep that
  // order within each presence group while placing online devices first.
  std::stable_partition(
      model.begin(), model.end(),
      [](const ui::RecentConnection& connection) { return connection.online; });
  ui_->recent_model->set_vector(std::move(model));
}

void GuiApplication::SyncConnectionDialog() {
  const bool gallery_dialog = !ui_->gallery_auth_id.empty();
  const auto& id = gallery_dialog ? ui_->gallery_auth_id : connection_dialog_target_;
  const auto props = FindRemoteSession(id);
  const bool waiting_cleanup = pending_reconnects_.count(id);
  const auto cleanup_error = reconnect_errors_.find(id);
  const char* error = cleanup_error != reconnect_errors_.end() ? cleanup_error->second.message
                                                              : props ? props->join_error_ : nullptr;
  if (!show_connection_status_window_ || (!props && !waiting_cleanup && !error) ||
      (props && props->connection_status_ == MiniRtcConnectionConnected)) {
    if (props && props->connection_status_ == MiniRtcConnectionConnected) ui_->gallery_auth_id.clear();
    show_connection_status_window_ = false;
    for (const auto& window : {ui_->main, ui_->wall}) {
      window->set_connection_pending(false);
      window->set_connection_dialog_open(false);
    }
    ui_->connection_password_initialized = false;
    return;
  }

  if (ui_->connection_dialog_gallery != gallery_dialog || ui_->connection_dialog_remote_id != id)
    ui_->connection_password_initialized = false;
  ui_->connection_dialog_gallery = gallery_dialog;
  ui_->connection_dialog_remote_id = id;
  auto& dialog = ui_->Window(gallery_dialog);
  auto& other = ui_->Window(!gallery_dialog);
  other->set_connection_pending(false);
  other->set_connection_dialog_open(false);
  const auto status = props ? props->connection_status_.load() : MiniRtcConnectionClosed;
  const auto auth = props ? props->connection_auth_.Get() : ConnectionAuthState::Snapshot{};
  const bool password_required = !waiting_cleanup && !error && (auth.password_required ||
      (auth.validating && (props->rejoin_ || status == MiniRtcConnectionIncorrectPassword)));
  const bool pending = waiting_cleanup || (!error && !password_required &&
      (status == MiniRtcConnectionConnecting || status == MiniRtcConnectionGathering));
  std::string text;
  if (props && props->files_unsupported_) {
    text = localization::Literal("对方不支持仅文件传输，请更新对方客户端。", localization_language_index_);
  } else if (waiting_cleanup) {
    text = localization::Literal("正在清理上一次连接…", localization_language_index_);
  } else if (error) {
    text = localization::Literal(error, localization_language_index_);
  } else if (password_required) {
    text = auth.validating
               ? localization::validate_password[localization_language_index_]
           : auth.incorrect_password
               ? localization::reinput_password[localization_language_index_]
               : localization::Literal("请输入对方的固定密码或临时密码", localization_language_index_);
  } else if (auth.unresponsive) {
    text = localization::join_unresponsive[localization_language_index_];
  } else if (pending && props->join_handed_off_) {
    text = localization::p2p_connecting[localization_language_index_];
  } else if (pending && auth.checking_delivery) {
    text = localization::join_checking[localization_language_index_];
  } else if (pending && auth.received) {
    text = localization::join_received[localization_language_index_];
  } else if (auth.error == MiniRtcJoinFailureKindThrottled) {
    text = localization::connection_auth_throttled[localization_language_index_];
  } else if (auth.error == MiniRtcJoinFailureKindBusy) {
    text = localization::connection_service_busy[localization_language_index_];
  } else if (auth.error == MiniRtcJoinFailureKindNotAuthenticated) {
    text = localization::connection_not_authenticated[localization_language_index_];
  } else {
    text = props->lan_session_ && !props->lan_session_->error.empty()
               ? props->lan_session_->error
               : ConnectionStatusText(status, localization_language_index_);
  }
  if (auth.retry_after > 0) {
    char retry_text[256];
    std::snprintf(retry_text, sizeof(retry_text),
        localization::connection_retry_after[localization_language_index_].c_str(),
        auth.retry_after);
    text += "\n" + std::string(retry_text);
  }

  dialog->set_connection_dialog_open(true);
  dialog->set_connection_status_text(UiText(text));
  dialog->set_connection_pending(pending);
  dialog->set_connection_password_required(password_required);
  dialog->set_connection_validating(password_required && auth.validating);
  dialog->set_connection_retry_label(error && !waiting_cleanup
      ? UiText(localization::Literal("重试", localization_language_index_)) : slint::SharedString{});
  if (password_required && !auth.validating &&
      !ui_->connection_password_initialized) {
    dialog->set_connection_password("");
    dialog->set_connection_remember_password(props->remember_password_);
    ui_->connection_password_initialized = true;
  } else if (!password_required) {
    ui_->connection_password_initialized = false;
  }
}

void GuiApplication::SyncPlatformDialogs() {
#ifdef _WIN32
  for (const auto& window : {ui_->main, ui_->wall}) {
    if (!window->get_settings_open()) continue;
    const auto state = vb_cable_state_.load();
    const auto& label = state == VbCableSetup::ready ? localization::windows_service_installed :
        state == VbCableSetup::installing ? localization::vb_cable_installing :
        state == VbCableSetup::restart_required ? localization::vb_cable_restart :
        state == VbCableSetup::check_device ? localization::vb_cable_check_device :
        state == VbCableSetup::failed ? localization::vb_cable_retry : localization::install_vb_cable;
    window->set_vb_cable_action(UiText(label[localization_language_index_]));
    window->set_vb_cable_action_enabled(state != VbCableSetup::ready &&
        state != VbCableSetup::installing && state != VbCableSetup::restart_required);
  }
#endif
#if _WIN32 && CROSSDESK_PORTABLE
  CheckPortableWindowsService();
  const PortableServiceInstallState state =
      portable_service_install_state_.load(std::memory_order_acquire);
  if (state == PortableServiceInstallState::succeeded) {
    portable_service_installed_ = true;
  }
  ui_->main->set_portable_service_settings_visible(true);
  ui_->main->set_portable_service_dialog_open(
      show_portable_service_install_window_);
  ui_->main->set_portable_service_suppressed_notice_open(
      show_portable_service_prompt_suppressed_window_);
  ui_->main->set_portable_service_installed(portable_service_installed_);
  ui_->wall->set_portable_service_settings_visible(true);
  ui_->wall->set_portable_service_installed(portable_service_installed_);
  ui_->main->set_portable_service_needs_repair(portable_service_needs_repair_);
  ui_->wall->set_portable_service_needs_repair(portable_service_needs_repair_);
  ui_->wall->set_portable_service_installing(
      state == PortableServiceInstallState::installing);
  ui_->main->set_portable_service_installing(
      state == PortableServiceInstallState::installing);
  ui_->main->set_portable_service_succeeded(
      state == PortableServiceInstallState::succeeded);
  const std::string* status = nullptr;
  if (state == PortableServiceInstallState::installing) {
    status = &(portable_service_needs_repair_
                   ? localization::windows_service_repairing
                   : localization::installing_windows_service)[localization_language_index_];
  } else if (state == PortableServiceInstallState::succeeded) {
    status = &(portable_service_needs_repair_
                   ? localization::windows_service_repair_success
                   : localization::windows_service_install_success)[localization_language_index_];
  } else if (state == PortableServiceInstallState::failed) {
    status = &(portable_service_needs_repair_
                   ? localization::windows_service_repair_failed
                   : localization::windows_service_install_failed)[localization_language_index_];
  }
  ui_->main->set_portable_service_status(status ? UiText(*status)
                                                : slint::SharedString{});
  if (show_portable_service_install_window_) {
    if (!ui_->portable_service_dialog_initialized) {
      ui_->main->set_portable_service_do_not_remind(
          portable_service_do_not_remind_);
      ui_->portable_service_dialog_initialized = true;
    }
  } else {
    ui_->portable_service_dialog_initialized = false;
  }
#else
  ui_->main->set_portable_service_settings_visible(false);
  ui_->main->set_portable_service_dialog_open(false);
  ui_->main->set_portable_service_suppressed_notice_open(false);
#endif
#ifdef __APPLE__
  auto& main_window = ui_->main->window();
  const bool dialog_visible = show_request_permission_window_ &&
                              main_window.is_visible() && !main_window.is_minimized();
  SyncMacPermissionStatus(dialog_visible ? main_window.appkit_view() : nullptr);
  const bool permissions_missing = !mac_screen_recording_permission_granted_ ||
                                   !mac_accessibility_permission_granted_;
  show_request_permission_window_ = !mac_permission_dialog_dismissed_ &&
      (mac_permission_dialog_requested_ || permissions_missing ||
       mac_microphone_state_ != MacMicrophoneState::ready);
  ui_->main->set_microphone_installer_available(mac_microphone_installer_available_);
  ui_->main->set_microphone_installed(mac_microphone_state_ != MacMicrophoneState::missing);
  ui_->main->set_microphone_restart_required(mac_microphone_state_ == MacMicrophoneState::restart_required);
  ui_->main->set_mac_permission_settings_visible(true);
  ui_->wall->set_mac_permission_settings_visible(true);
  ui_->main->set_permission_migration_running(permissions_missing && mac_permission_migration_task_.valid());
  ui_->main->set_permission_migration_failed(permissions_missing && mac_permission_migration_failed_);
  ui_->main->set_permission_dialog_open(show_request_permission_window_);
  ui_->main->set_screen_recording_granted(
      mac_screen_recording_permission_granted_);
  ui_->main->set_accessibility_granted(mac_accessibility_permission_granted_);
#else
  ui_->main->set_permission_dialog_open(false);
#endif
}

#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
void GuiApplication::SyncXWaylandWindowActivation() {
  if (!use_xwayland_gui_) {
    SyncStreamKeyboardFocus();
    return;
  }

  const auto now = std::chrono::steady_clock::now();
  if (now - ui_->last_x11_activation_poll < 100ms) {
    return;
  }
  ui_->last_x11_activation_poll = now;

  if (!ui_->x11_focus_display) {
    ui_->x11_focus_display = XOpenDisplay(nullptr);
  }
  Display* display = ui_->x11_focus_display;
  const ::Window active_window = X11GetActiveWindow(display);
  const auto pid = active_window ? X11GetWindowProcessId(display, active_window) : std::nullopt;
  const auto title = active_window && (!pid || *pid == static_cast<unsigned long>(getpid()))
                         ? X11WindowTitle(display, active_window) : std::string{};
  ui_->main->set_window_active(title == "CrossDesk");
  const bool wall_active = title == std::string(ui_->wall->get_window_title());
  ui_->wall->set_window_active(wall_active);
  SyncGalleryInputFocus();
  for (auto& [_, view] : ui_->streams) {
    const bool active = view.Visible() && title == std::string(view.window->get_session_title());
    view.window->set_window_active(active);
    SetStreamKeyboardFocus(view, active);
    for (auto& [slot, display] : view.display_windows) {
      const bool active_display = title == std::string(display.window->get_display_title());
      display.window->set_window_active(active_display);
      SetStreamKeyboardFocus(view, active_display, slot);
    }
  }
}
#endif

void GuiApplication::SetStreamKeyboardFocus(StreamView& view, bool focused, int slot) {
  if (ui_->releasing_input) return;
  const auto& props = view.session;
  const auto& id = props->remote_id_;
  ui::DisplayWindow* display = nullptr;
  if (slot >= 0) {
    const auto it = view.display_windows.find(slot);
    if (it == view.display_windows.end()) return;
    display = &*it->second.window;
  }
  auto& window = display ? display->window() : view.window->window();
  const bool visible = window.is_visible() && !window.is_minimized();
  const bool local_ui = !display && view.window->get_local_input_active();
  focused = focused && visible && props->stream_window_open_ && !props->closing_ &&
      (display || !ui_->hidden_stream.chord || ui_->hidden_stream.session.lock() != props) &&
      props->capture_state_ == RemoteSession::CaptureState::Live &&
      !props->recovery_from_ && !view.waiting_for_peer && !local_ui &&
      props->connection_status_ == MiniRtcConnectionConnected &&
      (!display || (display->get_control_enabled() &&
                    props->control_mouse_ && !props->view_only_));
#if defined(__APPLE__)
  const bool active = visible && IsStreamWindowActive(window.appkit_view());
#elif defined(_WIN32)
  const auto hwnd = visible ? window.win32_hwnd() : nullptr;
  const bool active = hwnd && GetForegroundWindow() == hwnd;
#endif
#if defined(__APPLE__) || defined(_WIN32)
  if (display) display->set_window_active(active);
  else view.window->set_window_active(active);
  focused = focused && active;
#elif defined(__OHOS__)
  focused = focused && IsHarmonyWindowActive(window);
#else
  focused = focused && (display
      ? display->get_window_active() && display->get_video_input_focused()
      : view.window->get_window_active() && view.window->get_video_input_focused());
#endif
  const bool owns_input = ui_->gallery_control_id.empty() && controlled_remote_id_ == id &&
                          ui_->input_display == slot;
  if (!focused) {
    if (owns_input) {
      UpdateStreamKeyboardFocus(false, local_ui, focus_on_stream_window_,
          [this](bool preserve_local_ui) { ReleaseControl(preserve_local_ui); });
    }
    return;
  }
  if (focus_on_stream_window_ && owns_input) {
    RestoreClipboardFocus(*props);
    return;
  }
  if (!controlled_remote_id_.empty() || !ui_->gallery_control_id.empty()) ReleaseControl();
  if (!props->display_input_supported_ && props->peer_ &&
      (display || props->legacy_display_input_.Target() >= 0) &&
      !props->legacy_display_input_.Select(props->peer_, display ? slot : props->selected_display_.load()))
    return;
  controlled_remote_id_ = id;
  ui_->input_display = slot;
  focus_on_stream_window_ = true;
#ifndef __OHOS__
  // The hook may see the next shortcut before Slint dispatches a pointer leave.
  ui_->drag_capture = std::make_shared<std::atomic<bool>>(false);
#endif
#if defined(_WIN32) || defined(__APPLE__)
  const auto target = StreamKeyboardTarget(window, ui_->drag_capture);
  devices_.SetKeyboardCaptureFilter(target);
  if (display) display->on_keyboard_pointer_inside(target);
  else view.window->on_keyboard_pointer_inside(target);
#ifdef _WIN32
  // A repeat or release can reach Slint before the first native capture tick.
  const auto inherited = [this](slint::SharedString text) {
    if (keyboard_capturer_is_started_) return false;
    const int key = SlintKeyToWindowsVk(std::string(text));
    return !IsKeyboardModifier(key) && !keyboard_.HasWindowPress(key);
  };
  if (display) display->on_ignore_inherited_key(inherited);
  else view.window->on_ignore_inherited_key(inherited);
#endif
#endif
#if defined(__linux__) && !defined(__OHOS__)
  // The hook runs on its own X11 connection. Only the UI thread may
  // query Slint, and only the current grab may extend keyboard capture.
  const auto dragging = [grab = ui_->drag_capture] { return grab->load(); };
  devices_.SetKeyboardCaptureFilter(dragging);
  const auto bind_pointer = [dragging](auto* source) {
    source->on_keyboard_pointer_inside([source, dragging] {
      return source->get_pointer_in_window() || dragging();
    });
  };
  if (display) bind_pointer(display);
  else bind_pointer(&*view.window);
  keyboard_.SetWaylandSurface(window.wayland_surface());
  if (!keyboard_.UsesWaylandWindow() && IsWaylandSession()) {
    if (!ui_->x11_focus_display) ui_->x11_focus_display = XOpenDisplay(nullptr);
    const auto xid = ActiveX11StreamWindow(ui_->x11_focus_display, window);
    if (xid && X11WindowTitle(ui_->x11_focus_display, xid) ==
                   std::string(display ? display->get_display_title() : view.window->get_session_title())) {
      devices_.SetXWaylandKeyboardWindow(xid);
    }
  }
#endif
  UpdateStreamKeyboardCapture(view);
  CaptureClipboard(props, RemoteSession::ClipboardTarget::Stream);
}

void GuiApplication::CaptureClipboard(const std::shared_ptr<RemoteSession>& viewer,
                                      RemoteSession::ClipboardTarget target) {
  {
    std::unique_lock lock(remote_sessions_mutex_);
    for (const auto& [_, session] : remote_sessions_)
      session->clipboard_target_ = session == viewer ? target : RemoteSession::ClipboardTarget::Inactive;
    viewer->clipboard_focused_ = viewer->control_mouse_;
  }
  clipboard_.SetInputCaptured(viewer->control_mouse_ ? viewer : nullptr);
  if (viewer->control_mouse_) clipboard_.HandleLocalUpdate();
}

void GuiApplication::RestoreClipboardFocus(RemoteSession& session) {
  // A disconnect can clear clipboard focus between two UI ticks without
  // changing which window owns input.
  if (session.recovery_from_ || !session.control_mouse_ ||
      session.view_only_ || session.clipboard_focused_) return;
  {
    std::unique_lock lock(remote_sessions_mutex_);
    if (session.closing_ || session.connection_status_ != MiniRtcConnectionConnected) return;
    session.clipboard_focused_ = true;
  }
  clipboard_.HandleLocalUpdate();
}

void GuiApplication::SyncKeyboardLocks() {
  if (privacy_.Snapshot().input_blocked) return;
  // Only take a snapshot when acquiring control. A repair heartbeat before
  // a lock key down must not also send the result of that press.
  KeyboardLocks locks;
#ifdef __APPLE__
  // NumericPad describes the key's location, not the state of Num Lock.
  const auto flags = CGEventSourceFlagsState(kCGEventSourceStateCombinedSessionState);
  locks.caps = (flags & kCGEventFlagMaskAlphaShift) != 0;
#elif defined(_WIN32)
  BYTE state[256]{};
  if (!GetKeyboardState(state)) return;
  const auto read = [&](int vk) -> std::optional<bool> {
    if (state[vk] & 0x80) return {};  // A down event may itself start capture.
    return (state[vk] & 1) != 0;
  };
  locks = {read(VK_CAPITAL), read(VK_NUMLOCK), read(VK_SCROLL)};
  if (locks.caps) {
    if (auto session = FindRemoteSession(controlled_remote_id_)) {
      const bool native = focus_on_stream_window_ && config_center_->IsGlobalKeyboardHookEnabled();
      locks.caps = session->caps_lock_.Resolve(*locks.caps, native);
    }
  }
#elif defined(__linux__) && !defined(__OHOS__)
  if (keyboard_.UsesWaylandWindow()) return;
  if (!ui_->x11_focus_display) ui_->x11_focus_display = XOpenDisplay(nullptr);
  auto* display = ui_->x11_focus_display;
  if (!display) return;
  const auto read = [display](const char* name) -> std::optional<bool> {
    const Atom atom = XInternAtom(display, name, True);
    Bool enabled = False;
    if (!atom || !XkbGetNamedIndicator(display, atom, nullptr, &enabled, nullptr, nullptr))
      return {};
    return enabled != False;
  };
  locks = {read("Caps Lock"), read("Num Lock"), read("Scroll Lock")};
#endif
  if (!locks.Empty()) keyboard_.SendHeartbeat(true, locks);
}

bool GuiApplication::UpdateStreamKeyboardCapture(StreamView& view) {
  if (!focus_on_stream_window_ || controlled_remote_id_ != view.session->remote_id_)
    return false;
  const bool inside = ui_->input_display < 0 ? view.window->invoke_keyboard_pointer_inside()
      : view.display_windows.at(ui_->input_display).window->invoke_keyboard_pointer_inside();
  const bool capture = view.session->control_mouse_ && inside;
  const bool was_capturing = std::exchange(start_keyboard_capturer_, capture);
  if (was_capturing && !capture) {
    devices_.StopKeyboardCapturer();
    if (view.session->control_mouse_) keyboard_.ReleaseKeysOnPointerLeave();
    else keyboard_.ForceReleasePressedKeys();
  }
  if (capture && !was_capturing) SyncKeyboardLocks();
#ifdef __APPLE__
  if (capture && !keyboard_.MacRelayActive()) devices_.UpdateMacRelayTarget(true);
#endif
  return capture;
}

bool GuiApplication::AcceptStreamInput(StreamView& view, int slot) {
  SetStreamKeyboardFocus(view, true, slot);
  return !view.session->recovery_from_ && !view.waiting_for_peer && !ui_->releasing_input &&
         focus_on_stream_window_ && ui_->input_display == slot &&
         view.session->control_mouse_ && !view.session->view_only_ &&
         controlled_remote_id_ == view.session->remote_id_;
}

bool GuiApplication::RequestWindowShortcut(StreamView& view, shortcuts::Action action) {
  // A shortcut can be the first input after switching between session windows.
  SetStreamKeyboardFocus(view, true);
  if (ui_->releasing_input || !focus_on_stream_window_ || ui_->input_display >= 0 || !ui_->gallery_control_id.empty() ||
      controlled_remote_id_ != view.session->remote_id_ || view.window->get_local_input_active() ||
      !view.window->invoke_keyboard_pointer_inside() ||
      (keyboard_capturer_is_started_ && !keyboard_capturer_uses_window_events_)) return false;
  if (action == shortcuts::ToggleWindow)
    ui_->window_toggle_requested = true;
  else
    devices_.RequestFullscreenToggle();
  return true;
}

bool GuiApplication::WindowFullscreenKeyDown() {
#if defined(_WIN32) || defined(__APPLE__)
  auto* view = FindStreamView(controlled_remote_id_);
  if (!view || !ui_->gallery_control_id.empty()) return false;
#if defined(_WIN32)
  return ui_->window_shortcut.InProgress(view->window->window().win32_hwnd());
#else
  return IsStreamWindowFullscreenKeyDown(view->window->window().appkit_view());
#endif
#else
  return false;
#endif
}

bool GuiApplication::SyncGalleryInputFocus() {
  if (ui_->gallery_control_id.empty() || ui_->releasing_input) return false;
  bool focused = ui_->gallery_video_focused;
#if defined(__APPLE__)
  focused = focused && IsGalleryWindowActive();
#elif defined(_WIN32)
  focused = focused && GetForegroundWindow() == ui_->wall->window().win32_hwnd();
#elif defined(__OHOS__)
  focused = focused && IsHarmonyWindowActive(ui_->wall->window());
#elif defined(__linux__)
  focused = focused && ui_->wall->get_window_active();
#endif
  // The selection survives an app switch. Only the foreground video owns
  // input, and group control always requires an explicit new takeover.
  if (!focused) {
    if (!gallery_group_control_id_.empty()) ReleaseControl();
    else if (!controlled_remote_id_.empty()) ReleaseInput();
    return false;
  }
  if (ui_->gallery_transition.Active()) return false;
  if (controlled_remote_id_.empty()) {
    auto viewer = FindRemoteSession(ui_->gallery_control_id);
    if (viewer && viewer->capture_state_ != RemoteSession::CaptureState::Live) return false;
    if (!viewer || viewer->closing_ || viewer->view_only_ || !viewer->control_mouse_ ||
        viewer->clipboard_target_ != RemoteSession::ClipboardTarget::Gallery ||
        viewer->connection_status_ != MiniRtcConnectionConnected) {
      ReleaseControl();
      return false;
    }
    controlled_remote_id_ = viewer->remote_id_;
#if defined(__linux__) && !defined(__OHOS__)
    keyboard_.SetWaylandSurface(ui_->wall->window().wayland_surface());
#endif
    SyncKeyboardLocks();
    clipboard_.SetInputCaptured(viewer);
    RestoreClipboardFocus(*viewer);
  }
  return !controlled_remote_id_.empty() && controlled_remote_id_ == ui_->gallery_control_id;
}

void GuiApplication::SyncStreamWindowShortcut() {
  auto& hidden = ui_->hidden_stream;
  if (!hidden.chord && !ui_->window_toggle_requested) return;
  const int chord = config_center_->LocalShortcuts()[shortcuts::ToggleWindow];
  if (!chord) {
    hidden = {};
    ui_->window_toggle_requested = false;
    return;
  }

  // Wait for the trigger key to come up before changing focus. This also
  // prevents its auto-repeat from immediately restoring the window.
  const bool toggle = ui_->window_toggle_requested && !WindowFullscreenKeyDown() &&
                      !keyboard_.ShortcutHeld(chord & shortcuts::kKeyMask);
  if (toggle) ui_->window_toggle_requested = false;
  const auto now = std::chrono::steady_clock::now();
  const auto register_restore = [&] {
    return StreamRestoreShortcut::Register(chord,
        localization::Literal("隐藏或恢复窗口", localization_language_index_));
  };
  if (hidden.chord) {
    auto session = hidden.session.lock();
    auto* view = session ? FindStreamView(session->remote_id_) : nullptr;
    if (!view || view->session != session || session->closing_ || !session->stream_window_open_) {
      hidden = {};
      return;
    }
    // Fullscreen macOS windows exit their Space before minimizing. Keep a
    // second press during this transition, and detect manual Dock restores.
    auto& window = view->window->window();
    bool minimized = window.is_minimized();
#if defined(__linux__) && !defined(__OHOS__)
    // Native Wayland does not report a minimized state. The compositor
    // returns keyboard focus when the window is restored from the taskbar.
    if (window.wayland_surface()) minimized = !view->window->get_video_input_focused();
#endif
    if (minimized) {
      hidden.minimized = true;
    } else if (hidden.minimized || now > hidden.minimize_deadline) {
      hidden = {};
      return;
    }
    if (chord != hidden.chord) {
      hidden.shortcut = register_restore();
      hidden.chord = chord;
    }
    using State = StreamRestoreShortcut::State;
    const auto state = hidden.shortcut ? hidden.shortcut->Poll() : State::Unavailable;
    if (state == State::Unavailable) view->restore_warning_until = now + 5s;
    if (toggle || state != State::Waiting) hidden.restore_requested = true;
    if (hidden.restore_requested && hidden.minimized) {
      auto token = hidden.shortcut ? hidden.shortcut->ActivationToken() : std::string{};
      ShowStreamWindow(session, token);
    }
#ifdef __APPLE__
    // AppKit can ignore miniaturize while the previous Dock restore is
    // animating. Only retry a windowed request that has never minimized.
    else if (!hidden.minimized && now >= hidden.retry_at) {
      if (hidden.restore_requested || !IsStreamWindowActive(window.appkit_view())) {
        hidden = {};
        return;
      }
      hidden.retry_at = now + 150ms;
      view->window->invoke_minimize_stream_window();
    }
#endif
    return;
  }

  if (!toggle || !focus_on_stream_window_ || ui_->input_display >= 0 ||
      !ui_->gallery_control_id.empty() || ui_->releasing_input) return;
  auto* view = FindStreamView(controlled_remote_id_);
  if (!view || !view->Visible() || view->window->get_local_input_active() ||
      view->window->get_fullscreen_transitioning() || view->session->closing_) return;
  auto restore = register_restore();
  if (!restore) {
    view->restore_warning_until = now + 5s;
    return;
  }
  hidden = {view->session, std::move(restore), chord, now + 4s};
#ifdef __APPLE__
  if (!IsStreamWindowFullscreen(view->window->window().appkit_view())) {
    hidden.retry_at = now + 150ms;
    hidden.minimize_deadline = now + 1s;
  }
#endif
  ReleaseControl();
  view->window->invoke_minimize_stream_window();
}

void GuiApplication::SyncStreamKeyboardFocus() {
#if defined(__OHOS__)
  ui_->main->set_window_active(IsHarmonyWindowActive(ui_->main->window()));
  ui_->wall->set_window_active(IsHarmonyWindowActive(ui_->wall->window()));
#endif
  for (auto& [_, view] : ui_->streams) {
#if defined(__OHOS__)
    view.window->set_window_active(IsHarmonyWindowActive(view.window->window()));
#endif
    SetStreamKeyboardFocus(view, true);
    for (auto& [slot, display] : view.display_windows) SetStreamKeyboardFocus(view, true, slot);
  }
}

GuiApplication::StreamView* GuiApplication::FindStreamView(const std::string& id) {
  if (!ui_) return nullptr;
  auto it = ui_->streams.find(id);
  return it == ui_->streams.end() ? nullptr : &it->second;
}

bool GuiApplication::SelectStreamCursorMode(StreamView& view, StreamCursorMode mode) {
  const auto& session = view.session;
  if (mode < StreamCursorMode::Local || mode > StreamCursorMode::Hidden ||
      !session->control_mouse_ || session->view_only_ || session->closing_ ||
      session->connection_status_ != MiniRtcConnectionConnected) return false;
  if (view.cursor_mode == mode) return true;
  view.cursor_mode = mode;
  SyncStreamCursor(view);
  view.window->invoke_show_cursor_mode();
  if (!remote_display_settings_.RememberCursorMode(session->device_preference_key_, mode))
    session->toolbar_save_failed_ = true;
  return true;
}

void GuiApplication::SyncStreamCursor(StreamView& view) {
  auto& stream = view.window;
  const auto& props = view.session;
  HostPlatform platform;
  {
    std::lock_guard lock(props->remote_version_mutex_);
    platform = props->remote_platform_;
  }
  const bool hide_cursor = view.cursor_mode == StreamCursorMode::Hidden && props->control_mouse_;
  const bool use_remote_cursor = view.cursor_mode == StreamCursorMode::Remote;
  auto shape = RemoteCursorShape::default_cursor;
  bool active = false;
  bool suppressed = hide_cursor;
  CursorState state{};
  uint64_t id = 0;
  std::shared_ptr<const CapturedCursorImage> bitmap;
  {
    std::lock_guard lock(props->remote_cursor_state_mutex_);
    if (props->connection_status_ == MiniRtcConnectionConnected && props->remote_cursor_state_received_) {
      state = props->remote_cursor_state_;
      active = use_remote_cursor;
      if (active) shape = props->cursor_presentation_.Resolve(SDL_GetTicks(), platform);
      suppressed = hide_cursor || CursorPresentation::SuppressCursor(state, shape);
      if (active && !suppressed && state.visible &&
          (state.render_mode == CursorRenderMode::separate ||
           state.render_mode == CursorRenderMode::legacy)) {
        id = state.image_id;
        if (const auto* image = props->cursor_images_.Find(id)) bitmap = *image;
      }
    }
  }
  view.native_cursor_bitmap = bitmap;
  view.native_cursor_image_id = id;
  if (props->connection_status_ == MiniRtcConnectionConnected) {
    view.UpdateNativeCursorWindow();
  } else {
    view.DetachNativeCursor();
  }
  stream->set_cursor_mode(static_cast<int>(view.cursor_mode));
  stream->set_use_remote_cursor(use_remote_cursor);
  stream->set_remote_cursor_active(active && props->control_mouse_);
  stream->set_remote_cursor_shape(static_cast<int>(shape));
  stream->set_remote_cursor_suppressed(suppressed && props->control_mouse_);
  const bool was_bitmap = stream->get_remote_cursor_use_bitmap();

  int frame_width, frame_height;
  {
    std::lock_guard lock(props->video_frame_mutex_);
    frame_width = props->video_width_;
    frame_height = props->video_height_;
  }
  stream->set_remote_cursor_frame_width(frame_width);
  stream->set_remote_cursor_frame_height(frame_height);

  if (bitmap && bitmap != view.stream_cursor.pixels.lock()) {
    const auto* texture = view.cursor_textures.Find(id);
    if (!texture || texture->pixels.lock() != bitmap) {
      view.cursor_textures.Insert(id, MakeCursorTexture(bitmap));
      texture = view.cursor_textures.Find(id);
    } else {
      view.cursor_textures.Touch(id);
    }
    stream->set_remote_cursor_image(texture->image);
    stream->set_remote_cursor_bitmap_scale(texture->bitmap_scale);
    stream->set_remote_cursor_image_width(bitmap->width);
    stream->set_remote_cursor_image_height(bitmap->height);
    stream->set_remote_cursor_hotspot_x(bitmap->hotspot_x);
    stream->set_remote_cursor_hotspot_y(bitmap->hotspot_y);
    view.stream_cursor = *texture;
  } else if (!bitmap && was_bitmap) {
    stream->set_remote_cursor_image({});
    view.stream_cursor = {};
  }
  stream->set_remote_cursor_use_bitmap(bool(bitmap));
  const auto host = HostCursorPositionFor(state, bool(bitmap));
  const auto host_position = [&](int slot, bool separate) {
    ui::HostCursorPosition position{};
    position.valid = separate && !suppressed && slot >= 0 && host.display_id == slot;
    position.x = host.x;
    position.y = host.y;
    return position;
  };
  const auto& legacy = props->legacy_display_input_;
  const int main_slot = props->selected_display_.load();
  stream->set_remote_cursor_display(view.stream_cursor.DisplaySize(*props, main_slot, shape));
  stream->set_host_cursor(host_position(main_slot, legacy.Target() < 0 || legacy.Target() == main_slot));
  view.SyncNativeCursor();

  for (auto& [slot, display] : view.display_windows) {
    auto& window = display.window;
    const bool legacy_primary = legacy.Target() == slot && legacy.Ready();
    const bool separate = props->separate_display_cursor_supported_ || legacy_primary;
    // Old hosts compose the independent stream. A focus-driven legacy primary
    // instead follows the cursor mode reported on the session's mouse channel.
    window->set_suppress_local_cursor(separate ? suppressed : hide_cursor || props->display_input_supported_.load());
    window->set_remote_cursor_shape(separate ? static_cast<int>(shape) : 0);
    window->set_host_cursor(host_position(slot, separate));
    window->set_remote_cursor_display(separate ? view.stream_cursor.DisplaySize(*props, slot, shape)
                                               : ui::CursorDisplaySize{});
    if (separate && bitmap) {
      if (display.cursor_pixels.lock() != bitmap) {
        window->set_remote_cursor_image(stream->get_remote_cursor_image());
        window->set_remote_cursor_bitmap_scale(stream->get_remote_cursor_bitmap_scale());
        window->set_remote_cursor_hotspot_x(bitmap->hotspot_x);
        window->set_remote_cursor_hotspot_y(bitmap->hotspot_y);
        display.cursor_pixels = bitmap;
      }
    } else if (window->get_remote_cursor_image().size().width > 0) {
      window->set_remote_cursor_image({});
      display.cursor_pixels.reset();
    }
    SyncWindowCursor(window, display.native_cursor_window, bitmap.get(), id);
  }
}

void GuiApplication::ResetRemoteCapture(RemoteSession& session) {
  using State = RemoteSession::CaptureState;
  const auto& id = session.remote_id_;
  if (controlled_remote_id_ == id) ReleaseControl();
  // The transport survives the switch. Drain old media callbacks before
  // discarding their buffers, including a pending native texture upload.
  std::unique_lock delivery(session.capture_delivery_mutex_);
  if (session.capture_state_ != State::ResetPending) return;
  session.received_display_ = -1;
  session.first_frame_retry_ = {};
  if (!session.displays_.Live()) session.display_windows_.Reset();
  {
    std::lock_guard lock(session.video_frame_mutex_);
    session.ResetVideoFramesLocked();
  }
  {
    std::lock_guard lock(session.gallery_frame_mutex_);
    session.gallery_rgba_.reset();
    session.gallery_frame_at_ = {};
    session.gallery_frame_timing_ = {};
  }
  ui_->gallery_previews.erase(session.DeviceRecordId());
  if (auto* view = FindStreamView(id); view && view->session.get() == &session)
    view->presenter.ClearFrame();
  else if (auto renderer = session.GetVideoRenderer())
    renderer->DiscardStream(id);
  // A frame already reassembled on the old desktop may still be decoding.
  const auto now_us = session.peer_ ? MiniRtcGetSystemTimeMicros(session.peer_) : 0;
  session.capture_since_us_ = now_us > 0 ? static_cast<uint64_t>(now_us) : 0;
  {
    std::lock_guard lock(session.remote_version_mutex_);
    if (session.capture_state_ != State::ResetPending) return;
    session.key_mapper_ = {};
    session.capture_state_ = session.capture_epoch_ == 0 ? State::Paused : State::WaitingForFrame;
  }
  delivery.unlock();
  const int display = session.capture_display_;
  if (session.primary_video_expected_ && !session.CapturePaused() && session.peer_)
    RequestDisplayKeyFrame(session, display >= 0 ? display : session.selected_display_.load());
}

void GuiApplication::SyncStreamWindows() {
  std::map<std::string, std::shared_ptr<RemoteSession>> open;
  std::vector<std::shared_ptr<RemoteSession>> resets;
  {
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [id, session] : remote_sessions_) {
      if (!session->closing_ && session->capture_state_ == RemoteSession::CaptureState::ResetPending)
        resets.push_back(session);
      if (!session->stream_window_open_) continue;
      const auto view = ui_->streams.find(id);
      const bool recovering = session->recovery_from_ && view != ui_->streams.end() &&
          session->recovery_from_ == view->second.session->recovery_from_;
      if (recovering || (!session->closing_ && session->was_connected_))
        open.emplace(id, session);
    }
  }
  for (const auto& session : resets) ResetRemoteCapture(*session);
  for (auto it = ui_->streams.begin(); it != ui_->streams.end();) {
    auto session = open.find(it->first);
    auto& view = it->second;
    if (session != open.end() && session->second != view.session &&
        view.session->recovery_from_ &&
        session->second->recovery_from_ == view.session->recovery_from_) {
      // The old peer and all of its callbacks have drained before replacement.
      view.session->SetVideoRenderer(nullptr);
      // The new session restarts frame numbering in the same window.
      view.presenter.ClearFrame();
      view.session = session->second;
      view.session->audio_capture_button_pressed_ = view.recovery_audio;
      BindStreamSession(view);
      view.recovery_deadline = {};
      NotifyVideoFrameReady(*view.session);
    }
    if (session != open.end() && session->second == view.session) {
      ++it;
      continue;
    }
    if (ui_->gallery_control_id.empty() && controlled_remote_id_ == it->first)
      ReleaseControl();
    if (!it->second.display_windows.empty()) {
      for (auto& [_, display] : it->second.display_windows) display.Hide();
      SyncDisplayWindows(it->second);
    }
    it->second.SaveSize(*config_center_);
    it = ui_->streams.erase(it);
  }
  for (const auto& [id, session] : open) {
    auto [it, created] = ui_->streams.try_emplace(id, session);
    auto& view = it->second;
    if (created) InitializeStreamWindow(view);
    else SyncStreamRecovery(view);
    if (!session->closing_) SyncStreamWindow(view);
  }
}

void GuiApplication::BindStreamSession(StreamView& view) {
  const auto& stream = view.window;
  {
    std::lock_guard lock(view.session->remote_cursor_state_mutex_);
    view.session->refresh_cursor_image_ =
        [this, weak = slint::ComponentWeakHandle(stream), id = view.session->remote_id_] {
          slint::invoke_from_event_loop([this, weak, id] {
            if (auto handle = weak.lock()) {
              if (auto* stream_view = FindStreamView(id);
                  stream_view && &*stream_view->window == &**handle)
                SyncStreamCursor(*stream_view);
            }
          });
        };
  }
  view.session->SetVideoRenderer(view.renderer);
}

namespace {
void LogStreamTimeout(gui_detail::RemoteSession& session, const char* reason) {
  const auto path = session.traversal_mode_.load();
  const auto stats = session.net_traffic_stats_.Load();
  const auto codecs = session.net_traffic_stats_.LoadVideoCodecs();
  const auto decoded = session.received_video_stats_.Get();
  bool host_info;
  {
    std::lock_guard lock(session.remote_version_mutex_);
    host_info = session.remote_host_info_received_;
  }
  // Record presence only. Host-supplied strings and endpoint addresses do
  // not belong in this diagnostic.
  LOG_WARN("{}: join={} path={} turn={} recent_report={} video_rtp={} audio_rtp={} "
           "data_rtp={} rtt_ms={} host_info={} capture_reported={} encoder_reported={} "
           "decoder_reported={} decoded={}x{}",
           reason, session.join_attempt_,
           path == MiniRtcTraversalP2P ? "p2p" : path == MiniRtcTraversalRelay ? "relay" : "unknown",
           stats.relay_protocol[0] ? stats.relay_protocol : "-", session.net_traffic_stats_.HasRecentReport(),
           stats.video_inbound_stats.rtp_packet_count, stats.audio_inbound_stats.rtp_packet_count,
           stats.data_inbound_stats.rtp_packet_count, stats.rtt_ms, host_info,
           !codecs.capture_method.empty(), !codecs.remote_encoder.empty(),
           !codecs.local_decoder.empty(), decoded.width, decoded.height);
}
}  // namespace

void GuiApplication::BeginStreamRecovery(StreamView& view, const char* timeout_error) {
  const auto& props = view.session;
  const auto& id = props->remote_id_;
  if (props->closing_ || !props->was_connected_ || !props->join_attempt_ ||
      pending_reconnects_.count(id) ||
      props->connection_status_ != (timeout_error ? MiniRtcConnectionConnected : MiniRtcConnectionFailed))
    return;

  if (timeout_error) props->join_error_ = timeout_error;
  props->recovery_from_ = props->join_attempt_;
  view.restore_display = props->selected_display_;
  view.recovery_audio = props->audio_capture_button_pressed_;
  if (controlled_remote_id_ == id) ReleaseControl();
  for (auto& [_, display] : view.display_windows) display.Hide();
  view.display_windows.clear();
  view.pending_dock = -1;
  view.window->set_tab_drop_target(false);
  view.window->set_tab_detach_preview(false);
  view.detach_after_switch.reset();
  view.subscribed_displays.clear();
  props->display_windows_.Reset();
#ifndef __OHOS__
  view.file_drag.reset();
#endif
  view.cursor_textures.Clear();
  view.DetachNativeCursor();
  view.unlock_lookup = {};
  view.unlock_saved = {};
  view.window->set_session_connected(false);
  view.resize_notice.Reset();
  view.window->set_resizing_text("");
  view.window->set_has_frame(false);
  view.window->set_disconnect_lock_pending(false);
  CloseRemoteSession(props);
  if (timeout_error) ResetRemoteSessionResources(props);
  props->SetVideoRenderer(nullptr);
}

void GuiApplication::SyncStreamRecovery(StreamView& view) {
  using namespace std::chrono;
  static constexpr char kFrameTimeout[] = "等待远端画面超时，请重新连接。";
  const auto& props = view.session;
  const auto& id = props->remote_id_;
  const auto now = steady_clock::now();
  const auto language = localization_language_index_;
  auto& stream = view.window;

  using State = gui_detail::StreamLiveness::State;
  using Video = gui_detail::StreamLiveness::Video;
  const bool paused = props->preview_subscription_supported_ &&
      props->preview_requested_.request_id && props->preview_requested_.fps == 0;
  const bool monitor = !paused && !props->closing_ && !props->recovery_from_ &&
      props->connection_status_ == MiniRtcConnectionConnected;
  auto video = Video::Inactive;
  if (stream->get_has_frame()) {
    video = Video::Presented;
  } else if (monitor && props->primary_video_expected_ && !props->CapturePaused() &&
             !props->lan_session_ && !props->wall_managed_ && props->join_attempt_ &&
             stream->get_video_warning().empty() && view.Visible()) {
    video = Video::Expected;
  }
  const auto state = props->stream_liveness_.Poll(monitor, now, video);
  const bool frame_overdue = state == State::FirstFrameOverdue;
  const bool manual = std::exchange(view.retry_requested, false);
  if (state == State::Waiting || (frame_overdue && !manual)) {
    if (!view.waiting_for_peer) {
      view.waiting_for_peer = true;
      if (controlled_remote_id_ == id) ReleaseControl();
      if (!frame_overdue) {
        // Re-arm the normal keyframe retries even though the old image is cached.
        stream->set_has_frame(false);
        props->received_display_ = -1;
        if (props->primary_video_expected_) RequestDisplayKeyFrame(*props, props->selected_display_);
      }
    }
    // Keep requesting keyframes until the user retries or a late frame arrives.
    if (frame_overdue && !stream->get_recovery_retry())
      LogStreamTimeout(*props, "Remote stream waiting for first frame");
    stream->set_recovery_retry(frame_overdue);
    if (frame_overdue) stream->set_recovery_button(UiText(localization::signal_reconnect[language]));
    stream->set_recovery_text(UiText(localization::Literal(
        frame_overdue ? kFrameTimeout : "正在等待远端设备响应…", language)));
    return;
  }
  if (view.waiting_for_peer) {
    // A probe can return before video resumes. Don't reveal the pre-outage
    // desktop or accept input over it while waiting for the new keyframe.
    if (state == State::Active && monitor && props->primary_video_expected_ &&
        !stream->get_recovery_retry() && (props->received_display_ < 0 || !stream->get_has_frame())) {
      stream->set_recovery_text(UiText(localization::receiving_screen[language]));
      return;
    }
    view.waiting_for_peer = false;
    stream->set_recovery_text("");
    stream->set_recovery_retry(false);
  }
  const bool timed_out = state == State::TimedOut;
  if (timed_out) {
    LogStreamTimeout(*props, "Remote stream timed out without inbound traffic or RTT replies");
    if (props->lan_session_ || props->wall_managed_ || !props->join_attempt_) {
      DisconnectSession(id);
      return;
    }
  }

  using Retry = RemoteSession::IceRetry;
  if (!timed_out && !frame_overdue && !props->recovery_from_ && props->ice_retry_ == Retry::Idle) return;
  const auto retry = props->ice_retry_.exchange(Retry::Idle);
  if (exit_ || server_switching_ || !IdConnectionsAllowed() || !props->stream_window_open_ ||
      props->lan_session_ || props->wall_managed_ || props->remote_close_pending_ ||
      props->remote_trust_rejected_ || FindRemoteSession(id) != props) return;

  const bool starting = !props->recovery_from_;
  if (starting) {
    const char* timeout_error = frame_overdue ? kFrameTimeout : "对端未响应，请确认设备在线后重试。";
    BeginStreamRecovery(view, retry == Retry::Idle ? timeout_error : nullptr);
  }
  if (!props->recovery_from_) return;
  const auto auth = props->connection_auth_.Get();
  bool automatic = false;
  if (manual) power_.Cancel(props->DeviceRecordId(), true);
  const auto* power_task = power_.Find(props->DeviceRecordId());
  const bool power_pending = power_task && !power_task->resumed && power_task->exchange.Committed() &&
      (power_task->Active() || power_task->exchange.state == "submitted" ||
       power_task->exchange.state == "unknown");
  if (!power_pending && starting && retry == Retry::ConsentExpired && !manual && view.Visible() &&
      props->remember_password_ && !props->used_temporary_password_ &&
      !auth.password_required && !auth.retry_after && !auth.unresponsive &&
      auth.error == MiniRtcJoinFailureKindUnknown && HasRegistration()) {
    // The cooldown must survive replacement of the failed session.
    auto& limits = ui_->next_auto_reconnect;
    std::erase_if(limits, [now](const auto& entry) { return entry.second <= now; });
    const char* disabled = std::getenv("CROSSDESK_DISABLE_AUTO_RECONNECT");
    if ((!disabled || std::string_view(disabled) != "1") &&
        limits.try_emplace(id, now + seconds(60)).second) {
      automatic = true;
      LOG_INFO("ICE consent expired, recovering Join {}", props->join_attempt_);
    }
  }
  if ((automatic || manual) && !pending_reconnects_.count(id) && !auth.retry_after) {
    view.prompt_on_retry = manual;
    if (props->closing_ || !auth.password_required) {
      // Reload the saved credential after history writes and peer cleanup.
      const RemoteSession::StartMode mode{false, props->view_only_.load(),
          !props->used_temporary_password_, props->recovery_from_};
      if (ConnectTo(id, "", false, true, mode) != 0)
        reconnect_errors_[id] = {"对等连接失败", mode};
    }
  }

  const auto status = props->connection_status_.load();
  bool failed = true;
  std::string message;
  if (pending_reconnects_.count(id) || FindRemoteSession(id) != props) {
    failed = false;
  } else if (const auto error = reconnect_errors_.find(id); error != reconnect_errors_.end()) {
    message = localization::Literal(error->second.message, language);
  } else if (props->join_error_) {
    message = localization::Literal(props->join_error_, language);
  } else if (props->closing_) {
    message = localization::p2p_disconnected[language];
  } else if (auth.retry_after) {
    message = localization::connection_auth_throttled[language];
  } else if (auth.password_required) {
    if (std::exchange(view.prompt_on_retry, false)) {
      connection_dialog_target_ = id;
      show_connection_status_window_ = true;
      ShowMainWindow();
    }
    message = auth.incorrect_password ? localization::reinput_password[language]
        : localization::Literal("请输入对方的固定密码或临时密码", language);
  } else if (auth.unresponsive) {
    message = localization::join_unresponsive[language];
  } else if (auth.error == MiniRtcJoinFailureKindBusy) {
    message = localization::connection_service_busy[language];
  } else if (auth.error == MiniRtcJoinFailureKindNotAuthenticated) {
    message = localization::connection_not_authenticated[language];
  } else if (status == MiniRtcConnectionConnected) {
    if (props->received_display_ >= 0 && stream->get_has_frame()) {
      LOG_INFO("Recovered foreground stream on Join {}", props->join_attempt_);
      props->recovery_from_ = 0;
      view.prompt_on_retry = false;
      view.recovery_deadline = {};
      stream->set_recovery_text("");
      stream->set_recovery_retry(false);
      return;
    }
    // Minimized streams may deliberately be unsubscribed by SyncGallery.
    if (!view.Visible() || view.recovery_deadline == steady_clock::time_point{})
      view.recovery_deadline = now + seconds(15);
    failed = now >= view.recovery_deadline;
    if (failed) {
      LogStreamTimeout(*props, "Reconnected stream timed out waiting for first frame");
      props->join_error_ = kFrameTimeout;
      message = localization::Literal(props->join_error_, language);
      CloseRemoteSession(props);
    } else {
      message = localization::receiving_screen[language];
    }
  } else if (status == MiniRtcConnectionConnecting || status == MiniRtcConnectionGathering) {
    failed = props->join_handed_off_ && now - props->join_started_ >= seconds(45);
    if (failed) {
      props->join_error_ = "P2P/TURN 建链失败，请检查网络后重试。";
      message = localization::Literal(props->join_error_, language);
      CloseRemoteSession(props);
    }
  } else {
    message = ConnectionStatusText(status, language);
  }
  if (message.empty()) message = localization::Literal("网络连接中断，正在重新连接…", language);
  stream->set_recovery_text(UiText(message));
  stream->set_recovery_retry(failed && !auth.retry_after);
  stream->set_recovery_button(UiText(localization::signal_reconnect[language]));
}

void GuiApplication::InitializeStreamWindow(StreamView& view) {
  auto& stream = view.window;
  view.cursor_mode = remote_display_settings_.GetToolbarPreferences(view.session->device_preference_key_)
      .cursor_mode.value_or(config_center_->UseRemoteCursor() ? StreamCursorMode::Remote : StreamCursorMode::Local);
  ui_theme::Apply(stream, config_center_->GetThemePreference());
  // DeskHub may already have closed since this preview's window was requested.
  if (!view.session->view_only_) {
    view.session->control_mouse_ = true;
    view.session->enable_mouse_control_ = true;
    if (ui_->gallery_control_id == view.session->remote_id_)
      ui_->gallery_previous_mouse_control = true;
  }
  if (const auto& direct = view.session->lan_session_) {
    view.endpoint = lan::FormatEndpoint(direct->target.address, direct->target.port);
    // LAN permits simultaneous connections to the same address. Give each
    // window a stable title even when the other connection closes first.
    for (const auto& [_, other] : ui_->streams)
      if (&view != &other && other.endpoint == view.endpoint)
        view.endpoint_window_number = std::max(view.endpoint_window_number,
                                               other.endpoint_window_number + 1);
  } else {
    view.endpoint = FormatPeerId(view.session->remote_id_.c_str());
  }
#if defined(__OHOS__)
  ConfigureHarmonyStreamTitlebar(stream);
#elif defined(__linux__)
  stream->window().set_xdg_app_id("crossdesk-remote-control");
  ui_->ConfigureLinuxTitlebar(stream, use_x11_custom_titlebar_);
#endif
#if defined(_WIN32)
  InitializeWindowsStreamTitlebar(stream);
#endif
  stream->set_fullscreen_shortcut_label(UiText(
      shortcuts::Label(config_center_->LocalShortcuts()[shortcuts::Fullscreen])));
  stream->set_control_hand_cursor_supported(SupportsControlHandCursor(ui_->main->window()));
  RegisterFontAwesome(stream->window());
  ui_localization::ApplyStreamWindowStrings(stream, localization_language_index_, config_center_->LocalShortcuts());
  stream->set_display_full_names(view.display_model);
  stream->set_displays(view.display_tab_model);
  stream->set_remote_resolutions(view.resolution_model);
  stream->set_stats_rows(view.stats_model);
  stream->set_native_cursor_supported(kHasNativeStreamCursor);
  BindStreamCallbacks(view);
  BindStreamSession(view);
  view.presenter.PrepareWindow(stream, [this, &view] {
    NotifyVideoFrameReady(*view.session);
  });
  view.normal_size.height += static_cast<int>(stream->get_client_titlebar_height());
  if (auto saved = config_center_->GetStreamWindowSize(view.session->device_preference_key_))
    view.normal_size = *saved;
  // Windows waits for the native frame to fit the saved size to the monitor's work area.
#if !defined(_WIN32)
  stream->window().set_size(slint::LogicalSize({
      static_cast<float>(view.normal_size.width), static_cast<float>(view.normal_size.height)}));
#endif
}

void GuiApplication::SetStreamFullscreen(StreamView& view, bool fullscreen) {
  auto& stream = view.window;
#if !defined(__APPLE__)
  stream->set_fullscreen_enabled(fullscreen);
#endif
  auto& window = stream->window();
  window.request_redraw();
#if defined(_WIN32)
  view.windows_fullscreen.Set(*stream, fullscreen);
#else
  window.set_fullscreen(fullscreen);
#endif
#if defined(__APPLE__)
  NotifyVideoFrameReady(*view.session);
#endif
}

void GuiApplication::SyncSessionUnlock(StreamView& view) {
  using unlock::Step;
  auto& state = view.session->unlock_;
  std::shared_ptr<unlock::Password> automatic;
  bool prompt = false, linux_host = false, allow_blank = false, confirm_blank = false;
  std::string confirm_account, notice;
  {
    std::lock_guard lock(state.mutex);
    linux_host = state.offer.IsLinux();
    allow_blank = state.offer.allow_blank;
    if (!view.session->CanPromptForSessionUnlock() ||
        ((state.step == Step::loading || state.step == Step::prompt || state.step == Step::submitted) &&
          unlock::Clock::now() >= state.deadline)) {
      if (state.step != Step::idle) state.step = Step::done;
      state.to_save.reset();
    }
    if (state.step == Step::offered && !view.unlock_lookup.valid()) {
      state.step = Step::loading;
      view.lookup_nonce = state.offer.nonce;
      const auto history = view.session->history_store_->UnlockHistoryKey(view.session->DeviceRecordId());
      std::packaged_task<std::shared_ptr<unlock::SavedPassword>()> task([history, target = state.target, allow_blank] {
        return unlock::LookupPassword(history, target, allow_blank);
      });
      view.unlock_lookup = task.get_future();
      std::thread(std::move(task)).detach();
    }
    if (view.unlock_lookup.valid() && view.unlock_lookup.wait_for(0ms) == std::future_status::ready) {
      auto value = view.unlock_lookup.get();
      if (state.step == Step::loading && state.offer.nonce == view.lookup_nonce) {
        state.step = Step::prompt;
        state.saved = std::move(value);
        if (!state.saved->confirm && state.saved->password.HasValue()) {
          automatic = std::make_shared<unlock::Password>();
          automatic->text = state.saved->password.text;
          automatic->blank = state.saved->password.blank;
        }
      }
    }
    if (state.step == Step::accepted || state.step == Step::rejected) {
      const bool accepted = state.step == Step::accepted;
      if (state.saved && (state.to_save || state.saved->password.HasValue())) {
        std::packaged_task<bool()> task([saved = state.saved, value = std::move(state.to_save), accepted] {
          return unlock::FinishPassword(*saved, accepted, value.get());
        });
        view.unlock_saved = task.get_future();
        std::thread(std::move(task)).detach();
      }
      state.to_save.reset();
      if (!accepted) state.notice = linux_host ? "Linux 拒绝了密码，请在远端登录界面重试。"
                                             : "Windows 拒绝了账号密码。请关闭此提示，在远端登录界面重试或选择 PIN。";
      state.step = Step::done;
    }
    if (view.unlock_saved.valid() && view.unlock_saved.wait_for(0ms) == std::future_status::ready &&
        !view.unlock_saved.get()) state.notice = "无法保存密码，请检查系统凭据库后重试。";
    prompt = state.step == Step::prompt && !automatic;
    if (prompt && state.saved && state.saved->confirm) {
      confirm_blank = state.saved->password.blank;
      const auto& account = state.offer.account;
      confirm_account = linux_host ? account.substr(account.find(':', 6) + 1) : account;
    }
    if (state.step == Step::done) state.saved.reset();
    notice = state.notice;
  }
  if (automatic) SubmitSessionUnlock(view.session, std::move(automatic), false);
  auto window = view.window;
  if (prompt || !notice.empty()) {
    window->set_session_unlock_confirm_label(UiText(localization::Literal(linux_host ? "确认使用已填写的密码解锁此 Linux 账号" : "确认使用已填写的密码解锁此 Windows 账号", localization_language_index_)));
    window->set_session_unlock_password_label(UiText(localization::Literal(linux_host ? "Linux 账号密码" : "Windows 账号密码", localization_language_index_)));
    window->set_session_unlock_blank_label(allow_blank ?
        UiText(localization::Literal("此账号未设置密码", localization_language_index_)) : slint::SharedString{});
    window->set_session_unlock_pin_label(linux_host ? slint::SharedString{} :
        UiText(localization::Literal("在 Windows 登录界面使用 PIN", localization_language_index_)));
    window->set_session_unlock_title(UiText(localization::Literal(linux_host ? "远端 Linux 已锁屏" : "远端 Windows 已锁屏", localization_language_index_)));
    window->set_session_unlock_remember_label(UiText(localization::Literal("下次直接登录", localization_language_index_)));
    window->set_session_unlock_submit_label(UiText(localization::Literal("解锁", localization_language_index_)));
  }
  window->set_session_unlock_notice(notice.empty() ? slint::SharedString{} :
      UiText(localization::Literal(notice.c_str(), localization_language_index_)));
  window->set_session_unlock_confirm_account(UiText(confirm_account));
  window->set_session_unlock_confirm_blank(confirm_blank);
  window->set_session_unlock_prompt(prompt);
}

void GuiApplication::BindDisplayWindowInput(StreamView& view, int slot) {
  auto& display = view.display_windows.at(slot);
  auto& window = display.window;
  ui_theme::Apply(window, config_center_->GetThemePreference());
  RegisterFontAwesome(window->window());
  window->set_show_display_tab(true);
  ui_localization::ApplyStreamWindowStrings(window, localization_language_index_);
  window->on_toggle_fullscreen([&display] {
    auto& native = display.window->window();
#if defined(__APPLE__)
    ToggleMacDisplayWindowFullscreen(native.appkit_view());
#else
    native.set_fullscreen(!native.is_fullscreen());
#endif
  });
#if defined(_WIN32)
  InitializeWindowsStreamTitlebar(window);
#elif defined(__OHOS__)
  ConfigureHarmonyStreamTitlebar(window);
#elif defined(__linux__)
  window->window().set_xdg_app_id("crossdesk-remote-control");
  ui_->ConfigureLinuxTitlebar(window, use_x11_custom_titlebar_);
  window->on_stream_title_drag([&display](int phase, float x, float y) {
    DragWindow(display.window, phase, x, y, display.drag);
  });
#endif
#if defined(_WIN32) || defined(__linux__) || defined(__OHOS__)
  window->on_minimize_stream_window([&display] { display.window->window().set_minimized(true); });
  window->on_toggle_maximize_stream_window([&display] {
    auto& native = display.window->window();
    native.set_maximized(!native.is_maximized());
  });
  window->on_close_stream_window([&display] { display.Hide(); });
#endif
  window->on_tab_drag([this, &view, slot](int tab, bool drop) {
    HandleDisplayTabDrag(view, slot, tab, drop);
  });
  window->window().on_close_requested([&display] {
    display.DetachCursor();
    return slint::CloseRequestResponse::HideWindow;
  });
  window->on_native_cursor_changed([&view, &display] {
    SyncWindowCursor(display.window, display.native_cursor_window,
                     view.native_cursor_bitmap.get(), view.native_cursor_image_id);
  });
  window->on_keyboard_focus_changed([this, &view, slot](bool focused) {
    SetStreamKeyboardFocus(view, focused, slot);
  });
  window->on_pointer_input([this, &view, slot](slint::PointerEventButton button,
      slint::PointerEventKind kind, float x, float y, bool shift) {
    if (kind == slint::PointerEventKind::Cancel) {
      if (controlled_remote_id_ == view.session->remote_id_ && ui_->input_display == slot)
        ReleasePressedMouseButtons();
    } else if (AcceptStreamInput(view, slot)) {
#ifndef __OHOS__
      if (HandleDisplayDrag(view, static_cast<int>(button), static_cast<int>(kind), {x, y})) return;
#endif
      SendPointerInput(static_cast<int>(button), static_cast<int>(kind), x, y, shift);
    }
  });
  window->on_scroll_input([this, &view, slot](float dx, float dy, float x, float y, bool shift) {
    if (AcceptStreamInput(view, slot))
      SendScrollInput(dx, dy, x, y, shift,
                      IsPreciseScrollEvent(view.display_windows.at(slot).window->window()));
  });
  window->on_key_input([this, &view, slot](slint::SharedString text, bool pressed,
      bool control, bool alt, bool shift, bool meta) {
    if (AcceptStreamInput(view, slot) && UpdateStreamKeyboardCapture(view))
      SendKeyInput(std::string(text), pressed, control, alt, shift, meta);
  });
}

bool GuiApplication::QueueDisplayTab(StreamView& view, int direction) {
  const auto& tabs = view.tab_displays;
  if (tabs.size() < 2 || view.detach_after_switch || view.pending_dock >= 0 ||
      view.window->get_local_input_active() ||
      ui_->releasing_input || !focus_on_stream_window_ || ui_->input_display >= 0 ||
      !ui_->gallery_control_id.empty() || controlled_remote_id_ != view.session->remote_id_)
    return false;

  // Video confirmation can lag several key presses. Advance from the most
  // recent request, following the visible tab order (which excludes pop-outs).
  const auto selection = view.session->display_windows_.Poll(std::chrono::steady_clock::now());
  const int requested = selection.pending >= 0 ? selection.pending : selection.current;
  const int from = ui_->queued_tab_display >= 0 ? ui_->queued_tab_display : requested;
  const auto current = std::find(tabs.begin(), tabs.end(), from);
  if (current == tabs.end()) return false;
  const int count = static_cast<int>(tabs.size());
  const int index = static_cast<int>(current - tabs.begin());
  const int target = tabs[(index + count + direction) % count];
  ui_->queued_tab_display = target == requested ? -1 : target;
  return true;
}

void GuiApplication::OpenDisplayWindowForTab(
    StreamView& view, int tab, uint32_t target_display) {
  const auto& session = view.session;
  if (view.window->get_modal_visible() || view.detach_after_switch || view.pending_dock >= 0 ||
      tab < 0 || size_t(tab) >= view.tab_displays.size() || view.tab_displays.size() < 2 ||
      !session->display_windows_supported_ || session->closing_ ||
      session->connection_status_ != MiniRtcConnectionConnected) return;
  const int slot = view.tab_displays[tab];
  if (slot >= kMaxResolutionDisplays || view.display_windows.contains(slot)) return;
  if (slot == session->selected_display_) {
    const int next = view.tab_displays[tab == 0 ? 1 : tab - 1];
    // Keep the current tab until the replacement actually delivers video.
    if (SwitchStreamDisplay(view, next)) {
      view.detach_after_switch = StreamView::PendingDetach{slot, next, target_display};
    }
    return;
  }
  auto frame = session->display_windows_.Open(
      slot, std::atomic_load_explicit(&video_frame_wakeup_, std::memory_order_acquire));
  if (!frame) return;
  auto& display = view.display_windows.try_emplace(slot, std::move(frame)).first->second;
  BindDisplayWindowInput(view, slot);
  SyncStreamDisplayTabs(view, true);
  const float height = 540.f + display.window->get_client_titlebar_height();
  display.PlaceOnDisplay(target_display, {960, height}, view.window->window());
  display.window->window().set_minimized(false);
  display.window->show();
#if defined(__APPLE__)
  MacActivateWindow(display.window->window().appkit_view());
#elif defined(_WIN32)
  SetForegroundWindow(display.window->window().win32_hwnd());
#elif defined(__linux__) && !defined(__OHOS__)
  auto& native = display.window->window();
  if (native.wayland_surface()) {
    platform::ActivateWaylandWindow(native.wayland_display(), native.wayland_surface(), {});
  }
#endif
}

void GuiApplication::HandleDisplayTabDrag(StreamView& view, int source_slot, int tab, bool drop) {
  // Slint owns the gesture, including capture and the single terminal event.
  // Never translate a cancelled or stale release into a display selection.
  auto& stream = view.window;
  const bool allowed = tab >= 0 && !stream->get_modal_visible() && !view.detach_after_switch &&
      view.pending_dock < 0 && !view.session->closing_ && view.session->display_windows_supported_ &&
      view.session->connection_status_ == MiniRtcConnectionConnected;
  const auto pointer = allowed ? ReadTabPointer(*stream, view.drag) : std::nullopt;
  const bool detach = pointer && source_slot < 0 && !pointer->over_titlebar;
  const bool dock = pointer && source_slot >= 0 && pointer->over_window &&
                    stream->window().is_visible() && !stream->window().is_minimized();
  stream->set_tab_detach_preview(!drop && detach);
  stream->set_tab_drop_target(!drop && dock);
  if (!drop || !pointer) return;

  if (dock) {
    // The source callback still owns the detached window. Close it on the next sync.
    view.pending_dock = source_slot;
    return;
  }
  const auto target = SDL_GetDisplayForPoint(&pointer->point);
  if (!target) return;
  if (detach) {
    OpenDisplayWindowForTab(view, tab, target);
  } else if (auto it = view.display_windows.find(source_slot); it != view.display_windows.end()) {
    auto& display = it->second;
    auto& native = display.window->window();
    if (target == window_work_area::DisplayOf(native)) return;
    if (native.is_maximized()) native.set_maximized(false);
    display.PlaceOnDisplay(target, window_work_area::CurrentSize(native), stream->window());
  }
}

bool GuiApplication::SwitchStreamDisplay(StreamView& view, int slot, bool dock) {
  const auto& props = view.session;
  if (!props->peer_ || props->closing_ ||
      props->connection_status_ != MiniRtcConnectionConnected || slot < 0) return false;
  bool reliable;
  {
    std::lock_guard lock(props->remote_version_mutex_);
    if (slot >= static_cast<int>(props->display_info_list_.size()) ||
        view.display_windows.contains(slot) != dock) return false;
    if (props->fixed_display_) return false;
    const auto& output = props->display_info_list_[slot];
    if (props->remote_platform_ == HostPlatform::Linux && (output.width <= 0 || output.height <= 0))
      return false;
    // Legacy hosts announce their displays and receive display_id on "data".
    reliable = props->remote_host_info_received_;
  }
  if (controlled_remote_id_ == props->remote_id_) ReleasePressedInput(InputReset::DisplaySwitch);
  RemoteAction action{};
  action.type = ControlType::display_id;
  action.d = slot;
  const auto& channel = reliable ? props->control_data_label_ : props->data_label_;
  const auto send = reliable ? MiniRtcSendReliableDataFrame : MiniRtcSendDataFrame;
  if (!props->displays_.Live() && !props->display_input_supported_ &&
      props->legacy_display_input_.Target() >= 0) {
    if (!props->legacy_display_input_.Select(props->peer_, slot)) return false;
  } else if (!props->displays_.Send(std::move(action), [&](const auto& message) {
    return send(props->peer_, message.data(), message.size(), channel.c_str()) == 0;
  })) {
    return false;
  }
  LOG_DEBUG("Requested display {} for {} on {}", slot + 1, props->remote_id_, channel);
  view.detach_after_switch.reset();
  props->display_windows_.Request(slot);
  props->first_frame_retry_ = {};
  return true;
}

void GuiApplication::SyncDisplayWindows(StreamView& view) {
  auto& session = *view.session;
  const bool available = session.display_windows_supported_ && !session.closing_ &&
      session.connection_status_ == MiniRtcConnectionConnected;
  auto& legacy_input = session.legacy_display_input_;
  const bool reset = session.display_subscription_reset_.exchange(false);
  if (legacy_input.Target() >= 0 && (!available || session.display_input_supported_ || reset))
    legacy_input.Reset();
  const int dock = std::exchange(view.pending_dock, -1);
  // If the switch cannot be sent, keep the existing window and its subscription.
  const bool docked = dock >= 0 && available && !reset && !view.window->get_modal_visible() &&
      view.window->window().is_visible() && !view.window->window().is_minimized() &&
      view.display_windows.contains(dock) && view.display_windows.at(dock).window->window().is_visible() &&
      SwitchStreamDisplay(view, dock, true);
  if (reset) {
    view.subscribed_displays.clear();
    view.detach_after_switch.reset();
    if (view.display_windows.empty()) session.display_windows_.Reset();
  }
  const auto now = std::chrono::steady_clock::now();
  const auto selection = session.display_windows_.Poll(now);
  if (session.selected_display_ != selection.current) {
    if (controlled_remote_id_ == session.remote_id_ && (ui_->input_display < 0 || ui_->display_drag))
      ReleasePressedInput(InputReset::DisplaySwitch);
    session.selected_display_ = selection.current;
    view.viewport = {};
    view.window->global<ui::RemoteCursor>().invoke_reset();
    std::lock_guard lock(session.remote_cursor_state_mutex_);
    session.cursor_presentation_ = {};
  }
  if (view.detach_after_switch && selection.pending < 0) {
    const auto pending = *view.detach_after_switch;
    view.detach_after_switch.reset();
    const auto tab = std::find(view.tab_displays.begin(), view.tab_displays.end(), pending.slot);
    if (available && pending.replacement == selection.current && tab != view.tab_displays.end()) {
      OpenDisplayWindowForTab(view, int(tab - view.tab_displays.begin()), pending.target_display);
    }
  }
  if (view.display_windows.empty() && view.subscribed_displays.empty() && legacy_input.Target() < 0) return;
  bool isolated;
  {
    std::lock_guard lock(session.privacy_status_mutex_);
    isolated = session.privacy_status_received_ &&
        session.privacy_status_.physical_displays_off && SDL_GetTicks() - session.privacy_status_tick_ <= 5000;
  }
  size_t count;
  int extension = -1;
  {
    std::lock_guard lock(session.remote_version_mutex_);
    count = session.display_info_list_.size();
    extension = ExtensionSlot(session.display_info_list_);
  }
  const int active = session.selected_display_.load();
  const int selected = active < int(count) ? active : 0;
  std::vector<int> requested;
  for (auto it = view.display_windows.begin(); it != view.display_windows.end();) {
    const auto slot = it->first;
    auto& display = it->second;
    if (!available || size_t(slot) >= count || slot == selected ||
        (session.displays_.Live() && session.displays_.Stream(slot) != display.frame->stream) ||
        (docked && slot == dock) || !display.window->window().is_visible()) {
      if (controlled_remote_id_ == session.remote_id_ && ui_->input_display == slot)
        ReleaseControl();
      display.Hide();
      session.display_windows_.Close(slot);
      it = view.display_windows.erase(it);
      view.window->set_tab_drop_target(false);
      if (docked && slot == dock) ShowStreamWindow(view.session);
      continue;
    }
    ++it;
    auto& native = display.window->window();
#if defined(__APPLE__)
    display.window->set_fullscreen_enabled(IsStreamWindowFullscreen(native.appkit_view()));
#else
    display.window->set_fullscreen_enabled(native.is_fullscreen());
    display.window->set_window_maximized(native.is_maximized());
#endif
#if defined(_WIN32)
    if (display.window->get_windows_titlebar() && native.win32_hwnd() &&
        !ConfigureWindowsStreamTitlebar(display.window))
      display.window->set_windows_titlebar(false);
    if (!display.window->get_windows_titlebar()) ConfigureWindowsNativeTitlebar(display.window);
#endif
    if (display.position_attempts > 0 && NativeWindowReady(native)) {
      --display.position_attempts;
      if (!display.fit.CenterOnDisplay(display.window, display.target_display, display.target_size)) {
        display.PlaceOnDisplay(0, display.target_size, view.window->window());
      }
    }
    auto& frame = *display.frame;
    const bool visible = !native.is_minimized();
    if (visible && !display.window->get_fullscreen_enabled() && !native.is_maximized()) {
      UpdateStreamWindowFit(display.window, display.fit);
    }
    const bool was_visible = frame.visible.exchange(visible);
    if (visible != was_visible) display.presenter.OnVisibilityChanged(visible);
    if (visible && !was_visible) {
      display.visible_since = now;
      display.first_frame_retry = {};
    }
    if (visible && (display.presenter.EnsureAttached() || !was_visible)) frame.MarkDirty();
    bool physical_displays_off = isolated && slot != extension;
    if (physical_displays_off) {
      // The main window can show the extension while the isolated
      // primary desktop is detached into a separate window.
      std::lock_guard lock(session.display_resolution_mutex_);
      const auto* info = session.display_resolution_.Find(slot);
      if (info && info->virtual_follow) physical_displays_off = false;
    }
    if (!physical_displays_off && !display.window->get_display_off_text().empty()) {
      display.visible_since = now;
      display.first_frame_retry = {};
      display.window->set_status(UiText(localization::receiving_screen[localization_language_index_]));
    }
    display.window->set_display_off_text(physical_displays_off
        ? UiText(localization::Literal("隐私屏已关闭实体显示器，请在主窗口查看桌面。", localization_language_index_))
        : slint::SharedString{});
    display.window->set_control_enabled(visible &&
        session.control_mouse_ && !session.view_only_ && display.window->get_display_status().empty() &&
        display.window->get_has_frame());
    const bool owns_input = controlled_remote_id_ == session.remote_id_ &&
        ui_->gallery_control_id.empty() && ui_->input_display == slot && focus_on_stream_window_;
    display.window->set_owns_pointer(owns_input);
    auto handle = visible ? NativeCursorWindow(display.window->window()) : nullptr;
    if (handle != display.native_cursor_window) {
      if (display.native_cursor_window) ClearNativeStreamCursor(display.native_cursor_window);
      display.native_cursor_window = handle;
      display.window->set_native_cursor_active(false);
      display.window->set_native_cursor_transparent(false);
    }
    if (!visible) continue;
    requested.push_back(slot);
    std::unique_lock lock(frame.mutex, std::try_to_lock);
    if (!lock) continue;
    const auto updated = frame.updated;
    lock.unlock();
    const bool stalled = now - updated > std::chrono::seconds(4);
    const bool waiting = updated < display.visible_since || !display.window->get_has_frame() || stalled;
    const bool paused = session.preview_subscription_supported_ && session.preview_requested_.fps == 0;
    if (display.first_frame_retry.Due(waiting && !physical_displays_off && !paused, now))
      RequestDisplayKeyFrame(session, slot);
    if (stalled) {
      display.window->set_status(UiText(localization::receiving_screen[localization_language_index_]));
    }
  }
  // The destination can disappear without the source window losing focus.
  if (ui_->display_drag && controlled_remote_id_ == session.remote_id_ &&
      (reset || !available || !session.display_input_supported_ || view.display_windows.empty() ||
       !session.control_mouse_ || session.view_only_ || !view.DisplayDragReady(ui_->pointer_display) ||
       !ui_->DisplayDragCurrent(session, ui_->pointer_display)))
    ReleasePressedInput();
  if (legacy_input.Target() >= 0 && session.peer_) {
    const bool owns_input = controlled_remote_id_ == session.remote_id_ && ui_->gallery_control_id.empty();
    const int target = owns_input && ui_->input_display >= 0 && session.control_mouse_ && !session.view_only_
        ? ui_->input_display : selection.pending >= 0 ? selection.pending : selected;
    legacy_input.Select(session.peer_, target);
    if (!session.control_mouse_ || session.view_only_) legacy_input.DiscardPending();
    legacy_input.Flush(session.peer_);
    if (view.display_windows.empty() && legacy_input.Ready()) legacy_input.Reset();
  }
  // Another controller can move the shared capture at any time. Pin our
  // visible main view even if every detached window is minimized. The host
  // skips independent capture of whichever slot it is already broadcasting.
  if (!view.display_windows.empty() && view.Visible() &&
      selected >= 0 && selected < int(count) && selected < kMaxResolutionDisplays)
    requested.insert(std::lower_bound(requested.begin(), requested.end(), selected), selected);
  if (!available) {
    view.subscribed_displays.clear();
    session.display_windows_.Reset();
  } else if (session.peer_ && now >= view.retry_display_subscription &&
             (requested != view.subscribed_displays ||
              view.subscription_revision != session.displays_.Revision())) {
    RemoteAction action{};
    action.type = ControlType::display_windows;
    action.window_displays = requested;
    action.separate_display_cursor = true;
    if (!session.displays_.Stamp(action)) return;
    const auto message = action.to_json();
    if (MiniRtcSendReliableDataFrame(session.peer_, message.data(), message.size(),
                                     session.control_data_label_.c_str()) == 0) {
      view.subscribed_displays = std::move(requested);
      view.subscription_revision = action.display_revision;
    } else
      view.retry_display_subscription = now + std::chrono::milliseconds(250);
  }
  if (view.display_windows.empty() && view.subscribed_displays.empty())
    session.display_windows_.Unsubscribed();
}

void GuiApplication::SyncStreamDisplayTabs(StreamView& view, bool connected) {
  auto& stream = view.window;
  const auto& props = view.session;
  std::vector<slint::SharedString> displays;
  std::vector<slint::SharedString> tab_labels;
  view.tab_displays.clear();
  int selected = -1;
  std::vector<DisplayInfo> display_info;
  std::optional<int> fixed_display;
  bool linux_host = false;
  const auto now = SDL_GetTicks();
  bool can_create = false;
  int created_slot = -1;
  {
    std::lock_guard lock(props->remote_version_mutex_);
    const char* reason = props->display_windows_reported_ ? "设备不支持" : "被控端版本过低，请升级到最新版本。";
    if (!connected || props->closing_) reason = "未连接";
    stream->set_display_window_disabled_hint(UiText(localization::Literal(reason, localization_language_index_)));
    display_info = props->display_info_list_;
    fixed_display = props->fixed_display_;
    linux_host = props->remote_platform_ == HostPlatform::Linux;
    auto& request = props->virtual_display_;
    // Wait for both the matching reply and the published, usable output.
    const int slot = request.result.value_or(-1);
    const bool ready = slot >= 0 && size_t(slot) < display_info.size() &&
        display_info[slot].name == kCrossDeskVirtualDisplayName &&
        display_info[slot].width > 0 && display_info[slot].height > 0;
    if (request.id && (ready || (request.result && slot < 0) || now >= request.deadline)) {
      if (ready) created_slot = slot;
      else view.create_display_error_until = now + 4500;
      request.id = 0;
      request.result.reset();
    }
    view.creating_display = request.id != 0;
    can_create = request.available && !view.creating_display && !fixed_display;
  }
  if (!connected) view.create_display_error_until = 0;
  const bool interactive = connected && !props->closing_ && props->control_mouse_ && !props->view_only_ &&
      !view.detach_after_switch && view.pending_dock < 0 && !stream->get_modal_visible();
  if (created_slot >= 0 && interactive) SwitchStreamDisplay(view, created_slot);
  // An empty label hides the button in both Slint and the native macOS title bar.
  constexpr bool kShowCreateVirtualDisplayButton = false;
  const auto create_label = kShowCreateVirtualDisplayButton && can_create && interactive && !display_info.empty()
      ? UiText(localization::Literal("创建虚拟屏", localization_language_index_)) : slint::SharedString{};
  stream->set_create_display_error(now < view.create_display_error_until
      ? UiText(localization::Literal("无法创建虚拟屏，请稍后重试。", localization_language_index_))
      : slint::SharedString{});
  const bool can_drag = connected && !props->closing_ && props->display_windows_supported_ &&
      !view.detach_after_switch && view.pending_dock < 0 && CanDragDisplayTabs(stream->window());
  stream->set_tab_drag_enabled(can_drag);
  displays.reserve(display_info.size());
  tab_labels.reserve(display_info.size());
  for (size_t index = 0; index < display_info.size(); ++index) {
    if (fixed_display && int(index) != *fixed_display) continue;
    if (props->displays_.Live() && props->displays_.Stream(int(index)).empty()) continue;
    if (linux_host && (display_info[index].width <= 0 || display_info[index].height <= 0)) continue;
    const auto& name = display_info[index].name;
    auto full_name = UiText(localization::FormatDisplayLabel(index, name, localization_language_index_));
    const auto& type = name == kCrossDeskVirtualDisplayName
        ? localization::Literal("虚拟屏", localization_language_index_)
        : localization::display_screen[localization_language_index_];
    auto tab_label = UiText(type + " " + std::to_string(index + 1));
    if (auto detached = view.display_windows.find(int(index)); detached != view.display_windows.end()) {
      auto& window = detached->second.window;
      window->set_tab_drag_enabled(can_drag && !stream->get_modal_visible());
      auto title = full_name + " — " + stream->get_session_title();
      if (!props->control_mouse_ || props->view_only_)
        title = title + " · " + stream->global<ui::StreamStrings>().get_view_only();
#if defined(__APPLE__)
      if (!detached->second.titlebar_ready || window->get_display_title() != title) {
        detached->second.titlebar_ready = ConfigureDetachedDisplayTab(
            window->window().appkit_view(), std::string(tab_label), std::string(full_name),
            std::string(window->global<ui::StreamStrings>().get_fullscreen_window()), NativeTabPointer(window));
        window->set_show_display_tab(!detached->second.titlebar_ready);
      }
#endif
      window->set_display_label(tab_label);
      window->set_display_full_name(full_name);
      window->set_display_title(title);
      continue;
    }
    if (props->selected_display_ == int(index)) selected = int(view.tab_displays.size());
    view.tab_displays.push_back(int(index));
    tab_labels.emplace_back(std::move(tab_label));
    displays.emplace_back(std::move(full_name));
  }
  const bool can_open = connected && !props->closing_ && props->display_windows_supported_ &&
                        view.tab_displays.size() > 1;
  stream->set_display_windows_supported(can_open);
#if defined(__APPLE__)
  auto* metal = dynamic_cast<MacMetalVideoRenderer*>(view.renderer.get());
  const bool native_tabs = metal && metal->IsAttached();
  if (native_tabs && (!stream->get_native_display_tabs() || stream->get_create_display_label() != create_label)) {
    metal->SetCreateDisplayButton(std::string(create_label), [weak = slint::ComponentWeakHandle(stream)] {
      if (auto window = weak.lock()) (*window)->invoke_create_virtual_display();
    });
  }
  const auto& strings = stream->global<ui::StreamStrings>();
  const auto open_label = strings.get_open_display_window();
  const auto open_help = can_open ? strings.get_display_window_quality_hint() : stream->get_display_window_tooltip();
  if (native_tabs &&
      (stream->get_native_display_tabs() != native_tabs || view.titlebar_labels != tab_labels ||
       view.titlebar_full_names != displays ||
       view.titlebar_open_label != open_label ||
       view.titlebar_open_help != open_help || view.titlebar_can_open != can_open)) {
    view.titlebar_labels = tab_labels;
    view.titlebar_full_names = displays;
    view.titlebar_selection = selected;
    view.titlebar_open_label = open_label;
    view.titlebar_open_help = open_help;
    view.titlebar_can_open = can_open;
    metal->SetDisplayTabs(std::vector<std::string>(tab_labels.begin(), tab_labels.end()),
        std::vector<std::string>(displays.begin(), displays.end()),
        selected, can_open, std::string(open_label), std::string(open_help),
        [weak = slint::ComponentWeakHandle(stream)](int index, bool open) {
          if (auto window = weak.lock()) (*window)->invoke_activate_display_tab(index, open);
        }, NativeTabPointer(stream));
  } else if (native_tabs && view.titlebar_selection != selected) {
    view.titlebar_selection = selected;
    metal->SetSelectedDisplayTab(selected);
  }
  const auto hover = native_tabs && view.Visible() && !stream->get_fullscreen_transitioning()
      ? metal->HoveredDisplayTab() : MacMetalVideoRenderer::DisplayTabHover{};
  stream->set_native_display_hint_x(hover.x);
  stream->set_native_display_hint_y(hover.y);
  stream->set_native_display_hint_label(hover.label_index);
  stream->set_native_display_tabs(native_tabs);
#endif
  stream->set_create_display_label(create_label);
  ui::UpdateModelRows(*view.display_model, std::move(displays));
  ui::UpdateModelRows(*view.display_tab_model, std::move(tab_labels));
  stream->set_selected_display(selected);
}

void GuiApplication::SyncStreamResolution(StreamView& view, bool other_controllers) {
  auto& props = *view.session;
  const auto now = SDL_GetTicks();
  const bool connected = !props.closing_ && props.peer_ &&
                         props.connection_status_ == MiniRtcConnectionConnected;
  const int selected = props.selected_display_;
  const bool live = connected && !view.waiting_for_peer && view.restore_display < 0 &&
                    props.capture_state_ == RemoteSession::CaptureState::Live;
  const auto selection = props.display_windows_.Poll(std::chrono::steady_clock::now());
  int extension = -1;
  {
    std::lock_guard lock(props.remote_version_mutex_);
    extension = ExtensionSlot(props.display_info_list_);
  }
  const auto sync_window = [&](int id, const auto& window, StreamView::ViewportPoll& poll, bool visible) {
    std::unique_lock lock(props.display_resolution_mutex_);
    auto& state = props.display_resolution_;
    const auto* info = connected ? state.Find(id) : nullptr;
    if (!info) {
      poll = {};
      return;
    }
    // Only the selected tab or a subscribed independent window owns a size.
    // Isolating a physical panel is unsafe with other physical views open.
    const auto viewport = ControllerViewport(*info);
    const bool viewport_capable = info->supports_virtual_follow || viewport != ViewportFollow::none ||
                                  info->independent_resize || id == extension;
    const auto compatible = [&](int slot) { return slot == id || slot == extension; };
    const bool can_match = id == extension ||
        (std::all_of(view.display_windows.begin(), view.display_windows.end(),
                     [&](const auto& item) { return compatible(item.first); }) &&
         std::all_of(view.subscribed_displays.begin(), view.subscribed_displays.end(), compatible));
    const bool active = live && visible && selection.current == selected && selection.pending < 0 &&
                        (!viewport_capable || can_match);
    std::optional<DisplayResolutionChange> change;
    auto* display = &state.StateFor(*info);
    if (display->Expire(now)) {
      const auto& request = display->requested;
      LOG_WARN("Display resolution: request={} slot={} requested={}x{} timed out waiting for {}",
               request.request_id, request.display_id, request.resolution.width,
               request.resolution.height, request.accepted ? "matching mode" : "host reply");
    }
    if (!display->follow_enabled.has_value())
      display->follow_enabled = remote_display_settings_.FollowsController(
          props.device_preference_key_, info->PreferenceKey());
    if (!info->modes.empty() && *display->follow_enabled && state.desktop_available &&
        !props.view_only_ && active && (!other_controllers || !viewport_capable)) {
      if (!display->pending && now >= poll.next) {
        poll.next = now + 500;
        const auto key = info->display_key;
        const bool logical_window = viewport != ViewportFollow::none && info->UsesLogicalViewport();
        const bool exact_isolation = viewport == ViewportFollow::isolate_exact;
        const bool supports_vdd = info->supports_virtual_follow;
        const bool independent = info->independent_resize;
        lock.unlock();
        // Linux cannot change a physical mode while its privacy guard
        // owns the gamma ramp, even for a native size such as 1920x1080.
        bool privacy_active = false;
        if (exact_isolation) {
          std::lock_guard privacy_lock(props.privacy_status_mutex_);
          const auto& status = props.privacy_status_;
          privacy_active = props.privacy_status_received_ &&
              (status.overlay_active || status.state == PrivacyState::on ||
               status.state == PrivacyState::starting);
        }
        const bool pixel_window = viewport_capable && !logical_window;
        auto target = ControllerDisplayTarget(window, pixel_window, logical_window);
        if (viewport_capable) poll.next = now + 100;
        // Send the first size before privacy admission. Coalesce subsequent
        // zoom, tab and backing-scale changes across two stable samples.
        if (viewport_capable && target.mode.width &&
            (poll.size != target.mode || poll.scale != target.viewport_scale)) {
          poll.scale = target.viewport_scale;
          const auto previous = std::exchange(poll.size, target.mode);
          if (previous.width) {
            poll.next = now + 150;
            target = {};
          }
        }
        lock.lock();
        // A topology update or a reply can arrive during the native query.
        info = state.Find(id);
        if (!info || info->display_key != key || props.selected_display_ != selected ||
            props.closing_ || props.view_only_ || !props.peer_ ||
            props.capture_state_ != RemoteSession::CaptureState::Live ||
            props.connection_status_ != MiniRtcConnectionConnected) return;
        display = &state.StateFor(*info);
        if (viewport != ControllerViewport(*info) ||
            supports_vdd != info->supports_virtual_follow || independent != info->independent_resize) return;
        if (state.BeginFollowing(*info, target.mode, now, target.scale, viewport_capable,
                                 target.viewport_scale, privacy_active)) {
          change = display->requested;
          if (change->virtual_follow) change->viewport_modes = std::move(target.viewport_modes);
          LOG_INFO("Display resolution: following slot={} {} {}x{} scale={} requested={}x{} virtual={}",
                   id, viewport_capable ? "window" : "desktop", target.mode.width, target.mode.height, target.scale,
                   change->resolution.width, change->resolution.height, change->virtual_follow);
        }
      }
    } else {
      poll = {};
    }
    // Let resolution matching select the actual output first. Use its
    // current capabilities and the same acknowledgement path as a drag.
    const bool waiting_for_follow = display->follow_enabled.value_or(false) && !info->modes.empty() &&
        !display->follow;
    if (!waiting_for_follow && !display->scale_checked && !display->pending && !display->failed &&
        info->scale_percentages.size() > 1 && active && state.desktop_available &&
        !props.view_only_ && !other_controllers) {
      const int saved = remote_display_settings_.GetScale(props.device_preference_key_, *info);
      if (state.BeginScale(*info, saved, now, /*restoring=*/true))
        change = display->requested;
    }
    lock.unlock();
    if (change) SendDisplayResolution(props, *change);
  };
  sync_window(selected, *view.window, view.viewport,
              view.Visible() && !view.window->get_fullscreen_transitioning());
  for (auto& [slot, display] : view.display_windows) {
    if (slot == selected || (slot != extension && selected != extension)) continue;
    const bool subscribed = std::find(view.subscribed_displays.begin(), view.subscribed_displays.end(),
                                      slot) != view.subscribed_displays.end();
    sync_window(slot, *display.window, display.viewport,
                subscribed && display.frame->visible && !display.position_attempts);
  }

  const int id = selected;
  auto& notice = view.resize_notice;
  bool enabled = false, follow = false, failed = false, save_failed = false;
  bool rebuild = false;
  {
    std::lock_guard lock(props.display_resolution_mutex_);
    auto& state = props.display_resolution_;
    if (const auto* info = connected ? state.Find(id) : nullptr) {
      auto* display = &state.StateFor(*info);
      enabled = state.desktop_available && !props.view_only_ && !display->pending;
      notice.Sync(*display, *info, now);
      failed = display->ShowFailure();
      save_failed = display->save_failed || display->scale_save_failed;
      follow = !info->modes.empty() && display->follow_enabled.value_or(false);
      rebuild = view.resolution_choices != *info;
      if (rebuild) view.resolution_choices = *info;
    } else {
      notice.Reset();
      view.viewport = {};
      rebuild = !view.resolution_choices.display_key.empty();
      if (rebuild) view.resolution_choices = {};
    }
  }
  if (notice.deadline) {
    if (view.window->get_has_frame() && props.received_display_ == id)
      notice.CheckFrame(now, props.remote_id_, view.renderer);
    else
      notice.ClearFrame();
  }
  if (rebuild) {
    const auto& display = view.resolution_choices;
    int selected = -1;
    std::vector<slint::SharedString> resolutions;
    resolutions.reserve(display.modes.size());
    for (const auto& mode : display.modes) {
      if (mode == display.current) selected = int(resolutions.size());
      resolutions.emplace_back(UiText(FormatResolution(mode.width, mode.height)));
    }
    view.window->set_remote_resolution_visible(!resolutions.empty());
    view.window->set_remote_resolution_text(UiText(selected < 0 && !resolutions.empty()
        ? FormatResolution(display.current.width, display.current.height) : ""));
    ui::UpdateModelRows(*view.resolution_model, std::move(resolutions));
    view.window->set_remote_resolution_index(selected);
    view.window->set_remote_scale_options(
        std::make_shared<slint::VectorModel<int>>(display.scale_percentages));
  }
  // Leave a live drag alone. Reconcile even a rejected request whose host
  // snapshot has not changed when the controls become available again.
  if (rebuild || (enabled && !view.window->get_remote_resolution_enabled())) {
    const auto& display = view.resolution_choices;
    const auto& options = display.scale_percentages;
    const auto current = std::find(options.begin(), options.end(), display.ScalePercent());
    view.window->set_remote_scale_index(current == options.end() ? 0 : int(current - options.begin()));
  }
  view.window->set_follow_controller_window(follow);
  view.window->set_remote_resolution_enabled(enabled);
  view.window->set_resizing_text(UiText(view.creating_display
      ? localization::Literal("正在创建虚拟屏…", localization_language_index_) : notice.request_id
      ? localization::screen_size_adjusting[localization_language_index_] : ""));
  view.window->set_remote_resolution_feedback(UiText(
      failed ? localization::video_settings_failed[localization_language_index_] :
      save_failed ? localization::Literal("保存失败，请重试", localization_language_index_) : ""));
}

void GuiApplication::SyncStreamWindow(StreamView& view) {
  if (!view.session->recovery_from_) SyncSessionUnlock(view);
  auto& stream = view.window;
  const auto& props = view.session;
  const auto name = SessionDisplayName(props->remote_id_);
  auto title = "CrossDesk — " + (name.empty() ? view.endpoint : name + " (" + view.endpoint + ")");
  if (view.endpoint_window_number > 1) title += " #" + std::to_string(view.endpoint_window_number);
  stream->set_session_title(UiText(title));
#if _WIN32
  ConfigureWindowsStreamTaskbar(stream->window().win32_hwnd());
  ConfigureWindowsFileDrop(stream->window().win32_hwnd(), view.windows_file_drop);
  ConfigureWindowsWindowIcons(stream->window().win32_hwnd());
#elif defined(__APPLE__)
  if (view.chrome_attempts > 0) {
    if (ConfigureStreamWindowLiveResize(stream->window().appkit_view(),
            [this, weak = slint::ComponentWeakHandle(stream), id = props->remote_id_](bool active) {
              if (auto handle = weak.lock()) {
                (*handle)->set_fullscreen_transitioning(active);
                if (!active) {
                  StreamView::ApplyMacWindowState(**handle);
                  if (auto* current = FindStreamView(id)) current->session->frame_dirty_ = true;
                }
                return (*handle)->get_native_video_enabled();
              }
              return false;
            }, [this, id = props->remote_id_] {
              auto* view = FindStreamView(id);
              return view && RequestWindowShortcut(*view, shortcuts::Fullscreen);
            })) {
      view.chrome_attempts = 0;
    } else {
      --view.chrome_attempts;
    }
  }
#endif
  const bool attached_now = view.presenter.EnsureAttached();
#if defined(__APPLE__)
  if (attached_now) stream->set_native_display_tabs(false);
#endif
  const MiniRtcConnectionStatus status = props->connection_status_.load();
  SyncDisplayWindows(view);
  SyncStreamDisplayTabs(view, status == MiniRtcConnectionConnected);
  if (view.restore_display >= 0 && status == MiniRtcConnectionConnected &&
      !view.tab_displays.empty()) {
    const int slot = std::exchange(view.restore_display, -1);
    if (slot != props->selected_display_) SwitchStreamDisplay(view, slot);
  }
  if (view.position_attempts > 0 && NativeWindowReady(stream->window())) {
    if (PositionWindowAtCenter(stream, ui_->main->window(), view.fit,
            view.normal_size.width, view.normal_size.height))
      --view.position_attempts;
    else
      view.position_attempts = 0;
    if (view.position_attempts == 0) {
      stream->show();
      if (remote_display_settings_.GetToolbarPreferences(props->device_preference_key_).fullscreen &&
          !view.Fullscreen())
        SetStreamFullscreen(view, true);
    }
  }
  const bool visible = view.Visible();
  const bool became_visible = visible && !view.was_visible;
  if (visible != view.was_visible) view.presenter.OnVisibilityChanged(visible);
  if (attached_now || became_visible) {
    NotifyVideoFrameReady(*props);
  }
  view.was_visible = visible;
  std::optional<bool> lock_result;
  std::optional<bool> lock_policy;
  bool other_controllers = false;
  bool lock_pending = false;
  bool remote_update_available = false;
  std::optional<bool> remote_service_available;
  bool elevated_input_blocked = false;
  bool wayland_share_ended = false;
  bool vdd_unavailable = false;
  std::string remote_version;
  HostPlatform remote_platform = HostPlatform::Unknown;
  if (status == MiniRtcConnectionConnected) {
    std::lock_guard lock(props->remote_version_mutex_);
    lock_policy = props->lock_on_disconnect_;
    other_controllers = props->other_controllers_connected_;
    lock_result = props->disconnect_lock_request_.TakeResult();
    lock_pending = props->disconnect_lock_request_.id != 0;
    remote_platform = props->remote_platform_;
    remote_service_available = props->remote_service_available_;
    elevated_input_blocked = props->remote_elevated_input_blocked_;
    if (props->net_traffic_stats_button_pressed_) remote_version = props->remote_app_version_;
    wayland_share_ended = props->wayland_share_ended_;
    vdd_unavailable = props->vdd_unavailable_;
    // Wait for host_info: a version still in transit is not a legacy peer.
    if (props->remote_host_info_received_ && !props->remote_update_dismissed_) {
      remote_update_available = props->remote_app_version_.empty() ||
          (update_checker_->latest() &&
           AvailableAppUpdate(props->remote_app_version_,
                              *update_checker_->latest()).has_value());
    }
  }
  stream->set_automatic_disconnect_lock(lock_policy == true);
  stream->set_manual_disconnect_lock(lock_policy == false && !props->view_only_);
  stream->set_other_controllers_connected(other_controllers);
  stream->set_disconnect_lock_pending(lock_pending);
  if (lock_result == true) {
    DisconnectSession(props->remote_id_);
    return;
  }
  if (lock_result == false) {
    stream->set_disconnect_lock_failed(true);
    stream->invoke_open_disconnect_menu();
  }
  stream->set_remote_update_visible(remote_update_available);
#ifndef __OHOS__
  const bool game_mouse_available = visible && props->relative_mouse_supported_ &&
      props->control_mouse_ && !props->view_only_ &&
      status == MiniRtcConnectionConnected;
  stream->set_game_mouse_available(game_mouse_available);
  if (stream->get_game_mode_enabled()) {
    if (game_mouse_available && focus_on_stream_window_ && ui_->input_display < 0 &&
        controlled_remote_id_ == props->remote_id_ && !stream->get_local_input_active())
      FlushGameMouseMotion(view);
    else
      EndGameMouse(view);
  }
  if (view.sensitivity_capture == StreamView::SensitivityCapture::Active) {
    if (visible && focus_on_stream_window_ && ui_->input_display < 0 && controlled_remote_id_ == props->remote_id_ &&
        ui_->gallery_control_id.empty() && props->control_mouse_ && !props->view_only_ &&
        status == MiniRtcConnectionConnected &&
        !stream->get_local_input_active() && !stream->get_fullscreen_transitioning()) {
      FlushSensitivityCapture(view);
    } else {
      EndSensitivityCapture(view);
    }
  }
#endif
  stream->set_mapping_platform(remote_platform == HostPlatform::Unknown ? "" :
      UiText(std::string(PlatformLabel(ClientPlatform())) + "  →  " + PlatformLabel(remote_platform)));
  const bool windows_host = remote_platform == HostPlatform::Windows;
  stream->set_shortcuts_visible(windows_host);
  stream->set_secure_attention_available(windows_host && remote_service_available == true);
  stream->set_input_warning(UiText(
      std::chrono::steady_clock::now() < view.restore_warning_until
          ? localization::Literal("无法注册窗口恢复快捷键，请在设置中更换组合键。", localization_language_index_)
          : windows_host && elevated_input_blocked && !props->view_only_
          ? localization::remote_elevated_input_blocked[localization_language_index_]
          : std::string{}));
  stream->set_service_warning(UiText(
      windows_host && remote_service_available == false
          ? localization::remote_service_unavailable_message[localization_language_index_]
          : std::string{}));
  const auto codecs = props->net_traffic_stats_.LoadVideoCodecs();
  const bool hevc_timeout = status == MiniRtcConnectionConnected &&
      !codecs.hevc_timeout_stream.empty() &&
      codecs.hevc_timeout_stream == props->displays_.Stream(props->selected_display_);
  stream->set_video_warning(UiText(wayland_share_ended
      ? localization::wayland_share_ended[localization_language_index_]
      : hevc_timeout ? localization::remote_hevc_timeout[localization_language_index_]
                     : std::string{}));
  stream->set_vdd_warning(vdd_unavailable
      ? UiText(localization::Literal("被控端无法启用虚拟显示驱动（VDD），分辨率可能受限。", localization_language_index_))
      : slint::SharedString{});
  const bool waiting_for_frame =
      status == MiniRtcConnectionConnected &&
      !hevc_timeout && !wayland_share_ended && !stream->get_has_frame();
  // Once the peer is connected, the frame-waiting hint replaces the
  // connection status. Keeping these states mutually exclusive also avoids a
  // transient overlap when both properties are synchronized in one tick.
  stream->set_status_text(UiText(
          status == MiniRtcConnectionConnected
              ? std::string{}
              : ConnectionStatusText(status, localization_language_index_)));
  stream->set_receiving_text(UiText(
          waiting_for_frame
              ? localization::receiving_screen[localization_language_index_]
              : std::string{}));
  stream->set_mouse_control_enabled(props->control_mouse_);
  stream->set_view_only(props->view_only_);
  if (visible || status != MiniRtcConnectionConnected) {
    using BrowserStatus = FileTransferManager::BrowserStatus;
    const auto browser = status == MiniRtcConnectionConnected
        ? transfers_.BrowserStatusFor(props->remote_id_) : BrowserStatus::Unavailable;
    stream->set_file_browser_supported(browser != BrowserStatus::Unavailable);
    stream->set_file_browser_requested(browser == BrowserStatus::Requested);
  }
  if (props->toolbar_save_failed_.exchange(false))
    stream->invoke_show_drop_error(UiText(
        localization::Literal("保存失败，请重试", localization_language_index_)));
  if (visible && props->password_save_failed_ && !props->password_save_warning_shown_) {
    stream->invoke_show_drop_error(UiText(localization::Literal(
        "无法保存密码，请检查系统凭据库后重试。", localization_language_index_)));
    props->password_save_warning_shown_ = true;
  }
  if (visible || status != MiniRtcConnectionConnected)
    stream->set_session_connected(!props->recovery_from_ && status == MiniRtcConnectionConnected);
  bool restore_privacy = false;
  {
    std::lock_guard lock(props->privacy_status_mutex_);
    const auto& status = props->privacy_status_;
    const auto& command = props->privacy_request_;
    const uint64_t now = SDL_GetTicks();
    const auto controls = GetPrivacyControlState(
        status, props->privacy_status_received_, command.pending,
        now - props->privacy_status_tick_, now - command.tick);
    const bool connected =
        props->connection_status_.load() == MiniRtcConnectionConnected;
    // The host needs an active capture before it can accept an enable command.
    if (props->view_only_ || props->wall_managed_) props->privacy_restore_pending_ = false;
    restore_privacy = props->privacy_restore_pending_ && connected && controls.can_restore &&
        props->control_mouse_ && props->PrivacyAvailable() && stream->get_has_frame();
    stream->set_privacy_unlock_visible(connected && props->privacy_unlock_notice_);
    stream->set_privacy_can_lock(connected && !props->view_only_ &&
                                 props->PrivacyAvailable() && controls.can_lock);
    stream->set_privacy_active(controls.active);
    stream->set_privacy_off(connected && controls.off);
    stream->set_privacy_unsupported(controls.unsupported);
    stream->set_privacy_visible(props->PrivacyAvailable());
    stream->set_privacy_can_toggle(
        props->PrivacyAvailable() && props->control_mouse_ &&
        connected && controls.can_toggle);
    const int language = localization_language_index_;
    std::string text = !connected || !props->privacy_status_received_
        ? localization::privacy_screen[language]
        : controls.unsupported ? localization::privacy_unsupported[language]
        : controls.enabled ? localization::privacy_on[language]
        : controls.off ? localization::privacy_off[language]
        : localization::privacy_screen[language];
    stream->set_privacy_status_text(UiText(text));
  }
  if (restore_privacy) view.SendPrivacy(StreamView::PrivacyAction::Restore);
  std::optional<VideoPoint> game_cursor;
  if (stream->get_game_mouse_active() && view.cursor_mode != StreamCursorMode::Hidden) {
    std::lock_guard lock(props->remote_cursor_state_mutex_);
    const bool remote_cursor_active =
        status == MiniRtcConnectionConnected && props->control_mouse_ &&
        props->remote_cursor_state_received_;
    if (remote_cursor_active) {
      const auto& cursor = props->remote_cursor_state_;
      if (cursor.position_valid &&
          cursor.display_id == props->selected_display_ && cursor.visible &&
          (cursor.render_mode == CursorRenderMode::separate ||
           cursor.render_mode == CursorRenderMode::legacy) &&
          cursor.shape != RemoteCursorShape::none) {
        game_cursor = VideoPoint{cursor.x + cursor.visual_offset_x, cursor.y + cursor.visual_offset_y};
      }
    }
  }
  float game_cursor_x = -1;
  if (game_cursor) {
    std::lock_guard lock(props->video_frame_mutex_);
    if (props->video_width_ > 0 && props->video_height_ > 0) {
      const float width = stream->get_video_area_width(), height = stream->get_video_area_height();
      const float scale = std::min(width / props->video_width_, height / props->video_height_);
      game_cursor_x = width * 0.5f + (game_cursor->x - 0.5f) * props->video_width_ * scale;
      stream->set_game_cursor_y(height * 0.5f + (game_cursor->y - 0.5f) * props->video_height_ * scale);
    }
  }
  stream->set_game_cursor_x(game_cursor_x);
  stream->set_audio_enabled(props->audio_capture_button_pressed_);
#ifndef __OHOS__
  const bool microphone_available = status == MiniRtcConnectionConnected && props->microphone_supported_;
  stream->set_microphone_visible(microphone_available);
  // Consume the restore once, even if another window already owns the microphone.
  if (visible && microphone_available && props->microphone_restore_pending_ &&
      props->microphone_restore_pending_.exchange(false) && !props->wall_managed_ &&
      !props->view_only_ && !microphone_target_ && microphone_capture_.CanRestore())
    ToggleMicrophone(props);
#endif
  using MicUi = RemoteSession::MicrophoneUi;
  const auto mic = props->microphone_ui_;
  stream->set_microphone_active(mic == MicUi::sending);
  stream->set_microphone_pending(mic == MicUi::waiting);
  stream->set_microphone_error(mic == MicUi::busy || mic == MicUi::remote_error ||
                               mic == MicUi::local_error || mic == MicUi::connection_error);
  const int mic_language = localization_language_index_;
  const auto mic_tooltip = [&] {
    switch (mic) {
      case MicUi::sending: return localization::microphone_disable[mic_language];
      case MicUi::waiting: return localization::microphone_pending[mic_language];
      case MicUi::busy: return localization::microphone_busy[mic_language];
      case MicUi::remote_error:
        if (windows_host) return localization::microphone_windows_remote_error[mic_language];
        return remote_platform == HostPlatform::MacOS
            ? localization::microphone_mac_remote_error[mic_language]
            : localization::microphone_remote_error[mic_language];
      case MicUi::local_error: return localization::microphone_local_error[mic_language];
      case MicUi::connection_error: return localization::microphone_connection_error[mic_language];
      default: return windows_host ? localization::microphone_windows_enable[mic_language]
                                   : localization::microphone_enable[mic_language];
    }
  };
  stream->set_microphone_tooltip(UiText(mic_tooltip()));
  stream->set_microphone_setup_needed(windows_host && mic == MicUi::remote_error &&
                                     stream->get_microphone_visible() && !props->view_only_);
  {
    std::lock_guard lock(props->video_settings_mutex_);
    // Preview subscriptions share the requested settings. Reverting on a
    // delayed reply would send the previous frame rate back to the host.
    const bool waiting_for_reply = props->video_settings_pending_ &&
        SDL_GetTicks() - props->video_settings_request_tick_ > 5000;
    stream->set_video_settings_enabled(status == MiniRtcConnectionConnected &&
                                     props->video_settings_supported_);
    stream->set_video_settings_feedback(UiText(
        props->video_settings_failed_
            ? localization::video_settings_failed[localization_language_index_]
            : waiting_for_reply ? localization::video_settings_pending[localization_language_index_]
            : props->video_settings_save_failed_
                ? localization::Literal("保存失败，请重试", localization_language_index_) : ""));
    view.confirmed_frame_rate = props->confirmed_frame_rate_.Get();
    stream->set_video_quality_index(props->video_settings_.quality);
    stream->set_high_frame_rate_supported(props->high_frame_rate_supported_);
    stream->set_frame_rate_index(int(std::find(kVideoFrameRates.begin(), kVideoFrameRates.end(),
        props->video_settings_.frame_rate) - kVideoFrameRates.begin()));
    stream->set_adaptation_policy_index(props->video_settings_.preference);
  }
  view.ObserveWindowState();
  stream->set_stats_visible(props->net_traffic_stats_button_pressed_);

  SyncStreamResolution(view, other_controllers);
  SyncStreamCursor(view);

  const auto net = props->net_traffic_stats_.Load();
  if (props->net_traffic_stats_button_pressed_) {
    static const auto local_system = UiText(PlatformVersion(ClientPlatform(), CROSSDESK_VERSION));
    stream->set_stats_controller(local_system);
    stream->set_stats_host(UiText(PlatformVersion(remote_platform, remote_version)));
    stream->set_stats_capture(UiText(status == MiniRtcConnectionConnected && !codecs.capture_method.empty()
                                        ? codecs.capture_method : "—"));
  }
  stream->set_stats_encoder(UiText(
      status == MiniRtcConnectionConnected && !codecs.remote_encoder.empty()
          ? codecs.remote_encoder : "—"));
  stream->set_stats_decoder(UiText(
      status == MiniRtcConnectionConnected && !codecs.local_decoder.empty()
          ? codecs.local_decoder : "—"));
  stream->set_stats_encryption_enabled(
      status == MiniRtcConnectionConnected && net.srtp_active);
  std::vector<ui::NetworkStatsRow> stats_rows;
  stats_rows.reserve(4);
  const auto append_stats_row = [&](const std::string& label,
                                    const auto& inbound, const auto& outbound) {
    ui::NetworkStatsRow row;
    row.label = UiText(label);
    row.inbound = UiText(FormatBitrate(inbound.bitrate));
    row.outbound = UiText(FormatBitrate(outbound.bitrate));
    row.loss_rate = UiText(FormatLossRate(inbound.loss_rate));
    stats_rows.push_back(std::move(row));
  };
  append_stats_row(localization::video[localization_language_index_],
                   net.video_inbound_stats, net.video_outbound_stats);
  append_stats_row(localization::audio[localization_language_index_],
                   net.audio_inbound_stats, net.audio_outbound_stats);
  append_stats_row(localization::data[localization_language_index_],
                   net.data_inbound_stats, net.data_outbound_stats);
  append_stats_row(localization::total[localization_language_index_],
                   net.total_inbound_stats, net.total_outbound_stats);
  ui::UpdateModelRows(*view.stats_model, std::move(stats_rows));
  {
    std::lock_guard lock(props->video_frame_mutex_);
    stream->set_stats_resolution(UiText(FormatResolution(props->video_width_, props->video_height_)));
  }
  const auto mode = props->traversal_mode_.load();
  const bool direct = mode == MiniRtcTraversalP2P &&
                      status == MiniRtcConnectionConnected;
  stream->set_stats_connection_mode(UiText(mode == MiniRtcTraversalP2P
      ? localization::connection_mode_direct[localization_language_index_]
      : mode == MiniRtcTraversalRelay
          ? localization::connection_mode_relay[localization_language_index_] +
                (net.relay_protocol[0] ? " (" + std::string(net.relay_protocol) + ")" : "") : "—"));
  stream->set_stats_local_endpoint(UiText(direct ? net.local_endpoint : ""));
  std::string remote_endpoint = direct ? net.remote_endpoint : "";
  const auto& session = props->lan_session_;
  if (!remote_endpoint.empty() && session &&
      lan::IsDnsName(session->target.address))
    remote_endpoint =
        lan::FormatEndpoint(session->target.address, session->target.port) +
        " → " + remote_endpoint;
  stream->set_stats_remote_endpoint(UiText(remote_endpoint));

  if (props->net_traffic_stats_button_pressed_) {
    const auto decoded = props->received_video_stats_.Get();
    stream->set_stats_fps(UiText(decoded.fps ? std::to_string(*decoded.fps) : "—"));
    stream->set_stats_target_fps(UiText(view.confirmed_frame_rate ? std::to_string(*view.confirmed_frame_rate) : "—"));
  }
  const auto now = std::chrono::steady_clock::now();
  const bool show_latency = props->net_traffic_stats_button_pressed_ &&
                            status == MiniRtcConnectionConnected;
  const bool refresh_latency = show_latency &&
      (props->last_latency_refresh_ == std::chrono::steady_clock::time_point{} ||
       now - props->last_latency_refresh_ >= 1s);
  if (!show_latency) {
    props->last_latency_refresh_ = {};
    props->video_latency_snapshot_.reset();
  } else if (refresh_latency) {
    props->last_latency_refresh_ = now;
    props->video_latency_snapshot_ = props->video_latency_->Get(now);
  }
  const auto& latency = props->video_latency_snapshot_;
  stream->set_stats_video_latency(UiText(
          latency ? std::to_string(
                        static_cast<int>(std::lround(latency->average_ms))) +
                        " ms"
                  : "—"));
  const auto display_rtt = props->net_traffic_stats_.SmoothedRttMs(now);
  std::string connection_latency = "—";
  if (show_latency && display_rtt) {
    connection_latency =
        *display_rtt < 1
            ? "<1 ms"
            : std::to_string(static_cast<int>(std::lround(*display_rtt))) + " ms";
  }
  stream->set_stats_connection_latency(UiText(connection_latency));
  if (refresh_latency) {
    LOG_DEBUG("Latency stats: remote={} video_ms={} video_samples={} video_endpoint={} "
              "rtt_raw_ms={} rtt_display_ms={}",
              props->remote_id_, latency ? latency->average_ms : -1,
              latency ? latency->samples : 0,
              !latency ? "unavailable" : latency->estimated ? "estimated" : "presented",
              net.rtt_ms,
              display_rtt.value_or(-1));
  }
}

void GuiApplication::SyncSessionVideoStats() {
  const auto now = VideoLatencyFrame::Clock::now();
  const bool log = last_video_frame_gap_log_time_ ==
                       VideoLatencyFrame::Clock::time_point{} ||
      now - last_video_frame_gap_log_time_ >= std::chrono::seconds(5);
  if (log) last_video_frame_gap_log_time_ = now;
  std::shared_lock lock(remote_sessions_mutex_);
  for (const auto& [id, props] : remote_sessions_) {
    if (!props) continue;
    const bool connected = props->connection_status_ == MiniRtcConnectionConnected;
    props->UpdatePresentationFps(connected, now);
    const bool paused = props->preview_subscription_supported_ &&
                        props->preview_requested_.fps == 0;
    const auto* view = FindStreamView(id);
    const bool active = connected && view && view->Visible() && !props->closing_ && !paused;
    if (log && active) {
      const auto decoded = props->received_video_stats_.Get(now);
      LOG_DEBUG("Video receive cadence: session={} decoded_fps={} presented_fps={}",
                id, decoded.fps.value_or(-1), props->fps_);
    }
    LogVideoFrameDiagnostics(id,
        props->video_latency_->SetFrameGapTrackingEnabled(
            active, props->selected_display_, now));
    if (active && log) {
      LogVideoFrameDiagnostics(id, props->video_latency_->TakeDiagnostics(now));
    }
  }
}

void GuiApplication::SyncStreamVideoFrame(
    StreamView& view, std::optional<double> timer_lateness_ms) {
  const auto& props = view.session;
  const auto state = props->capture_state_.load();
  if (state == RemoteSession::CaptureState::ResetPending) return;
  if (state == RemoteSession::CaptureState::Paused) {
    // DiscardStream invalidates Metal's slots. Present the empty surface
    // to replace the last login frame, even if the desktop takes a while.
    if (view.presenter.NeedsRedraw()) view.presenter.Present({});
    return;
  }
  props->video_latency_->RecordRenderTick(timer_lateness_ms);

  SlintVideoPresenter<>::Frame frame;
  {
    std::lock_guard lock(props->video_frame_mutex_);
    frame.nv12 = props->front_frame_;
    frame.width = props->video_width_;
    frame.height = props->video_height_;
    frame.sequence = props->video_frame_sequence_;
    frame.timing = props->video_frame_timing_;
  }

  const auto result = view.presenter.Present(frame);
  if (view.resize_notice.deadline && result.new_frames > 0 &&
      props->received_display_ == props->selected_display_ && view.window->get_has_frame()) {
    view.resize_notice.Presented(frame, result, view.window->get_native_video_enabled());
  }
  if (result.width > 0 && result.height > 0) {
    if (props->received_display_ >= 0 && view.window->get_has_frame()) props->CapturePresented();
    view.window
        ->set_stats_resolution(UiText(FormatResolution(result.width, result.height)));
  }
  props->frame_count_ += result.new_frames;
}

void GuiApplication::PresentPendingVideoFrame(std::optional<double> timer_lateness_ms) {
  for (auto& [_, view] : ui_->streams) {
    if (view.Visible() && (view.session->frame_dirty_.exchange(false) || view.presenter.NeedsRedraw()))
      SyncStreamVideoFrame(view, timer_lateness_ms);
    for (auto& [slot, display] : view.display_windows) {
      auto& frame = *display.frame;
      if (!frame.visible || !(frame.dirty.exchange(false) || display.presenter.NeedsRedraw())) continue;
      gui_detail::DisplayWindowFrame::Presenter::Frame latest;
      {
        std::lock_guard lock(frame.mutex);
        latest = frame.latest;
      }
      const auto result = display.presenter.Present(latest);
      if (result.width > 0 && result.height > 0) {
        display.window->set_source_width(result.width);
        display.window->set_source_height(result.height);
      }
    }
  }
}

void GuiApplication::RequestVideoPresent() {
  if (!video_present_enabled_.load(std::memory_order_relaxed)) return;
  // A decoder thread can produce frames faster than the UI drains wakeups, and
  // the post itself allocates on the event queue. Coalesce to one in-flight
  // task; the newest frame is picked up when it runs because presentation reads
  // the session's latest frame, not a queued copy.
  if (video_present_queued_.exchange(true, std::memory_order_acq_rel)) return;
  const auto queued_at = std::chrono::steady_clock::now();
  // Safe to capture this: the task only runs while the event loop is running,
  // and Cleanup() (which resets ui_) runs after run_event_loop() returns.
  slint::invoke_from_event_loop([this, queued_at] {
    video_present_queued_.store(false, std::memory_order_release);
    if (exit_ || !ui_) return;
    const double queued_ms = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - queued_at).count();
    for (auto& [_, view] : ui_->streams) {
      if (view.Visible() && view.session->frame_dirty_)
        view.session->video_latency_->RecordFrameWake(queued_ms);
    }
    PresentPendingVideoFrame();
  });
}

void GuiApplication::UpdateVideoFrameScheduler() {
#if defined(__APPLE__)
  if (ui_->video_scheduler.IsRunning()) {
    bool visible = false, pending = false;
    for (auto& [_, view] : ui_->streams) {
      if (view.Visible()) {
        visible = true;
        pending |= view.session->frame_dirty_ || view.presenter.NeedsRedraw();
      }
      for (auto& [slot, display] : view.display_windows) {
        if (!display.frame->visible) continue;
        visible = true;
        pending |= display.frame->dirty || display.presenter.NeedsRedraw();
      }
    }
    ui_->video_scheduler.SetEnabled(visible);
    if (pending) ui_->video_scheduler.Request();
    return;
  }
#endif
  const bool visible = std::any_of(ui_->streams.begin(), ui_->streams.end(),
      [](const auto& entry) { return entry.second.HasVisibleVideo(); });
  video_present_enabled_.store(visible, std::memory_order_relaxed);
  if (!visible) {
    if (ui_->video_timer.running()) ui_->video_timer.stop();
    next_video_frame_time_ = {};
  } else if (!ui_->video_timer.running()) {
    ScheduleNextVideoFrame();
  }
}

void GuiApplication::ScheduleNextVideoFrame() {
  // Frame arrival can already wake the UI immediately. This timer picks up
  // pending work between wakeups and is shared by all visible stream windows.
  // Use the fastest confirmed target; legacy peers start at the previous 60 Hz.
  int refresh_rate = 0;
  for (const auto& [_, view] : ui_->streams) {
    if (view.HasVisibleVideo())
      refresh_rate = std::max(refresh_rate, view.confirmed_frame_rate.value_or(60));
  }
  if (refresh_rate == 0) refresh_rate = 60;  // All streams are paused or hidden.
  const auto frame_interval = std::chrono::nanoseconds(1'000'000'000 / refresh_rate);
  const auto now = std::chrono::steady_clock::now();
  if (next_video_frame_time_ == std::chrono::steady_clock::time_point{}) {
    next_video_frame_time_ = now;
  }

  if (now >= next_video_frame_time_) {
    const double lateness_ms = std::chrono::duration<double, std::milli>(
        now - next_video_frame_time_).count();
    for (auto& [_, view] : ui_->streams) {
      if (!view.Visible()) continue;
      view.session->video_latency_->RecordSchedulerTick(
          lateness_ms, (now - next_video_frame_time_) / frame_interval);
    }
    // Measure a long stall before resynchronizing, without replaying missed
    // frames. Otherwise the most important scheduler delays appear as zero.
    if (now - next_video_frame_time_ > 250ms) next_video_frame_time_ = now;
    PresentPendingVideoFrame(lateness_ms);
    do {
      next_video_frame_time_ += frame_interval;
    } while (next_video_frame_time_ <= now);
  }

  const auto after_render = std::chrono::steady_clock::now();
  const auto remaining = std::max(next_video_frame_time_ - after_render,
                                  std::chrono::steady_clock::duration::zero());
  const auto delay_ns =
      std::chrono::duration_cast<std::chrono::nanoseconds>(remaining).count();
  const auto delay_ms = std::max<int64_t>(1, (delay_ns + 999'999) / 1'000'000);
  ui_->video_timer.start(slint::TimerMode::SingleShot,
                         std::chrono::milliseconds(delay_ms),
                         [this] { ScheduleNextVideoFrame(); });
}

bool GuiApplication::SendWakeSignal(const nlohmann::json& message) {
  if (server_switching_ || !IdConnectionsAllowed() || !signal_connected_ || !HasRegistration())
    return false;
  const auto wire = message.dump();
  return SendRegistrationMessage(wire.data(), wire.size()) == 0;
}

namespace {
int WakeFeedback(wol::WakeManager::State state) {
  using State = wol::WakeManager::State;
  switch (state) {
    case State::Sending: return 302;
    case State::Waiting: return 303;
    case State::Ready: return 166;
    case State::Failed: return 304;
    case State::Unavailable: return 305;
    case State::Timeout: return 306;
    case State::Invalid: return 307;
    case State::Untrusted: return 308;
    default: return 0;
  }
}
}  // namespace

namespace {
int PowerFeedback(const power::Exchange& x) {
  if (x.state == "preparing") return 323;
  if (x.state == "committing") return 324;
  if (x.state == "accepted") return 325;
  if (x.state == "submitted") return 326;
  if (x.state == "dispatched") return 327;
  if (x.state == "unknown") return 328;
  if (x.code == "denied") return 329;
  if (x.code == "power_disabled") return 344;
  if (x.code == "trust_required") return 308;
  if (x.code == "duplicate") return 349;
  if (x.code == "save_failed") return 346;
  if (x.code == "busy" || x.code == "rate_limited") return 330;
  if (x.code == "invalid_credentials") return 347;
  if (x.code == "identity_changed") return 317;
  if (x.code == "offline") return 167;
  if (x.state == "failed") return 331;
  if (x.code == "cancelled" || x.code == "expired") return 339;
  return 332;
}
}  // namespace

std::string GuiApplication::PowerServer() const {
  auto server = config_center_->ActiveServer();
  // Keep remembered device keys separate for each service and for LAN.
  return server.Public() ? "CrossDesk" : server.Key();
}

bool GuiApplication::CanGrantLocalPermission() {
  if (unattended_host_ || server_switching_ || (lan_ && lan_->HasIncomingSession())) return false;
#ifdef _WIN32
  if (managed_host_frontend_ &&
      (!ManagedPowerReady() || !local_host_status_.values.value("update_idle", false) ||
       local_status_deadline_ < GetTickCount64() + 13000)) return false;
#endif
  std::shared_lock lock(connection_status_mutex_);
  return std::none_of(connection_status_.begin(), connection_status_.end(), [](const auto& entry) {
    return entry.second == MiniRtcConnectionConnecting || entry.second == MiniRtcConnectionConnected;
  });
}

power::Context GuiApplication::PowerContext() {
  bool allowed = !stopping_ && !server_switching_ && power_endpoint_ && trusted_devices_ &&
                 !password_change_pending_ && !credential_recovery_in_progress_ &&
                 (unattended_host_ || power_.policy.Ready());
  std::function<std::string()> machine_grant;
#if defined(__linux__) && !defined(__OHOS__)
  allowed = allowed && !HeadlessConsole::Instance().active() &&
            !std::getenv("CROSSDESK_HEADLESS_ACTIVE");
#endif
#ifdef _WIN32
  if (managed_host_frontend_) allowed = allowed && ManagedPowerReady();
  if (unattended_host_ && !shared_identity_) allowed = false;
  if (shared_identity_) {
    allowed = allowed && (managed_host_frontend_ || shared_identity_->OwnsRegistration());
    machine_grant = [this]() -> std::string {
      // Both processes read the same protected grant. Recheck ownership,
      // service attachment and authorization before every submission.
      if (!trusted_devices_ || UpdateMaintenanceActive() || settings_.HasPendingPasswordChange())
        return {};
      if (managed_host_frontend_ && !ManagedPowerReady()) return {};
      if (unattended_host_ && (!local_host_ || local_gui_ready_ || local_host_->Connected() ||
                              !IsUnattendedEnabled() || SharedHostIdentity::GuiPresent())) return {};
      auto grant = SharedHostIdentity::ReadPowerGrant(trusted_devices_->PublicKey()).value_or("");
      if (grant.empty() || !local_host_) return grant;
      return grant + "/" + std::to_string(local_host_->Generation());
    };
  }
#endif
  return {trusted_devices_.get(),
          LanAvailable() ? lan_.get() : nullptr,
          PowerServer(),
          client_id_,
          [this](const power::Json& j) {
#ifdef _WIN32
            if (managed_host_frontend_ && power::Field(j, "type") == "power")
              return SendManagedPower(j);
#endif
            return SendWakeSignal(j);
          },
          [this](const std::string& key) {
#ifdef _WIN32
            if (unattended_host_ && (frontend_lan_controller_ || id_router_.HasGuiSessions()))
              return true;
#endif
#if CROSSDESK_HAS_UPDATER
            if (updater_ && updater_->busy()) return true;
#endif
            std::vector<std::string> controllers;
            {
              std::shared_lock lock(connection_status_mutex_);
              for (auto& [id, status] : connection_status_) {
                if (status == MiniRtcConnectionConnecting) return true;
                if (status == MiniRtcConnectionConnected)
                  controllers.push_back(id);
              }
            }
            for (const auto& id : controllers) {
              auto peer = VerifiedController(id);
              if (!peer || peer->public_key != key) return true;
            }
            const auto active = [](FileTransferState& state) {
              using Status = FileTransferState::FileTransferStatus;
              std::lock_guard lock(state.file_transfer_list_mutex_);
              for (auto& item : state.file_transfer_list_)
                if (item.status == Status::Queued ||
                    item.status == Status::Sending ||
                    item.status == Status::Receiving ||
                    item.status == Status::Cancelling)
                  return true;
              return false;
            };
            if (active(transfers_.global_state()) ||
                active(transfers_.received_state()))
              return true;
            std::shared_lock lock(remote_sessions_mutex_);
            for (auto& [_, session] : remote_sessions_)
              if (session && active(session->file_transfer_)) return true;
            return false;
          },
          allowed && !unattended_host_,
          allowed && power::Supported(),
          [this](const power::Endpoint& target) {
            auto current = PowerTarget(target.id);
            return current.Index() == target.Index() && current.pin == target.pin &&
                   PowerControlAllowed(target.id);
          },
          config_center_->IsTrustedDevicesOnly(),
          std::move(machine_grant)};
}

power::Endpoint GuiApplication::PowerTarget(const std::string& id) {
  for (const auto& [_, recent] : recent_connections_) {
    if (recent.remote_id != id || !recent.controller_id.empty()) continue;
    if (!Thumbnail::IsLanRecordId(id))
      return {id, PowerServer(), {}, {}, 0};
    power::Endpoint e{id, "lan", recent.lan.address, recent.lan.fingerprint,
                      recent.lan.port};
    if (e.pin.empty()) e.pin = power_.policy.Pin(e);
    return e;
  }
  return {};
}

bool GuiApplication::PowerControlAllowed(const std::string& id) {
  std::shared_lock lock(remote_sessions_mutex_);
  for (const auto& [_, session] : remote_sessions_)
    if (session && session->DeviceRecordId() == id && session->view_only_)
      return false;
  return true;
}

void GuiApplication::OpenPowerSelection() {
  auto& view = ui_->main->global<ui::WakeUi>();
  if (view.get_opened() || ui_->gallery.selected.empty() || wake_.Busy())
    return;
  if (ui_->gallery.selected.size() == 1) {
    OpenPower(*ui_->gallery.selected.begin());
    return;
  }
  ReleaseControl();
  ShowMainWindow();
  ui_->power_batch.clear();
  std::vector<slint::SharedString> names;
  const auto server = config_center_->ActiveServer().Key();
  std::set<std::string> proxies;
  for (const auto& [_, record] : recent_connections_)
    if (record.controller_id.empty()) {
      auto info = wake_.Get(server, record.remote_id);
      if (!info.proxy.empty()) proxies.insert(info.proxy);
      if (!info.controller.empty()) proxies.insert(record.remote_id);
    }
  for (auto& id : ui_->gallery_ids) {
    if (!ui_->gallery.selected.count(id)) continue;
    auto e = PowerTarget(id);
    auto key = power_.policy.Binding(e);
    names.emplace_back(UiText(
        id + "  ·  " +
        (e.Lan() ? lan::FormatEndpoint(e.address, e.port) : e.scope) +
        (view.get_show_wake_on_lan() && wake_.Get(server, id).endpoint.mac.empty()
             ? "  ·  WoL ?" : "")));
    ui_->power_batch.push_back({e, key, {}, proxies.contains(id)});
  }
  if (names.empty()) return;
  view.set_feedback(names.size() > 32 ? 352 : 0);
  view.set_batch_names(
      std::make_shared<slint::VectorModel<slint::SharedString>>(
          std::move(names)));
  view.set_page("batch");
  view.set_device("");
  view.set_running(false);
  view.set_opened(true);
}

void GuiApplication::PowerBatch(const std::string& action) {
  auto& view = ui_->main->global<ui::WakeUi>();
  auto& batch = ui_->power_batch;
  if (batch.empty() || batch.size() > 32) return;
  if (action == "batch-stop") {
    for (auto& item : batch) {
      if (item.request.empty()) {
        if (item.status == 355) item.status = 339;
        continue;
      }
      auto task = power_.Find(item.target.id);
      if (task &&
          power::Field(task->exchange.intent, "request_id") == item.request &&
          !task->exchange.Committed())
        power_.Cancel(item.target.id);
    }
    ui_->batch_expires = {};
  }
  const auto now = power::Clock::now();
  const bool review = action == "batch-reboot" || action == "batch-shutdown";
  if (review) {
    if (view.get_page() != "batch") return;
    view.set_restart(action == "batch-reboot");
    view.set_page("review");
  } else if (action == "batch-start") {
    if (view.get_page() != "review") return;
    ui_->batch_keys = std::make_shared<std::set<std::string>>();
    ui_->batch_expires = now + std::chrono::seconds(60);
    view.set_page("results");
  } else if (view.get_page() != "results")
    return;
  const auto context = PowerContext();
  auto inspect = [&](const auto& item, std::string& password) {
    const auto& e = item.target;
    const auto current = PowerTarget(e.id);
    if (e.Index() != current.Index() ||
        e.pin != current.pin || item.key != power_.policy.Binding(e))
      return 317;
    if (item.proxy) return view.get_show_wake_on_lan() ? 350 : 332;
    if (e.Lan() && e.pin.empty()) return 319;
    if (!power_.Available(context, e) || !PowerControlAllowed(e.id)) return 332;
    if (auto task = power_.Find(e.id); task && task->Active()) return 330;
    if (!e.Lan() && !device_presence_cache_.IsOnline(e.id)) return 167;
    if (thumbnail_)
      password = thumbnail_->LoadConnectionPassword(
          e.id, Thumbnail::ConnectionOrigin::Background,
          e.Lan() && lan::IsDnsName(e.address) ? e.pin : "");
    return password.empty() ? 348 : 355;
  };
  std::set<std::string> keys;
  unsigned pending = 0;
  bool running = false;
  for (auto& item : batch) {
    if (review) {
      std::string password;
      item.status = inspect(item, password);
      if (item.status == 355 && !item.key.empty() && !keys.insert(item.key).second)
        item.status = 349;
    } else if (!item.request.empty()) {
      auto task = power_.Find(item.target.id);
      if (!task ||
          power::Field(task->exchange.intent, "request_id") != item.request)
        continue;
      item.status = task->returned    ? 333
                    : task->timed_out ? 353
                    : task->offline   ? 335
                                      : PowerFeedback(task->exchange);
      if (task->exchange.Pending()) ++pending;
      running = running || task->exchange.Pending();
    }
  }
  if (review)
    view.set_batch_count(
        std::count_if(batch.begin(), batch.end(),
                      [](const auto& item) { return item.status == 355; }));
  else
    for (auto& item : batch) {
      if (item.status != 355 || !item.request.empty()) continue;
      if (power::Clock::now() >= ui_->batch_expires) {
        item.status = 339;
        continue;
      }
      running = true;
      if (pending >= 4) continue;
      std::string password;
      item.status = inspect(item, password);
      if (item.status != 355) continue;
      if (power::Clock::now() >= ui_->batch_expires ||
          !power_.Start(context, item.target,
                        view.get_restart() ? "reboot" : "shutdown",
                        std::move(password), ui_->batch_keys)) {
        item.status = 339;
        continue;
      }
      item.request = power::Field(power_.Find(item.target.id)->exchange.intent,
                                  "request_id");
      item.status = 323;
      ++pending;
    }
  std::vector<int> statuses;
  for (auto& item : batch) statuses.push_back(item.status);
  if (review || statuses != ui_->batch_status) {
    ui_->batch_status = statuses;
    view.set_batch_status(
        std::make_shared<slint::VectorModel<int>>(std::move(statuses)));
  }
  view.set_running(running);
}

void GuiApplication::OpenPower(const std::string& id) {
  auto& dialog = ui_->main->global<ui::WakeUi>();
  if (PowerTarget(id).id.empty() || !PowerControlAllowed(id) || dialog.get_opened()) return;
  ReleaseControl();
  ShowMainWindow();
  dialog.invoke_action("open", UiText(id));
}

void GuiApplication::PowerAction(const std::string& action) {
  auto& view = ui_->main->global<ui::WakeUi>();
  auto context = PowerContext();
  auto& policy = power_.policy;
  if (action == "settings") {
    bool enabled = policy.Enabled();
    view.set_shared_power(false);
#ifdef _WIN32
    if (shared_identity_ && context.identity) {
      view.set_shared_power(true);
      const auto grant = SharedHostIdentity::ReadPowerGrant(context.identity->PublicKey());
      enabled = grant && !grant->empty();
      if (!grant) view.set_feedback(346);
    }
#endif
    view.set_master(enabled);
    view.set_saved_master(enabled);
    view.set_can_host(context.host);
    view.set_trusted_only(context.trusted_only);
    view.set_device("");
    view.set_page("settings");
    view.set_opened(true);
    return;
  }
  if (action == "apply" && view.get_page() == "settings") {
    const bool local = CanGrantLocalPermission();
    if (!context.host || !context.identity) {
      view.set_feedback(332);
      return;
    }
    const bool enable = view.get_master();
    if (enable && !local) {
      view.set_feedback(338);
      return;
    }
    bool saved = false;
#ifdef _WIN32
    if (shared_identity_) {
      // Clear legacy desktop consent before opting in. On opt-out, revoke
      // the shared grant first even if the legacy policy cannot be written.
      const auto owner = context.identity->PublicKey();
      if (enable)
        saved = policy.SetEnabled(false, local) && SharedHostIdentity::SetPowerEnabled(owner, true);
      else
        saved = SharedHostIdentity::SetPowerEnabled(owner, false) && policy.SetEnabled(false, local);
    } else
#endif
    {
      saved = policy.SetEnabled(enable, local);
    }
    if (!saved) {
      view.set_feedback(346);
      return;
    }
    view.set_opened(false);
    return;
  }
  auto id = std::string(view.get_device());
  auto e = PowerTarget(id);
  if (id.empty() || e.id.empty()) {
    view.set_opened(false);
    return;
  }
  if (action == "stop") {
    power_.Cancel(id);
    return;
  }
  if (action == "home") {
    ui_->power_target = e;
    ui_->power_key = policy.Binding(e);
    view.set_needs_pin(e.Lan() && e.pin.empty());
    if (e.Lan() && !e.pin.empty() && !policy.Pin(e).empty() && policy.Pin(e) != e.pin)
      view.set_feedback(317);
    view.set_can_send(power_.Available(context, e) && PowerControlAllowed(id));
    view.set_page("home");
    if (auto* task = power_.Find(id);
        task && task->endpoint.Index() == e.Index()) {
      if (task->Active()) view.set_page("progress");
      view.set_feedback(PowerFeedback(task->exchange));
    }
    return;
  }
  if (ui_->power_target.Index() != e.Index() ||
      ui_->power_target.pin != e.pin) {
    view.set_opened(false);
    return;
  }
  if (!context.controller || !PowerControlAllowed(id) ||
      !power_.Available(context, e) || policy.Binding(e) != ui_->power_key) {
    view.set_feedback(332);
    return;
  }
  if (power::Action(action)) {
    view.set_page("confirm");
    view.set_restart(action == "reboot");
    view.set_credential("");
    return;
  }
  if (action != "submit" || view.get_page() != "confirm") return;
  std::string password;
  if (view.get_has_saved()) {
    if (thumbnail_)
      password = thumbnail_->LoadConnectionPassword(
          id, Thumbnail::ConnectionOrigin::Foreground,
          e.Lan() && lan::IsDnsName(e.address) ? e.pin : "");
    if (password.empty()) {
      view.set_has_saved(false);
      view.set_feedback(348);
      return;
    }
  } else {
    password = std::string(view.get_credential());
    view.set_credential("");
    if (password.empty()) return;
  }
  if (!power_.Start(context, e, view.get_restart() ? "reboot" : "shutdown",
                    std::move(password))) {
    view.set_feedback(339);
    return;
  }
  view.set_page("progress");
  view.set_feedback(323);
}

void GuiApplication::TickPower() {
  auto& view = ui_->main->global<ui::WakeUi>();
  power_.Tick(PowerContext());
  if (view.get_opened() && view.get_page() == "results") PowerBatch("tick");
  if (view.get_opened() && view.get_page() == "home") {
    const auto& target = ui_->power_target;
    view.set_can_send(power_.Available(PowerContext(), target) && PowerControlAllowed(target.id));
  }
  if (!view.get_opened() || view.get_page() != "progress") return;
  auto task = power_.Find(std::string(view.get_device()));
  if (!task) {
    view.set_opened(false);
    return;
  }
  view.set_restart(power::Field(task->exchange.intent, "action") == "reboot");
  view.set_feedback(PowerFeedback(task->exchange));
  if (task->exchange.code == "invalid_credentials") {
    view.set_has_saved(false);
    view.set_credential("");
    view.set_page("confirm");
    return;
  }
  view.set_can_cancel(task->exchange.Pending() && !task->exchange.Committed());
  view.set_watching(task->watching);
  view.set_observation(task->returned   ? 333
                       : task->timed_out ? 353
                       : task->offline   ? 335
                       : task->watching ? 334
                                        : 0);
}

void GuiApplication::BindWakeCallbacks() {
  auto& dialog = ui_->main->global<ui::WakeUi>();
  dialog.set_available(true);
#ifdef _WIN32
  dialog.set_adapters_available(dialog.get_show_wake_on_lan());
#endif
  dialog.on_power_disabled_reason([this](slint::SharedString device) {
    const auto target = PowerTarget(std::string(device));
    if (power_.Available(PowerContext(), target) && PowerControlAllowed(target.id))
      return slint::SharedString{};
    const char* reason = "当前设备或连接不支持此操作。";
    if (target.Lan()) {
      const auto pin = power_.policy.Pin(target);
      if (target.pin.empty()) reason = "请先用固定密码直连一次，以确认设备身份。";
      else if (!pin.empty() && pin != target.pin) reason = "设备身份已变化，请核实目标设备。";
    }
    return UiText(localization::Literal(reason, localization_language_index_));
  });
  dialog.on_action([this](slint::SharedString command, slint::SharedString value) {
    auto& view = ui_->main->global<ui::WakeUi>();
    const std::string action(command);
    const auto server = config_center_->ActiveServer().Key();
    if (action.starts_with("batch-")) { PowerBatch(action); return; }
    if (action == "cancel") {
      if (view.get_page() == "results" && view.get_running()) PowerBatch("batch-stop");
      view.set_credential("");
      if (view.get_page() == "progress") {
        auto id = std::string(view.get_device());
        if (auto* task = power_.Find(id); task && !task->exchange.Committed()) power_.Cancel(id);
      }
      wake_.Cancel();
      view.set_opened(false);
      view.set_busy(false);
      return;
    }
    if (wake_.Busy()) return;
    view.set_feedback(0);
    if (action != "open" && action != "save" && action != "wake" && action != "inspect") {
      PowerAction(action);
      return;
    }
    if (action != "open" && !view.get_show_wake_on_lan()) return;
    if (action == "inspect") {
      view.set_page("wake");
#ifdef _WIN32
      auto& report = ui_->wake_diagnostics;
      report = wol::Inspect();
      const auto text = [this](const char* key) {
        return localization::Literal(key, localization_language_index_);
      };
      const auto state = [&](std::optional<bool> option) {
        return text(!option ? "未知" : *option ? "开启" : "未启用");
      };
      std::vector<slint::SharedString> names, details;
      int selected = 0;
      for (const auto& adapter : report.adapters) {
        if (adapter.endpoint.mac == wake_.LocalMac()) selected = static_cast<int>(names.size());
        names.push_back(UiText(adapter.name + "   ·   " + adapter.endpoint.mac));
        const auto ip = adapter.endpoint.ipv4.empty() ? text("未连接") : adapter.endpoint.ipv4;
        details.push_back(UiText(std::string("IPv4    ") + ip + "\nWake on Magic Packet    " +
            state(adapter.magic_packet) + "\n" + text("快速启动") + "    " + state(report.fast_startup) +
            "\n" + text("开机自启") + "    " + state(IsUnattendedEnabled())));
      }
      view.set_adapters(std::make_shared<slint::VectorModel<slint::SharedString>>(std::move(names)));
      view.set_details(std::make_shared<slint::VectorModel<slint::SharedString>>(std::move(details)));
      view.set_selected(selected);
      view.set_share(!wake_.LocalMac().empty());
      view.set_device("");
      view.set_opened(true);
#endif
      return;
    }
    const std::string id(action == "open" ? value : view.get_device());
    if (id.empty()) {
      const auto index = static_cast<size_t>(view.get_selected());
      const auto& adapters = ui_->wake_diagnostics.adapters;
      if (view.get_share() && index >= adapters.size()) { view.set_feedback(7); return; }
      if (!wake_.Select(view.get_share() ? adapters[index].endpoint : wol::Endpoint{})) {
        view.set_feedback(2);
        return;
      }
#ifdef _WIN32
      if (managed_host_frontend_ && local_host_) SendLocalHostHello();
      RefreshHostCapabilities();
#endif
      view.set_opened(false);
      return;
    }
    const auto row = std::find_if(recent_connections_.begin(), recent_connections_.end(),
        [&](const auto& item) { return item.second.remote_id == id && item.second.controller_id.empty(); });
    if (row == recent_connections_.end() || server_switching_) { view.set_opened(false); return; }
    const auto& recent = row->second;
    const bool lan = Thumbnail::IsLanRecordId(id);
    if (action == "open") {
      wake_.Cancel();
      const auto p = wake_.Get(server, id);
      auto endpoint = lan ? lan::FormatEndpoint(recent.lan.address, recent.lan.port) : id;
      if (!lan && !server.empty()) endpoint += "  ·  " + server;
      ui_->wake_server = server;
      view.set_device(value);
      view.set_name(UiText(settings_.RecentConnectionDisplayName(recent)));
      view.set_endpoint(UiText(endpoint));
      view.set_has_saved(thumbnail_ && recent.remember_password);
      view.set_lan(lan);
      view.set_mac(UiText(p.endpoint.mac));
      view.set_ipv4(UiText(p.endpoint.ipv4.empty() && lan ? recent.lan.address : p.endpoint.ipv4));
      view.set_proxy(UiText(p.proxy));
      view.set_controller(UiText(p.controller));
      view.set_relay(!p.controller.empty());
      PowerAction("home");
      view.set_busy(false);
      view.set_opened(true);
      return;
    }
    if (!lan && server != ui_->wake_server) { view.set_opened(false); return; }
    wol::Profile profile;
    profile.endpoint = {std::string(view.get_mac()), std::string(view.get_ipv4())};
    if (!lan) {
      if (view.get_relay()) {
        profile.controller = CompactPeerId(std::string(view.get_controller()));
        if (profile.controller.empty()) { view.set_feedback(308); return; }
      } else {
        profile.proxy = CompactPeerId(std::string(view.get_proxy()));
      }
    }
    const auto configured = wake_.Configure(server, id, client_id_, profile, trusted_devices_.get());
    if (configured != wol::WakeManager::State::Idle) {
      view.set_feedback(configured == wol::WakeManager::State::Failed ? 2 : WakeFeedback(configured));
      return;
    }
    if (action != "wake" || view.get_relay()) { view.set_opened(false); return; }
    if (!lan) {
      device_presence_cache_.Forget(id);
      need_to_send_recent_connections_ = true;
    }
    wake_.Start(server, id, client_id_, lan ? recent.lan.address : "", recent.lan.port,
                trusted_devices_.get(), [this](const auto& j) { return SendWakeSignal(j); });
    view.set_busy(wake_.Busy());
    view.set_feedback(WakeFeedback(wake_.Status()));
  });
}

void GuiApplication::TickWake() {
#ifdef _WIN32
  if (wake_.RefreshAdapter()) {
    if (managed_host_frontend_ && local_host_) SendLocalHostHello();
    RefreshHostCapabilities();
  }
#endif
  const auto server = config_center_->ActiveServer().Key();
  wake_.Tick(server, client_id_, !server_switching_ && IdConnectionsAllowed() &&
      signal_connected_ && HasRegistration(), trusted_devices_.get(),
      [this](const auto& j) { return SendWakeSignal(j); },
      [this](const auto& id) { return device_presence_cache_.IsOnline(id); });
  auto& view = ui_->main->global<ui::WakeUi>();
  if (!view.get_busy()) return;
  if (wake_.Busy() && !view.get_lan() && std::chrono::steady_clock::now() >= ui_->wake_refresh) {
    need_to_send_recent_connections_ = true;
    ui_->wake_refresh = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  }
  const int feedback = WakeFeedback(wake_.Status());
  if (view.get_feedback() != feedback) view.set_feedback(feedback);
  if (!wake_.Busy()) view.set_busy(false);
}

void GuiApplication::BindTrustedDeviceCallbacks(bool gallery_window) {
  const auto main = ui_->Window(gallery_window);
  main->on_trust_action([this, main, gallery_window](
      slint::SharedString action, slint::SharedString id, slint::SharedString key) {
    const auto message = [this](const char* text) {
      return UiText(localization::Literal(text, localization_language_index_));
    };
    const bool copying = action == "copy";
    if (main->get_trust_update_pending() && !copying && action != "open" && action != "close")
      return;
    const auto set_error = [&](const char* text) {
      if (copying) main->set_trust_copy_error(message(text));
      else main->set_trusted_devices_error(message(text));
    };
    if (copying || action == "open" || action == "close") {
      main->set_trust_copy_error("");
      main->set_trust_copy_notice("");
    }
    if (!copying) {
      main->set_trusted_devices_error("");
      main->set_trusted_devices_notice("");
    }
    if (action == "open" || action == "close") {
#ifdef _WIN32
      // Cancel an unsent command and discard late feedback for this dialog.
      // A sent change will still arrive through the normal host snapshot.
      if (action == "close" && host_trust_update_ && host_trust_update_->gallery == gallery_window) {
        host_trust_update_.reset();
        for (auto& window : {ui_->main, ui_->wall}) window->set_trust_update_pending(false);
      }
#endif
      main->set_trust_pairing_input("");
      SyncTrustedDevices();
      return;
    }
    if (!trusted_devices_) {
      set_error("无法读取设备身份或可信列表，请修复后再启用。");
      return;
    }
    if (action == "edit") return;
    try {
      if (copying) {
        const auto text = trusted_devices_->PairingInfo(client_id_, GetHostName());
        if (SDL_SetClipboardText(text.c_str()))
          main->set_trust_copy_notice(message("配对信息已复制。"));
        else set_error("无法访问剪贴板，请重试。");
        return;
      }
      const bool importing = action == "import";
      std::optional<TrustedDevices::Device> device;
      if (importing) {
        const auto input = std::string(main->get_trust_pairing_input());
        if (input.empty()) return;
        device = TrustedDevices::ParsePairingInfo(input);
        if (!device) {
          set_error("配对信息无效，请从控制端重新复制。");
          return;
        }
      } else if (action == "add") {
        const auto controller = std::string(id);
        if (IsAuthorizedController(controller)) device = VerifiedController(controller);
        if (!device || device->public_key != std::string(key)) {
          set_error("对等连接已断开");
          return;
        }
      } else if (action != "remove") return;
#ifdef _WIN32
      if (managed_host_frontend_) {
        nlohmann::json command = device
            ? nlohmann::json{{"op", "trust_add"}, {"key", device->public_key},
                             {"name", device->name}, {"device", device->device_id}}
            : nlohmann::json{{"op", "trust_remove"}, {"key", std::string(key)}};
        command["request"] = ++next_trust_request_;
        host_trust_update_ = HostTrustUpdate{std::move(command),
            action == "add" ? std::string(id) : std::string{}, gallery_window, importing,
            GetTickCount64() + 5000};
        for (auto& window : {ui_->main, ui_->wall}) window->set_trust_update_pending(true);
        main->set_trusted_devices_notice(message("正在等待后台宿主确认设置"));
        return;
      }
#endif
      FinishTrustUpdate(gallery_window, importing,
          device ? AddTrustedDevice(*device) : RemoveTrustedDevice(std::string(key)));
    } catch (const std::exception&) {
      set_error(copying ? "无法复制配对信息，请重试。"
                        : "无法更新可信设备，请检查列表容量和存储权限后重试。");
    }
    SyncTrustedDevices();
  });
}

void GuiApplication::FinishTrustUpdate(bool gallery, bool importing, TrustUpdateResult result) {
  auto& main = ui_->Window(gallery);
  main->set_trusted_devices_notice("");
  const auto message = [this](const char* text) {
    return UiText(localization::Literal(text, localization_language_index_));
  };
  if (result == TrustUpdateResult::Disconnected) {
    main->set_trusted_devices_error(message("对等连接已断开"));
  } else if (result == TrustUpdateResult::OtherSession) {
    main->set_trusted_devices_error(UiText(localization::host_other_session[localization_language_index_]));
  } else if (result == TrustUpdateResult::Unconfirmed) {
    main->set_trusted_devices_error(message("未能确认可信设备更新。请检查 CrossDesk 后台服务和可信列表后重试。"));
  } else if (result == TrustUpdateResult::SyncError) {
    main->set_trusted_devices_error(message("可信列表已更改，但同步失败。请检查存储权限后重试。"));
  } else if (result == TrustUpdateResult::StorageError) {
    main->set_trusted_devices_error(message("无法更新可信设备，请检查列表容量和存储权限后重试。"));
  } else if (importing) {
    main->set_trusted_devices_notice(message(result == TrustUpdateResult::Existing
        ? "已在可信列表中" : "已加入可信设备。"));
    main->set_trust_pairing_input("");
  }
}

#ifdef _WIN32
void GuiApplication::TickHostTrustUpdate() {
  if (!host_trust_update_) return;
  auto& pending = *host_trust_update_;
  const auto now = GetTickCount64();
  const bool connected = local_host_ && local_host_->Connected();
  if (now >= pending.deadline || (pending.generation &&
      (!connected || pending.generation != local_host_->Generation()))) {
    LOG_WARN("Trusted device update unconfirmed: sent={}, host_connected={}",
             pending.generation != 0, connected);
    FinishHostTrustUpdate(TrustUpdateResult::Unconfirmed);
    return;
  }
  // Retry only until queued. Never replay a possibly committed change after
  // a disconnect, even if the GUI attaches to a new host immediately.
  if (pending.generation || now < pending.retry_at) return;
  if (!connected) {
    if (service_host_in_other_session_) FinishHostTrustUpdate(TrustUpdateResult::OtherSession);
    return;
  }
  const auto generation = local_host_->Generation();
  if (!generation) return;
  // A live candidate may have disconnected or changed while the pipe was busy.
  if (!pending.controller.empty()) {
    const auto device = VerifiedController(pending.controller);
    if (!device || device->public_key != pending.command.at("key").get_ref<const std::string&>() ||
        !IsAuthorizedController(pending.controller)) {
      FinishHostTrustUpdate(TrustUpdateResult::Disconnected);
      return;
    }
  }
  if (local_host_->Send(pending.command, generation)) {
    pending.generation = generation;
    pending.deadline = now + 10000;
  } else {
    pending.retry_at = now + 250;
  }
}

void GuiApplication::FinishHostTrustUpdate(TrustUpdateResult result) {
  const auto& pending = *host_trust_update_;
  for (auto& window : {ui_->main, ui_->wall}) window->set_trust_update_pending(false);
  FinishTrustUpdate(pending.gallery, pending.importing, result);
  host_trust_update_.reset();
}
#endif

void GuiApplication::SyncTrustedDevices() {
  if (!ui_->main->get_trusted_devices_open() && !ui_->wall->get_trusted_devices_open()) return;
  std::vector<ui::TrustedDeviceEntry> saved, candidates;
  if (trusted_devices_) {
    for (const auto& device : trusted_devices_->List()) saved.push_back(TrustRow(device));
    for (const auto& id : ConnectedControllers())
      if (const auto device = VerifiedController(id);
          device && !trusted_devices_->Contains(device->public_key))
        candidates.push_back(TrustRow(*device, id));
  }
  std::sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) {
    return std::string(a.remote_id) < std::string(b.remote_id);
  });
  std::string signature = trusted_devices_ ? "ready" : "unavailable";
  for (const auto* rows : {&saved, &candidates}) {
    signature += "|";
    for (const auto& device : *rows)
      signature += std::string(device.remote_id) + '\0' + std::string(device.public_key) + '\0' +
          std::string(device.display_name) + '\0' + std::string(device.device_id) + '\0';
  }
  if (signature != ui_->trusted_device_signature) {
    // Tick runs frequently. Hash keys and update Slint only when the rows change.
    for (auto* rows : {&saved, &candidates})
      for (auto& device : *rows)
        device.fingerprint = TrustFingerprint(TrustedDevices::Fingerprint(std::string(device.public_key)));
    ui_->trusted_device_model->set_vector(std::move(saved));
    ui_->trust_candidate_model->set_vector(std::move(candidates));
    ui_->trusted_device_signature = std::move(signature);
    const auto fingerprint = TrustFingerprint(trusted_devices_ ? trusted_devices_->Fingerprint() : "");
    for (auto& window : {ui_->main, ui_->wall}) {
      window->set_trusted_devices(ui_->trusted_device_model);
      window->set_trust_candidates(ui_->trust_candidate_model);
      window->set_device_fingerprint(fingerprint);
    }
  }
  if (!trusted_devices_) {
    for (auto& window : {ui_->main, ui_->wall})
      window->set_trusted_devices_error(UiText(localization::Literal(
          "无法读取设备身份或可信列表，请修复后再启用。", localization_language_index_)));
  }
}

void GuiApplication::SyncIncomingControllers() {
  if (!incoming_controllers_changed_.exchange(false)) return;
  std::vector<ui::ControllerEntry> controllers;
  {
    std::shared_lock lock(connection_status_mutex_);
    controllers.reserve(connection_status_.size());
    for (const auto& [id, status] : connection_status_) {
      if (status != MiniRtcConnectionConnected) continue;
      const auto host = controller_hosts_.find(id);
      const std::string name =
          host != controller_hosts_.end() && !host->second.name.empty()
              ? host->second.name : id;
      controllers.push_back({UiText(id), UiText(name), false});
    }
  }
#if defined(__linux__) && !defined(__OHOS__)
  for (const auto& id : x11_controllers_)
    controllers.push_back({UiText(id), UiText(id), true});
#endif
  // Stable ordering and model identity preserve radio selection, hover and
  // scrolling while the 16 ms UI timer reconciles asynchronous peer events.
  std::sort(controllers.begin(), controllers.end(), [](const auto& a, const auto& b) {
    return std::string(a.remote_id) < std::string(b.remote_id);
  });
  std::vector<std::string> ids;
  ids.reserve(controllers.size());
  for (const auto& controller : controllers) ids.emplace_back(controller.remote_id);
  if (ids != ui_->controller_ids) ui_->main->set_confirming_disconnect(false);
  if (ids.empty()) ui_->main->set_controller_panel_open(false);
  ui_->controller_ids = std::move(ids);
  ui::UpdateModelRows(*ui_->controller_model, std::move(controllers));
  const int selected = server_window_state::ReconcileSelectedController(
      ui_->controller_ids, &selected_server_remote_id_);
  ui_->main->set_selected_controller(selected);
}

void GuiApplication::CancelFileTransfer(uint32_t file_id) {
  using Status = RemoteSession::FileTransferStatus;
  const auto found = ui_->transfer_notifications.find(file_id);
  if (found == ui_->transfer_notifications.end()) return;
  auto& info = found->second.info;
  if (info.receiving || (info.status != Status::Queued && info.status != Status::Sending))
    return;
  // DeskHub tasks waiting for a concurrency slot have no sender yet.
  for (auto& operation : ui_->batch_operations) {
    if (operation.file_id == file_id &&
        operation.state == SlintUi::BatchOperation::State::Queued) {
      operation.state = SlintUi::BatchOperation::State::Finished;
      info.status = Status::Cancelled;
      info.rates = {};
      return;
    }
  }
  if (transfers_.CancelSend(file_id)) {
    info.status = Status::Cancelling;
    info.rates = {};
  }
}

std::string GuiApplication::SessionDisplayName(const std::string& remote) {
  Thumbnail::RecentConnection device{};
  device.remote_id = remote;
  if (const auto props = FindRemoteSession(remote)) {
    device.remote_id = props->DeviceRecordId();
    std::lock_guard lock(props->remote_version_mutex_);
    device.remote_host_name = props->remote_host_name_;
  } else {
    std::shared_lock lock(connection_status_mutex_);
    if (const auto host = controller_hosts_.find(remote);
        host != controller_hosts_.end())
      device.remote_host_name = host->second.name;
  }
  if (device.remote_host_name.empty() || device.remote_host_name == "unknown") {
    for (const auto& [_, recent] : recent_connections_) {
      if (recent.remote_id == device.remote_id) {
        device.remote_host_name = recent.remote_host_name;
        break;
      }
    }
  }
  const auto name = settings_.RecentConnectionDisplayName(device);
  // Keep transport IDs out of the header while peer information is arriving.
  return name == device.remote_id ? std::string{} : name;
}

bool GuiApplication::HasPendingFiles(const std::string& remote) {
  using Status = RemoteSession::FileTransferStatus;
  for (const auto& task : transfers_.TransferTasks(remote)) {
    if (task.Transferring() || task.status == Status::Queued || task.status == Status::Cancelling)
      return true;
  }
  return false;
}

void GuiApplication::RequestFileTransfer(const std::string& device, bool gallery) {
  if (exit_ || server_switching_ || device.empty()) return;
  auto& window = ui_->Window(gallery);
  const auto warn = [&](const char* message) {
    window->set_offline_warning(UiText(localization::Literal(message, localization_language_index_)));
  };
  const auto existing = FindRemoteSession(device);
  if (existing && !existing->closing_) {
    if (existing->view_only_) return warn("当前处于仅观看模式");
    if (existing->recovery_from_) return warn("该设备正在连接，请稍候");
    const auto status = existing->connection_status_.load();
    if (existing->connection_established_ || status == MiniRtcConnectionConnecting ||
        status == MiniRtcConnectionGathering || existing->connection_auth_.Get().password_required) {
      existing->open_files_pending_ = true;
      if (existing->connection_auth_.Get().password_required) {
        ui_->gallery_auth_id = gallery ? existing->remote_id_ : "";
        connection_dialog_target_ = existing->remote_id_;
        show_connection_status_window_ = true;
      }
      return;
    }
  }
  if (!gallery && window->get_connect_view_only()) return warn("当前处于仅观看模式");
  power_.Cancel(device, true);
  if (Thumbnail::IsLanRecordId(device)) {
    if (!LanAvailable()) return warn("IP 连接未就绪");
    if (gallery) {
      const auto it = ui_->gallery.lan_endpoints.find(device);
      if (it != ui_->gallery.lan_endpoints.end()) {
        window->invoke_request_lan_files(UiText(it->second));
        return;
      }
    }
    for (const auto& [_, recent] : recent_connections_) {
      if (recent.remote_id == device && !recent.lan.address.empty()) {
        window->invoke_request_lan_files(
            UiText(lan::FormatEndpoint(recent.lan.address, recent.lan.port)));
        return;
      }
    }
    return warn("文件传输暂不可用，请稍后重试。");
  }
  if (!IdConnectionsAllowed()) {
    window->set_offline_warning(UiText(localization::ip_only_id_disabled[localization_language_index_]));
    return;
  }
#if defined(__linux__) && !defined(__OHOS__)
  if (x11_desktop_) {
    window->set_offline_warning(UiText(localization::x11_login_id_busy[localization_language_index_]));
    return;
  }
#endif
  const auto id = CompactPeerId(device);
  if (!gallery::Workspace::ValidId(id)) return warn("请输入有效的 9 位设备 ID");
  if (!HasRegistration()) return warn("尚未连接服务器，请稍后重试");
  // This is an interactive request, including when the button belongs to the
  // wall. Its lifetime belongs to the file window, never the preview queue.
  ui_->gallery_auth_id = gallery ? id : "";
  ConnectTo(id, "", false, gallery, {.load_saved_password = true,
      .purpose = RemoteSession::SessionPurpose::FileTransfer});
}

void GuiApplication::SyncFileSessions() {
  std::vector<std::shared_ptr<RemoteSession>> sessions;
  {
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [_, session] : remote_sessions_)
      if (!session->closing_ && (session->open_files_pending_ || session->FilesOnly()))
        sessions.push_back(session);
  }
  const auto now = std::chrono::steady_clock::now();
  for (const auto& session : sessions) {
    const auto& id = session->remote_id_;
    if (!session->connection_established_ || session->connection_status_ != MiniRtcConnectionConnected) {
      if (session->was_connected_ && session->FilesOnly() && FindRemoteSession(id) == session)
        DisconnectSession(id);
      continue;
    }
    if (session->open_files_pending_) {
      if (FindRemoteSession(id) != session) continue;
      if (session->view_only_ || session->recovery_from_) {
        session->open_files_pending_ = false;
        continue;
      }
      bool received = false;
      {
        std::lock_guard lock(session->remote_version_mutex_);
        received = session->remote_host_info_received_;
      }
      if (!received) {
        if (session->file_capability_deadline_ == std::chrono::steady_clock::time_point{})
          session->file_capability_deadline_ = now + 10s;
        if (now < session->file_capability_deadline_) continue;
      }
      if (ui_->file_dialog_open || ui_->main->get_lan_open() || ui_->wall->get_lan_open()) continue;
      session->open_files_pending_ = false;
      session->file_capability_deadline_ = {};
      if (session->FilesOnly() && (!received || !transfers_.BrowserSupported(id))) {
        ui_->Window(ui_->wall->window().is_visible())->set_offline_warning(
            UiText(localization::Literal("文件传输暂不可用，请稍后重试。", localization_language_index_)));
        DisconnectSession(id);
        continue;
      }
      OpenFileManager(id);
    }
    if (!session->FilesOnly()) continue;
    const auto browser = ui_->file_browsers.find(id);
    if (browser != ui_->file_browsers.end() && browser->second->Open()) continue;
    if (FindRemoteSession(id) == session) DisconnectSession(id);
  }
}

void GuiApplication::OpenFileManager(const std::string& remote, bool expand_tasks) {
  const auto session = FindRemoteSession(remote);
  if (session) session->open_files_pending_ = false;
  if (!transfers_.OpenBrowser(remote)) return;
  if (!transfers_.BrowserSupported(remote)) {
    // Host information from older clients omits the capability. Use their
    // existing file protocol and picker directly, without a directory RPC.
    const auto generation = transfers_.browser().Generation(remote);
    OpenFileDialog(std::string(localization::select_file[localization_language_index_]),
        [this, remote, generation](std::string path) {
          if (path.empty() || !transfers_.BrowserConnected(remote) ||
              transfers_.browser().Generation(remote) != generation) return;
          const auto props = FindRemoteSession(remote);
          transfers_.ProcessSelectedFile(path, props,
              props ? props->file_label_ : file_label_, remote);
        });
    return;
  }
  auto& browser = ui_->file_browsers[remote];
  if (browser && !browser->Tick()) browser.reset();
  if (!browser) {
    const bool controller = session != nullptr;
    browser = std::make_unique<FileBrowserWindow>(transfers_, remote, controller,
        localization_language_index_);
    if (controller ? session->FilesOnly() : IsFileController(remote)) {
      browser->SetStandaloneCloseHandler(
          [this] { return config_center_->ConfirmFileTransferClose(); },
          [this, remote, controller, weak = std::weak_ptr<RemoteSession>(session)](bool dont_ask_again) {
            if (controller) {
              const auto current = weak.lock();
              if (!current || current->closing_ || FindRemoteSession(remote) != current) return;
              DisconnectSession(remote);
            } else {
              if (!IsFileController(remote)) return;
              const auto events = ControllerEvents(remote);
              if (!events) return;
              // Incoming ID sessions share a handler. Stop just this peer while it disconnects.
              transfers_.Cancel(events.get(), remote);
              CloseServerController(remote);
            }
            if (!dont_ask_again) return;
            if (config_center_->SetConfirmFileTransferClose(false) != 0) {
              LOG_ERROR("Failed to save file transfer close preference");
              return;
            }
            ui_->main->set_confirm_file_transfer_close(false);
            ui_->wall->set_confirm_file_transfer_close(false);
          });
    }
    browser->SetTheme(config_center_->GetThemePreference());
  }
  browser->SetPeerName(SessionDisplayName(remote));
  browser->Show(expand_tasks);
  ui_->next_transfer_sync = {};
  SyncFileTransferNotifications();
}

void GuiApplication::SyncClipboardNotification() {
  using Status = file_transfer::ReceiveStatus;
  const auto snapshot = clipboard_.NotificationSnapshot();
  const auto hide = [this] {
    if (ui_->clipboard_notification) (*ui_->clipboard_notification)->hide();
    ui_->clipboard_notification.reset();
    ui_->clipboard_notification_id = 0;
    ui_->clipboard_notification_display = 0;
  };
  if (!snapshot) { hide(); return; }
  const auto& progress = snapshot->transfer;
  const bool active = progress.status == Status::Receiving;
  const bool completed = progress.status == Status::Completed;
  const bool failed = progress.status == Status::Failed;
  using OfferError = Clipboard::FileOfferError;
  const bool unavailable = snapshot->paste_failed || snapshot->offer_error != OfferError::NoError;
  const auto now = std::chrono::steady_clock::now();
  if (!active && now - snapshot->updated > (failed ? 6s : 3s)) {
    clipboard_.DismissNotification(snapshot->id); hide(); return;
  }
  if (ui_->clipboard_notification_id != snapshot->id) {
    hide();
    // Avoid flashing a progress window for tiny selections; they go straight
    // to the short completion confirmation on the receiving computer.
    if (active && now - snapshot->started < 250ms) return;
    ui_->clipboard_notification.emplace(ui::ClipboardFileNotification::create());
    ui_->clipboard_notification_id = snapshot->id;
    auto& component = *ui_->clipboard_notification;
    ui_theme::Apply(component, config_center_->GetThemePreference());
    RegisterFontAwesome(component->window());
    const auto action = [this, id = snapshot->id] {
      const auto current = clipboard_.NotificationSnapshot();
      if (!current || current->id != id) return;
      if (current->transfer.status == Status::Receiving) clipboard_.CancelFileReceive(id);
      else clipboard_.DismissNotification(id);
    };
    component->on_action_requested(action);
    component->window().on_close_requested([action] {
      action(); return slint::CloseRequestResponse::KeepWindowShown;
    });
    if (CanUseGlobalPointerPosition()) {
      float x = 0, y = 0;
      SDL_GetGlobalMouseState(&x, &y);
      const SDL_Point point{static_cast<int>(std::lround(x)), static_cast<int>(std::lround(y))};
      ui_->clipboard_notification_display = SDL_GetDisplayForPoint(&point);
    }
  }
  auto& component = *ui_->clipboard_notification;
  const auto text = [this](const char* key) {
    return UiText(localization::Literal(key, localization_language_index_));
  };
  component->set_unavailable(unavailable);
  if (snapshot->paste_failed) {
    component->set_heading(text("剪贴板文件粘贴失败"));
    component->set_detail(UiText(progress.name));
    component->set_summary(text("可使用文件传输窗口发送文件。"));
  } else if (unavailable) {
    const bool fuse_error = snapshot->offer_error == OfferError::UnavailableRuntime ||
                            snapshot->offer_error == OfferError::MountFailed;
    component->set_heading(text("文件粘贴暂不可用"));
    component->set_detail(fuse_error ? text("请检查 FUSE 安装和挂载权限。")
                                     : text("剪贴板文件接收失败"));
    component->set_summary(text("可使用文件传输窗口发送文件。"));
  } else {
    component->set_heading(text(active ? "正在接收剪贴板文件" : completed ? "剪贴板文件接收完成"
                                  : failed ? "剪贴板文件接收失败" : "已取消文件接收"));
    component->set_detail(UiText(progress.name));
    auto count = localization::Literal("{0} / {1} 个文件", localization_language_index_);
    for (const auto& [key, value] : {std::pair{"{0}", std::to_string(progress.completed_files)},
                                    std::pair{"{1}", std::to_string(progress.files)}})
      if (const auto pos = count.find(key); pos != std::string::npos) count.replace(pos, 3, value);
    component->set_summary(UiText(count + " · " + FormatFileSize(progress.received) +
                                  " / " + FormatFileSize(progress.total)));
  }
  const float fraction = completed ? 1.0f : progress.total
      ? static_cast<float>(static_cast<double>(progress.received) / progress.total)
      : progress.files ? static_cast<float>(progress.completed_files) / progress.files : 0.0f;
  component->set_progress(std::clamp(fraction, 0.0f, 1.0f));
  component->set_active(active); component->set_completed(completed); component->set_failed(failed);
  component->set_action_label(active ? UiText(localization::cancel[localization_language_index_])
                                     : text("关闭"));
  SDL_Rect bounds{};
  if (!SDL_GetDisplayUsableBounds(ui_->clipboard_notification_display, &bounds)) {
    ui_->clipboard_notification_display = SDL_GetPrimaryDisplay();
    if (!SDL_GetDisplayUsableBounds(ui_->clipboard_notification_display, &bounds)) return;
  }
#if defined(__APPLE__)
  const float scale = 1;
#else
  const float scale = std::max(0.01f, SDL_GetDisplayContentScale(ui_->clipboard_notification_display));
#endif
  auto& window = component->window();
  const float width = std::min(344.0f, std::max(1.0f, bounds.w / scale - 32));
  const float window_scale = std::max(0.01f, window.scale_factor());
  const auto size = window.size();
  if (std::abs(size.width / window_scale - width) > 0.5f ||
      std::abs(size.height / window_scale - 112) > 0.5f)
    window.set_size(slint::LogicalSize({width, 112}));
  if (CanUseGlobalPointerPosition()) {
    const float x = bounds.x / scale + std::max(0.0f, bounds.w / scale - width - 16);
    const float y = bounds.y / scale + std::max(0.0f, bounds.h / scale - 128);
#if defined(__APPLE__)
    const auto position = window.position();
    if (std::abs(position.x / window_scale - x) > 0.5f ||
        std::abs(position.y / window_scale - y) > 0.5f)
      window.set_position(slint::LogicalPosition({x, y}));
#else
    const slint::PhysicalPosition target({static_cast<int32_t>(std::lround(x * scale)),
                                         static_cast<int32_t>(std::lround(y * scale))});
    const auto position = window.position();
    if (position.x != target.x || position.y != target.y) window.set_position(target);
#endif
  }
  if (window.is_visible() || !NativeWindowReady(window)) return;
#if _WIN32
  const auto configure = [&] {
    if (const HWND hwnd = window.win32_hwnd()) {
      SetWindowLongPtr(hwnd, GWL_EXSTYLE,
          (GetWindowLongPtr(hwnd, GWL_EXSTYLE) | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE) & ~WS_EX_APPWINDOW);
      SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
          SWP_NOMOVE | SWP_NOSIZE | SWP_FRAMECHANGED | SWP_NOACTIVATE);
    }
  };
  configure();
#endif
#if defined(__APPLE__)
  ShowFileTransferNotification(window.appkit_view(), [&window] { window.show(); });
#else
  component->show();
#endif
#if _WIN32
  configure();
#endif
}

void GuiApplication::SyncFileTransferNotifications() {
  using Status = RemoteSession::FileTransferStatus;
  using namespace transfer_notification;
  const auto now = std::chrono::steady_clock::now();
  if (now < ui_->next_transfer_sync) return;
  ui_->next_transfer_sync = now + std::chrono::milliseconds(150);
  std::set<uint32_t> live;
  ui_->transfers_pending = false;
  for (auto& info : transfers_.TransferTasks()) {
    // Include hidden tasks and individual files within a batch.
    if (info.status != Status::Completed && info.status != Status::Failed &&
        info.status != Status::Cancelled) ui_->transfers_pending = true;
    if (info.parent_id || !info.notify_locally) continue;
    live.insert(info.file_id);
    ui_->transfer_notifications[info.file_id].info = std::move(info);
  }
  for (const auto& operation : ui_->batch_operations)
    if (operation.file_id && operation.state != SlintUi::BatchOperation::State::Finished)
      live.insert(operation.file_id);

  auto& ids = ui_->visible_transfer_ids;
  ids.clear();
  uint64_t bytes = 0, total = 0;
  double rate = 0;
  RemainingTime remaining;
  size_t active = 0;
  FileTransferState::FileCounts totals;
  bool receiver_at_limit = false;
  ui_->transfer_details_peer.clear();
  std::erase_if(ui_->transfer_notifications, [&](const auto& item) {
    const auto& notification = item.second;
    return !live.count(item.first) && (notification.info.batch ||
        notification.presentation.dismissed || notification.presentation.result_seen);
  });
  for (auto& [id, notification] : ui_->transfer_notifications) {
    auto& info = notification.info;
    if (!live.count(id) && info.status != Status::Completed &&
        info.status != Status::Failed && info.status != Status::Cancelled)
      info.status = Status::Failed;
    const auto browser = ui_->file_browsers.find(info.remote_id);
    const bool in_browser = browser != ui_->file_browsers.end() && browser->second->PresentsTransfers();
    const bool presented = in_browser && browser->second->PresentsResult(id, info.status);
    if (!notification.presentation.ShowNotification(in_browser, presented)) continue;
    if (info.status == Status::Completed) {
      if (notification.completed_at == std::chrono::steady_clock::time_point{})
        notification.completed_at = now;
      if (now - notification.completed_at >= std::chrono::seconds(4)) {
        notification.presentation.dismissed = true;
        continue;
      }
    }
    ids.push_back(id);
    receiver_at_limit |= info.receiver_at_limit;
    info.CountFiles(totals);
    if (info.status != Status::Failed && info.status != Status::Cancelled && info.status != Status::Completed)
      ++active;
    total += info.file_size;
    bytes += info.sent_bytes;
    if (info.Transferring()) {
      rate += info.rates.current_bps;
      remaining.Add(info.remote_id, info.receiving, info.RemainingBytes(), info.rates);
    } else if (info.status == Status::Queued) {
      remaining.Add(info.remote_id, info.receiving, info.RemainingBytes());
    }
    if (ui_->transfer_details_peer.empty() && transfers_.BrowserSupported(info.remote_id) &&
        transfers_.BrowserConnected(info.remote_id))
      ui_->transfer_details_peer = info.remote_id;
  }
  if (ids.empty()) {
    if (ui_->transfer_window && (*ui_->transfer_window)->window().is_visible())
      (*ui_->transfer_window)->hide();
    ui_->transfer_display = 0;
    return;
  }
  const auto& first = ui_->transfer_notifications.at(ids.front()).info;
  if (!ui_->transfer_display) {
    const auto* view = FindStreamView(first.remote_id);
    const auto& anchor = view && view->Visible()
        ? view->window->window()
        : ui_->gallery_shown ? ui_->wall->window() : ui_->main->window();
    ui_->transfer_display = window_work_area::DisplayOf(anchor);
  }
  SDL_Rect bounds{};
  if (!SDL_GetDisplayUsableBounds(ui_->transfer_display, &bounds)) {
    ui_->transfer_display = SDL_GetPrimaryDisplay();
    if (!SDL_GetDisplayUsableBounds(ui_->transfer_display, &bounds)) return;
  }
#if defined(__APPLE__)
  const float desktop_scale = 1;
#else
  const float desktop_scale = std::max(0.01f, SDL_GetDisplayContentScale(ui_->transfer_display));
#endif
  const float screen_x = bounds.x / desktop_scale;
  const float screen_y = bounds.y / desktop_scale;
  const float screen_width = bounds.w / desktop_scale;
  const bool clipboard_visible = ui_->clipboard_notification &&
      (*ui_->clipboard_notification)->window().is_visible() &&
      ui_->clipboard_notification_display == ui_->transfer_display;
  const float screen_height = bounds.h / desktop_scale - (clipboard_visible ? 122.0f : 0.0f);
  const auto layout = Fit(screen_width, screen_height);
  const bool created = !ui_->transfer_window;
  if (created) {
    ui_->transfer_window.emplace(ui::FileTransferNotification::create());
    auto& window = *ui_->transfer_window;
    ui_theme::Apply(window, config_center_->GetThemePreference());
    RegisterFontAwesome(window->window());
    const auto dismiss = [this] {
      for (const auto id : ui_->visible_transfer_ids)
        ui_->transfer_notifications.at(id).presentation.dismissed = true;
      (*ui_->transfer_window)->hide();
    };
    window->on_dismissed(dismiss);
    window->on_open_requested([this] {
      const auto peer = ui_->transfer_details_peer;
      if (!peer.empty()) OpenFileManager(peer, true);
    });
    window->on_cancel_requested([this] {
      if (ui_->visible_transfer_ids.size() == 1) CancelFileTransfer(ui_->visible_transfer_ids.front());
    });
    window->window().on_close_requested([dismiss] {
      dismiss();
      return slint::CloseRequestResponse::KeepWindowShown;
    });
  }
  auto& component = *ui_->transfer_window;
  const bool completed = !active && !totals.failed && !totals.cancelled;
  ui::FileTransferEntry entry;
  auto count = localization::Literal("{0} / {1} 个文件", localization_language_index_);
  for (const auto& [key, value] : {std::pair{"{0}", totals.completed}, std::pair{"{1}", totals.files}})
    if (const auto pos = count.find(key); pos != std::string::npos) count.replace(pos, 3, std::to_string(value));
  entry.name = UiText(first.file_name + (ids.size() > 1 ? " +" + std::to_string(ids.size() - 1) : ""));
  auto status = count;
  if (ids.size() == 1 && first.status == Status::Queued)
    status = totals.waiting ? FormatQueuedFiles(totals.waiting, localization_language_index_)
                            : localization::Literal("正在准备", localization_language_index_);
  else if (totals.waiting)
    status += " · " + FormatQueuedFiles(totals.waiting, localization_language_index_);
  if (totals.failed) status += " · " + std::to_string(totals.failed) + " " + localization::failed[localization_language_index_];
  if (totals.cancelled) status += " · " + std::to_string(totals.cancelled) + " " + localization::cancelled[localization_language_index_];
  entry.status = UiText(status);
  entry.progress = completed ? 1.f : total ? std::clamp(float(bytes) / total, 0.f, 1.f) : 0.f;
  if (totals.transferring) {
    entry.speed = UiText(FormatTransferRate(rate));
    entry.remaining_time = UiText(FormatTransferRemaining(remaining.Seconds(), localization_language_index_));
  }
  entry.size = UiText(FormatFileSize(bytes) + " / " + FormatFileSize(total));
  component->set_entry(entry);
  component->set_failure_reason(receiver_at_limit
      ? UiText(localization::file_receive_limit_reached[localization_language_index_])
      : slint::SharedString{});
  auto device = ids.size() == 1 ? first.remote_id : ui_->transfer_details_peer;
  if (!device.empty()) {
    const auto name = SessionDisplayName(device);
    if (!name.empty()) device = name;
  }
  component->set_remote_id(UiText(device));
  component->set_heading(UiText(localization::file_transfer_progress[localization_language_index_]));
  component->set_transferring(active > 0);
  component->set_completed(completed);
  component->set_failed(totals.failed > 0);
  component->set_cancelled(totals.cancelled && !active);
  component->set_can_open(!ui_->transfer_details_peer.empty());
  component->set_can_cancel(ids.size() == 1 && !first.batch && !first.receiving &&
      (first.status == Status::Queued || first.status == Status::Sending));
  component->set_cancel_text(UiText(localization::cancel[localization_language_index_]));
  auto& window = component->window();
  const auto size = window.size();
  const float scale = std::max(window.scale_factor(), 0.01f);
  if (created || std::abs(size.width / scale - layout.width) > 0.5f ||
      std::abs(size.height / scale - layout.height) > 0.5f) {
    window.set_size(slint::LogicalSize({layout.width, layout.height}));
  }
  const auto position = Place(layout, screen_x, screen_y, screen_width, screen_height, 0);
  if (CanUseGlobalPointerPosition()) {
    const auto current = window.position();
#if defined(__APPLE__)
    if (created || std::abs(current.x / scale - position.x) > 0.5f ||
        std::abs(current.y / scale - position.y) > 0.5f)
      window.set_position(slint::LogicalPosition({position.x, position.y}));
#else
    const auto x = static_cast<int32_t>(std::lround(position.x * desktop_scale));
    const auto y = static_cast<int32_t>(std::lround(position.y * desktop_scale));
    if (created || current.x != x || current.y != y)
      window.set_position(slint::PhysicalPosition({x, y}));
#endif
  }
  if (!window.is_visible()) {
    // Wait until native placement and focus restoration can be synchronous.
    if (!NativeWindowReady(window)) return;
#if _WIN32
    // Tool windows stay out of Alt-Tab and must not interrupt remote input.
    const auto configure = [&] {
      const HWND hwnd = window.win32_hwnd();
      if (!hwnd) return;
      SetWindowLongPtr(hwnd, GWL_EXSTYLE,
          (GetWindowLongPtr(hwnd, GWL_EXSTYLE) | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE) & ~WS_EX_APPWINDOW);
      SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
          SWP_NOMOVE | SWP_NOSIZE | SWP_FRAMECHANGED | SWP_NOACTIVATE);
    };
    configure();
#endif
#if defined(__APPLE__)
    ShowFileTransferNotification(window.appkit_view(), [&window] { window.show(); });
#else
    component->show();
#endif
#if _WIN32
    configure();
#endif
  }

}

namespace {
int ServerIndex(const std::vector<SignalServer>& servers, const std::string& key) {
  for (size_t i = 0; i < servers.size(); ++i)
    if (servers[i].Key() == key) return static_cast<int>(i);
  return -1;
}

std::vector<SignalServer> ServerOptions(const ConfigCenter& config) {
  auto servers = config.SavedServers();
  servers.insert(servers.begin(), SignalServer{});
  const auto active = config.ActiveServer();
  if (ServerIndex(servers, active.Key()) < 0) servers.push_back(active);
  return servers;
}

auto ServerLabels(const std::vector<SignalServer>& servers, int language) {
  auto model = std::make_shared<slint::VectorModel<slint::SharedString>>();
  for (const auto& server : servers) {
    std::string label = server.Public() ? localization::server_public[language] : server.Key();
    if (!server.name.empty()) label = server.name + " · " + label;
    model->push_back(UiText(label));
  }
  return model;
}
}  // namespace

void GuiApplication::ResetServerDraft(bool gallery) {
  server_draft_dirty_[gallery] = false;
  draft_server_key_[gallery] = config_center_->ActiveServer().Key();
  server_drafts_[gallery] = ServerOptions(*config_center_);
  RefreshServerDraft(gallery, -1);
}

void GuiApplication::RefreshServerDraft(bool gallery, int index) {
  auto& window = ui_->Window(gallery);
  const auto& draft = server_drafts_[gallery];
  const int active = ServerIndex(draft, draft_server_key_[gallery]);
  window->set_server_options(ServerLabels(draft, localization_language_index_));
  window->set_server_active_index(active);
  SelectDraftServer(gallery, index < 0 ? active : index);
}

void GuiApplication::SelectDraftServer(bool gallery, int index) {
  if (index < 0 || index >= static_cast<int>(server_drafts_[gallery].size())) return;
  auto& window = ui_->Window(gallery);
  window->set_server_index(index);
  window->set_self_hosted_enabled(index > 0);
  EditDraftServer(gallery, index);
}

void GuiApplication::EditDraftServer(bool gallery, int index) {
  auto& window = ui_->Window(gallery);
  const auto& draft = server_drafts_[gallery];
  if (index < -1 || index >= static_cast<int>(draft.size())) return;
  const auto server = index < 0 ? SignalServer{} : draft[index];
  window->set_server_edit_index(index);
  window->set_server_nickname(UiText(server.name));
  window->set_server_host(UiText(server.host));
  window->set_server_port(server.port ? UiText(std::to_string(server.port)) : slint::SharedString{});
  window->set_self_host_settings_error("");
}

bool GuiApplication::ValidateSelfHostedSettingsFromUi(bool gallery) {
  auto& window = ui_->Window(gallery);
  auto& draft = server_drafts_[gallery];
  const int index = window->get_server_edit_index();
  auto parsed = SignalServer::Parse(std::string(window->get_server_host()),
      ParsePort(window->get_server_port()).value_or(0), std::string(window->get_server_nickname()));
  if (!parsed || index < -1 || index == 0 || index >= static_cast<int>(draft.size())) {
    window->set_self_host_settings_error(UiText(
        localization::self_hosted_address_invalid[localization_language_index_]));
    return false;
  }
  const int duplicate = ServerIndex(draft, parsed->Key());
  if (duplicate >= 0 && duplicate != index) {
    EditDraftServer(gallery, duplicate);
    return false;
  }
  // Editing the active address keeps the previous shortcut until a successful
  // switch. Adding a bookmark never changes the outer selection.
  if (index < 0 || (index == window->get_server_active_index() && duplicate < 0))
    draft.push_back(*parsed);
  else draft[index] = *parsed;
  server_draft_dirty_[gallery] = true;
  RefreshServerDraft(gallery, window->get_server_index());
  return true;
}

void GuiApplication::SyncServerControls() {
  const auto language = localization_language_index_;
  const auto& change = server_switch_;
  std::string notice;
  switch (change.state) {
    case SwitchState::Idle: break;
    case SwitchState::Connecting: notice = localization::server_connecting[language]; break;
    case SwitchState::Confirm: notice = localization::server_legacy[language]; break;
    case SwitchState::Rejected:
      notice = localization::identity_rejected[language];
      if (!change.target.Public()) notice += "\n" + std::string(localization::confirm_register_device[language]);
      break;
    case SwitchState::Tls: notice = localization::server_tls[language]; break;
    case SwitchState::Busy: notice = localization::server_busy[language]; break;
    case SwitchState::Recovery: notice = localization::server_recovery[language]; break;
    case SwitchState::Storage: notice = localization::self_hosted_save_failed[language]; break;
    case SwitchState::Failed: notice = localization::server_switch_failed[language]; break;
  }
  if (!notice.empty()) {
    notice += "\n";
    if (!change.target.name.empty()) notice += change.target.name + " · ";
    notice += change.target.Public() ? localization::server_public[language] : change.target.Key();
    if (!change.expected_id.empty()) notice += "\nID " + change.expected_id;
  }
  for (const auto& window : {ui_->main, ui_->wall}) {
    window->set_server_switching(server_switching_);
    window->set_server_notice(UiText(notice));
    window->set_server_confirm(change.state == SwitchState::Confirm);
    window->set_server_rejected(change.state == SwitchState::Rejected && !change.target.Public());
  }
}

bool GuiApplication::SaveSettingsFromUi(bool gallery_window) {
  auto& window = ui_->Window(gallery_window);
  const auto& draft = server_drafts_[gallery_window];
  const int index = window->get_server_index();
  if (index < 0 || index >= static_cast<int>(draft.size())) return false;
  const auto target = draft[index];
  const bool switching = target.Key() != config_center_->ActiveServer().Key();
  if (server_switching_ || draft_server_key_[gallery_window] != config_center_->ActiveServer().Key() ||
      ((switching || server_draft_dirty_[gallery_window]) && ui_->Window(!gallery_window)->get_settings_open()) ||
      (switching && (ServerBusy() || (!managed_host_frontend_ && settings_.HasPendingPasswordChange())))) {
    window->set_settings_save_error(UiText(localization::server_busy[localization_language_index_]));
    return false;
  }
#if _WIN32
  if (ui_->Window(gallery_window)->get_receive_folder_pending() || host_proxy_save_request_) return false;
  const auto previous_host_config = config_center_->ExportSharedHostConfig();
#endif
  const auto previous_route = GetSignalingRoute(*config_center_);
  const bool previous_roughtime = config_center_->IsRoughtimeEnabled();
  const bool saved = PersistSettingsFromUi(gallery_window);
#ifdef _WIN32
  const bool network_changed = previous_route.second != config_center_->GetProxySettings() ||
                               previous_roughtime != config_center_->IsRoughtimeEnabled();
  if (!saved && network_changed)
    config_center_->RestoreNetworkFromHostConfig(previous_host_config);
  if (saved && managed_host_frontend_ && network_changed &&
      !pending_local_config_.is_null()) {
    previous_host_proxy_ = previous_host_config;
    host_proxy_save_request_ = pending_local_config_.at("request").get<uint64_t>();
    host_proxy_save_gallery_ = gallery_window;
    host_proxy_draft_version_ = ui_->Window(gallery_window)->get_proxy_draft_version();
    ui_->main->set_host_proxy_save_pending(true);
    ui_->Window(true)->set_host_proxy_save_pending(true);
    return false;
  }
#endif
  const bool route_changed = previous_route != GetSignalingRoute(*config_center_);
  auto& other = ui_->Window(!gallery_window);
  if (other->get_roughtime_enabled() == previous_roughtime)
    other->set_roughtime_enabled(config_center_->IsRoughtimeEnabled());
  const auto current_proxy = config_center_->GetProxySettings();
  const auto& old = previous_route.second;
  if (old != current_proxy && other->get_proxy_mode_index() == static_cast<int>(old.mode) &&
      std::string(other->get_signaling_proxy()) == old.url &&
      std::string(other->get_proxy_username()) == old.username && other->get_proxy_password().empty()) {
    other->set_proxy_mode_index(static_cast<int>(current_proxy.mode));
    other->set_legacy_proxy_available(current_proxy.mode == ProxyMode::SignalingOnly);
    other->set_signaling_proxy(UiText(current_proxy.url));
    other->set_proxy_username(UiText(current_proxy.username));
    other->set_proxy_has_password(!current_proxy.credential.empty());
  }
  // Individual settings are committed separately. Even if a later setter
  // fails, the saved endpoint and preview preference already apply.
  if (saved || route_changed || ui_->main->get_ip_direct_enabled() != config_center_->IsIpDirectEnabled())
    ApplySettingsFromConfig(route_changed);
  else settings_.ApplyPreviewPreference();
  if (saved) {
    ResetSettingsUi(gallery_window);
    if (switching) SwitchServer(target);
    ui_->gallery_synced = {};
  }
  return saved;
}

#ifdef _WIN32
void GuiApplication::FinishHostProxySave(uint64_t request, bool accepted) {
  // TickLocalHost has matched the reply to the latest outgoing snapshot.
  // That snapshot may also include preferences saved while the host was reconnecting.
  if (!host_proxy_save_request_ || request < host_proxy_save_request_) return;
  host_proxy_save_request_ = 0;
  ui_->main->set_host_proxy_save_pending(false);
  ui_->Window(true)->set_host_proxy_save_pending(false);
  auto& window = ui_->Window(host_proxy_save_gallery_);
  if (accepted) {
    const auto target = server_drafts_[host_proxy_save_gallery_].at(window->get_server_index());
    ApplySettingsFromConfig(true);
    if (target.Key() != config_center_->ActiveServer().Key()) SwitchServer(target);
    if (window->get_proxy_draft_version() == host_proxy_draft_version_) {
      ResetSettingsUi(host_proxy_save_gallery_);
      window->set_settings_open(false);
      window->set_self_host_settings_open(false);
    }
    ui_->gallery_synced = {};
  } else {
    if (!config_center_->RestoreNetworkFromHostConfig(previous_host_proxy_))
      LOG_ERROR("Could not restore the previous host network configuration");
    window->set_settings_save_error(UiText(localization::Literal("保存失败，请重试", localization_language_index_)));
  }
  previous_host_proxy_.clear();
}
#endif

void GuiApplication::StopIdConnections() {
  // Never close or recreate the LAN manager, its sessions, or the local host
  // IPC proxy. The Windows SYSTEM process closes its own network peer.
  if (!managed_host_frontend_) CloseConnectionPeer();
  else announcements_.Reset();
#ifdef _WIN32
  CloseDetachedPresence();
  local_reconnect_deadline_ = 0;
  local_reconnect_on_attach_ = false;
#endif
  pending_reconnects_.clear();
  reconnect_errors_.clear();
  need_to_rejoin_ = false;
  {
    std::lock_guard lock(pending_presence_probe_mutex_);
    pending_presence_probe_ = pending_presence_result_ready_ = pending_presence_online_ = false;
    pending_presence_remote_id_.clear();
    pending_presence_password_.clear();
    pending_presence_remember_password_ = false;
  }
  {
    std::lock_guard lock(password_change_mutex_);
    // The ID password journal remains on disk for recovery when ID is restored.
    password_change_pending_ = password_change_result_ready_ = false;
    credential_recovery_in_progress_ = credential_recovery_attempt_pending_ = false;
    credential_recovery_action_ = CredentialRecoveryAction::Idle;
    pending_password_change_request_id_.clear();
    pending_local_password_.clear();
  }
  if (connection_dialog_target_.rfind("lan/", 0) != 0) {
    connection_dialog_target_.clear();
    show_connection_status_window_ = false;
  }
  RetryFailedIdPeerCloses();
  // The unattended host owns incoming controllers only.
  if (!ui_) return;
  std::vector<std::string> viewers;
  {
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [id, session] : remote_sessions_)
      if (!session->lan_session_) viewers.push_back(id);
  }
  for (const auto& id : viewers) DisconnectSession(id);
}

bool GuiApplication::CanChangeIpOnlyPolicy() const {
#if defined(__OHOS__)
  return false;
#elif defined(_WIN32)
  if (managed_host_frontend_)
    return local_host_ && local_host_->Connected() && host_ip_policy_.Ready() &&
           local_host_status_.values.contains("ip_direct_enabled");
  if (shared_identity_ && shared_identity_->OwnsRegistration()) return true;
  // A separate persistent installation cannot be controlled from a portable
  // or alternate frontend. Do not claim that a per-user switch stopped it.
  bool enabled = false;
  return QueryUnattendedEnabled(enabled) && !enabled &&
      !SharedHostIdentity::Configured() && !IsSharedIdentityServiceConfigured();
#elif defined(__linux__)
  return !HeadlessConsole::Instance().active() && !std::getenv("CROSSDESK_HEADLESS_ACTIVE");
#else
  return true;
#endif
}

bool GuiApplication::SaveNetworkAccess(bool enable_ip, bool only) {
  const bool previous_only = config_center_->IsIpDirectOnly();
  if (only == previous_only && enable_ip == config_center_->IsIpDirectEnabled()) return true;
  if (only != previous_only && !CanChangeIpOnlyPolicy()) return false;
#ifdef _WIN32
  if (managed_host_frontend_) {
    if (!CanChangeIpOnlyPolicy() || (enable_ip && !PrepareUnattendedLan())) return false;
    const auto request = host_ip_policy_.Begin(only, enable_ip);
    if (!request) return false;
    if (!SendLocalHostCommand({{"op", "ip_policy"}, {"request", *request},
                               {"only", only}, {"enable_ip", enable_ip}})) {
      host_ip_policy_.Reject(*request);
      return false;
    }
    reconcile_host_lan_policy_ = true;
    host_ip_policy_deadline_ = GetTickCount64() + 15000;
    return true;
  }
#endif
  if (config_center_->SetNetworkAccess(enable_ip, only) != 0) return false;
  if (only && !previous_only) StopIdConnections();
  return true;
}

void GuiApplication::SyncIpOnlyPolicyUi() {
  const bool id_blocked = !IdConnectionsAllowed();
  bool confirmed_only = IdConnectionsStopped();
  bool cleanup_failed = IdPeerCleanupFailed();
  bool host_unconfirmed = false;
#ifdef _WIN32
  if (managed_host_frontend_) {
    const bool attached = local_host_ && local_host_->Connected();
    confirmed_only &= attached && host_ip_policy_.ConfirmedOnly();
    host_unconfirmed = id_blocked && (!attached || !host_ip_policy_.HasReport());
    cleanup_failed |= attached && local_host_status_.values.value("ip_cleanup_failed", false);
  } else if (id_blocked) {
    // The existence of an independently configured host is not evidence it
    // applied this profile's policy (e.g. when launching a portable copy).
    const auto now = GetTickCount64();
    if (now >= next_ip_only_conflict_check_) {
      ip_only_conflict_ = !CanChangeIpOnlyPolicy();
      next_ip_only_conflict_check_ = now + 2000;
    }
    host_unconfirmed = ip_only_conflict_;
    confirmed_only &= !host_unconfirmed;
  }
#endif
  auto& main = ui_->main;
  if (main->get_id_connections_blocked() != id_blocked) {
    main->set_id_connections_blocked(id_blocked);
    main->invoke_set_connection_mode(id_blocked || config_center_->GetConnectionMode() ==
                                                    ConfigCenter::CONNECTION_MODE::DIRECT_IP);
  }
  ui_->wall->set_id_connections_blocked(id_blocked);
  for (const auto& window : {ui_->main, ui_->wall}) {
    const int saved = config_center_->IsIpDirectOnly() ? 1 : config_center_->IsIpDirectEnabled() ? 2 : 0;
    if (saved != window->get_network_mode_saved()) {
      // A reply can arrive after settings were reopened or in the other
      // window. Never turn a stale draft into an implicit restore-ID action.
      window->set_network_mode_saved(saved);
      window->set_network_mode_index(saved);
    }
#ifdef _WIN32
    if (managed_host_frontend_) {
      const bool ready = CanChangeIpOnlyPolicy();
      window->set_can_change_ip_only(ready);
      window->set_network_mode_editable(ready);
    }
#endif
    window->set_ip_only_status(id_blocked && (cleanup_failed || !confirmed_only)
        ? UiText((cleanup_failed ? localization::ip_only_apply_failed : host_unconfirmed
        ? localization::ip_only_host_unconfirmed : localization::ip_only_applying)
            [localization_language_index_]) : slint::SharedString{});
  }
}

bool GuiApplication::PersistSettingsFromUi(bool gallery_window) {
#ifdef _WIN32
  // A later setter can fail after earlier values were persisted. Reconcile
  // with the host on the next status even when no config request was sent.
  if (managed_host_frontend_)
    local_host_status_.config_dirty = local_host_status_.identity_dirty = true;
#endif
  auto& main = ui_->Window(gallery_window);
  main->set_settings_save_error("");
#ifdef _WIN32
  const int unlock = ui_->shortcut_drafts[gallery_window].Active()[shortcuts::PrivacyUnlock];
  if (unlock && main->get_privacy_local_unlock_allowed() &&
      (!config_center_->IsPrivacyLocalUnlockAllowed() ||
       unlock != config_center_->LocalShortcuts()[shortcuts::PrivacyUnlock]) &&
      !IsWindowsPrivacyShortcutAvailable(unlock)) {
    main->set_settings_tab(2);
    main->set_settings_save_error(UiText(shortcuts::Label(unlock) + "  " +
        localization::Literal("已有相同组合的快捷键", localization_language_index_)));
    return false;
  }
#endif
  const bool ip_only = main->get_ip_only_draft();
  const bool saved_ip_only = config_center_->IsIpDirectOnly();
  const bool change_ip_only = ip_only != saved_ip_only;
  if (change_ip_only && !CanChangeIpOnlyPolicy()) {
    main->set_settings_save_error(UiText(localization::ip_only_unavailable[localization_language_index_]));
    return false;
  }
  if (main->get_trusted_devices_only() && !trusted_devices_) {
    main->set_settings_save_error(UiText(localization::Literal(
        "无法读取设备身份或可信列表，请修复后再启用。", localization_language_index_)));
    return false;
  }
  const auto previous_proxy = config_center_->GetProxySettings();
  ProxySettings proxy;
  proxy.mode = static_cast<ProxyMode>(main->get_proxy_mode_index());
  const std::string address(main->get_signaling_proxy());
  auto url = proxy.mode == ProxyMode::System ? FixedSystemProxy() :
      proxy.mode == ProxyMode::SignalingOnly ? ConfigCenter::NormalizeSignalingProxy(address) :
      ConfigCenter::NormalizeNetworkProxy(proxy.mode == ProxyMode::Off ? "" : address);
  if (!url || (proxy.mode != ProxyMode::Off && url->empty())) {
    main->set_settings_tab(0);
    main->set_settings_save_error(UiText((proxy.mode == ProxyMode::System ? localization::proxy_system_missing :
        localization::network_proxy_invalid)[localization_language_index_]));
    return false;
  }
  proxy.url = *url;
  std::optional<std::string> new_password;
  if (proxy.mode == ProxyMode::Manual) {
    proxy.username = std::string(main->get_proxy_username());
    const auto entered = std::string(main->get_proxy_password());
    if (proxy.url == previous_proxy.url && proxy.username == previous_proxy.username)
      proxy.credential = previous_proxy.credential;
    if (!entered.empty() || (!proxy.username.empty() && proxy.credential.empty())) new_password = entered;
  }
  const bool proxy_changed = new_password.has_value() || proxy != previous_proxy;
  if (proxy_changed || main->get_roughtime_enabled() != config_center_->IsRoughtimeEnabled()) {
#ifdef _WIN32
    if (managed_host_frontend_ && (!local_host_ || !local_host_->Connected() || !pending_local_config_.is_null())) {
      main->set_settings_save_error(UiText(localization::proxy_host_pending[localization_language_index_]));
      return false;
    }
#endif
    std::lock_guard lock(password_change_mutex_);
    if (HasActiveSession() || password_change_pending_ || credential_recovery_in_progress_) {
      main->set_settings_save_error(UiText(localization::console_settings_busy[localization_language_index_]));
      return false;
    }
  }
  const auto& servers = server_drafts_[gallery_window];
  if (change_ip_only && (proxy_changed || servers.at(main->get_server_index()).Key() !=
                                         config_center_->ActiveServer().Key())) {
    main->set_settings_save_error(UiText(localization::ip_only_save_separately[localization_language_index_]));
    return false;
  }
  const auto wall_settings = gallery::StreamSettings::FromIndices(
      main->get_gallery_resolution_draft(), main->get_gallery_frame_rate_draft(),
      main->get_gallery_bandwidth_draft());
  const bool wall_changed = wall_settings &&
      (wall_settings->resolution != ui_->gallery.stream_settings.resolution ||
       wall_settings->frame_rate != ui_->gallery.stream_settings.frame_rate ||
       wall_settings->bandwidth_mbps != ui_->gallery.stream_settings.bandwidth_mbps);
  const auto shared_wall_path = std::filesystem::path(cache_path_) / "deskhub.json";
  gallery::Workspace previous_wall;
  const bool wall_readable = !wall_changed || previous_wall.Load(shared_wall_path);
  auto updated_wall = previous_wall;
  if (wall_settings) updated_wall.stream_settings = *wall_settings;
  // Persist the draft first, but leave live sessions unchanged until the
  // common save succeeds. Restore the previous wall file if it fails.
  if (!wall_settings || (wall_changed && (!wall_readable || !updated_wall.Save(shared_wall_path)))) {
    main->set_gallery_settings_error(UiText(
        localization::Literal("保存失败，请重试", localization_language_index_)));
    main->set_settings_tab(1);
    return false;
  }
  if (server_draft_dirty_[gallery_window]) {
    if (!config_center_->SaveServers({servers.begin() + 1, servers.end()})) {
      if (wall_changed) previous_wall.Save(shared_wall_path);
      main->set_settings_save_error(UiText(localization::self_hosted_save_failed[localization_language_index_]));
      return false;
    }
  }
  if (proxy_changed && config_center_->SetProxySettings(proxy, new_password) != 0) {
    if (wall_changed) previous_wall.Save(shared_wall_path);
    main->set_settings_save_error(UiText(localization::Literal("保存失败，请重试", localization_language_index_)));
    return false;
  }
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  const auto keep_awake = static_cast<KeepAwakeMode>(main->get_keep_awake_index());
  if (config_center_->SetKeepAwakeMode(keep_awake) != 0) {
    if (wall_changed) previous_wall.Save(shared_wall_path);
    main->set_settings_save_error(UiText(
        localization::Literal("保存失败，请重试", localization_language_index_)));
    return false;
  }
  if (config_center_->SetLockOnDisconnect(main->get_lock_on_disconnect_enabled()) != 0) {
    if (wall_changed && !previous_wall.Save(shared_wall_path))
      LOG_ERROR("Failed to restore DeskHub settings after lock preference save failure");
    main->set_settings_save_error(UiText(
        localization::Literal("无法保存断开后锁屏设置，请重试。", localization_language_index_)));
    return false;
  }
#endif
  if (config_center_->SetPrivacyLocalUnlock(main->get_privacy_local_unlock_allowed()) != 0) {
    if (wall_changed) previous_wall.Save(shared_wall_path);
    main->set_settings_save_error(UiText(
        localization::Literal("无法保存隐私屏解锁设置，请重试。", localization_language_index_)));
    return false;
  }
#ifdef __APPLE__
  if (config_center_->SetAutoVirtualDisplay(main->get_auto_virtual_display()) != 0) {
    if (wall_changed) previous_wall.Save(shared_wall_path);
    main->set_settings_save_error(UiText(
        localization::Literal("保存失败，请重试", localization_language_index_)));
    return false;
  }
  const bool immersive = main->get_immersive_fullscreen();
  if (immersive != config_center_->IsMacosImmersiveFullscreenEnabled()) {
    if (config_center_->SetMacosImmersiveFullscreen(immersive) != 0) {
      if (wall_changed) previous_wall.Save(shared_wall_path);
      main->set_settings_save_error(UiText(localization::Literal("保存失败，请重试", localization_language_index_)));
      return false;
    }
    SetMacStreamImmersiveFullscreen(immersive);
    ui_->Window(!gallery_window)->set_immersive_fullscreen(immersive);
  }
#endif
  if (!SaveClipboardSyncSetting(main->get_clipboard_sync_enabled())) {
    if (wall_changed) previous_wall.Save(shared_wall_path);
    main->set_settings_save_error(UiText(
        localization::Literal("保存失败，请重试", localization_language_index_)));
    return false;
  }
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  const int mode_index = main->get_privacy_mode_index();
  const auto& modes = kPrivacyScreenModes;
  if (mode_index < 0 || mode_index >= static_cast<int>(std::size(modes)) ||
      config_center_->SetPrivacyScreenMode(modes[mode_index]) != 0) {
    if (wall_changed) previous_wall.Save(shared_wall_path);
    main->set_settings_save_error(UiText(
        localization::Literal("保存失败，请重试", localization_language_index_)));
    return false;
  }
#endif
  if (config_center_->SetDesktopRealtimeRateControl(main->get_desktop_realtime_rate_control()) != 0) {
    if (wall_changed) previous_wall.Save(shared_wall_path);
    main->set_settings_save_error(UiText(localization::Literal(
        "保存失败，请重试", localization_language_index_)));
    return false;
  }
  if (config_center_->SetPauseVideoWhenMinimized(main->get_pause_video_when_minimized()) != 0) {
    if (wall_changed && !previous_wall.Save(shared_wall_path))
      LOG_ERROR("Failed to restore DeskHub settings after video pause preference save failure");
    main->set_settings_save_error(UiText(
        localization::Literal("保存失败，请重试", localization_language_index_)));
    return false;
  }
  try {
    const bool listen_all = main->get_lan_listen_all_draft();
    if (LanAvailable() && main->get_ip_direct_enabled_draft()) {
      lan_->SetListenAll(listen_all);
    } else if (lan_) {
      // Persist the preference without rebinding a disabled/stopping listener.
      if (listen_all != lan_->identity().listen_all())
        lan_->identity().SaveListenerMode(listen_all, {});
    } else if (listen_all != main->get_lan_listen_all()) {
      // Do not open/create an inactive identity when this preference is unchanged.
      lan::Identity identity(LanDirectory());
      identity.Load();
      if (listen_all != identity.listen_all())
        identity.SaveListenerMode(listen_all, {});
    }
  } catch (const std::exception& error) {
    if (wall_changed && !previous_wall.Save(shared_wall_path))
      LOG_ERROR("Failed to restore DeskHub settings after listener settings failure");
    main->set_settings_tab(0);
    main->set_settings_save_error(
        main->global<ui::LanStrings>().invoke_error_message(UiText(error.what())));
    return false;
  }
  language_button_value_ =
      std::clamp(main->get_language_index(), 0, localization::kSystemLanguage);
  video_encode_format_button_value_ = std::clamp(
      main->get_codec_index(), 0, static_cast<int>(ConfigCenter::kVideoEncodeFormats.size()) - 1);
  enable_self_hosted_ = config_center_->IsSelfHosted();
#if !defined(__OHOS__)
  enable_autostart_ = main->get_autostart_enabled();
#endif
  enable_daemon_ = main->get_daemon_enabled();

  localization_language_ =
      static_cast<ConfigCenter::LANGUAGE>(language_button_value_);
  localization_language_index_ = localization::detail::ClampLanguageIndex(language_button_value_);
  config_center_->SetLanguage(localization_language_);
  SyncPrivacyScreenSettings();
  if (config_center_->SetVideoEncodeFormat(
          ConfigCenter::kVideoEncodeFormats[video_encode_format_button_value_]) != 0) {
    if (wall_changed) previous_wall.Save(shared_wall_path);
    main->set_settings_save_error(UiText(
        localization::Literal("保存失败，请重试", localization_language_index_)));
    return false;
  }
  if (config_center_->SetForceRelay(main->get_force_relay_enabled()) != 0 ||
      config_center_->SetRoughtimeEnabled(main->get_roughtime_enabled()) != 0) {
    if (wall_changed) previous_wall.Save(shared_wall_path);
    main->set_settings_save_error(UiText(localization::Literal("保存失败，请重试", localization_language_index_)));
    return false;
  }
  main->set_force_relay_enabled(config_center_->IsForceRelay());
  if (config_center_->SetTrustedDevicesOnly(main->get_trusted_devices_only()) != 0) {
    main->set_settings_save_error(UiText(localization::Literal(
        "无法保存可信设备设置，请重试。", localization_language_index_)));
    return false;
  }
  TickControllerTrust();
  if (!SaveNetworkAccess(main->get_ip_direct_enabled_draft(), ip_only)) {
    main->set_settings_save_error(UiText(localization::ip_only_save_failed[localization_language_index_]));
    return false;
  }
#if !defined(__OHOS__)
#ifdef _WIN32
  std::string autostart_error;
  const bool autostart_saved = SetGuiAutostart(enable_autostart_, autostart_error);
#else
  const bool autostart_saved = config_center_->SetAutostart(enable_autostart_) == 0;
#endif
  if (!autostart_saved) {
    enable_autostart_ = config_center_->IsEnableAutostart();
    main->set_autostart_enabled(enable_autostart_);
#ifdef _WIN32
    const auto& translated = localization::Literal(autostart_error, localization_language_index_);
    main->set_settings_save_error(UiText(translated.empty() ? autostart_error : translated));
#else
    main->set_settings_save_error(UiText(
        localization::Literal("保存失败，请重试", localization_language_index_)));
#endif
    return false;
  }
#endif
  if (config_center_->SetDaemon(enable_daemon_) != 0) {
    enable_daemon_ = config_center_->IsEnableDaemon();
    main->set_daemon_enabled(enable_daemon_);
    main->set_settings_save_error(UiText(
        localization::Literal("保存失败，请重试", localization_language_index_)));
    return false;
  }
  if (config_center_->SetSaveRemotePreviews(main->get_save_remote_previews()) != 0) {
    LOG_ERROR("Failed to save remote preview preference");
  }
  if (config_center_->SetConfirmFileTransferClose(main->get_confirm_file_transfer_close()) != 0) {
    main->set_settings_save_error(UiText(
        localization::Literal("保存失败，请重试", localization_language_index_)));
    return false;
  }
  reload_recent_connections_ = true;
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  if (main->get_mute_local_audio_available() &&
      config_center_->SetMuteLocalAudio(main->get_mute_local_audio()) != 0) {
    main->set_settings_save_error(UiText(
        localization::Literal("保存失败，请重试", localization_language_index_)));
    return false;
  }
  if (config_center_->SetPrivacyScreen(main->get_privacy_on_connect_enabled()) !=
      0) {
    main->set_privacy_on_connect_enabled(
        config_center_->IsEnablePrivacyScreen());
  }
#endif

  const std::string path(main->get_file_save_path());
  std::memset(file_transfer_save_path_buf_, 0,
              sizeof(file_transfer_save_path_buf_));
  std::strncpy(file_transfer_save_path_buf_, path.c_str(),
               sizeof(file_transfer_save_path_buf_) - 1);
  config_center_->SetFileTransferSavePath(path);

  if (wall_changed) {
    ui_->gallery.stream_settings = *wall_settings;
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [_, props] : remote_sessions_)
      if (props && !props->closing_ && props->wall_managed_)
        props->preview_needs_sync_ = true;
    ui_->gallery_synced = {};
  }
  if (!PublishSharedIdentity(true)) {
    main->set_settings_save_error(UiText(localization::Literal(
        "保存失败，请重试", localization_language_index_)));
    return false;
  }
  const auto previous_backend = config_center_->GetSlintBackend();
  const auto backend = static_cast<SlintBackendPreference>(main->get_slint_backend_index());
  if (config_center_->SetSlintBackend(backend) != 0) {
    main->set_settings_save_error(UiText(localization::Literal("保存失败，请重试", localization_language_index_)));
    return false;
  }
  auto& other_window = ui_->Window(!gallery_window);
  if (other_window->get_slint_backend_index() == static_cast<int>(previous_backend))
    other_window->set_slint_backend_index(static_cast<int>(backend));
  const auto previous_theme = config_center_->GetThemePreference();
  const auto theme = static_cast<ThemePreference>(main->get_theme_index());
  if (config_center_->SetThemePreference(theme) != 0) {
    main->set_settings_save_error(UiText(localization::Literal("保存失败，请重试", localization_language_index_)));
    return false;
  }
  if (other_window->get_theme_index() == static_cast<int>(previous_theme))
    other_window->set_theme_index(static_cast<int>(theme));
  if (theme != previous_theme) ApplyWindowThemes();
#ifdef _WIN32
  const bool all_outputs = main->get_capture_all_audio_outputs();
  if (main->get_capture_all_audio_outputs_available() &&
      all_outputs != config_center_->IsCaptureAllAudioOutputsEnabled()) {
    if (config_center_->SetCaptureAllAudioOutputs(all_outputs) != 0) {
      main->set_settings_save_error(UiText(
          localization::Literal("保存失败，请重试", localization_language_index_)));
      return false;
    }
    // A second open settings window must not restore the previous capture scope.
    other_window->set_capture_all_audio_outputs(all_outputs);
  }
#endif
#if CROSSDESK_HAS_UPDATER
  if (main->get_auto_download_updates_supported()) {
    const bool download = main->get_auto_download_updates();
    const bool install = main->get_auto_install_updates_supported() && main->get_auto_install_updates();
    if (config_center_->SetUpdatePreferences(download, install) != 0) {
      main->set_settings_save_error(UiText(
          localization::Literal("保存失败，请重试", localization_language_index_)));
      return false;
    }
    other_window->set_auto_download_updates(download);
    other_window->set_auto_install_updates(install);
  }
#endif
#ifndef __OHOS__
  const bool switch_input = main->get_auto_switch_microphone_input();
  if (switch_input != config_center_->AutoSwitchMicrophoneInput()) {
    if (config_center_->SetAutoSwitchMicrophoneInput(switch_input) != 0) {
      main->set_settings_save_error(UiText(
          localization::Literal("保存失败，请重试", localization_language_index_)));
      return false;
    }
    other_window->set_auto_switch_microphone_input(switch_input);
  }
#endif
  const auto previous = config_center_->LocalShortcutSettings();
  const auto& draft = ui_->shortcut_drafts[gallery_window];
  if (draft != previous) {
    if (config_center_->SetLocalShortcuts(draft) != 0) {
      main->set_settings_tab(2);
      main->set_settings_save_error(UiText(localization::Literal("保存失败，请重试", localization_language_index_)));
      return false;
    }
    shortcuts::native_fullscreen = config_center_->LocalShortcuts()[shortcuts::Fullscreen];
    if (ui_->shortcut_drafts[!gallery_window] == previous)
      ui_->SetShortcutDraft(!gallery_window, draft);
    ui_->localized_language = -1;
  }
  return true;
}

void GuiApplication::LoadHistoryWorkspace() {
  ui_->gallery = {};
  ui_->gallery_path = settings_.HistoryDirectory() / "deskhub.json";
  if (!ui_->gallery.Load(ui_->gallery_path))
    LOG_WARN("Could not load DeskHub workspace; original file retained");
  gallery::Workspace shared;
  if (shared.Load(std::filesystem::path(cache_path_) / "deskhub.json"))
    ui_->gallery.stream_settings = shared.stream_settings;
}

void GuiApplication::ApplySettingsFromConfig(bool reconnect) {
  const bool changed_history = settings_.SelectHistoryServer();
  settings_.ApplyPreviewPreference();
  if (changed_history) {
    if (ui_) ReleaseControl();
    CloseAllRemoteSessions();
    ReloadRecentConnections();
    device_presence_cache_.SetSignalConnected(false);
    gallery_presence_ids_.clear();
    {
      std::lock_guard lock(pending_presence_probe_mutex_);
      pending_presence_probe_ = false;
      pending_presence_result_ready_ = false;
      pending_presence_remote_id_.clear();
      pending_presence_password_.clear();
      pending_presence_remember_password_ = false;
    }
    connection_dialog_target_.clear();
    show_connection_status_window_ = false;
    if (ui_) {
      ui_->recent_group_filter.reset();
      ui_->recent_preview_images.clear();
      ui_->recent_model_signature.clear();
      ui_->recent_model->set_vector({});
      ui_->gallery_previews.clear();
      ui_->gallery_pending_previews.clear();
      ui_->gallery_ids.clear();
      ui_->gallery_focus.clear();
      ui_->gallery_auth_id.clear();
      ui_->gallery_requested_auth.clear();
      ui_->batch_operations.clear();
      ui_->gallery_hidden_active_ids.clear();
      ui_->gallery_recent_model->set_vector({});
      ui_->gallery_network_model->set_vector({});
      ui_->gallery_model->set_vector({});
      ui_->gallery_selected_model->set_vector({});
      ui_->wall->set_gallery_group_index(0);
      ui_->wall->invoke_reset_gallery_transient();
      for (const auto& window : {ui_->main, ui_->wall})
        window->invoke_reset_history_view();
      LoadHistoryWorkspace();
      ui_->gallery_synced = {};
      SyncMainWindow();
    }
  }
  language_button_value_ = static_cast<int>(config_center_->GetLanguage());
  localization_language_index_ = localization::detail::ClampLanguageIndex(language_button_value_);
  localization_language_ = config_center_->GetLanguage();
  video_encode_format_button_value_ = config_center_->GetVideoEncodeFormatIndex();
  enable_self_hosted_ = config_center_->IsSelfHosted();
  enable_autostart_ = config_center_->IsEnableAutostart();
  enable_daemon_ = config_center_->IsEnableDaemon();
  SyncPrivacyScreenSettings();
  const auto path = config_center_->GetFileTransferSavePath();
  std::snprintf(file_transfer_save_path_buf_, sizeof(file_transfer_save_path_buf_), "%s", path.c_str());
  const auto host = config_center_->GetSignalServerHost();
  std::snprintf(signal_server_ip_self_, sizeof(signal_server_ip_self_), "%s", host.c_str());
  const int port = config_center_->GetSignalServerPort();
  const auto port_text = port > 0 ? std::to_string(port) : std::string{};
  std::snprintf(signal_server_port_self_, sizeof(signal_server_port_self_), "%s", port_text.c_str());
  language_button_value_last_ = language_button_value_;
  video_encode_format_button_value_last_ = video_encode_format_button_value_;
  enable_self_hosted_last_ = enable_self_hosted_;
  enable_autostart_last_ = enable_autostart_;
  enable_daemon_last_ = enable_daemon_;
  file_transfer_save_path_last_ = path;
#if defined(__linux__) && !defined(__OHOS__)
  HeadlessConsole::Instance().SetLanguage(localization_language_index_);
#endif
  if (ui_) {
    ApplyWindowThemes();
    ui_->localized_language = -1;
    for (const auto& window : {ui_->main, ui_->wall})
      window->set_ip_direct_enabled(config_center_->IsIpDirectEnabled());
    if (!ui_->main->get_settings_open()) ResetSettingsUi();
    if (!ui_->wall->get_settings_open()) ResetSettingsUi(true);
  }
  ApplyLanSettings();
  if (changed_history) return;
  if (reconnect && !HasActiveSession()) {
    // Tick recreates the peer after asynchronous cleanup, using the committed
    // configuration. Keep the application and its console running throughout.
    CloseAllRemoteSessions();
  } else {
    MiniRtcConnectionParams params{};
    params.video_codec = config_center_->GetPreferredVideoCodec();
    params.hardware_acceleration = true;
    params.turn_mode = static_cast<MiniRtcTurnMode>(config_center_->GetTurnMode());
    params.desktop_encoding_mode = config_center_->GetDesktopEncodingMode();
    if (params.video_codec != preferred_video_codec_ || params.turn_mode != params_.turn_mode ||
        params.desktop_encoding_mode != params_.desktop_encoding_mode) {
      if (!ApplyConnectionParams(params)) {
        LOG_ERROR("Failed to apply connection settings without reconnecting");
      }
    }
  }
}

#ifdef _WIN32
void GuiApplication::TickRecentShortcut() {
  if (exit_ || stopping_) return;
  const auto warn = [this](const char* message) {
    ui_->main->set_offline_warning(UiText(localization::Literal(message, localization_language_index_)));
  };
  auto& token = ui_->shortcut_token;
  auto& target = ui_->shortcut_target;
  if (ui_->activation_receiver) {
    auto request = ui_->activation_receiver->TakeShortcutRequest();
    if (!request.empty()) {
      ShowMainWindow();
      if (token.empty()) token = std::move(request);
      else if (request != token) warn("设备正忙，请稍后重试。");
    }
  }
  if (token.empty()) return;

  const auto now = std::chrono::steady_clock::now();
  const bool first_tick = target.empty();
  if (first_tick && thumbnail_) {
    target = thumbnail_->ResolveShortcut(token, recent_connections_);
    ui_->shortcut_deadline = now + 20s;
  }
  const auto cancel = [&](const char* message) {
    token.clear();
    target.clear();
    if (message) warn(message);
  };
  if (server_switching_ || !thumbnail_ || target.empty())
    return cancel("快捷方式已失效，请从近期连接重新创建。");

  const bool direct = Thumbnail::IsLanRecordId(target);
  const auto session = FindRemoteSession(target);
  const bool connected = session && session->connection_established_ &&
                         !session->closing_ && !session->FilesOnly();
  if (!connected) {
    // A second double-click should keep the original prompt or presence
    // request. A different target must not replace it.
    std::string probing;
    {
      std::lock_guard lock(pending_presence_probe_mutex_);
      if (pending_presence_probe_) probing = pending_presence_remote_id_;
    }
    if (probing == target || (show_connection_status_window_ && connection_dialog_target_ == target))
      return cancel(nullptr);
    if (!probing.empty() || show_connection_status_window_ || lan_connecting_ ||
        ui_->main->get_lan_open() || ui_->wall->get_lan_open() ||
        ui_->main->get_connection_pending() || ui_->wall->get_connection_pending())
      return cancel("设备正忙，请稍后重试。");
    if (!direct && !IdConnectionsAllowed()) {
      ui_->main->set_offline_warning(UiText(localization::ip_only_id_disabled[localization_language_index_]));
      return cancel(nullptr);
    }
    if (direct && !config_center_->IsIpDirectEnabled()) return cancel("IP 连接未就绪");
    // Registration and LAN initialization can finish after the first UI tick.
    if (now >= ui_->shortcut_deadline)
      return cancel(direct ? "IP 连接未就绪" : "尚未连接服务器，请稍后重试");
    const bool ready = direct ? LanAvailable()
                              : HasRegistration() && (signal_connected_ || DetachedHostFrontend());
    if (!ready) return;
  }

  // The user can delete a row or change server while startup is pending.
  if (!first_tick && thumbnail_->ResolveShortcut(token, recent_connections_) != target)
    return cancel("快捷方式已失效，请从近期连接重新创建。");
  const auto id = std::move(target);
  cancel(nullptr);
  ConnectFromUi(id, ui_->main->get_connect_view_only());
}
#endif

void GuiApplication::ConnectFromUi(const std::string& input, bool view_only) {
  if (server_switching_) return;
  if (auto current = FindRemoteSession(Thumbnail::IsLanRecordId(input) ? input : CompactPeerId(input));
      current && current->FilesOnly() && !current->closing_) {
    if (HasPendingFiles(current->remote_id_)) {
      ui_->main->set_offline_warning(UiText(localization::Literal(
          "请等待当前文件发送完成", localization_language_index_)));
      return;
    }
    DisconnectSession(current->remote_id_);
  }
  power_.Cancel(Thumbnail::IsLanRecordId(input) ? input : CompactPeerId(input), true);
  ui_->gallery_auth_id.clear();
  if (input.rfind("lan-", 0) == 0) {
    if (!LanAvailable()) return;
    if (auto existing = FindRemoteSession(input);
        existing && existing->connection_established_) {
      if (view_only && !existing->view_only_) SetSessionViewOnly(existing, true);
      ShowStreamWindow(existing);
      return;
    }
    for (const auto& [_, recent] : recent_connections_)
      if (recent.remote_id == input && !recent.lan.address.empty()) {
        ui_->main->invoke_request_lan_connection(
            UiText(lan::FormatEndpoint(recent.lan.address, recent.lan.port)), "", false, view_only);
        return;
      }
    return;
  }
  if (!IdConnectionsAllowed()) {
    ui_->main->set_connection_input_error(UiText(localization::ip_only_id_disabled[localization_language_index_]));
    return;
  }
#if defined(__linux__) && !defined(__OHOS__)
  if (x11_desktop_) {
    offline_warning_text_ = localization::x11_login_id_busy[localization_language_index_];
    show_offline_warning_window_ = true;
    return;
  }
#endif
  const std::string remote_id = CompactPeerId(input);
  if (!gallery::Workspace::ValidId(remote_id)) {
    ui_->main->set_connection_input_error(
        UiText(localization::Literal("请输入有效的 9 位设备 ID", localization_language_index_)));
    return;
  }
  ui_->main->set_connection_input_error("");
  if (auto existing = FindRemoteSession(remote_id); existing && !existing->closing_) {
    if (view_only && !existing->view_only_) SetSessionViewOnly(existing, true);
    if (existing->connection_established_) {
      ShowStreamWindow(existing);
      return;
    }
  }

  ConnectTo(remote_id, "", false, false, {.view_only = view_only, .load_saved_password = true});
}

void GuiApplication::SetSessionViewOnly(const std::shared_ptr<RemoteSession>& session, bool view_only) {
  if (controlled_remote_id_ == session->remote_id_ || ui_->gallery_control_id == session->remote_id_ ||
      !gallery_group_control_id_.empty())
    ReleaseControl();
  if (view_only) {
    session->microphone_restore_pending_ = false;
    if (microphone_target_ == session) StopMicrophone();
    session->clipboard_focused_ = false;
    session->legacy_display_input_.DiscardPending();
  }
  session->view_only_ = view_only;
  if (view_only) clipboard_.RevokeSessionFileOffers(session->remote_id_);
  session->control_mouse_ = !view_only;
  session->enable_mouse_control_ = !view_only;
}

void GuiApplication::ShowStreamWindow(const std::shared_ptr<RemoteSession>& session,
                                      [[maybe_unused]] const std::string& activation_token) {
  if (session->FilesOnly()) return;
  if (ui_->hidden_stream.session.lock() == session) ui_->hidden_stream = {};
  session->stream_window_open_ = true;
  if (auto* view = FindStreamView(session->remote_id_)) {
    // Let the initial presentation install the display tabs and position the window.
    if (view->position_attempts > 0) return;
    auto& window = view->window->window();
    window.set_minimized(false);
    view->window->show();
#if defined(__APPLE__)
    MacActivateWindow(window.appkit_view());
#elif defined(_WIN32)
    SetForegroundWindow(window.win32_hwnd());
#elif defined(__linux__) && !defined(__OHOS__)
    if (window.wayland_surface()) {
      platform::ActivateWaylandWindow(window.wayland_display(), window.wayland_surface(), activation_token);
    } else {
      if (!ui_->x11_focus_display) ui_->x11_focus_display = XOpenDisplay(nullptr);
      X11ActivateWindow(ui_->x11_focus_display, std::string(view->window->get_session_title()));
    }
#endif
  }
}

#if defined(__APPLE__)
void GuiApplication::ShowWindowForDockReopen() {
  const StreamView* target = nullptr;
  std::uint64_t latest_order = 0;
  for (const auto& [_, view] : ui_->streams) {
    const auto& window = view.window->window();
    if (view.session->closing_ || !view.session->stream_window_open_ ||
        !NativeWindowReady(window) ||
        (!window.is_visible() && !window.is_minimized()))
      continue;

    const auto order = StreamWindowActivationOrder(window.appkit_view());
    if (!target || order > latest_order ||
        (order == latest_order && view.Visible() && !target->Visible())) {
      target = &view;
      latest_order = order;
    }
  }

  if (target) ShowStreamWindow(target->session);
  else ShowMainWindow();
}
#endif

void GuiApplication::CloseDisconnectedSessions() {
  std::vector<std::shared_ptr<RemoteSession>> closed;
  {
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [id, props] : remote_sessions_) {
      if (props && props->remote_close_pending_.exchange(false)) {
        closed.push_back(props);
      }
    }
  }
  // CloseRemoteSession drains transport callbacks and takes the session map
  // lock. Do this on the UI thread, outside both the callback and map lock.
  for (const auto& props : closed) {
    if (props->polling_join_) PollIdJoin(props);
    if (props->join_error_) continue;
    if (props->remote_trust_rejected_) {
      const auto target = props->lan_session_
          ? lan::FormatEndpoint(props->lan_session_->target.address, props->lan_session_->target.port)
          : FormatPeerId(props->remote_id_.c_str());
      ui_->Window(props->wall_managed_)->set_untrusted_target(UiText(target));
    }
    DisconnectSession(props->remote_id_);
  }
}

bool GuiApplication::TryRequestDisconnectLock(StreamView& view) {
  const auto& session = view.session;
  if (!session->peer_ || session->closing_ || session->view_only_ ||
      session->connection_status_ != MiniRtcConnectionConnected ||
      FindRemoteSession(session->remote_id_) != session) return false;
  RemoteAction action{};
  action.type = ControlType::disconnect_lock_request;
  {
    std::lock_guard lock(session->remote_version_mutex_);
    if (session->disconnect_lock_request_.id) return true;
    if (session->lock_on_disconnect_ != false || session->other_controllers_connected_) return false;
    if (++next_disconnect_lock_request_ == 0) ++next_disconnect_lock_request_;
    action.lock_request_id = next_disconnect_lock_request_;
    session->disconnect_lock_request_.Begin(action.lock_request_id);
  }
  view.window->set_disconnect_lock_failed(false);
  view.window->set_disconnect_lock_pending(true);
  const auto message = action.to_json();
  if (MiniRtcSendReliableDataFrame(session->peer_, message.data(), message.size(),
                                   session->control_data_label_.c_str()) != 0) {
    std::lock_guard lock(session->remote_version_mutex_);
    session->disconnect_lock_request_.Complete(action.lock_request_id, false);
  }
  return true;
}

void GuiApplication::DisconnectSession(const std::string& id) {
  const auto props = FindRemoteSession(id);
  const std::string remote_id = props ? props->remote_id_ : id;
  // A user disconnect also cancels work that could reconnect this device.
  // Mark in place: this can run while SyncGallery is iterating the queue.
  for (auto& operation : ui_->batch_operations) {
    if (operation.id == id || (props && operation.id == props->DeviceRecordId())) {
      operation.state = SlintUi::BatchOperation::State::Finished;
      operation.password.reset();
    }
  }
  CancelPendingConnection(remote_id);
  if (ui_->gallery_requested_auth == remote_id)
    ui_->gallery_requested_auth.clear();
  if (ui_->gallery_auth_id == remote_id) {
    ui_->gallery_auth_id.clear();
    show_connection_status_window_ = false;
  }
  if (!props) return;
  RemoveRemoteSession(props);
  if (connection_dialog_target_ == remote_id) connection_dialog_target_.clear();
}

void GuiApplication::RemoveRemoteSession(const std::shared_ptr<RemoteSession>& props) {
  const auto& remote_id = props->remote_id_;
  if (controlled_remote_id_ == remote_id || ui_->gallery_control_id == remote_id)
    ReleaseControl();
  else if (!props->FilesOnly() && !gallery_group_control_id_.empty())
    ReleasePressedInput();
  if (!props->FilesOnly()) keyboard_.ReleaseRemotePressedKeys(remote_id, "stream_window_closed");
  CloseRemoteSession(props);
  ResetRemoteSessionResources(props);
  {
    std::unique_lock lock(remote_sessions_mutex_);
    remote_sessions_.erase(remote_id);
  }
}

void GuiApplication::ResetPointerMotion() {
  ui_->pointer_motion = {};
  ui_->wall->global<ui::RemoteCursor>().invoke_reset();
  if (auto* view = FindStreamView(controlled_remote_id_); view && ui_->gallery_control_id.empty()) {
    EndSensitivityCapture(*view);
    view->sensitivity_capture = StreamView::SensitivityCapture::Ready;
    view->sensitivity_motion = {};
    view->window->global<ui::RemoteCursor>().invoke_reset();
  }
}

#ifndef __OHOS__
bool GuiApplication::HandleDisplayDrag(StreamView& view, int button, int kind, VideoPoint position) {
  using Kind = slint::PointerEventKind;
  using Route = DisplayDrag::Route;
  auto& drag = ui_->display_drag;
  if (!drag) return false;
  const bool release = kind == static_cast<int>(Kind::Up) &&
      button == static_cast<int>(slint::PointerEventButton::Left);
  if (view.file_drag && view.file_drag->drop_target.valid()) return false;
  if (!release && kind != static_cast<int>(Kind::Move)) {
    // Do not let another button retarget a live drop to the source window.
    if (drag->crossed) {
      if (kind == static_cast<int>(Kind::Down) && ui_->input_display < 0)
        view.window->invoke_set_remote_button(static_cast<slint::PointerEventButton>(button), false);
      return true;
    }
    // A second press ends single-button routing even during relative capture.
    if (kind == static_cast<int>(Kind::Down)) ui_->EndDisplayDrag();
    return false;
  }
  if (view.sensitivity_capture == StreamView::SensitivityCapture::Active) return false;
  const auto& session = view.session;
  if (!ui_->DisplayDragCurrent(*session, ui_->pointer_display) ||
      !session->display_windows_.RoutesByDisplay() || session->display_subscription_reset_ ||
      view.display_windows.empty() || !view.DisplayDragReady(ui_->pointer_display) ||
      session != FindRemoteSession(controlled_remote_id_)) {
    view.file_drag.reset();
    ReleasePressedMouseButtons();
    return true;
  }

  const auto& main = view.window;
  const auto* detached = ui_->input_display < 0 ? nullptr :
      &*view.display_windows.at(ui_->input_display).window;
  const auto& source = detached ? detached->window() : main->window();
  const float top = detached ? detached->get_video_area_top() : main->get_video_area_top();
  const auto screen = DragScreenPoint(source, position.x, position.y + top, view.drag);
  DisplayDrag::Hit hit;
  bool external = false;
  if (screen) {
    const DisplayDragTarget target(*screen, view.drag);
    external = target.external;
    const int selected = session->selected_display_.load();
    if (!external && view.Visible()) {
      if (auto local = target.LocalPoint(main->window(), main->get_session_title())) {
        hit.display = selected;
        const float inset = main->get_video_area_top();
        if (view.DisplayDragReady(selected) &&
            !main->invoke_is_local_control_area(local->x, local->y - inset))
          hit = DisplayDrag::Hit::FromClient(selected, *local, inset, view.VideoFrame(),
                                              main->window().scale_factor());
      }
    }
    if (hit.display < 0 && !external) {
      for (auto& [slot, display] : view.display_windows) {
        const auto& window = display.window;
        const auto& native = window->window();
        if (!native.is_visible() || native.is_minimized()) continue;
        if (auto local = target.LocalPoint(native, window->get_display_title())) {
          hit.display = slot;
          const float inset = window->get_video_area_top();
          if (!view.DisplayDragReady(slot) ||
              window->invoke_is_local_control_area(local->x, local->y - inset)) break;
          const auto bounds = ContainedVideoBounds(window->get_video_area_width(),
              window->get_video_area_height(), window->get_source_width(), window->get_source_height());
          hit = DisplayDrag::Hit::FromClient(slot, *local, inset, bounds, native.scale_factor());
          break;
        }
      }
    }
  }

  switch (drag->Resolve(hit, release, external)) {
    case Route::Source:
      return false;
    case Route::Hold:
      return true;
    case Route::Cancel:
      view.file_drag.reset();
      CancelRemoteDrag();
      return true;
    case Route::LocalDrop:
      if (view.file_drag) return false;
      [[fallthrough]];
    case Route::LastPoint:
      hit = {ui_->pointer_display, VideoPoint{ui_->pointer_x, ui_->pointer_y}};
      break;
    case Route::Target:
      break;
  }
  // Invalidate any pending drag-source lookup before it can cancel the host's
  // drag (Escape + button up) or enqueue a download.
  view.file_drag.reset();
  if (release && drag->crossed && keyboard_capturer_is_started_ &&
      !keyboard_capturer_uses_window_events_) {
    // Apply any queued Ctrl/Shift change before deciding copy vs. move.
    devices_.DrainCapturedKeyboardInput();
    if (!drag) return true;  // A local shortcut may have ended capture.
  }
  SendMappedPointer(session, button, kind, *hit.point, hit.display, false);
  return true;
}

bool GuiApplication::DeferDisplayDrop(const std::shared_ptr<RemoteSession>& session, int source,
                                      uint64_t layout_generation, const RemoteAction& up) {
  if (!keyboard_.PastePending()) return false;
  // A slot can be closed and reopened with the same remote binding while
  // waiting for the clipboard. Keep neither the session nor its windows alive.
  const auto frame = [view = FindStreamView(session->remote_id_)](int slot)
      -> std::weak_ptr<gui_detail::DisplayWindowFrame> {
    if (view) {
      auto it = view->display_windows.find(slot);
      if (it != view->display_windows.end()) return it->second.frame;
    }
    return {};
  };
  const int target = up.mouse_display;
  return keyboard_.DeferPointerForPaste(up, 0, false,
      [this, weak = std::weak_ptr(session), generation = session->input_generation_.load(),
       selected = session->selected_display_.load(), revision = up.display_revision,
       source, target, layout_generation, from = frame(source), to = frame(target)] {
        const auto session = weak.lock();
        const auto* view = FindStreamView(controlled_remote_id_);
        if (!session || !view || view->session != session || !focus_on_stream_window_ ||
            session != FindRemoteSession(controlled_remote_id_) || session->closing_ ||
            session->input_generation_ != generation || !session->control_mouse_ || session->view_only_ ||
            session->display_subscription_reset_ || !session->display_input_supported_ ||
            !session->display_windows_.RoutesByDisplay() || ui_->PointerDisplay(*session) != source ||
            session->selected_display_ != selected || session->displays_.Revision() != revision)
          return false;
        const auto selection = session->displays_.SelectionOr({selected});
        if (selection.current != selected || selection.pending >= 0) return false;
        const auto ready = [&](int slot, const auto& original) {
          if (!session->display_windows_.Unchanged(slot, layout_generation) ||
              !view->DisplayDragReady(slot)) return false;
          if (slot != selected) {
            const auto& subscribed = view->subscribed_displays;
            const auto it = view->display_windows.find(slot);
            if (it == view->display_windows.end() || it->second.frame != original.lock() ||
                !std::binary_search(subscribed.begin(), subscribed.end(), slot)) return false;
          }
          RemoteAction probe{};
          probe.type = ControlType::mouse;
          probe.mouse_display = slot;
          return session->displays_.Stamp(probe) && probe.display_revision == revision;
        };
        return ready(source, from) && ready(target, to);
      });
}

void GuiApplication::CancelRemoteDrag() {
  ReleasePressedMouseButtons(false, 0, /*cancel_drag=*/true);
}

void GuiApplication::CancelFileDrag(StreamView& view, bool escape_pressed) {
  auto drag = std::move(view.file_drag);
  if (!drag || drag->handed_off || !drag->outside || controlled_remote_id_ != view.session->remote_id_ ||
      !ui_->gallery_control_id.empty() || ui_->input_display >= 0 || !ui_->pressed_mouse_buttons.count(1)) return;
  // A timed-out or superseded release might still be a file drag. Escape
  // first so releasing over the last remote folder cannot move the original.
  if ((drag->drop_target.valid() && !drag->paths) || escape_pressed) CancelRemoteDrag();
  else if (drag->drop_target.valid()) ReleasePressedMouseButtons();
}

bool GuiApplication::HandleFileDrag(StreamView& view, int button, int kind, VideoPoint position) {
  using Kind = slint::PointerEventKind;
  const auto event = static_cast<Kind>(kind);
  auto drag = view.file_drag;
  if (!drag) return false;
  if (event == Kind::Down || view.window->get_modal_visible() || view.session->view_only_ ||
      ui_->input_display >= 0 || !ui_->gallery_control_id.empty()) {
    CancelFileDrag(view);
    return false;
  }
  if (drag->drop_target.valid()) return true;
  const bool release = event == Kind::Up && button == static_cast<int>(slint::PointerEventButton::Left);
  if (!release && event != Kind::Move) return false;
  auto& window = view.window->window();
  const auto size = window.size();
  const float y = position.y + view.window->get_video_area_top();
  drag->outside = position.x < 0 || y < 0 || position.x * window.scale_factor() >= size.width ||
                  y * window.scale_factor() >= size.height;
  if (release && !drag->outside) {
    view.file_drag.reset();
    return drag->handed_off;
  }
  if (!drag->requested && (drag->outside ||
      std::hypot(position.x - drag->press.x, position.y - drag->press.y) >= 4)) {
    drag->requested = true;
    const auto session = view.session;
    const std::weak_ptr<StreamView::FileDrag> current = drag;
    if (!transfers_.browser().ReadDragSources(session->remote_id_, drag->origin.first, drag->origin.second,
        [this, session, current](std::vector<std::string> paths) {
          slint::invoke_from_event_loop([this, session, current, paths = std::move(paths)]() mutable {
            const auto drag = current.lock();
            auto* view = FindStreamView(session->remote_id_);
            if (!drag || !view || view->session != session || view->file_drag != drag) return;
            drag->paths = std::move(paths);
            FinishFileDrag(*view);
          });
        })) { view.file_drag.reset(); return false; }
  }
  if (release) {
    const auto point = DragScreenPoint(window, position.x, y, view.drag);
    if (!point) { view.file_drag.reset(); return drag->handed_off; }
    drag->drop_target = transfers_.browser().CaptureDropTarget(view.session->remote_id_, point->x, point->y);
    drag->release_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  }
  FinishFileDrag(view);
  return drag->handed_off || drag->drop_target.valid();
}

void GuiApplication::FinishFileDrag(StreamView& view) {
  auto drag = view.file_drag;
  if (!drag || !drag->paths) return;
  if (view.session->closing_ || view.session->view_only_ || !view.session->stream_window_open_ ||
      controlled_remote_id_ != view.session->remote_id_ || ui_->input_display >= 0) {
    view.file_drag.reset();
    return;
  }
  if (drag->paths->empty()) { CancelFileDrag(view); return; }
  if (!drag->outside || (ui_->display_drag && !drag->drop_target.valid())) return;
  // Only cancel a confirmed file drag. An ordinary drag that leaves the
  // window still receives its normal remote button-up.
  if (!drag->handed_off && ui_->pressed_mouse_buttons.count(1)) {
    CancelRemoteDrag();
    drag->handed_off = true;
  }
  if (!drag->handed_off || !drag->drop_target.valid()) return;
  view.file_drag.reset();
  auto error = [weak = slint::ComponentWeakHandle(view.window), language = localization_language_index_] {
    slint::invoke_from_event_loop([weak, language] {
      if (auto target = weak.lock()) (*target)->invoke_show_drop_error(UiText(localization::Literal(
          "无法发送到此位置，请在文件管理器中选择目标目录。", language)));
    });
  };
  if (!transfers_.DownloadDrop(view.session->remote_id_, std::move(*drag->paths), std::move(drag->drop_target), error))
    error();
}
#endif

bool GuiApplication::PrepareSensitivityCapture(StreamView& view, VideoPoint local, bool pressed) {
#ifndef __OHOS__
  using Capture = StreamView::SensitivityCapture;
  auto& stream = view.window;
  if (config_center_->GetMouseSensitivityPercent() == 100) return true;
  const auto bounds = view.VideoFrame();
  if (!bounds || view.session->view_only_ || stream->get_fullscreen_transitioning()) return false;
  auto& state = view.sensitivity_capture;
  if (view.WaitingForSensitivityReentry()) {
    // The original surface owns the entire chord, including buttons pressed
    // after the handoff. Re-enter relative mode only after its last up.
    if (!ui_->pressed_mouse_buttons.empty()) return true;
    if (!bounds->Contains(local)) {
      if (state == Capture::WarpedEdge) return false;
      state = Capture::Ready;
      return false;
    }
    if (state == Capture::WarpedEdge) {
      // A queued move can still carry the coordinates from before the warp.
      constexpr float kReentryInset = 2;
      const auto edge = *view.sensitivity_exit_edge;
      if (!bounds->HasReenteredFrom(local, edge, kReentryInset)) return false;
      auto native = StreamPointerPosition(stream->window());
      if (!native) return false;
      native->y -= stream->get_video_area_top();
      if (!bounds->HasReenteredFrom(*native, edge, kReentryInset) ||
          stream->invoke_is_local_control_area(native->x, native->y)) return false;
      local = *native;
    } else if (!pressed) {
      if (state == Capture::Handoff) state = Capture::HandoffInside;
      return false;
    }
    state = Capture::Ready;
  }
  if (state == Capture::Ready && bounds->Contains(local) &&
      !stream->invoke_is_local_control_area(local.x, local.y)) {
    if (!stream->window().set_relative_mouse_capture(true)) {
      state = Capture::Unavailable;
    } else {
      keyboard_.TakeEscapePress();
      state = Capture::Active;
      view.sensitivity_motion.Start(local, *bounds);
      auto& cursor = stream->global<ui::RemoteCursor>();
      cursor.set_adjusted_y(local.y);
      cursor.set_adjusted_x(local.x);
      cursor.set_outside_video(false);
      stream->set_sensitivity_capture_active(true);
    }
  }
#endif
  return true;
}

void GuiApplication::EndSensitivityCapture(StreamView& view, std::optional<VideoPoint> handoff,
                                           std::optional<VideoEdge> edge, bool keep_drag) {
#ifndef __OHOS__
  using Capture = StreamView::SensitivityCapture;
  if (view.sensitivity_capture != Capture::Active) return;
  view.sensitivity_capture = Capture::Handoff;
  if (!keep_drag && ui_->gallery_control_id.empty() && controlled_remote_id_ == view.session->remote_id_)
    ReleasePressedMouseButtons();
  auto& stream = view.window;
  const auto& window = stream->window();
  const auto place_handoff = [&] {
    if (!handoff) return false;
    const auto video_top = stream->get_video_area_top();
    if (edge) {
      if (const auto bounds = view.VideoFrame()) {
        constexpr float kEdgeExitOffset = 4;
        const auto outside = bounds->OffsetFromEdge(view.sensitivity_motion.Position(), *edge,
                                                    kEdgeExitOffset);
        const float pixel = 1 / std::max(1.0f, window.scale_factor());
        const auto inside = bounds->Clamp(bounds->OffsetFromEdge(*handoff, *edge, -pixel));
        // At the outermost display edge, land just inside the frame.
        if (PlaceStreamControlPointer(window, outside.x, video_top + outside.y, true) ||
            PlaceStreamControlPointer(window, inside.x, video_top + inside.y, true)) return true;
      }
    }
    return PlaceStreamControlPointer(window, handoff->x, video_top + handoff->y);
  };
  if (keep_drag) {
    for (int button : ui_->pressed_mouse_buttons)
      stream->invoke_hand_off_sensitivity_drag(static_cast<slint::PointerEventButton>(button));
  } else {
    stream->invoke_reset_pressed_input();
  }
  bool placed = false;
#if defined(__APPLE__)
  // Quartz can place the cursor while it is still disassociated.
  placed = place_handoff();
  window.set_relative_mouse_capture(false);
#else
  // Windows and X11 must remove confinement before moving the hidden cursor.
  window.release_relative_mouse_capture([&] { placed = place_handoff(); });
#endif
  view.sensitivity_exit_edge = placed ? edge : std::nullopt;
  stream->global<ui::RemoteCursor>().invoke_reset();
  stream->set_sensitivity_capture_active(false);
  view.sensitivity_motion = {};
  if (placed) {
    if (edge) {
      view.sensitivity_capture = Capture::WarpedEdge;
    } else if (stream->invoke_is_local_control_area(handoff->x, handoff->y)) {
      view.sensitivity_capture = Capture::Ready;
    }
  }
#endif
}

bool GuiApplication::FlushSensitivityCapture(StreamView& view) {
#ifndef __OHOS__
  auto& stream = view.window;
  const auto bounds = view.VideoFrame();
  const int percent = config_center_->GetMouseSensitivityPercent();
  double dx = 0, dy = 0;
  if (!bounds || percent == 100 || !stream->window().take_relative_mouse_motion(dx, dy)) {
    EndSensitivityCapture(view);
    return false;
  }
  if (keyboard_.TakeEscapePress()) {
    CancelFileDrag(view);
    EndSensitivityCapture(view, bounds->Clamp(view.sensitivity_motion.Position()));
    return false;
  }
  const auto previous = view.sensitivity_motion.Position();
  const auto point = view.sensitivity_motion.Move(dx, dy, *bounds, percent);
  if (view.file_drag && (dx || dy))
    HandleFileDrag(view, 0, static_cast<int>(slint::PointerEventKind::Move), point);
  // Keep the remote drag captured until its last button-up has been sent.
  const bool can_handoff = ui_->pressed_mouse_buttons.empty();
  // The toolbar can sit over a black bar. Use the attempted motion only for
  // local hit testing, and keep the displayed and forwarded hotspot in-frame.
  const VideoBounds surface{0, 0, stream->get_video_area_width(), stream->get_video_area_height()};
  const auto toolbar_target = surface.Clamp(view.sensitivity_motion.ProjectedPosition());
  if (can_handoff && stream->invoke_is_local_control_area(toolbar_target.x, toolbar_target.y)) {
    EndSensitivityCapture(view, toolbar_target);
    return false;
  }
  if (point.x != previous.x || point.y != previous.y) {
    auto& cursor = stream->global<ui::RemoteCursor>();
    cursor.set_adjusted_y(point.y);
    cursor.set_adjusted_x(point.x);
    SendPointerInput(static_cast<int>(slint::PointerEventButton::Other),
                     static_cast<int>(slint::PointerEventKind::Move), point.x, point.y, false);
  }
  const auto edge = view.sensitivity_motion.ExitEdge();
  const bool file_drag = view.file_drag && view.file_drag->paths && !view.file_drag->paths->empty();
  const bool keep_drag = file_drag || ui_->display_drag.has_value();
  if ((can_handoff || keep_drag) && edge && !stream->get_fullscreen_enabled()) {
    // Native placement can round to a physical pixel. Stay at least one
    // physical pixel inside the exclusive frame edges.
    const float pixel = 1 / std::max(0.01f, stream->window().scale_factor());
    const VideoPoint target{std::min(point.x, std::max(bounds->left, bounds->right - pixel)),
                            std::min(point.y, std::max(bounds->top, bounds->bottom - pixel))};
    EndSensitivityCapture(view, target, edge, keep_drag);
    return false;
  }
#endif
  return true;
}

std::optional<VideoPoint> GuiApplication::MapRemotePointer(
    RemoteSession& session, float x, float y, bool apply_sensitivity) {
  const bool gallery = !ui_->gallery_control_id.empty();
  auto* view = FindStreamView(session.remote_id_);
  if (!gallery && !view) return std::nullopt;
  if (ui_->input_display >= 0) {
    const auto& window = view->display_windows.at(ui_->input_display).window;
    return MapVideoPoint(x, y, window->get_video_area_width(), window->get_video_area_height(),
                         window->get_source_width(), window->get_source_height(),
                         window->window().scale_factor());
  }
  const auto width = gallery ? ui_->wall->get_gallery_video_width()
                             : view->window->get_video_area_width();
  const auto height = gallery ? ui_->wall->get_gallery_video_height()
                              : view->window->get_video_area_height();
  std::optional<VideoBounds> bounds;
  if (gallery) {
    std::lock_guard lock(session.video_frame_mutex_);
    bounds = ContainedVideoBounds(width, height, session.video_width_, session.video_height_);
  } else {
    bounds = view->VideoFrame();
  }
  if (!bounds) return std::nullopt;
  const float scale = gallery ? ui_->wall->window().scale_factor()
                              : view->window->window().scale_factor();
  if (!apply_sensitivity) return bounds->Normalize({x, y}, scale);
  if (!gallery && view->sensitivity_capture == StreamView::SensitivityCapture::Active)
    return bounds->Normalize(view->sensitivity_motion.Position(), scale);

  const auto& cursor = gallery ? ui_->wall->global<ui::RemoteCursor>()
                               : view->window->global<ui::RemoteCursor>();
  if (!std::isfinite(width) || !std::isfinite(height) ||
      !(width > 0 && height > 0 && x >= 0 && x < width && y >= 0 && y < height)) {
    cursor.set_adjusted_x(-1);
    cursor.set_outside_video(true);
    return std::nullopt;
  }
  const int percent = config_center_->GetMouseSensitivityPercent();
  if (percent != 100) {
    auto& motion = gallery ? ui_->pointer_motion : view->sensitivity_motion;
    if (!cursor.get_adjusted()) {
      if (!bounds->Contains({x, y})) return std::nullopt;
      motion.Start({x, y}, *bounds);
    }
    const auto adjusted = motion.Update({x, y}, *bounds, percent);
    x = adjusted.x;
    y = adjusted.y;
    cursor.set_adjusted_y(y);
    cursor.set_adjusted_x(x);
  }
  const auto point = bounds->Normalize({x, y}, scale);
  cursor.set_outside_video(!point);
  // The stream takes over local hover after this callback. Do not send the
  // covered move, press or scroll to the peer.
  if (percent != 100 && !gallery && ui_->pressed_mouse_buttons.empty() &&
      view->window->invoke_is_local_control_area(x, y)) {
    return std::nullopt;
  }
  return point;
}

void GuiApplication::SyncPointerShift(bool shift) {
  if (ui_->gallery_control_id.empty() && !start_keyboard_capturer_) return;
  if (keyboard_capturer_is_started_ && !keyboard_capturer_uses_window_events_) {
    // A native Shift edge may already be queued for the next UI tick.
    devices_.DrainCapturedKeyboardInput();
  } else {
    keyboard_.SyncPointerShift(shift);
  }
}

void GuiApplication::EndGameMouse(StreamView& view) {
  if (!view.window->get_game_mode_enabled()) return;
  view.game_exit_requested = false;
  view.window->set_game_mode_enabled(false);
  if (view.window->get_game_mouse_active()) {
    if (controlled_remote_id_ == view.session->remote_id_ && ui_->gallery_control_id.empty())
      ReleasePressedMouseButtons(true);
    view.window->set_game_mouse_active(false);
#ifndef __OHOS__
    view.window->window().set_relative_mouse_capture(false);
#endif
  }
  view.window->invoke_reset_pressed_input();
}

bool GuiApplication::FlushGameMouseMotion(StreamView& view) {
#ifndef __OHOS__
  double dx = 0, dy = 0;
  if (view.game_exit_requested) {
    EndGameMouse(view);
    return false;
  }
  if (!view.window->get_game_mouse_active()) return true;
  if (view.window->window().take_relative_mouse_motion(dx, dy)) {
    if (dx || dy) {
      const float gain = config_center_->GetMouseSensitivityPercent() / 100.0f;
      RemoteAction action{};
      action.type = ControlType::mouse;
      action.m = view.game_motion.Move(dx * gain, dy * gain);
      if (action.m.dx || action.m.dy) SendRemoteInput(action);
    }
    return true;
  }
#endif
  EndGameMouse(view);
  return false;
}

void GuiApplication::FlushPointerMove() {
  ui_->pointer_timer.stop();
  auto move = std::exchange(ui_->pending_move, std::nullopt);
  if (!move) return;
  const auto session = ui_->move_session.lock();
  if (session && session == FindRemoteSession(controlled_remote_id_) && session->control_mouse_ &&
      move->mouse_display == ui_->pointer_display &&
      (ui_->display_drag ? ui_->DisplayDragCurrent(*session, move->mouse_display)
                         : move->mouse_display == ui_->PointerDisplay(*session))) {
    SendRemoteInput(*move);
    ui_->next_pointer_send = std::chrono::steady_clock::now() + 4ms;
  }
}

void GuiApplication::SendPointerInput(int button, int kind, float x, float y,
                                      bool shift, bool relative) {
  auto props = FindRemoteSession(controlled_remote_id_);
  if (!props || !props->peer_ || !props->control_mouse_) {
    return;
  }
  if (kind == 0) {
    // Losing mouse capture can cancel a gesture before the focus event.
    if (!ui_->gallery_control_id.empty() && gallery_group_control_id_.empty())
      ReleasePressedInput();
    else
      ReleaseControl();
    return;
  }
  if (kind == 2 && !ui_->pressed_mouse_buttons.count(button)) return;
  auto point = relative ? VideoPoint{} : MapRemotePointer(*props, x, y);
  if (!point) {
    if (kind != 2) return;
    point = VideoPoint{ui_->pointer_x, ui_->pointer_y};
  }
  SendMappedPointer(props, button, kind, *point, relative ? -1 : ui_->PointerDisplay(*props), shift, relative);
}

void GuiApplication::SendMappedPointer(const std::shared_ptr<RemoteSession>& props, int button, int kind,
                                        VideoPoint point, int display, bool shift, bool relative) {
  RemoteAction action{};
  action.type = ControlType::mouse;
  action.m = {};
  action.m.x = point.x;
  action.m.y = point.y;
  action.m.relative = relative;
  action.mouse_display = display;
  // Slint enum order: Cancel=0, Down=1, Up=2, Move=3.
  if (kind == 3) {
    action.m.flag = MouseFlag::move;
  } else if (kind == 1 || kind == 2) {
    const auto flag = PointerButtonFlag(button, kind == 1);
    if (!flag) return;
    if (kind == 1 && IsSideButton(*flag) && !props->side_buttons_supported_ &&
        gallery_group_control_id_ != controlled_remote_id_) return;
    action.m.flag = *flag;
  } else {
    return;
  }

#ifndef __OHOS__
  std::optional<DisplayDrag> drop;
  if (ui_->display_drag && ui_->display_drag->crossed) {
    // The hit window can outlive the advertised output. Check the new target
    // before sending any motion or draining the previous pending position.
    const bool release = action.m.flag == MouseFlag::left_up;
    if ((release || display != ui_->pointer_display) && !ui_->DisplayDragCurrent(*props, display)) {
      CancelRemoteDrag();
      return;
    }
    if (release) drop = ui_->display_drag;
  }
  // A reliable endpoint supersedes only an identical, still-unsent move.
  const auto& pending = ui_->pending_move;
  if (drop && pending && pending->mouse_display == display && pending->m.x == point.x &&
      pending->m.y == point.y && pending->display_revision == drop->revision &&
      ui_->move_session.lock() == props) {
    ui_->pending_move.reset();
  }
#endif
  if (kind != 3 || display != ui_->pointer_display) FlushPointerMove();
  if (kind == 1) {
    SyncPointerShift(shift);
    ui_->pressed_mouse_buttons.insert(button);
#ifndef __OHOS__
    auto* view = FindStreamView(props->remote_id_);
    if (button == static_cast<int>(slint::PointerEventButton::Left) && display >= 0 &&
        ui_->pressed_mouse_buttons.size() == 1 && ui_->gallery_control_id.empty() &&
        view && view->session == props && !view->display_windows.empty() &&
        view->DisplayDragReady(display) && !view->window->get_game_mode_enabled() &&
        props->display_windows_.RoutesByDisplay() && CanUseGlobalPointerPosition() &&
        window_work_area::CanPosition(view->window->window())) {
      const auto layout = props->display_windows_.LayoutGeneration();
      if (!props->display_windows_.Unchanged(display, layout)) {
        ui_->pressed_mouse_buttons.erase(button);
        return;
      }
      ui_->display_drag = DisplayDrag{display, props->displays_.Revision(), layout};
      if (ui_->drag_capture) *ui_->drag_capture = true;
    }
#endif
  }
  if (ui_->display_drag) action.display_revision = ui_->display_drag->revision;
  if (kind == 2) {
    ui_->pressed_mouse_buttons.erase(button);
    if (button == static_cast<int>(slint::PointerEventButton::Left)) ui_->EndDisplayDrag();
  }
  ui_->pointer_display = action.mouse_display;
  ui_->pointer_x = point.x;
  ui_->pointer_y = point.y;
#ifndef __OHOS__
  if (drop) {
    if (!DeferDisplayDrop(props, drop->source, drop->layout_generation, action)) SendDisplayDrop(action);
    return;
  }
#endif
  if (kind == 3 && !relative) {
    // Send the first move immediately. Keep the latest absolute endpoint of a
    // burst and flush it before a click or scroll. Relative deltas are additive.
    ui_->pending_move = action;
    ui_->move_session = props;
    const auto delay = ui_->next_pointer_send - std::chrono::steady_clock::now();
    if (delay <= decltype(delay)::zero()) FlushPointerMove();
    else if (!ui_->pointer_timer.running())
      ui_->pointer_timer.start(slint::TimerMode::SingleShot,
          std::chrono::ceil<std::chrono::milliseconds>(delay), [this] { FlushPointerMove(); });
    return;
  }
  SendRemoteInput(action);
}

void GuiApplication::SendScrollInput(float delta_x, float delta_y, float x,
                                     float y, bool shift, bool precise, bool relative) {
  if (ui_->display_drag && ui_->display_drag->crossed) return;
  FlushPointerMove();
  auto props = FindRemoteSession(controlled_remote_id_);
  if (!props || !props->peer_ || !props->control_mouse_) {
    return;
  }
  const auto point = relative ? VideoPoint{} : MapRemotePointer(*props, x, y);
  if (!point) {
    return;
  }
  RemoteAction action{};
  action.type = ControlType::mouse;
  action.m.x = point->x;
  action.m.y = point->y;
  action.m.relative = relative;
  action.mouse_display = relative ? -1 : ui_->PointerDisplay(*props);
  const bool vertical = std::abs(delta_y) >= std::abs(delta_x);
  const float delta = vertical ? delta_y : delta_x;
  action.m.flag =
      vertical ? MouseFlag::wheel_vertical : MouseFlag::wheel_horizontal;
  ui_->pointer_display = action.mouse_display;
  ui_->pointer_x = point->x;
  ui_->pointer_y = point->y;
  SyncPointerShift(shift);
  SendRemoteInput(action, delta, precise);
}

#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
KeyboardLayoutMode GuiApplication::CurrentKeyboardLayoutMode(MappedTypingKeys& keys) {
  if (controlled_remote_id_.empty()) return KeyboardLayoutMode::Physical;
  if (auto* view = FindStreamView(controlled_remote_id_);
      ui_->input_display < 0 && ui_->gallery_control_id.empty() && view && view->window->get_game_mode_enabled())
    return KeyboardLayoutMode::Physical;
  if (gallery_group_control_id_ != controlled_remote_id_) {
    const auto props = FindRemoteSession(controlled_remote_id_);
    if (!props) return KeyboardLayoutMode::Physical;
    std::lock_guard lock(props->remote_version_mutex_);
    keys.Include(props->key_profile_);
    return props->keyboard_layout_mode_.load();
  }
  // A group shares one physical key state. Use text only when every
  // recipient can consume the same sequence of commits and shortcuts.
  std::shared_lock lock(remote_sessions_mutex_);
  auto mode = KeyboardLayoutMode::Text;
  bool has_recipient = false;
  for (const auto& [id, props] : remote_sessions_) {
    if (!props || !props->peer_ || props->closing_ || props->view_only_ ||
        props->connection_status_ != MiniRtcConnectionConnected) continue;
    std::lock_guard version_lock(props->remote_version_mutex_);
    keys.Include(props->key_profile_);
    const auto peer_mode = props->keyboard_layout_mode_.load();
    if (peer_mode == KeyboardLayoutMode::Physical) return peer_mode;
    mode = (std::min)(mode, peer_mode);
    has_recipient = true;
  }
  return has_recipient ? mode : KeyboardLayoutMode::Physical;
}
#endif

void GuiApplication::SendKeyInput(const std::string& text, bool pressed,
                                  bool control, bool alt, bool shift,
                                  bool meta) {
  (void)control;
  (void)alt;
  (void)meta;
  auto props = FindRemoteSession(controlled_remote_id_);
  if (!props || !props->peer_ || !props->control_mouse_ ||
      props->connection_status_.load() != MiniRtcConnectionConnected) {
    return;
  }


  // Native capture forwards the event independently. Slint keyboard events
  // are used only by platforms whose native capture backend is unavailable.
  if (keyboard_capturer_is_started_ && !keyboard_capturer_uses_window_events_) {
    return;
  }

#ifdef __APPLE__
  if (IsMacCrossDeskKeyboardEvent()) return;
#endif
  const int virtual_key = SlintKeyToWindowsVk(text);
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  const auto character = DecodeFirstUtf8CodePoint(text);
  MappedTypingKeys mapped_keys;
  const auto layout_mode = CurrentKeyboardLayoutMode(mapped_keys);
#ifdef __APPLE__
  const bool mapped = mapped_keys.Matches(virtual_key, meta, shift, alt, control);
#else
  const bool mapped = mapped_keys.Matches(virtual_key, control, shift, alt, meta);
#endif
  if (character > 0x20 && !(character >= 0x7f && character <= 0x9f) &&
      !(character >= 0xF700 && character <= 0xF8FF) &&
      !mapped && TranslatesLayoutKeys(layout_mode) &&
      !mapped_keys.ShortcutHeld([this](int vk) { return keyboard_.HasWindowPress(vk); }) && (
#if defined(__linux__) && !defined(__OHOS__)
          keyboard_.UsesWaylandWindow() ||
#endif
          !keyboard_.HasWindowPress(virtual_key))) {
    // Slint already provides layout-resolved text when the native hook is unavailable.
    bool text_chord = !control && !alt;
#ifdef _WIN32
    if (!text_chord && !meta && character <= 0xffff &&
        keyboard_.HasWindowPress(VK_RMENU) && !keyboard_.HasWindowPress(VK_LMENU) &&
        !keyboard_.HasWindowPress(VK_RCONTROL)) {
      // Right Alt is also an ordinary shortcut modifier on some layouts.
      const SHORT stroke = VkKeyScanExW(static_cast<wchar_t>(character), GetKeyboardLayout(0));
      text_chord = stroke != -1 && (HIBYTE(stroke) & 6) == 6;  // Ctrl + Alt
    }
#elif defined(__APPLE__)
    // Slint maps Command to control and Control to meta. Option selects characters.
    text_chord = !control;
#endif
    if (!meta && text_chord) {
#ifdef _WIN32
      const bool caps_lock = (GetKeyState(VK_CAPITAL) & 1) != 0;
#elif defined(__linux__) && !defined(__OHOS__)
      // The X11 window fallback receives layout-resolved letters too.
      XkbStateRec state{};
      const bool caps_lock = virtual_key >= 'A' && virtual_key <= 'Z' &&
          !keyboard_.UsesWaylandWindow() && ui_->x11_focus_display &&
          XkbGetState(ui_->x11_focus_display, XkbUseCoreKbd, &state) == Success &&
          (state.mods & LockMask);
#else
      constexpr bool caps_lock = false;
#endif
      const bool prefer_key = text.size() == 1 &&
          ImeTypingKey(character, shift, layout_mode, caps_lock) == virtual_key;
      keyboard_.SyncPointerShift(shift);
#ifdef _WIN32
      // Slint can receive the first letter before the native hook starts.
      // Its text already includes the local toggle. Leave IME keys, AltGr
      // and composed text on their normal paths.
      if (layout_mode == KeyboardLayoutMode::Text && !control && !alt &&
          text.size() == 1 && virtual_key >= 'A' && virtual_key <= 'Z' &&
          UsTypingKey(character).vk == virtual_key && focus_on_stream_window_ &&
          config_center_->IsGlobalKeyboardHookEnabled() &&
          props->caps_lock_.Resolve(caps_lock, true) != caps_lock) {
        const char letter = static_cast<char>(shift != props->caps_lock_.effective
            ? virtual_key : virtual_key + ('a' - 'A'));
        keyboard_.SendWindowKey(virtual_key, pressed, shift, false, std::string(1, letter));
        return;
      }
#endif
      keyboard_.SendWindowKey(virtual_key, pressed, shift, false, text, prefer_key);
      return;
    }
  }
#endif
  keyboard_.SendWindowKey(virtual_key, pressed, shift, text == "\x13");
}

void GuiApplication::OpenFileDialog(const std::string& title,
                                   std::function<void(std::string)> completion) {
  if (!ui_ || exit_) return;
  if (ui_->file_dialog_open) {
    completion({});
    return;
  }
  ui_->file_dialog_open = true;
  std::weak_ptr<void> lifetime = ui_->file_dialog_lifetime;
  auto finished = [this, lifetime, completion = std::move(completion)](std::string path) {
    // Native callbacks can arrive after cancellation during application exit.
    if (lifetime.expired()) return;
    ui_->file_dialog_open = false;
    if (!exit_) completion(std::move(path));
  };
#if defined(__APPLE__)
  OpenNativeFileDialog(title, std::move(finished));
#else
  const char* path =
      tinyfd_openFileDialog(title.c_str(), "", 0, nullptr, nullptr, 0);
  finished(path ? path : "");
#endif
}

#if _WIN32
void GuiApplication::CancelWindowsPathDialog() {
  auto& picker = ui_->path_dialog;
  if (!picker) return;
  picker->stop.request_stop();
  if (picker->kind == WindowsPathKind::receive_folder) {
    ui_->Window(picker->gallery)->set_receive_folder_pending(false);
  } else {
    for (const auto& window : {ui_->main, ui_->wall}) window->set_feedback_exporting(false);
  }
  picker.reset();
  ui_->file_dialog_open = false;
}

void GuiApplication::PollWindowsPathDialog() {
  auto& picker = ui_->path_dialog;
  if (!picker) return;
  auto& window = ui_->Window(picker->gallery);
  const bool save = picker->kind == WindowsPathKind::diagnostic_zip;
  if (save && !window->get_feedback_open()) {
    CancelWindowsPathDialog();
    return;
  }
  if (picker->result.wait_for(0ms) != std::future_status::ready) return;
  auto result = std::move(picker->result);
  picker.reset();
  ui_->file_dialog_open = false;
  if (!save) window->set_receive_folder_pending(false);
  try {
    auto path = result.get();
    if (save) {
      SaveDiagnosticLogs(std::move(path));
    } else if (window->get_settings_open() && !path.empty()) {
      window->set_file_save_path(UiText(path));
    }
  } catch (const std::exception& error) {
    LOG_WARN("Windows file dialog failed: {}", error.what());
    if (save) FinishDiagnosticExport(feedback::ExportError::write_failed);
  }
}
#endif

std::string GuiApplication::DiagnosticReport(bool failure) const {
  const bool custom = config_center_->IsSelfHosted();
  const auto host = custom ? config_center_->GetSignalServerHost() : config_center_->GetDefaultServerHost();
  const int port = custom ? config_center_->GetSignalServerPort() : config_center_->GetDefaultSignalServerPort();
  char report[2048]{};
  if (MiniRtcReadDiagnosticReport(DiagnosticDirectory().c_str(), host.c_str(), port,
                                  failure, report, sizeof(report)) != 0) return {};
  return std::string("CrossDesk ") + CROSSDESK_VERSION + " (" + SDL_GetPlatform() + ")\n" + report;
}

void GuiApplication::ExportDiagnosticLogs(bool gallery_window) {
  if (!ui_ || exit_ || ui_->file_dialog_open || ui_->diagnostic_export.valid()) return;
  for (const auto& window : {ui_->main, ui_->wall}) {
    window->set_feedback_exporting(true);
    window->set_feedback_status("");
    window->set_feedback_saved_path("");
    window->set_feedback_succeeded(false);
  }
  const auto filename = feedback::DiagnosticFileName();
  const auto title = localization::Literal("导出诊断日志", localization_language_index_);
#ifdef _WIN32
  if (!ui_->StartPathDialog(gallery_window, WindowsPathKind::diagnostic_zip, title, filename))
    FinishDiagnosticExport(feedback::ExportError::write_failed);
#else
  (void)gallery_window;
  ui_->file_dialog_open = true;
  std::weak_ptr<void> lifetime = ui_->file_dialog_lifetime;
  auto finished = [this, lifetime](std::string path) {
    if (lifetime.expired()) return;
    ui_->file_dialog_open = false;
    if (!exit_) SaveDiagnosticLogs(std::move(path));
  };
#if defined(__APPLE__)
  SaveNativeFileDialog(title, filename, std::move(finished));
#elif defined(__OHOS__)
  const char* folder = tinyfd_selectFolderDialog(title.c_str(), "");
  finished(folder ? std::string(folder) + "/" + filename : "");
#else
  const char* filters[] = {"*.zip"};
  const char* path = tinyfd_saveFileDialog(title.c_str(), filename.c_str(), 1,
                                         filters, "ZIP archive");
  finished(path ? path : "");
#endif
#endif
}

void GuiApplication::SaveDiagnosticLogs(std::string path) {
  if (path.empty()) {
    for (const auto& window : {ui_->main, ui_->wall}) window->set_feedback_exporting(false);
    return;
  }
  try {
    auto destination = PathFromUtf8(path);
    auto extension = PathToUtf8(destination.extension());
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    // A save dialog only confirms replacement of the path it displayed.
    bool check_exists = extension != ".zip";
    if (check_exists) {
      destination += ".zip";
      path += ".zip";
    }
#ifdef __OHOS__
    check_exists = true;  // A folder picker never confirms replacement.
#endif
    ui_->diagnostic_saved_path = std::move(path);
    feedback::DiagnosticLogDirectories directories{};
    directories.application = exec_log_path_;
    directories.transport = PathFromUtf8(dll_log_path_);
#ifdef _WIN32
    if (managed_host_frontend_) {
      directories.host = PathFromUtf8(local_host_status_.diagnostic_log_directory);
      directories.host_components = PathFromUtf8(local_host_status_.diagnostic_component_directory);
      directories.using_last_host_directories = !local_host_ || !local_host_->Connected() ||
          !local_host_status_.values.contains("diagnostic_log_directory");
    }
#endif
    ui_->diagnostic_export = std::async(std::launch::async,
        [directories = std::move(directories), destination, check_exists]() mutable {
          if (check_exists && std::filesystem::exists(destination))
            return feedback::ExportResult{feedback::ExportError::write_failed};
#ifdef _WIN32
          directories.user_profile = platform::GetLogPath("CrossDesk");
#endif
          get_logger()->flush();
          return feedback::ExportDiagnostics(directories, destination, CROSSDESK_VERSION);
        });
  } catch (...) {
    FinishDiagnosticExport(feedback::ExportError::write_failed);
  }
}

void GuiApplication::PollDiagnosticExport() {
  if (!ui_->diagnostic_export.valid() ||
      ui_->diagnostic_export.wait_for(0ms) != std::future_status::ready) return;
  feedback::ExportResult result{feedback::ExportError::write_failed};
  try { result = ui_->diagnostic_export.get(); } catch (...) {}
  FinishDiagnosticExport(result.error);
}

void GuiApplication::FinishDiagnosticExport(feedback::ExportError error) {
  const char* message = "无法保存诊断包，请选择其他位置重试。";
  switch (error) {
    case feedback::ExportError::none:
      message = "诊断日志已导出，请将 ZIP 附到 GitHub Issue。"; break;
    case feedback::ExportError::no_logs:
      message = "没有找到可导出的日志。"; break;
    case feedback::ExportError::read_failed:
      message = "无法读取日志，请稍后重试。"; break;
    case feedback::ExportError::write_failed: break;
  }
  const bool succeeded = error == feedback::ExportError::none;
  for (const auto& window : {ui_->main, ui_->wall}) {
    window->set_feedback_exporting(false);
    window->set_feedback_succeeded(succeeded);
    window->set_feedback_status(UiText(localization::Literal(message, localization_language_index_)));
    window->set_feedback_saved_path(UiText(succeeded ? ui_->diagnostic_saved_path : ""));
  }
}

bool GuiApplication::OpenUrl(const std::string& url) {
  return SDL_OpenURL(url.c_str());
}

void GuiApplication::SyncAudioPlayback() {
  const bool wall_open = ui_ && ui_->wall->window().is_visible();

  std::lock_guard delivery_lock(audio_delivery_mutex_);
  std::shared_lock lock(remote_sessions_mutex_);
  for (const auto& [id, props] : remote_sessions_) {
    const bool allowed = !props->closing_ && !props->recovery_from_ &&
        props->connection_status_ == MiniRtcConnectionConnected &&
        props->audio_capture_button_pressed_ &&
        (props->stream_window_open_ || (wall_open && props->wall_managed_));
    if (props->audio_allowed_.exchange(allowed) != allowed)
      props->preview_needs_sync_ = true;
    if (!allowed) devices_.ClearAudio(id);
  }
}

void GuiApplication::ReleasePressedInput(InputReset reset) {
  ui_->pending_move.reset();
  ui_->pointer_timer.stop();
  ui_->next_pointer_send = {};
  {
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [_, session] : remote_sessions_) session->scroll_ = {};
  }
#ifndef __OHOS__
  // Detect an unsent drag before either reset clears its paste queue.
  if (ui_->display_drag && keyboard_.DiscardDeferredDrag()) {
    ui_->pressed_mouse_buttons.erase(static_cast<int>(slint::PointerEventButton::Left));
    ui_->EndDisplayDrag();
  }
#endif
  ResetPointerMotion();
  keyboard_.ForceReleasePressedKeys(reset == InputReset::DisplaySwitch);
  auto* view = FindStreamView(controlled_remote_id_);
#ifndef __OHOS__
  if (view) view->file_drag.reset();
#endif
  if (view && ui_->gallery_control_id.empty()) EndGameMouse(*view);
  ReleasePressedMouseButtons();
  if (view && ui_->gallery_control_id.empty()) {
    if (reset == InputReset::KeepLocalUi) view->window->invoke_reset_pressed_input();
    else view->window->invoke_reset_input_state();
  }
}

void GuiApplication::ReleasePressedMouseButtons(bool relative, int only_button, bool cancel_drag) {
  const auto left = static_cast<int>(slint::PointerEventButton::Left);
  uint64_t drag_revision = 0;
#ifndef __OHOS__
  if ((cancel_drag || ui_->display_drag) && (!only_button || only_button == left)) {
    if (ui_->display_drag && ui_->display_drag->crossed) {
      cancel_drag = true;
      drag_revision = ui_->display_drag->revision;
    }
    ui_->EndDisplayDrag();
    ui_->pending_move.reset();
    ui_->pointer_timer.stop();
    if (cancel_drag && ui_->pressed_mouse_buttons.count(left)) {
      // A deferred press never reached the host. Otherwise cancel and
      // release together, without replaying any queued drag motion later.
      if (keyboard_.DiscardDeferredDrag()) ui_->pressed_mouse_buttons.erase(left);
      else SendDragEscape(drag_revision);
    }
  }
#endif
  for (int button : ui_->pressed_mouse_buttons) {
    if (only_button && button != only_button) continue;
    RemoteAction action{};
    action.type = ControlType::mouse;
    action.m = {};
    action.m.relative = relative;
    action.mouse_display = ui_->pointer_display;
    action.m.x = ui_->pointer_x;
    action.m.y = ui_->pointer_y;
    const auto flag = PointerButtonFlag(button, false);
    if (!flag) continue;
    action.m.flag = *flag;
    if (button == left) action.display_revision = drag_revision;
    const auto source = cancel_drag && button == left
        ? InputSource::RemoteCommand : InputSource::Physical;
    SendRemoteInput(action, 0, false, {}, source);
  }
  if (only_button) ui_->pressed_mouse_buttons.erase(only_button);
  else ui_->pressed_mouse_buttons.clear();
}

void GuiApplication::ReleaseInput(bool preserve_local_ui) {
  if (ui_->releasing_input) return;
  ui_->releasing_input = true;
  clipboard_.SetInputCaptured(nullptr);
  focus_on_stream_window_ = false;
  devices_.StopKeyboardCapturer();
#if defined(__linux__) && !defined(__OHOS__)
  keyboard_.SetWaylandSurface(nullptr);
  devices_.SetXWaylandKeyboardWindow(0);
#endif
  ReleasePressedInput(preserve_local_ui ? InputReset::KeepLocalUi : InputReset::All);
  if (auto props = FindRemoteSession(controlled_remote_id_)) {
    ++props->input_generation_;
    props->legacy_display_input_.DiscardPending();
    props->clipboard_focused_ = false;
  }
  controlled_remote_id_.clear();
  ui_->input_display = -1;
  ui_->queued_tab_display = -1;
  ui_->window_toggle_requested = false;
  ui_->view_only_toggle_key = 0;
  start_keyboard_capturer_ = false;
  ui_->releasing_input = false;
}

void GuiApplication::ReleaseControl(bool preserve_local_ui) {
  if (ui_->releasing_input) return;
  auto gallery = FindRemoteSession(ui_->gallery_control_id);
  if (gallery) gallery->clipboard_target_ = RemoteSession::ClipboardTarget::Inactive;
  ReleaseInput(preserve_local_ui);
  gallery_group_control_id_.clear();
  ui_->wall->set_gallery_group_controlling(false);
  ui_->wall->set_gallery_remote_cursor_shape(
      static_cast<int>(RemoteCursorShape::default_cursor));
  if (!ui_->gallery_control_id.empty()) {
    ui_->gallery_control_id.clear();
    ui_->wall->set_gallery_controlling(false);
    if (gallery) {
      gallery->control_mouse_ = ui_->gallery_previous_mouse_control;
      gallery->enable_mouse_control_ = gallery->control_mouse_;
    }
  }
}

void GuiApplication::ShowGalleryWindow() {
  if (!ui_) return;
  auto& window = ui_->wall->window();
  if (!window.is_visible()) {
    ReleaseControl();
    std::vector<std::shared_ptr<RemoteSession>> sessions;
    {
      std::shared_lock lock(remote_sessions_mutex_);
      for (const auto& [_, props] : remote_sessions_)
        if (props && !props->closing_ && !props->FilesOnly()) sessions.push_back(props);
    }
    for (const auto& props : sessions) {
      props->resume_audio_after_wall_ =
          props->stream_window_open_ && props->audio_capture_button_pressed_;
      MuteRemoteAudio(props);
    }
    // The original monitor may have disappeared while DeskHub was hidden.
    if (!ui_->gallery_shown || (!ui_->gallery_window.wall_maximized &&
                                !ui_->gallery_window.wall_fullscreen)) {
      ui_->gallery_window.BeginRestore();
      RestoreWindowGeometry(true, true);
      ui_->gallery_shown = true;
    }
    need_to_send_recent_connections_ = true;
    ui_->wall->show();
  }
  window.set_minimized(false);
#if defined(__APPLE__)
  ConfigureMainWindowChrome(window.appkit_view(), true);
  MacActivateWindow(window.appkit_view());
  ui_->gallery_native_titlebar_attempts = 30;
#elif defined(_WIN32)
  ConfigureWindowsWindowIcons(window.win32_hwnd());
  SetForegroundWindow(window.win32_hwnd());
#elif defined(__linux__) && !defined(__OHOS__)
  if (!ui_->x11_focus_display) ui_->x11_focus_display = XOpenDisplay(nullptr);
  X11ActivateWindow(ui_->x11_focus_display, std::string(ui_->wall->get_window_title()));
#endif
  ui_->gallery_synced = {};
  SyncGallery();
}

void GuiApplication::CloseGalleryWindow() {
  if (!ui_) return;
  if (ui_->wall->get_lan_open()) {
    ui_->wall->invoke_lan_cancel_connect();
    ui_->wall->set_lan_open(false);
  }
  if (!ui_->gallery_control_id.empty()) ReleaseControl();
  // A foreground reconnect or presence probe may target the same device as a
  // wall request. Cancel wall work by origin, never by its device ID alone.
  ui_->batch_operations.clear();
  const auto background = [](const auto& entry) { return entry.second.mode.background; };
  std::erase_if(pending_reconnects_, background);
  std::erase_if(reconnect_errors_, background);
  std::vector<std::shared_ptr<RemoteSession>> wall_only;
  {
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [_, props] : remote_sessions_) {
      if (props->FilesOnly()) continue;
      if (!props->stream_window_open_) {
        wall_only.push_back(props);
        continue;
      }
      // Minimized windows still own their session. Drop preview limits before
      // SyncGallery computes the next subscription for the independent window.
      if (props->wall_managed_.exchange(false)) props->preview_needs_sync_ = true;
      if (std::exchange(props->resume_audio_after_wall_, false) && !props->closing_)
        props->audio_capture_button_pressed_ = true;
    }
  }
  for (const auto& props : wall_only) RemoveRemoteSession(props);
  ui_->wall->invoke_reset_gallery_transient();
  ui_->wall->set_alias_open(false);
  ui_->wall->set_rename_group_open(false);
  ui_->wall->set_delete_open(false);
  ui_->wall->set_device_group_open(false);
  ui_->wall->set_self_host_settings_open(false);
  ui_->wall->set_settings_open(false);
  ui_->wall->set_about_open(false);
  ui_->wall->set_messages_open(false);
  ResetSettingsUi(true);
  ui_->gallery_requested_auth.clear();
  ui_->gallery_auth_id.clear();
  // The same dialog also handles pending connections from the main window.
  SyncConnectionDialog();
  SyncWindowGeometry(true);
  ui_->gallery_transition.Cancel();
  ui_->wall->set_gallery_transitioning(false);
  ui_->window_saved = {};
  SaveGalleryWindowState();
#if defined(__APPLE__)
  // Restore application presentation options while the wall is hidden. Its
  // remembered fullscreen preference is applied again on the next open.
  if (IsGalleryWindowFullscreen()) {
    SetGalleryWindowFullscreen(false);
    ui_->gallery_window.BeginRestore();
  }
#endif
  ui_->wall->hide();
  ui_->gallery_synced = {};
  SyncGallery();
  SyncStreamWindows();
}

void GuiApplication::ToggleGalleryFullscreen() {
  if (!ui_ || !ui_->wall->window().is_visible() ||
      ui_->gallery_transition.Active()) return;
#if defined(__APPLE__)
  const bool fullscreen = IsGalleryWindowFullscreen();
#else
  const bool fullscreen = ui_->wall->window().is_fullscreen();
#endif
  const bool target = !(ui_->gallery_window.Restoring()
                            ? ui_->gallery_window.wall_fullscreen : fullscreen);
  ui_->gallery_transition.Begin(target, std::chrono::steady_clock::now());
  // Fullscreen only changes presentation. End held gestures before blocking
  // input, but retain the controlled session and its keyboard focus.
  if (!ui_->gallery_control_id.empty()) ReleasePressedInput();
  ui_->wall->set_gallery_transitioning(true);
  ui_->gallery_synced = {};
}

void GuiApplication::SaveGalleryWindowState() {
  if (ui_->wall->get_gallery_resizing() ||
      (ui_->main->window().is_visible() && ui_->connection_window.Restoring()) ||
      (ui_->wall->window().is_visible() && ui_->gallery_window.Restoring()) ||
      ui_->gallery_transition.Active()) return;
  const auto now = std::chrono::steady_clock::now();
  if (now - ui_->window_saved > 1s || exit_) {
    nlohmann::json state{{"version", 2},
                         {"tile_width", ui_->wall->get_gallery_tile_width()},
                         {"focus_rail_height", ui_->wall->get_gallery_focus_rail_height()},
                         {"fullscreen", ui_->gallery_window.wall_fullscreen},
                         {"maximized", ui_->gallery_window.wall_maximized}};
    if (ui_->gallery_window.wall_size) {
      state["width"] = int(std::lround(ui_->gallery_window.wall_size->width));
      state["height"] = int(std::lround(ui_->gallery_window.wall_size->height));
    }
    if (ui_->gallery_window.wall_position) {
      state["wall_x"] = ui_->gallery_window.wall_position->x;
      state["wall_y"] = ui_->gallery_window.wall_position->y;
      state["wall_position_scale"] = ui_->gallery_window.position_scale;
    }
    if (ui_->connection_window.connection_position) {
      state["connection_x"] = ui_->connection_window.connection_position->x;
      state["connection_y"] = ui_->connection_window.connection_position->y;
      state["connection_position_scale"] = ui_->connection_window.position_scale;
    }
    const auto text = state.dump();
    if (text != ui_->saved_window_signature &&
        gallery::WriteAtomically(std::filesystem::path(cache_path_) / "deskhub.json.window", text))
      ui_->saved_window_signature = text;
    ui_->window_saved = now;
  }
}

bool GuiApplication::AddGalleryDevice(const std::string& input,
                                      const std::string& password,
                                      const std::string& group,
                                      bool remember_password, bool direct) {
  const auto error = [this](const char* zh) {
    ui_->wall->set_gallery_notice(UiText(
        localization::Literal(zh, localization_language_index_).c_str()));
    return false;
  };
  auto updated = ui_->gallery;
  std::string id;
  if (direct) {
    if (!LanAvailable()) return error("IP 连接未就绪");
    try {
      id = updated.RegisterLanEndpoint(Trim(input));
    } catch (const std::exception& e) {
      ui_->wall->set_gallery_notice(
          ui_->wall->global<ui::LanStrings>().invoke_error_message(UiText(e.what())));
      return false;
    }
    if (!lan::ValidPassword(password))
      return error("访问密码必须为 6 位英文字母或数字，区分大小写。");
  } else {
    id = gallery::Workspace::NormalizeId(input);
    if (!gallery::Workspace::ValidId(id))
      return error("请输入有效的 9 位设备 ID");
    if (password.empty() || password.size() > 6 ||
        password.find_first_not_of(
            "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz") !=
            std::string::npos)
      return error("请输入 1–6 位英文字母或数字密码");
#if defined(__linux__) && !defined(__OHOS__)
    if (x11_desktop_) return error("登录界面远控结束后才能发起 ID 连接。");
#endif
    if (!signal_connected_ && !DetachedHostFrontend())
      return error("尚未连接服务器，请稍后重试");
  }
  if (const auto active = FindRemoteSession(id); active && active->recovery_from_)
    return error("该设备正在连接，请稍候");
  using State = SlintUi::BatchOperation::State;
  for (const auto& operation : ui_->batch_operations)
    if (operation.id == id && operation.action == "connect" &&
        (operation.state == State::Queued || operation.state == State::Running))
      return error("该设备正在连接，请稍候");

  auto target_group = group;
  const auto validation = ui_->gallery.ResolveAssignmentGroup(
      target_group, ReservedGroupNames(localization_language_index_));
  if (const auto* message = GroupNameErrorMessage(validation)) return error(message);
  updated.Add(id, target_group);
  if (!updated.Save(ui_->gallery_path))
    return error("保存失败，请重试");
  ui_->gallery = std::move(updated);
  ui_->gallery_hidden_active_ids.erase(id);
  if (auto props = FindRemoteSession(id); props && !props->FilesOnly()) {
    props->wall_managed_ = true;
    MuteRemoteAudio(props);
  }
  for (auto& operation : ui_->batch_operations)
    if (operation.id == id && operation.action == "connect" &&
        operation.state == State::AwaitingPassword)
      operation.state = State::Finished;
  SlintUi::BatchOperation operation;
  operation.id = id;
  operation.action = "connect";
  power_.Cancel(id, true);
  operation.password = password;
  operation.remember_password = remember_password;
  ui_->batch_operations.push_back(std::move(operation));
  if (!direct) ui_->gallery_requested_auth = id;
  ui_->gallery_focus.clear();
  ui_->wall->set_gallery_group_index(0);
  const auto ids = ui_->gallery.Ids();
  ui_->gallery.page = (std::find(ids.begin(), ids.end(), id) - ids.begin()) /
                      ui_->gallery.capacity;
  ui_->gallery_synced = {};
  ui_->wall->set_gallery_notice("");
  return true;
}

bool GuiApplication::ImportGalleryRecent(const std::string& input_group) {
  auto updated = ui_->gallery;
  std::vector<std::string> ids;
  for (size_t i = 0; i < ui_->gallery_recent_model->row_count(); ++i) {
    const auto device = ui_->gallery_recent_model->row_data(i);
    if (device && device->selected && !device->added &&
        !ui_->gallery.Contains(std::string(device->id))) {
      if (device->endpoint.empty()) {
        ids.emplace_back(device->id);
      } else {
        try {
          ids.push_back(updated.RegisterLanEndpoint(std::string(device->endpoint)));
        } catch (const std::exception& e) {
          ui_->wall->set_gallery_notice(
              ui_->wall->global<ui::LanStrings>().invoke_error_message(UiText(e.what())));
          return false;
        }
      }
    }
  }
  if (ids.empty()) return false;
  auto group = input_group;
  const auto validation = ui_->gallery.ResolveAssignmentGroup(
      group, ReservedGroupNames(localization_language_index_));
  if (const auto* message = GroupNameErrorMessage(validation)) {
    ui_->wall->set_gallery_notice(
        UiText(localization::Literal(message, localization_language_index_)));
    return false;
  }
  updated.AddMany(ids, group);
  if (!updated.Save(ui_->gallery_path)) {
    ui_->wall->set_gallery_notice(UiText(
        localization::Literal("保存失败，请重试", localization_language_index_)));
    return false;
  }
  ui_->gallery = std::move(updated);
  // Import only membership. Existing recent credentials remain in their own
  // store and are looked up by the normal connect action when requested.
  for (const auto& id : ids) {
    ui_->gallery_hidden_active_ids.erase(id);
    if (auto props = FindRemoteSession(id); props && !props->FilesOnly() && !props->recovery_from_) {
      props->wall_managed_ = true;
      MuteRemoteAudio(props);
    }
  }
  ui_->gallery_focus.clear();
  ui_->gallery.selected.clear();
  ui_->wall->set_gallery_batch(false);
  const int group_index = group.empty() ? 0 :
      int(std::find(ui_->gallery.groups.begin(), ui_->gallery.groups.end(), group) -
          ui_->gallery.groups.begin()) + 1;
  ui_->wall->set_gallery_group_index(group_index);
  const auto visible = ui_->gallery.Ids(group);
  ui_->gallery.page = (std::find(visible.begin(), visible.end(), ids.front()) -
                      visible.begin()) / ui_->gallery.capacity;
  ui_->gallery_synced = {};
  ui_->wall->set_gallery_notice("");
  return true;
}

void GuiApplication::DeviceGroupAction(const std::string& action,
                                      const std::string& value,
                                      bool gallery_window) {
  auto& editor = ui_->group_editors[gallery_window];
  auto& main = ui_->Window(gallery_window);
  main->set_device_group_error("");
  if (action == "close") {
    editor.id.clear();
    editor.options->set_vector({});
  } else if (action == "open") {
    editor.id = value;
    std::vector<ui::DeviceGroupOption> options;
    options.push_back({"", true});
    for (const auto& name : ui_->gallery.groups) {
      const bool selected = std::any_of(
          ui_->gallery.members.begin(), ui_->gallery.members.end(),
          [&](const auto& m) { return m.id == value && m.group == name; });
      options.push_back({UiText(name), selected});
      if (selected) options.front().selected = false;
    }
    editor.options->set_vector(options);
    main->set_device_group_options(editor.options);
  } else if (action == "toggle" && !editor.id.empty()) {
    bool grouped = false;
    for (size_t i = 1; i < editor.options->row_count(); ++i) {
      auto option = *editor.options->row_data(i);
      if (value.empty()) option.selected = false;
      else if (std::string(option.name) == value) option.selected = !option.selected;
      grouped |= option.selected;
      editor.options->set_row_data(i, option);
    }
    editor.options->set_row_data(0, {"", !grouped});
    if (value.empty()) main->set_device_group_new_name("");
  }
}

bool GuiApplication::SaveDeviceGroups(const std::string& new_group,
                                      bool gallery_window) {
  auto& editor = ui_->group_editors[gallery_window];
  auto& main = ui_->Window(gallery_window);
  const auto& id = editor.id;
  if (!gallery::Workspace::ValidMemberId(id)) return false;
  std::vector<std::string> names;
  for (size_t i = 0; i < editor.options->row_count(); ++i) {
    const auto option = *editor.options->row_data(i);
    if (option.selected && !option.name.empty()) names.emplace_back(option.name);
  }
  auto name = new_group;
  const auto validation = ui_->gallery.ResolveAssignmentGroup(
      name, ReservedGroupNames(localization_language_index_));
  if (const auto* message = GroupNameErrorMessage(validation)) {
    main->set_device_group_error(
        UiText(localization::Literal(message, localization_language_index_)));
    return false;
  }
  if (!name.empty()) names.push_back(name);

  auto updated = ui_->gallery;
  if (!updated.SetGroups(id, names) || !updated.Save(ui_->gallery_path)) {
    main->set_device_group_error(UiText(
        localization::Literal("保存失败，请重试", localization_language_index_)));
    return false;
  }
  // Removing an empty group shifts indices. Retain the filter by name instead
  // of accidentally switching to a different group at the old index.
  const int index = ui_->wall->get_gallery_group_index();
  const auto current = index > 0 && index <= int(ui_->gallery.groups.size())
                           ? ui_->gallery.groups[index - 1] : std::string{};
  ui_->gallery = std::move(updated);
  const auto found = std::find(ui_->gallery.groups.begin(),
                               ui_->gallery.groups.end(), current);
  ui_->wall->set_gallery_group_index(
      found == ui_->gallery.groups.end() ? 0
      : int(found - ui_->gallery.groups.begin()) + 1);
  // Group edits never enroll or unhide a device, or take ownership of an
  // existing session. Only the explicit wall-add actions do that.
  ui_->gallery_synced = {};
  main->set_device_group_error("");
  SyncMainWindow();
  SyncGallery();
  return true;
}

bool GuiApplication::RenameGroup(const std::string& old_name,
                                 const std::string& new_name,
                                 bool gallery_window) {
  auto& window = ui_->Window(gallery_window);
  const auto fail = [&](const char* key) {
    window->set_rename_group_error(
        UiText(localization::Literal(key, localization_language_index_)));
    return false;
  };
  const auto trimmed = gallery::Workspace::TrimGroupName(new_name);
  if ((new_name == old_name || trimmed == old_name) && ui_->gallery.HasGroup(old_name)) {
    window->set_rename_group_error("");
    return true;
  }
  const auto validation = ui_->gallery.ValidateRenameGroup(
      old_name, new_name, ReservedGroupNames(localization_language_index_));
  if (const auto* message = GroupNameErrorMessage(validation)) return fail(message);

  auto updated = ui_->gallery;
  if (!updated.RenameGroup(old_name, trimmed) ||
      !updated.Save(ui_->gallery_path)) {
    return fail("保存失败，请重试");
  }

  const int wall_index = ui_->wall->get_gallery_group_index();
  std::string wall_group =
      wall_index > 0 && wall_index <= int(ui_->gallery.groups.size())
          ? ui_->gallery.groups[wall_index - 1]
          : std::string{};
  if (wall_group == old_name) wall_group = trimmed;

  ui_->gallery = std::move(updated);
  if (wall_group.empty()) {
    ui_->wall->set_gallery_group_index(0);
  } else {
    const auto found = std::find(ui_->gallery.groups.begin(),
                                 ui_->gallery.groups.end(), wall_group);
    ui_->wall->set_gallery_group_index(
        found == ui_->gallery.groups.end()
            ? 0
            : int(found - ui_->gallery.groups.begin()) + 1);
  }
  if (ui_->recent_group_filter == old_name)
    ui_->recent_group_filter = trimmed;
  if (std::string(ui_->wall->get_gallery_import_group()) == old_name)
    ui_->wall->set_gallery_import_group(UiText(trimmed));

  // Keep any open device group dialogs in both windows synchronized in place.
  for (auto& editor : ui_->group_editors) {
    for (size_t row = 1; row < editor.options->row_count(); ++row) {
      auto option = *editor.options->row_data(row);
      if (std::string(option.name) == old_name) {
        option.name = UiText(trimmed);
        editor.options->set_row_data(row, option);
      }
    }
  }
  window->set_rename_group_error("");
  ui_->gallery_synced = {};
  SyncMainWindow();
  SyncGallery();
  return true;
}

bool GuiApplication::DeleteGroup(const std::string& name) {
  auto updated = ui_->gallery;
  if (!updated.DeleteGroup(name)) return true;
  if (!updated.Save(ui_->gallery_path)) return false;

  const auto removed = std::find(ui_->gallery.groups.begin(), ui_->gallery.groups.end(), name);
  const int removed_index = int(removed - ui_->gallery.groups.begin()) + 1;
  const int selected = ui_->wall->get_gallery_group_index();
  ui_->gallery = std::move(updated);
  if (selected == removed_index) ui_->wall->set_gallery_group_index(0);
  else if (selected > removed_index) ui_->wall->set_gallery_group_index(selected - 1);
  if (ui_->recent_group_filter == name) ui_->recent_group_filter.reset();

  // A device editor can still be open in the other window.
  for (auto& editor : ui_->group_editors) {
    if (editor.options->row_count() == 0) continue;
    std::vector<ui::DeviceGroupOption> options;
    for (size_t row = 0; row < editor.options->row_count(); ++row) {
      auto option = *editor.options->row_data(row);
      if (std::string(option.name) != name) options.push_back(option);
    }
    options.front().selected = std::none_of(options.begin() + 1, options.end(),
        [](const auto& option) { return option.selected; });
    editor.options->set_vector(options);
  }
  ui_->gallery_synced = {};
  SyncMainWindow();
  SyncGallery();
  return true;
}

void GuiApplication::GalleryAction(const std::string& action,
                                   const std::string& value,
                                   bool gallery_window) {
  if (action == "power") { OpenPower(value); return; }
  if (action == "file-manager") {
    RequestFileTransfer(value, gallery_window);
    return;
  }
  if (action == "power-selection") { OpenPowerSelection(); return; }
  if (action == "input-focus") {
    if (gallery_window && !ui_->gallery_control_id.empty()) {
      ui_->gallery_video_focused = value == "gained";
      SyncGalleryInputFocus();
    }
    return;
  }
  using OperationState = SlintUi::BatchOperation::State;
  auto& wall = ui_->gallery;
  ui_->gallery_synced = {};
  if (action == "settings-open") {
    ReleaseControl();
    ResetSettingsUi(gallery_window);
#if defined(__linux__) && !defined(__OHOS__)
    ui_->UpdatePortalSettings();
#endif
    return;
  }
  if (action == "network-open") {
    ReleaseControl();
    ui_->gallery_network_synced = {};
    return;
  }
  const auto tr = [this](const char* zh) {
    return UiText(localization::Literal(zh, localization_language_index_).c_str());
  };
  if (action == "recent-open") {
    ReleaseControl();
    need_to_send_recent_connections_ = true;
    ui_->wall->set_gallery_notice("");
    const int group_index = ui_->wall->get_gallery_group_index();
    ui_->wall->set_gallery_import_group(UiText(
        group_index > 0 && group_index <= int(wall.groups.size())
            ? wall.groups[group_index - 1] : ""));
    std::vector<ui::GalleryRecentDevice> devices;
    std::set<std::string> seen;
    int available = 0;
    for (const auto& [_, recent] : recent_connections_) {
      if (!recent.controller_id.empty()) continue;
      const bool direct = !recent.lan.address.empty();
      const auto id = direct ? Thumbnail::LanRecordId(recent.lan.address, recent.lan.port)
                             : recent.remote_id;
      if (!gallery::Workspace::ValidMemberId(id) || !seen.insert(id).second) continue;
      ui::GalleryRecentDevice device{};
      device.id = UiText(id);
      if (direct) device.endpoint = UiText(lan::FormatEndpoint(recent.lan.address, recent.lan.port));
      device.name = UiText(settings_.RecentConnectionDisplayName(recent));
      const auto online = direct ? std::nullopt : device_presence_cache_.GetOnline(id);
      device.online = online.value_or(false);
      device.presence_known = online.has_value();
      device.added = wall.Contains(id);
      device.selected = device.added;
      if (!device.added) ++available;
      devices.push_back(std::move(device));
    }
    ui_->gallery_recent_model->set_vector(std::move(devices));
    ui_->wall->set_gallery_recent_devices(ui_->gallery_recent_model);
    ui_->wall->set_gallery_recent_selected(0);
    ui_->wall->set_gallery_recent_available(available);
    return;
  }
  if (action == "recent-close") {
    ui_->gallery_recent_model->set_vector({});
    ui_->wall->set_gallery_recent_selected(0);
    ui_->wall->set_gallery_recent_available(0);
    ui_->wall->set_gallery_notice("");
    return;
  }
  if (action == "recent-select" || action == "recent-all") {
    const bool select_all = ui_->wall->get_gallery_recent_selected() <
                           ui_->wall->get_gallery_recent_available();
    int count = 0;
    for (size_t i = 0; i < ui_->gallery_recent_model->row_count(); ++i) {
      auto device = *ui_->gallery_recent_model->row_data(i);
      if (device.added) continue;
      if (action == "recent-all" || std::string(device.id) == value) {
        device.selected = action == "recent-all" ? select_all : !device.selected;
        ui_->gallery_recent_model->set_row_data(i, device);
      }
      if (device.selected) ++count;
    }
    ui_->wall->set_gallery_recent_selected(count);
    return;
  }
  if (action == "add-open") {
    ui_->wall->set_gallery_notice("");
    return;
  } else if (action == "group") {
    ReleaseControl();
    wall.page = 0;
    wall.selected.clear();
    ui_->gallery_focus.clear();
  } else if (action == "selection" || action == "view-mode") {
    ReleaseControl();
    wall.selected.clear();
    ui_->gallery_focus.clear();
  } else if (action == "select") {
    if (!wall.selected.erase(value)) wall.selected.insert(value);
  } else if (action == "all-select") {
    wall.ToggleSelectAll(ui_->gallery_ids);
  } else if (action == "page") {
    ReleaseControl();
    wall.page += value == "next" ? 1 : -1;
    ui_->gallery_focus.clear();
  } else if (action == "focus") {
    ReleaseControl();
    ui_->gallery_focus = value;
  } else if (action == "group-release") {
    // Flush releases to the old group before returning to single-device input.
    ReleasePressedInput();
    gallery_group_control_id_.clear();
    ui_->wall->set_gallery_group_controlling(false);
    if (auto viewer = FindRemoteSession(ui_->gallery_control_id))
      CaptureClipboard(viewer, RemoteSession::ClipboardTarget::Gallery);
  } else if (action == "control" || action == "group-control") {
    ReleaseControl();
    auto props = FindRemoteSession(value);
    if (value != ui_->gallery_focus || !props || props->FilesOnly() || props->view_only_ || !props->peer_ ||
        props->closing_ ||
        props->connection_status_ != MiniRtcConnectionConnected)
      return;
    {
      std::lock_guard lock(props->gallery_frame_mutex_);
      if (!props->gallery_rgba_ ||
          std::chrono::steady_clock::now() - props->gallery_frame_at_ > 5s)
        return;
    }
    // Observe any pre-existing copy before selecting a new file recipient.
    clipboard_.HandleLocalUpdate();
    ui_->gallery_previous_mouse_control = props->control_mouse_;
    ui_->gallery_video_focused = true;
    ui_->gallery_control_id = props->remote_id_;
    controlled_remote_id_ = props->remote_id_;
    if (action == "group-control") gallery_group_control_id_ = props->remote_id_;
    ui_->wall->set_gallery_group_controlling(!gallery_group_control_id_.empty());
    props->control_mouse_ = true;
    props->enable_mouse_control_ = true;
    CaptureClipboard(props, gallery_group_control_id_.empty()
                                ? RemoteSession::ClipboardTarget::Gallery
                                : RemoteSession::ClipboardTarget::Inactive);
    // The gallery window FocusScope owns keyboard input. Native capture stays
    // off so local toolbar/menu events never leak into this remote session.
    start_keyboard_capturer_ = false;
#if defined(__linux__) && !defined(__OHOS__)
    keyboard_.SetWaylandSurface(ui_->wall->window().wayland_surface());
#endif
    SyncKeyboardLocks();
#ifdef __APPLE__
    devices_.UpdateMacRelayTarget(!ui_->gallery_transition.Active());
#endif
    ui_->wall->set_gallery_controlling(true);
  } else if (action == "remove") {
    ReleaseControl();
    auto updated = wall;
    const int group_index = ui_->wall->get_gallery_group_index();
    const std::string group =
        group_index > 0 && group_index <= int(wall.groups.size())
            ? wall.groups[group_index - 1]
            : "";
    updated.Remove(value, group);
    if (updated.Save(ui_->gallery_path)) {
      wall = std::move(updated);
      const auto retained =
          std::find(wall.groups.begin(), wall.groups.end(), group);
      ui_->wall->set_gallery_group_index(
          retained == wall.groups.end() ? 0
          : int(retained - wall.groups.begin()) + 1);
      // Only removing from All devices hides an active session. Removing a
      // group assignment still leaves the device enrolled in the wall.
      if (group.empty())
        ui_->gallery_hidden_active_ids.insert(value);
      ui_->gallery_focus.clear();
    }
  } else if (action == "release") {
    ReleaseControl();
  } else if (action == "connect" || action == "disconnect" || action == "mute" ||
             action == "unmute" || action == "file") {
    std::vector<std::string> ids;
    if (!value.empty())
      ids.push_back(value);
    else
      for (const auto& id : ui_->gallery_ids)
        if (wall.selected.count(id)) ids.push_back(id);
    if (ids.empty()) return;
    if (action == "mute" || action == "unmute") {
      for (const auto& id : ids) {
        if (auto props = FindRemoteSession(id);
            props && !props->closing_ && !props->FilesOnly() &&
            props->connection_status_ == MiniRtcConnectionConnected) {
          props->resume_audio_after_wall_ = false;
          if (action == "mute") {
            MuteRemoteAudio(props);
          } else {
            UnmuteRemoteAudio(props);
          }
        }
      }
      SyncGallery();
      return;
    }
    if (action == "connect" && gallery::Workspace::ValidId(value))
      ui_->gallery_requested_auth = value;
    ReleaseControl();
    if (action == "disconnect") {
      // Disconnect must not wait for long-running file transfers to finish.
      for (const auto& id : ids) DisconnectSession(id);
      SyncGallery();
      return;
    }
    // Capture the selection before the asynchronous file picker opens.
    const auto enqueue = [this, ids, action, value](const std::string& file) {
      RemoteSession::FileTransferInfo queued_file;
      if (action == "file") {
        queued_file.file_path = PathFromUtf8(file);
        const auto name = queued_file.file_path.filename().u8string();
        queued_file.file_name.assign(name.begin(), name.end());
        std::error_code ec;
        if (std::filesystem::is_regular_file(queued_file.file_path, ec)) {
          const auto size = std::filesystem::file_size(queued_file.file_path, ec);
          if (!ec) queued_file.file_size = size;
        } else {
          queued_file.status = RemoteSession::FileTransferStatus::Failed;
        }
        if (ec) queued_file.status = RemoteSession::FileTransferStatus::Failed;
      }
      for (const auto& id : ids) {
        if (action == "connect") power_.Cancel(id, true);
        if (action == "connect" && !value.empty()) {
          if (auto props = FindRemoteSession(id);
              props && props->connection_auth_.Get().password_required) {
            ui_->gallery_auth_id = id;
            show_connection_status_window_ = true;
          }
        }
        const bool pending =
            std::any_of(ui_->batch_operations.begin(),
                        ui_->batch_operations.end(), [&](const auto& t) {
                          return t.id == id && t.action == action &&
                                 (t.state == OperationState::Queued ||
                                  t.state == OperationState::Running ||
                                  t.state == OperationState::AwaitingPassword);
                        });
        // Repeated file selections are distinct transfers, even to a busy peer.
        if (pending && action != "file") continue;
        SlintUi::BatchOperation operation;
        operation.id = id;
        operation.action = action;
        operation.file = file;
        if (action == "file") {
          operation.file_id = file_transfer::Session::NextFileId();
          auto& notification = ui_->transfer_notifications[operation.file_id];
          notification.info = queued_file;
          notification.info.file_id = operation.file_id;
          notification.info.remote_id = id;
          if (queued_file.status == RemoteSession::FileTransferStatus::Failed)
            operation.state = OperationState::Finished;
        }
        ui_->batch_operations.push_back(std::move(operation));
      }
      SyncGallery();
    };
    if (action == "file") {
      OpenFileDialog(std::string(tr("选择分发文件")),
          [enqueue](std::string file) {
            if (!file.empty()) enqueue(file);
          });
    } else {
      enqueue({});
    }
    return;
  }
  SyncGallery();
}

void GuiApplication::RestoreWindowGeometry(bool before_show,
                                           bool gallery_window) {
  if (!ui_) return;
  auto& placement = gallery_window ? ui_->gallery_window : ui_->connection_window;
  if (!placement.RestoringNormal()) return;
  auto& component = ui_->Window(gallery_window);
  auto& window = component->window();
  const auto current_size = window.size();
  auto& fit = ui_->window_fit[gallery_window];
  const float scale = std::max(window.scale_factor(), 1.0f);
  auto& saved = gallery_window ? placement.wall_position : placement.connection_position;
  window_geometry::PlacementRequest request;
  request.frame = window_work_area::NativeFrame(window, component->get_custom_titlebar());
  request.client = {component->get_minimum_window_width(), component->get_minimum_window_height()};
  if (gallery_window && placement.wall_size)
    request.client = {placement.wall_size->width, placement.wall_size->height};
  if (saved && window_work_area::CanPosition(window)) {
    request.position = window_geometry::Point{saved->x, saved->y};
    if (placement.position_scale > 0 && std::isfinite(placement.position_scale))
      request.position_scale = placement.position_scale;
  }
  if (before_show || !fit.target_display) {
    const auto fallback = gallery_window ? window_work_area::DisplayOf(ui_->main->window())
                                         : SDL_GetPrimaryDisplay();
    fit.target_display = window_work_area::TargetDisplay(fallback, request);
    if (!request.position) saved.reset();
  }

  // Re-evaluate the minimum after setting the available client size. Slint
  // includes notices and client-side titlebars in the connection canvas.
  auto display = fit.target_display;
  auto area = window_work_area::Query(display,
      before_show && display ? SDL_GetDisplayContentScale(display) : scale);
  if (!area && display != SDL_GetPrimaryDisplay()) {
    display = SDL_GetPrimaryDisplay();
    area = window_work_area::Query(display, scale);
    request.position.reset();
    saved.reset();
  }
  std::optional<window_geometry::Placement> fitted;
  if (area) {
    fit.Remember(display, *area);
    window_work_area::SetLimits(component, area->ClientLimit(request.frame));
  }
  const float min_width = component->get_minimum_window_width();
  const float min_height = component->get_minimum_window_height();
  auto target_size = placement.RestoreSize(gallery_window, scale, min_height, min_width);
  if (area) {
    request.client = {target_size.width / scale, target_size.height / scale};
    fitted = window_geometry::PlaceWindow(*area, request);
    const auto client = fitted->client;
    target_size = slint::PhysicalSize({uint32_t(std::lround(client.width * scale)),
                                       uint32_t(std::lround(client.height * scale))});
    if (gallery_window)
      placement.preferred.NoteFitted(fitted->clamped ? std::optional(client) : std::nullopt);
  }
  if (before_show) {
    placement.PrepareForShow(window, gallery_window, target_size, std::nullopt);
    if (fitted) window_work_area::SetPosition(window, fitted->position);
    return;
  }
  const bool normal_restored = placement.NormalSizeRestored(current_size, target_size);
  if (!normal_restored && current_size != target_size) window.set_size(target_size);
  if (fitted) window_work_area::SetPosition(window, fitted->position);
  if (normal_restored && gallery_window) {
    if (placement.wall_maximized &&
        !placement.wall_fullscreen) {
#if defined(__APPLE__)
      MaximizeGalleryWindowWithoutAnimation();
#else
      window.set_maximized(true);
#endif
    }
    if (placement.wall_fullscreen) {
#if defined(__APPLE__)
      ConfigureMainWindowChrome(window.appkit_view(), true);
      SetGalleryWindowFullscreen(true);
#elif defined(_WIN32)
      ui_->wall_fullscreen.Set(*component, true);
#else
      window.set_fullscreen(true);
#endif
    }
  }
}

void GuiApplication::SyncWindowGeometry(bool gallery_window) {
  auto& component = ui_->Window(gallery_window);
  auto& window = component->window();
  if (!window.is_visible() || window.is_minimized()) return;
  const auto current_size = window.size();
  auto& placement = gallery_window ? ui_->gallery_window : ui_->connection_window;
  const bool wall_mode = gallery_window;
  const bool transitioning = gallery_window && ui_->gallery_transition.Active();
#if defined(__APPLE__)
  const bool fullscreen = gallery_window && IsGalleryWindowFullscreen();
  // Preserve the saved placement during remote display changes. The fixed
  // connection window follows position only, even on a narrower desktop.
  auto& applied = ui_->followed_frame[gallery_window];
  if (const auto frame = mac_follow_.windows.FrameFor(window.appkit_view(), gallery_window)) {
    if (fullscreen || transitioning || (applied && CGRectEqualToRect(*applied, *frame))) return;
    applied = frame;
    if (gallery_window) {
      const auto chrome = window_work_area::NativeFrame(window, component->get_custom_titlebar());
      const window_geometry::Size client{std::max(1.f, float(frame->size.width) - chrome.width),
                                         std::max(1.f, float(frame->size.height) - chrome.height)};
      window_work_area::SetLimits(component, client);
      window.set_size(slint::LogicalSize({client.width, client.height}));
    }
    window_work_area::SetPosition(window, {int(frame->origin.x), int(frame->origin.y)});
    LOG_INFO("macOS window layout: {} frame={}x{} points",
             gallery_window ? "gallery" : "connection", frame->size.width, frame->size.height);
    return;
  }
  if (applied && !fullscreen && !transitioning) {
    applied.reset();
    ui_->window_fit[gallery_window] = {};
    placement.BeginRestore();
    ui_->restore_ticks[gallery_window] = 0;
  }
  // AppKit infers zoom from the frame. A normal window fitted on both
  // axes also fills visibleFrame and must still finish its normal restore.
  const bool fitted_normal = !placement.wall_maximized &&
      placement.preferred.IsFitted(window_work_area::CurrentSize(window));
  const bool maximized = gallery_window && !fitted_normal && IsGalleryWindowMaximized();
#else
  const bool fullscreen = window.is_fullscreen();
  const bool maximized = gallery_window && window.is_maximized();
#endif
#if defined(_WIN32)
  if (gallery_window)
    component->set_fullscreen_top_padding(ui_->wall_fullscreen.Update(window.win32_hwnd(), fullscreen));
#endif
  if (!transitioning && !placement.Restoring() && !fullscreen && !maximized) {
    auto& fit = ui_->window_fit[gallery_window];
    if (fit.Changed(window)) {
      placement.RememberPosition(gallery_window, window.position(), window.scale_factor());
      placement.wall_fullscreen = false;
      placement.wall_maximized = false;
      placement.BeginRestore();
      ui_->restore_ticks[gallery_window] = 0;
    }
  }
  const float compact_width = component->get_minimum_window_width();
  const float compact_height = component->get_minimum_window_height();
  if (!transitioning && placement.RecoverSizeMismatch(wall_mode, window.position(), current_size,
                                 window.scale_factor(), window.is_visible(),
                                 window.is_minimized(), fullscreen, maximized,
                                 compact_height, compact_width)) {
    ui_->window_fit[gallery_window].target_display = window_work_area::DisplayOf(window);
    ui_->restore_ticks[gallery_window] = 0;
    const auto target = placement.RestoreSize(wall_mode, window.scale_factor(),
                                               compact_height, compact_width);
    LOG_WARN("DeskHub window size mismatch: wall={} client={}x{} scale={}; restoring={}x{}",
             wall_mode, current_size.width, current_size.height,
             window.scale_factor(), target.width, target.height);
  }
  if (placement.Restoring() && ++ui_->restore_ticks[gallery_window] == 120) {
    const auto target = placement.RestoreSize(wall_mode, window.scale_factor(),
                                            compact_height, compact_width);
    LOG_WARN("DeskHub window restore delayed: wall={} client={}x{} target={}x{} scale={} fullscreen={} maximized={}",
             wall_mode, current_size.width, current_size.height, target.width,
             target.height, window.scale_factor(), fullscreen, maximized);
  }
  if (placement.RestoringNormal()) {
    RestoreWindowGeometry(false, gallery_window);
  } else if (placement.Restoring()) {
    if (placement.FinishRestore(wall_mode, current_size, fullscreen, maximized))
      LOG_INFO("DeskHub window restored: {}; client={}x{} scale={} fullscreen={} maximized={}",
               wall_mode ? "wall" : "connection", current_size.width,
               current_size.height, window.scale_factor(), fullscreen, maximized);
  } else if (window.is_visible() && !window.is_minimized() && !transitioning) {
    placement.Observe(wall_mode, window.position(), current_size, window.scale_factor(),
                      fullscreen, maximized, compact_height, compact_width);
  }
}

void GuiApplication::SyncGallery() {
  using OperationState = SlintUi::BatchOperation::State;
  if (!ui_) return;
  SyncAudioPlayback();
  SyncWindowGeometry(false);
  SyncWindowGeometry(true);
  auto& window = ui_->wall->window();
  const auto current_size = window.size();
  if (ui_->observed_gallery_size &&
      (current_size.width != ui_->observed_gallery_size->width ||
       current_size.height != ui_->observed_gallery_size->height)) {
    if (!ui_->gallery_control_id.empty() && !ui_->gallery_transition.Active())
      ReleaseControl();
    // Native resize can redraw before the usual 200ms preview refresh.
    ui_->gallery_synced = {};
  }
  ui_->observed_gallery_size = current_size;
  const bool wall_mode = window.is_visible();
  const bool visible = wall_mode && !window.is_minimized();
  auto& placement = ui_->gallery_window;
  auto& transition = ui_->gallery_transition;
  if (!visible) transition.Cancel();
#if defined(__APPLE__)
  const bool fullscreen = IsGalleryWindowFullscreen();
#else
  const bool fullscreen = window.is_fullscreen();
#endif
  // Apply publishes the requested layout once. A resize notification can
  // still describe the old native state while the fullscreen switch is pending.
  if (wall_mode && !placement.Restoring() && !transition.Active() &&
      fullscreen != ui_->wall->get_gallery_fullscreen()) {
    ReleaseControl();
    ui_->wall->set_gallery_fullscreen(fullscreen);
  }
  const bool use_remote_cursor = config_center_->UseRemoteCursor();
  auto cursor_shape = RemoteCursorShape::default_cursor;
  bool cursor_suppressed = false;
  if (!ui_->gallery_control_id.empty()) {
    // Only the selected control source owns the wall cursor, including group
    // control. Followers can report different shapes without replacing it.
    auto controlled = FindRemoteSession(ui_->gallery_control_id);
    if (!visible || !controlled || controlled->closing_ ||
        controlled->connection_status_ != MiniRtcConnectionConnected) {
      ReleaseControl();
    } else {
      if (!controlled_remote_id_.empty()) RestoreClipboardFocus(*controlled);
      HostPlatform platform;
      {
        std::lock_guard lock(controlled->remote_version_mutex_);
        platform = controlled->remote_platform_;
      }
      std::lock_guard lock(controlled->remote_cursor_state_mutex_);
      if (controlled->remote_cursor_state_received_) {
        cursor_suppressed =
            controlled->remote_cursor_state_.render_mode == CursorRenderMode::embedded;
        if (use_remote_cursor && !cursor_suppressed)
          cursor_shape = controlled->cursor_presentation_.Resolve(SDL_GetTicks(), platform);
      }
    }
  }
  ui_->wall->set_gallery_use_remote_cursor(use_remote_cursor);
  ui_->wall->set_gallery_remote_cursor_suppressed(cursor_suppressed);
  ui_->wall->set_gallery_remote_cursor_shape(static_cast<int>(cursor_shape));
  const auto now = std::chrono::steady_clock::now();
  const float scale = window.scale_factor();
  // A native fullscreen exit can briefly report an icon-sized client. Keep
  // normal geometry recovery out of the transition until that size settles.
  const bool undersized_normal =
      transition.Active() && !fullscreen && !window.is_maximized() &&
      gallery::WindowState::IsUndersized(current_size, scale,
          ui_->wall->get_minimum_window_height(), ui_->wall->get_minimum_window_width());
  const bool size_valid = current_size.width && current_size.height && !undersized_normal;
  const auto action = transition.Advance(now, current_size.width, current_size.height,
                                         scale, fullscreen, placement.Restoring(), size_valid);
  if (action == gallery::FullscreenTransition::Action::Apply) {
    // Keep previews visible while native resizing and the gallery model catch
    // up. Only input and geometry persistence wait for the window to settle.
    ui_->wall->set_gallery_fullscreen(transition.Target());
#if defined(__APPLE__)
    if (!SetGalleryWindowFullscreen(transition.Target())) {
      ui_->wall->set_gallery_fullscreen(fullscreen);
      transition.Cancel();
    } else
#elif defined(_WIN32)
    ui_->wall_fullscreen.Set(*ui_->wall, transition.Target());
#else
    window.set_fullscreen(transition.Target());
#endif
    {
      placement.wall_fullscreen = transition.Target();
    }
    ui_->gallery_synced = {};
  } else if (action == gallery::FullscreenTransition::Action::TimedOut) {
    LOG_WARN("DeskHub fullscreen transition timed out: target={} fullscreen={} client={}x{} scale={}",
             transition.Target(), fullscreen, current_size.width, current_size.height, scale);
    if (!transition.Target() && undersized_normal && !placement.Restoring()) {
      // Recover with the last valid normal position as well as its size.
      placement.wall_fullscreen = false;
      placement.wall_maximized = false;
      placement.BeginRestore();
      ui_->restore_ticks[true] = 0;
    }
  }
  ui_->wall->set_gallery_transitioning(transition.Active());
  if (!transition.Active() && now - ui_->gallery_synced <
      (visible ? 16ms : 200ms))
    return;
  ui_->gallery_synced = now;
  // Track every group, including devices that have never connected, without
  // replacing the recent-device subscription or starting an interactive probe.
  auto presence_ids = ui_->gallery.Ids();
  std::erase_if(presence_ids, [](const auto& id) { return !gallery::Workspace::ValidId(id); });
  if (gallery_presence_ids_ != presence_ids) {
    gallery_presence_ids_ = presence_ids;
    need_to_send_recent_connections_ = true;
  }
  if (ui_->wall->get_gallery_importing()) {
    // Keep the picker selection and ordering stable when presence changes.
    int available = 0, selected = 0;
    for (size_t i = 0; i < ui_->gallery_recent_model->row_count(); ++i) {
      auto device = *ui_->gallery_recent_model->row_data(i);
      const auto props = device.endpoint.empty() ? nullptr : FindRemoteSession(std::string(device.id));
      const auto presence = device.endpoint.empty()
          ? device_presence_cache_.GetOnline(std::string(device.id)) : std::nullopt;
      const bool online = presence.value_or(false) ||
          (props && props->connection_status_ == MiniRtcConnectionConnected && !props->closing_);
      const bool added = ui_->gallery.Contains(std::string(device.id));
      if (device.online != online || device.presence_known != presence.has_value() || device.added != added) {
        device.online = online;
        device.presence_known = presence.has_value();
        if (device.added != added) device.selected = added;
        device.added = added;
        ui_->gallery_recent_model->set_row_data(i, device);
      }
      if (!device.added) {
        ++available;
        if (device.selected) ++selected;
      }
    }
    ui_->wall->set_gallery_recent_available(available);
    ui_->wall->set_gallery_recent_selected(selected);
  }
  const auto tr = [this](const char* zh) -> std::string {
    return localization::Literal(zh, localization_language_index_).c_str();
  };
  const auto endpoint = [this](const std::string& id, const std::shared_ptr<RemoteSession>& props) {
    const auto found = ui_->gallery.lan_endpoints.find(id);
    if (found != ui_->gallery.lan_endpoints.end()) return found->second;
    if (props && props->lan_session_) {
      const auto& target = props->lan_session_->target;
      return lan::FormatEndpoint(target.address, target.port);
    }
    return std::string{};
  };
  const auto name = [this, &endpoint](const std::string& id) {
    for (const auto& [_, recent] : recent_connections_)
      if (recent.remote_id == id)
        return settings_.RecentConnectionDisplayName(recent);
    Thumbnail::RecentConnection device{};
    device.remote_id = id;
    const auto props = FindRemoteSession(id);
    if (props) {
      std::lock_guard lock(props->remote_version_mutex_);
      device.remote_host_name = props->remote_host_name_;
    }
    const auto label = settings_.RecentConnectionDisplayName(device);
    return label == id && Thumbnail::IsLanRecordId(id) ? endpoint(id, props) : label;
  };
  if (visible && ui_->wall->get_gallery_network_open() &&
      now - ui_->gallery_network_synced >= 1s) {
    ui_->gallery_network_synced = now;
    ui_->wall->set_gallery_controller_system(UiText(PlatformVersion(ClientPlatform(), CROSSDESK_VERSION)));
    // This list follows live connections, independently of the wall's current
    // group and page. Never show saved, queued or still-connecting devices.
    std::vector<std::string> connected_ids;
    {
      std::shared_lock lock(remote_sessions_mutex_);
      for (const auto& [id, props] : remote_sessions_)
        if (props && !props->closing_ &&
            props->connection_status_ == MiniRtcConnectionConnected)
          connected_ids.push_back(id);
    }
    std::sort(connected_ids.begin(), connected_ids.end());
    std::vector<ui::GalleryNetworkDevice> devices;
    for (const auto& id : connected_ids) {
      const auto props = FindRemoteSession(id);
      if (!props || props->closing_ ||
          props->connection_status_ != MiniRtcConnectionConnected)
        continue;
      ui::GalleryNetworkDevice device{};
      device.name = UiText(name(props->DeviceRecordId()));
      device.id = UiText(props->lan_session_ ? endpoint(props->DeviceRecordId(), props)
                                             : FormatPeerId(id.c_str()));
      const auto stats = props->net_traffic_stats_.Load();
      const auto mode = props->lan_session_ ? MiniRtcTraversalP2P : props->traversal_mode_.load();
      device.mode = UiText(mode == MiniRtcTraversalP2P
          ? tr("直连")
          : mode == MiniRtcTraversalUnknown
              ? tr("等待统计")
              : tr("中继") + (stats.relay_protocol[0] ? " (" + std::string(stats.relay_protocol) + ")" : ""));
      device.inbound = device.outbound = device.loss = "—";
      device.video_latency = "—";
      // Prefer the wall's own frame path. An independently displayed stream
      // may still supply a measurement for a device outside the current page.
      auto video_latency = props->gallery_video_latency_->Get(now);
      if (!video_latency) video_latency = props->video_latency_->Get(now);
      if (video_latency) {
        const auto ms = video_latency->average_ms;
        device.video_latency = UiText(ms < 1 ? "<1 ms"
            : std::to_string(static_cast<int>(std::lround(ms))) + " ms");
      }
      const auto video = props->received_video_stats_.Get(now);
      device.resolution = video.width > 0 && video.height > 0
          ? UiText(FormatResolution(video.width, video.height))
          : UiText("—");
      device.fps = video.fps ? UiText(std::to_string(*video.fps) + " FPS") : UiText("—");
      const auto codecs = props->net_traffic_stats_.LoadVideoCodecs();
      {
        std::lock_guard lock(props->remote_version_mutex_);
        device.host = UiText(PlatformVersion(props->remote_platform_, props->remote_app_version_));
      }
      device.capture = UiText(codecs.capture_method.empty() ? "—" : codecs.capture_method);
      device.encoder = UiText(codecs.remote_encoder.empty() ? "—" : codecs.remote_encoder);
      device.decoder = UiText(codecs.local_decoder.empty() ? "—" : codecs.local_decoder);
      const bool has_report = props->net_traffic_stats_.HasRecentReport(now);
      if (mode == MiniRtcTraversalP2P && has_report) {
        device.local_endpoint = UiText(stats.local_endpoint);
        device.remote_endpoint = UiText(stats.remote_endpoint);
      }
      // Use negotiated transport state, never the local encryption preference.
      // Missing/stale reports cannot confirm either encrypted or plaintext.
      device.encryption_known = has_report;
      device.encryption_enabled = has_report && stats.srtp_active;
      if (mode != MiniRtcTraversalUnknown && has_report) {
        device.inbound = UiText(FormatBitrate(stats.total_inbound_stats.bitrate));
        device.outbound = UiText(FormatBitrate(stats.total_outbound_stats.bitrate));
        // Report video loss explicitly, and only after receiving video packets.
        if (stats.video_inbound_stats.rtp_packet_count > 0 &&
            std::isfinite(stats.video_inbound_stats.loss_rate)) {
          char loss[24];
          std::snprintf(loss, sizeof(loss), "%.1f%%",
              std::clamp(stats.video_inbound_stats.loss_rate, 0.0f, 1.0f) * 100.0f);
          device.loss = UiText(loss);
        }
      }
      devices.push_back(std::move(device));
    }
    if (ui_->gallery_network_model->row_count() != devices.size())
      ui_->gallery_network_model->set_vector(std::move(devices));
    else
      for (size_t i = 0; i < devices.size(); ++i)
        ui_->gallery_network_model->set_row_data(i, devices[i]);
  }
  // Limit simultaneous operations without keeping a user-facing operation list
  // or operation history. Targets stay fixed when the selection changes.
  int running = std::count_if(
      ui_->batch_operations.begin(), ui_->batch_operations.end(),
      [](const auto& t) { return t.state == OperationState::Running; });
  std::string next_lan_endpoint, next_lan_password;
  bool remember_lan_password = false;
  for (auto& operation : ui_->batch_operations) {
    if (!IdConnectionsAllowed() && operation.action == "connect" &&
        !Thumbnail::IsLanRecordId(operation.id) && operation.state != OperationState::Finished) {
      if (config_center_->IsIpDirectOnly()) {
        operation.state = OperationState::Finished;
        operation.password.reset();
        ui_->wall->set_gallery_notice(UiText(localization::ip_only_id_disabled[localization_language_index_]));
        continue;
      }
      // Keep queued requests intact until the host accepts or rejects the change.
      if (operation.state == OperationState::Queued) continue;
    }
    if (operation.state == OperationState::Queued && running < 4) {
      if (const auto active = FindRemoteSession(operation.id);
          operation.action == "connect" && active && active->FilesOnly()) {
        operation.state = OperationState::Finished;
        operation.password.reset();
        continue;
      }
      if (operation.action == "connect" && Thumbnail::IsLanRecordId(operation.id)) {
        if (const auto active = FindRemoteSession(operation.id)) {
          active->wall_managed_ = true;
          MuteRemoteAudio(active);
        } else {
          if (!next_lan_endpoint.empty() || lan_connecting_ || ui_->main->get_lan_open() ||
              ui_->wall->get_lan_open() || ui_->wall->get_connection_pending() ||
              ui_->wall->get_connection_dialog_open())
            continue;
          if (LanAvailable()) {
            if (const auto found = ui_->gallery.lan_endpoints.find(operation.id);
                found != ui_->gallery.lan_endpoints.end()) {
              next_lan_endpoint = found->second;
              if (operation.password) next_lan_password = std::move(*operation.password);
              remember_lan_password = operation.remember_password;
            }
          } else {
            ui_->wall->set_offline_warning(UiText(tr("IP 连接未就绪")));
          }
        }
        operation.state = OperationState::Finished;
        continue;
      }
      operation.started = now;
      operation.state = OperationState::Running;
      ++running;
      auto props = FindRemoteSession(operation.id);
      if (operation.action == "connect") {
        if (props && props->recovery_from_) {
          operation.state = OperationState::Finished;
          operation.password.reset();
          ui_->wall->set_gallery_notice(UiText(tr("该设备正在连接，请稍候")));
          continue;
        }
        if (props && !props->closing_) {
          // A wall connect can reuse an already connected/connecting peer.
          props->wall_managed_ = true;
          MuteRemoteAudio(props);
        }
        const auto status = props ? props->connection_status_.load()
                                  : MiniRtcConnectionClosed;
        const bool usable = props && props->peer_ && !props->closing_;
        const bool connecting = usable &&
            (status == MiniRtcConnectionConnecting ||
             status == MiniRtcConnectionGathering);
        if (!signal_connected_ && !DetachedHostFrontend()) {
          operation.state = OperationState::Finished;
#if defined(__linux__) && !defined(__OHOS__)
          if (x11_desktop_)
            ui_->wall->set_gallery_notice(UiText(localization::x11_login_id_busy[localization_language_index_]));
#endif
        } else if (!(usable && status == MiniRtcConnectionConnected) &&
                 (!connecting || operation.password)) {
          // Join itself determines availability. Background probes must never
          // overwrite the interactive page's single pending presence probe.
          ConnectTo(operation.id, operation.password ? operation.password->c_str() : "",
                    operation.remember_password, true,
                    {.background = true, .load_saved_password = !operation.password});
          props = FindRemoteSession(operation.id);
          operation.password.reset();
        }
      } else if (!props || !props->peer_ ||
                 props->connection_status_ != MiniRtcConnectionConnected) {
        operation.state = OperationState::Finished;
      } else if (operation.action == "file") {
        if (!transfers_.ProcessSelectedFile(operation.file, props,
                                            props->file_label_, {}, operation.file_id))
          operation.state = OperationState::Finished;
      }
      operation.session = props;
    }
    if (operation.action == "connect" && operation.state == OperationState::Running) {
      if (pending_reconnects_.count(operation.id)) continue;
      operation.session = FindRemoteSession(operation.id);
    }
    auto props = operation.session.lock();
    if (props && ui_->gallery_requested_auth == operation.id) {
      const auto auth = props->connection_auth_.Get();
      if (auth.password_required || auth.error == MiniRtcJoinFailureKindThrottled) {
        ui_->gallery_auth_id = operation.id;
        ui_->gallery_requested_auth.clear();
        show_connection_status_window_ = true;
      }
    }
    if (operation.state == OperationState::Running ||
        operation.state == OperationState::AwaitingPassword) {
      if (!props || props->closing_)
        operation.state = OperationState::Finished;
      else if (operation.action == "connect") {
        const auto status = props->connection_status_.load();
        const auto auth = props->connection_auth_.Get();
        if (status == MiniRtcConnectionConnected)
          operation.state = OperationState::Finished;
        else if (auth.password_required && !auth.validating)
          operation.state = OperationState::AwaitingPassword;
        else if (status != MiniRtcConnectionConnecting &&
                 status != MiniRtcConnectionGathering && !auth.validating)
          operation.state = OperationState::Finished;
        else if (operation.state == OperationState::AwaitingPassword) {
          operation.state = OperationState::Running;
          operation.started = now;
        } else if (now - operation.started > 30s && !props->polling_join_) {
          operation.state = OperationState::Finished;
          // The batch slot can finish while an admitted ID transport is still negotiating.
          if (!props->join_attempt_) DisconnectSession(operation.id);
        }
      } else if (props->connection_status_ != MiniRtcConnectionConnected)
        operation.state = OperationState::Finished;
      else if (operation.action == "file") {
        std::lock_guard lock(props->file_transfer_.file_transfer_list_mutex_);
        const auto& files = props->file_transfer_.file_transfer_list_;
        const auto file = std::find_if(files.begin(), files.end(), [&](const auto& info) {
          return info.file_id == operation.file_id;
        });
        if (file == files.end() ||
            file->status == RemoteSession::FileTransferStatus::Completed ||
            file->status == RemoteSession::FileTransferStatus::Failed ||
            file->status == RemoteSession::FileTransferStatus::Cancelled)
          operation.state = OperationState::Finished;
      }
    }
  }
  std::erase_if(ui_->batch_operations, [](const auto& operation) {
    return operation.state == OperationState::Finished;
  });
  // Opening the shared password dialog can re-enter the UI. Dispatch after
  // removing the queued request, outside iteration over batch_operations.
  if (!next_lan_endpoint.empty())
    ui_->wall->invoke_request_lan_connection(UiText(next_lan_endpoint), UiText(next_lan_password),
                                             remember_lan_password, false);
  SaveGalleryWindowState();

  auto& wall = ui_->gallery;
  std::unordered_map<std::string, std::string> group_labels;
  for (const auto& member : wall.members) {
    if (member.group.empty()) continue;
    auto& label = group_labels[member.id];
    if (!label.empty()) label += " · ";
    label += member.group;
  }
  std::vector<slint::SharedString> groups{
      UiText(tr("全部设备"))};
  for (const auto& group : wall.groups) groups.push_back(UiText(group));
  const auto old_groups = ui_->wall->get_gallery_groups();
  bool changed_groups = !old_groups || old_groups->row_count() != groups.size();
  if (!changed_groups)
    for (size_t i = 0; i < groups.size(); ++i)
      changed_groups |= old_groups->row_data(i) != groups[i];
  if (changed_groups)
    ui_->wall->set_gallery_groups(
        std::make_shared<slint::VectorModel<slint::SharedString>>(groups));
  const int group_index = std::clamp(ui_->wall->get_gallery_group_index(), 0,
                                     int(wall.groups.size()));
  auto ids = wall.Ids(group_index == 0 ? "" : wall.groups[group_index - 1]);
  if (group_index == 0) {
    std::shared_lock lock(remote_sessions_mutex_);
    std::vector<std::string> active;
    std::set<std::string> seen(ids.begin(), ids.end());
    for (const auto& [_, props] : remote_sessions_) {
      if (!props || props->closing_) continue;
      const auto& id = props->DeviceRecordId();
      if (!ui_->gallery_hidden_active_ids.count(id) && seen.insert(id).second)
        active.push_back(id);
    }
    std::sort(active.begin(), active.end());
    ids.insert(ids.end(), active.begin(), active.end());
  }
  ids = wall.OrderIds(ids);
  ui_->gallery_ids = ids;
  std::erase_if(wall.selected, [&](const auto& id) {
    return std::find(ids.begin(), ids.end(), id) == ids.end();
  });
  const int columns = std::max(1, ui_->wall->get_gallery_columns());
  const int rows = std::max(1, ui_->wall->get_gallery_rows());
  wall.ResizePage(columns * rows, ids.size());
  // Resizing/fullscreen changes page capacity. Keep the focused device in
  // the page model so the rail shows the other devices on the same page.
  if (!ui_->gallery_focus.empty()) {
    const auto focused = std::find(ids.begin(), ids.end(), ui_->gallery_focus);
    if (focused != ids.end())
      wall.page = std::distance(ids.begin(), focused) / wall.capacity;
    else {
      ReleaseControl();
      ui_->gallery_focus.clear();
    }
  }
  ui_->wall->set_gallery_page(wall.page);
  ui_->wall->set_gallery_pages(
      std::max(1, (int(ids.size()) + wall.capacity - 1) / wall.capacity));
  ui_->wall->set_gallery_count(ids.size());
  int connected = 0, selected_on_page = 0;
  const auto gallery_viewport = visible && !ui_->gallery_focus.empty()
      ? gallery::PreviewResolution::Viewport(
            ui_->wall->get_gallery_video_width(),
            ui_->wall->get_gallery_video_height(), window.scale_factor())
      : gallery::PreviewResolution{};
  const auto gallery_preview_viewport = visible
      ? gallery::PreviewResolution::Viewport(
            ui_->wall->get_gallery_preview_width(),
            ui_->wall->get_gallery_preview_height(), window.scale_factor())
      : gallery::PreviewResolution{};
  std::set<std::string> preview_ids;
  std::vector<ui::GalleryTile> tiles;
  std::vector<VideoLatencyFrame> submitted_previews;
  const auto make_tile = [&](const std::string& id, bool preview) {
    ui::GalleryTile tile{};
    tile.id = UiText(id);
    tile.name = UiText(name(id));
    tile.group_names = UiText(group_labels[id]);
    tile.selected = wall.selected.count(id);
    auto props = FindRemoteSession(id);
    tile.endpoint = UiText(endpoint(id, props));
    for (const auto& [_, recent] : recent_connections_) {
      if (recent.remote_id != id) continue;
      tile.host_name = UiText(recent.remote_host_name);
      break;
    }
    if (props && tile.host_name.empty()) {
      std::lock_guard lock(props->remote_version_mutex_);
      tile.host_name = UiText(props->remote_host_name_);
    }
    tile.connected = props &&
                     props->connection_status_ == MiniRtcConnectionConnected &&
                     !props->closing_;
    const auto online = device_presence_cache_.GetOnline(id);
    tile.online = tile.connected || online.value_or(false);
    tile.presence_known = tile.connected || online.has_value();
    tile.status = UiText(
        tile.connected ? tr("等待画面")
                       : tr("未连接"));
    const bool queued = !tile.connected && std::any_of(
        ui_->batch_operations.begin(), ui_->batch_operations.end(),
        [&](const auto& operation) {
          return operation.id == id && operation.action == "connect" &&
                 operation.state == OperationState::Queued;
        });
    // A queued retry takes precedence over errors from the previous session.
    if (pending_reconnects_.count(id))
      tile.status = UiText(tr("正在清理上一次连接…"));
    else if (queued)
      tile.status = UiText(tr("队列中"));
    else if (const auto failure = reconnect_errors_.find(id); failure != reconnect_errors_.end())
      tile.status = UiText(tr(failure->second.message));
    else if (props && props->join_error_)
      tile.status = UiText(tr(props->join_error_));
    else if (props && props->connection_auth_.Get().password_required)
      tile.status = UiText(tr("需要密码"));
    else if (props && !tile.connected)
      tile.status = UiText(ConnectionStatusText(
          props->connection_status_.load(), localization_language_index_));
    tile.view_only = props && props->view_only_;
    if (tile.connected && props->FilesOnly()) {
      tile.status = UiText(props->open_files_pending_ ? tr("正在打开文件传输…") : tr("仅文件传输"));
      return tile;
    }
    if (preview && visible && tile.connected) {
      preview_ids.insert(id);
      const auto viewport = ui_->gallery_focus == id
          ? gallery_viewport : gallery_preview_viewport;
      props->gallery_preview_width_ =
          std::max({320, viewport.width, viewport.height});
      std::unique_lock lock(props->gallery_frame_mutex_);
      if (props->gallery_rgba_) {
        auto& cached = ui_->gallery_previews[id];
        if (cached.sequence != props->gallery_sequence_ ||
            cached.session.lock() != props) {
          slint::SharedPixelBuffer<slint::Rgba8Pixel> pixels(
              props->gallery_width_, props->gallery_height_);
          std::memcpy(pixels.begin(), props->gallery_rgba_->data(),
                      props->gallery_rgba_->size());
          cached.image = slint::Image(std::move(pixels));
          cached.sequence = props->gallery_sequence_;
          cached.session = props;
          submitted_previews.push_back(props->gallery_frame_timing_);
        }
        tile.frame = cached.image;
        tile.has_frame = true;
        if (!props->stream_window_open_) props->CapturePresented();
        tile.stale = now - props->gallery_frame_at_ > 5s;
        cached.stale = tile.stale;
        const int display = props->gallery_display_;
        lock.unlock();
        // Cursor feedback can move independently of the cached video frame.
        if (!tile.stale) cached.UpdateCursor(*props, display, use_remote_cursor, tile);
        tile.status =
            UiText(tile.stale ? tr("画面已停留")
                              : tr("只读预览"));
      }
    }
    return tile;
  };
  for (size_t i = 0; i < ids.size(); ++i) {
    const auto props = FindRemoteSession(ids[i]);
    if (props && props->connection_status_ == MiniRtcConnectionConnected &&
        !props->closing_) {
      ++connected;
    }
    if (i >= size_t(wall.page * wall.capacity) &&
        i < size_t((wall.page + 1) * wall.capacity)) {
      if (wall.selected.count(ids[i])) ++selected_on_page;
      tiles.push_back(make_tile(ids[i], true));
    }
  }
  if (ui_->gallery_model->row_count() != tiles.size())
    ui_->gallery_model->set_vector(std::move(tiles));
  else
    for (size_t i = 0; i < tiles.size(); ++i)
      ui_->gallery_model->set_row_data(i, tiles[i]);
  ui_->wall->set_gallery_focused(ui_->gallery_focus.empty()
                                     ? ui::GalleryTile{}
                                     : make_tile(ui_->gallery_focus, true));
  // Count each newly submitted image once, including conversion and UI queue
  // time. Slint image submission does not confirm physical screen presentation.
  for (const auto& timing : submitted_previews) timing.MarkSubmitted();
  ui_->wall->set_gallery_connected(connected);
  if (!ui_->wall->get_gallery_adding() && !ui_->wall->get_gallery_importing())
    ui_->wall->set_gallery_notice("");
  ui_->wall->set_gallery_selected(wall.selected.size());
  ui_->wall->set_gallery_hidden_selected(wall.selected.size() -
                                         selected_on_page);
  std::vector<ui::GalleryActionDevice> selected_devices;
  bool selected_audio_available = false, selected_audio_muted = true;
  for (const auto& id : ids)
    if (wall.selected.count(id)) {
      ui::GalleryActionDevice device{};
      device.id = UiText(id);
      device.name = UiText(name(id));
      const auto props = FindRemoteSession(id);
      device.endpoint = UiText(endpoint(id, props));
      device.connected = props && !props->closing_ &&
                         props->connection_status_ == MiniRtcConnectionConnected;
      if (device.connected) {
        selected_audio_available = true;
        selected_audio_muted &= !props->audio_capture_button_pressed_;
      }
      selected_devices.push_back(std::move(device));
    }
  ui_->wall->set_gallery_selected_audio_available(selected_audio_available);
  ui_->wall->set_gallery_selected_audio_muted(selected_audio_available &&
                                             selected_audio_muted);
  if (ui_->gallery_selected_model->row_count() != selected_devices.size())
    ui_->gallery_selected_model->set_vector(std::move(selected_devices));
  else
    for (size_t i = 0; i < selected_devices.size(); ++i) {
      const auto old = *ui_->gallery_selected_model->row_data(i);
      const auto& device = selected_devices[i];
      if (old.id != device.id || old.name != device.name ||
          old.connected != device.connected)
        ui_->gallery_selected_model->set_row_data(i, device);
    }
  auto& pending_previews = ui_->gallery_pending_previews;
  std::vector<std::pair<std::shared_ptr<RemoteSession>, int>> legacy_refreshes;
  auto& bandwidth_demands = ui_->gallery_bandwidth_demands;
  pending_previews.clear();
  bandwidth_demands.clear();
  {
    std::shared_lock lock(remote_sessions_mutex_);
    pending_previews.reserve(remote_sessions_.size());
    bandwidth_demands.reserve(remote_sessions_.size());
    for (const auto& [id, props] : remote_sessions_) {
      if (!props || props->closing_ || props->FilesOnly()) continue;
      const auto& gallery_id = props->DeviceRecordId();
      if (!preview_ids.count(gallery_id)) {
        props->gallery_preview_width_ = 0;
        std::unique_lock conversion_lock(props->gallery_conversion_mutex_,
                                         std::try_to_lock);
        if (conversion_lock.owns_lock()) {
          std::vector<unsigned char>().swap(props->gallery_nv12_);
          std::vector<unsigned char>().swap(props->gallery_scaled_);
          std::vector<unsigned char>().swap(props->gallery_scratch_);
        }
        std::lock_guard frame_lock(props->gallery_frame_mutex_);
        props->gallery_rgba_.reset();
      }
      const bool connected = props->connection_status_ == MiniRtcConnectionConnected;
      const auto* view = FindStreamView(id);
      if (!view) props->selected_display_ = props->display_windows_.Poll(now).current;
      const bool stream_visible = view && view->Visible() && props->stream_window_open_;
      const bool preview_visible = preview_ids.count(gallery_id);
      const bool primary_visible = stream_visible || preview_visible;
      const auto cached = ui_->gallery_previews.find(gallery_id);
      // Keep the last thumbnail visible while retrying keyframes for a stalled preview.
      const bool primary_presented = (!stream_visible || view->window->get_has_frame()) &&
          (!preview_visible || (cached != ui_->gallery_previews.end() && !cached->second.stale &&
                                cached->second.session.lock() == props));
      if (!connected || !props->preview_subscription_supported_) {
        const int slot = PrimaryFrameRefreshTarget(*props, connected && primary_visible, primary_presented, now);
        if (slot >= 0) legacy_refreshes.emplace_back(props, slot);
      } else {
        if (wall_mode && !props->recovery_from_ && !ui_->gallery_hidden_active_ids.count(gallery_id))
          props->wall_managed_ = true;
        // Keep session quality and audio; wall bandwidth, resolution and
        // cadence requests never overwrite session preferences.
        PreviewSubscription demand;
        {
          std::lock_guard settings_lock(props->video_settings_mutex_);
          demand = PreviewSubscription::Interactive(
              props->video_settings_.quality, props->video_settings_.frame_rate,
              props->video_settings_.preference, props->audio_allowed_.load());
        }
        if (props->wall_managed_)
          wall.stream_settings.ApplyFrameRate(demand, props->preview_fps15_supported_);
        if (!props->high_frame_rate_supported_) demand.frame_rate = std::min(demand.frame_rate, 60);
        const bool needs_sync = props->preview_needs_sync_.exchange(false);
        const bool stream_needs_video = view && props->stream_window_open_ &&
            (stream_visible || !view->subscribed_displays.empty() || !config_center_->IsPauseVideoWhenMinimized());
        if (props->preview_resolution_supported_) {
          const auto wall_viewport = !preview_ids.count(gallery_id)
              ? gallery::PreviewResolution{}
              : ui_->gallery_focus == gallery_id ? gallery_viewport
                                        : gallery_preview_viewport;
          const auto resolution = props->preview_resolution_.Update(
              wall.stream_settings.Resolution(
                  props->wall_managed_, wall_viewport,
                  stream_visible ? gallery::PreviewResolution::Viewport(
                      view->window->get_video_area_width(), view->window->get_video_area_height(),
                      view->window->window().scale_factor()) : gallery::PreviewResolution{}),
              now, needs_sync);
          demand.version = 2;
          demand.width = resolution.width;
          demand.height = resolution.height;
        }
        if (!preview_ids.count(gallery_id) && !stream_needs_video)
          demand.fps = 0;
        gallery::PreviewBandwidthDemand bandwidth;
        if (props->preview_bandwidth_supported_) {
          demand.max_bitrate_bps = 0;
          if (props->wall_managed_ && demand.fps > 0) {
            bandwidth = {
                demand.width, demand.height,
                demand.fps == 60 ? std::max(1, demand.frame_rate) : demand.fps,
                static_cast<MiniRtcVideoQuality>(demand.quality),
                stream_visible || (visible && ui_->gallery_focus == gallery_id)};
          }
        }
        bandwidth_demands.push_back(bandwidth);
        pending_previews.push_back({props, demand, needs_sync, primary_visible, primary_presented});
      }
    }
  }
  const auto& allocations = ui_->gallery_bandwidth_allocator.Allocate(
      bandwidth_demands, wall.stream_settings.bandwidth_mbps * 1'000'000);
  for (const auto& [props, slot] : legacy_refreshes) RequestDisplayKeyFrame(*props, slot);
  for (size_t i = 0; i < pending_previews.size(); ++i) {
    if (bandwidth_demands[i].fps == 0) continue;
    auto& demand = pending_previews[i].demand;
    // Quantize down to avoid resending subscriptions for sub-kbit rounding.
    const int bitrate = allocations[i] / 1000 * 1000;
    demand.max_bitrate_bps = bitrate;
    if (!bitrate) demand.fps = 0;
  }
  for (auto& pending : pending_previews) {
    auto& props = pending.props;
    auto& demand = pending.demand;
    // A frame already in flight when we paused can repopulate received_display_.
    // Only a fresh frame should stop keyframe retries after resuming video.
    if (demand.fps > 0 && props->preview_requested_.request_id && props->preview_requested_.fps == 0)
      props->received_display_ = -1;
    const int slot = PrimaryFrameRefreshTarget(*props, demand.fps > 0 && pending.primary_visible,
                                               pending.primary_presented, now);
    if (slot >= 0) RequestDisplayKeyFrame(*props, slot);
    std::lock_guard lock(props->video_settings_mutex_);
    const bool acknowledged = props->confirmed_frame_rate_.PreviewAcknowledged(props->preview_request_);
    if (pending.needs_sync || !demand.SameSettings(props->preview_requested_) ||
        (!acknowledged && now - props->preview_request_at_ > 5s)) {
      demand.request_id = ++props->preview_request_;
      if (!demand.request_id) demand.request_id = ++props->preview_request_;
      const auto message = demand.ToJson().dump();
      if (MiniRtcSendReliableDataFrame(props->peer_, message.data(), message.size(),
                                props->control_data_label_.c_str()) == 0) {
        props->preview_requested_ = demand;
        props->confirmed_frame_rate_.PreviewSent(demand);
      }
      props->preview_request_at_ = now;
    }
  }
  // Reuse capacity without retaining disconnected sessions between refreshes.
  pending_previews.clear();
  std::erase_if(ui_->gallery_previews, [&](const auto& item) {
    return !preview_ids.count(item.first);
  });
}

void GuiApplication::Cleanup() {
#if defined(__linux__) && !defined(__OHOS__)
  SyncX11Desktop(true);
#endif
  drain_keyboard_.reset();
  // Deactivate queued presentation work before sessions/renderers are released.
  // This covers every platform: the wakeup may be invoked from a decoder thread
  // that outlives the window.
  video_present_enabled_.store(false, std::memory_order_relaxed);
  std::atomic_store_explicit(&video_frame_wakeup_,
      std::shared_ptr<const std::function<void()>>{}, std::memory_order_release);
#if defined(__APPLE__)
  if (ui_) ui_->video_scheduler.Stop();
#endif
  BeginShutdown();
  while (!ShutdownDrained())
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  virtual_microphone_.Close();
  remote_input_.Stop();
#if _WIN32
  windows_rdp_handoff_allowed_->store(false, std::memory_order_relaxed);
  windows_rdp_handoff_connected_->store(false, std::memory_order_relaxed);
  if (windows_service_worker_) windows_service_worker_->Reset();
#endif
#if defined(__linux__) && !defined(__OHOS__)
  HeadlessConsole::Instance().BindServers({});
  HeadlessConsole::Instance().BindSettings(nullptr, {}, {});
#endif
  if (!ui_) {
    SDL_Quit();
    return;
  }
  ui_->file_dialog_lifetime.reset();
#if _WIN32
  CancelWindowsPathDialog();
#endif
#if defined(__APPLE__)
  CancelNativeFileDialog();
#endif
  SaveGalleryWindowState();
#if defined(__APPLE__)
  SetGalleryWindowFullscreen(false);
#endif
  ui_->wall->hide();
  if (ui_->transfer_window) (*ui_->transfer_window)->hide();
  ui_->transfer_window.reset();
  ui_->transfer_notifications.clear();
  if (ui_->clipboard_notification) (*ui_->clipboard_notification)->hide();
  ui_->clipboard_notification.reset();
  ui_->timer.stop();
  ui_->video_timer.stop();
#if _WIN32 && CROSSDESK_PORTABLE
  JoinPortableWindowsServiceInstallThread();
#endif
  privacy_.Disable();
  clipboard_.Shutdown();
  ReleaseControl();
  keyboard_.ReleaseAllRemotePressedKeys("application_exit");
  devices_.DestroyDevices();
  privacy_.Shutdown();
  HandleScreenLock();
  devices_.DestroyFactories();
  CloseAllRemoteSessions();
  WaitForSessionCleanup();
  devices_.DestroyAudioOutput();
  for (auto& [_, view] : ui_->streams) view.SaveSize(*config_center_);
  ui_->streams.clear();
#if defined(_WIN32) || defined(__APPLE__) || defined(__linux__)
  if (ui_->tray) {
    ui_->tray->RemoveTrayIcon();
    ui_->tray.reset();
  }
#endif
  ui_.reset();
  if (update_checker_) {
    update_checker_->Stop();
  }
#if CROSSDESK_HAS_UPDATER
  updater_.reset();
#endif
  SDL_Quit();
}

}  // namespace crossdesk
