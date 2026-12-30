#include "keyboard_capturer.h"

#include <X11/XKBlib.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XInput2.h>
#include <X11/extensions/XTest.h>
#include <X11/keysym.h>
#include <xkbcommon/xkbcommon-compose.h>

#include <array>
#include <clocale>
#include <exception>

#include <errno.h>
#include <poll.h>

#include "../../common/x11_error_trap.h"
#include "keyboard_converter.h"
#include "linux_evdev_keycode.h"
#include "platform.h"
#include "rd_log.h"
#include "unicode_key_packet.h"
#include "windows_key_metadata.h"

namespace crossdesk {

static KeyCode ResolveX11Keycode(Display* display, int key_code,
                                 uint32_t scan_code, bool extended) {
  if (!display) {
    return 0;
  }

  const auto key_it = vkCodeToX11KeySym.find(key_code);
  if (key_it != vkCodeToX11KeySym.end()) {
    const KeyCode x11_keycode =
        XKeysymToKeycode(display, static_cast<KeySym>(key_it->second));
    if (x11_keycode != 0) {
      return x11_keycode;
    }
  }

  // Some controllers can preserve the physical Windows scan code even when
  // they cannot resolve a Windows virtual-key value. Xorg's evdev keycodes use
  // the Linux input code plus the protocol-reserved offset of 8.
  const int evdev_keycode =
      ResolveLinuxEvdevKeycodeFromWindowsKey(key_code, scan_code, extended);
  if (evdev_keycode < 0) {
    return 0;
  }

  int min_keycode = 0;
  int max_keycode = 0;
  XDisplayKeycodes(display, &min_keycode, &max_keycode);
  const int x11_keycode = evdev_keycode + 8;
  if (x11_keycode < min_keycode || x11_keycode > max_keycode) {
    return 0;
  }
  return static_cast<KeyCode>(x11_keycode);
}

static KeySym NormalizeKeySym(KeySym key_sym) {
  if (key_sym >= XK_a && key_sym <= XK_z) {
    return key_sym - XK_a + XK_A;
  }
  return key_sym;
}

PlatformKeyboardCapturer::PlatformKeyboardCapturer()
    : display_(nullptr),
      running_(false),
      use_wayland_portal_(false),
      wayland_init_attempted_(false),
      dbus_connection_(nullptr) {
  XInitThreads();
  display_ = XOpenDisplay(nullptr);
  if (!display_) {
    LOG_ERROR("Failed to open X display.");
    return;
  }

  int event_base = 0;
  int error_base = 0;
  int major_version = 0;
  int minor_version = 0;
  x11_xtest_available_ =
      XTestQueryExtension(display_, &event_base, &error_base, &major_version,
                          &minor_version) != 0;
}

PlatformKeyboardCapturer::~PlatformKeyboardCapturer() {
  Unhook();
  CleanupWaylandPortal();

  if (display_) {
    std::lock_guard<std::mutex> lock(x11_injection_mutex_);
    ReleaseTextKeycodes();
    XCloseDisplay(display_);
    display_ = nullptr;
    x11_xtest_available_ = false;
  }
}

bool PlatformKeyboardCapturer::RefreshXTestDevices() {
  // XTEST identifies injected input. Do not filter by names such as "virtual":
  // an xrdp keyboard is a legitimate controller input device.
  const Atom property = XInternAtom(capture_display_, "XTEST Device", True);
  if (property == None) return false;
  int count = 0;
  XIDeviceInfo* devices = XIQueryDevice(capture_display_, XIAllDevices, &count);
  if (!devices) return false;
  xtest_devices_.clear();
  for (int i = 0; i < count; ++i) {
    if (devices[i].use != XISlaveKeyboard) continue;
    Atom type = None;
    int format = 0;
    unsigned long items = 0, remaining = 0;
    unsigned char* value = nullptr;
    const int result = XIGetProperty(
        capture_display_, devices[i].deviceid, property, 0, 1, False,
        XA_INTEGER, &type, &format, &items, &remaining, &value);
    if (result == Success && type == XA_INTEGER && format == 8 &&
        items == 1 && value && value[0] == 1) {
      xtest_devices_.insert(devices[i].deviceid);
    }
    if (value) XFree(value);
  }
  XIFreeDeviceInfo(devices);
  return true;
}

static uint64_t CaptureIdentity(int source_id, int x11_keycode) {
  return (static_cast<uint64_t>(source_id) << 32) | static_cast<uint32_t>(x11_keycode);
}

static bool PointerOverWindow(Display* display, Window target, bool dragging) {
  // A window under the pointer may disappear between two XQueryPointer replies.
  ScopedX11ErrorTrap trap(display);
  Window root, child;
  int rx, ry, x, y;
  unsigned int buttons;
  if (!XQueryPointer(display, target, &root, &child, &rx, &ry, &x, &y, &buttons))
    return false;
  // The source keeps focus while the pointer visits another display.
  // Check the physical button too in case the UI has not processed its up.
  if (dragging && (buttons & Button1Mask)) return trap.FinishAfterReply() == 0;
  // Follow the visible window hierarchy, including window-manager frames.
  for (Window current = root; current; current = child) {
    if (current == target) return trap.FinishAfterReply() == 0;
    if (!XQueryPointer(display, current, &root, &child, &rx, &ry, &x, &y, &buttons))
      break;
  }
  return false;
}

void PlatformKeyboardCapturer::ForwardRelease(const KeyboardKey& key) {
  if (!key.key_code) return;  // A text press has no remote key to release.
  // Two physical keyboards may still own the same remote key.
  for (const auto& [id, press] : captured_keys_)
    if (press.key.Id() == key.Id()) return;
  if (on_key_action_) on_key_action_(key.key_code, false, key.scan_code, key.extended, user_ptr_);
}

void PlatformKeyboardCapturer::ObserveKeyRelease(int source_id, int x11_keycode,
                                                 uint32_t time) {
  const auto it = captured_keys_.find(CaptureIdentity(source_id, x11_keycode));
  if (it == captured_keys_.end()) return;
  if (!CapturedKeyPress<uint32_t>::IsLater(time, it->second.last_down)) return;
  const auto key = it->second.key;
  captured_keys_.erase(it);
  ForwardRelease(key);
}

void PlatformKeyboardCapturer::ReleaseDeviceKeys(int source_id) {
  ResetCompose();
  for (auto it = captured_keys_.begin(); it != captured_keys_.end();) {
    if (source_id != XIAllDevices && static_cast<int>(it->first >> 32) != source_id) {
      ++it;
      continue;
    }
    const auto key = it->second.key;
    it = captured_keys_.erase(it);
    ForwardRelease(key);
  }
}

void PlatformKeyboardCapturer::ResetCompose() {
  if (compose_) xkb_compose_state_reset(compose_);
}

bool PlatformKeyboardCapturer::CaptureLayoutText(int x11_keycode, KeyboardLayoutMode mode,
                                                 int* typing_key) {
  KeySym symbol = NoSymbol;
  unsigned int consumed = 0;
  if (!XkbLookupKeySym(capture_display_, x11_keycode, capture_xkb_state_, &consumed, &symbol))
    return false;
  if (IsModifierKey(symbol) && symbol != XK_Multi_key) return false;
  const unsigned int shortcut = ControlMask | Mod1Mask | Mod4Mask;
  if ((capture_xkb_state_ & shortcut & ~consumed) || IsKeypadKey(symbol)) {
    ResetCompose();
    return false;
  }
  if (compose_) {
    xkb_compose_state_feed(compose_, symbol);
    const auto status = xkb_compose_state_get_status(compose_);
    if (status == XKB_COMPOSE_COMPOSING) return true;
    if (status == XKB_COMPOSE_COMPOSED) {
      const int size = xkb_compose_state_get_utf8(compose_, nullptr, 0);
      std::string text(size + 1, '\0');
      xkb_compose_state_get_utf8(compose_, text.data(), text.size());
      ResetCompose();
      text.resize(size);
      if (!text.empty()) on_text_(std::move(text));
      return true;
    }
    if (status == XKB_COMPOSE_CANCELLED) ResetCompose();
  }
  const auto cp = xkb_keysym_to_utf32(symbol);
  if (cp <= 0x20 || (cp >= 0x7f && cp < 0xa0)) return false;
  if (typing_key && !(capture_xkb_state_ & consumed & ~(ShiftMask | LockMask))) {
    *typing_key = ImeTypingKey(cp, capture_xkb_state_ & ShiftMask, mode,
                              (capture_xkb_state_ & LockMask) != 0);
    if (*typing_key) return false;
  }
  char utf8[8];
  const int size = xkb_keysym_to_utf8(symbol, utf8, sizeof(utf8));
  if (size <= 1) return false;
  on_text_(std::string(utf8, size - 1));  // xkb_keysym_to_utf8 counts the terminator.
  return true;
}

static KeyboardKey X11PhysicalKey(Display* display, int x11_keycode) {
  KeyboardKey key;
  // Use unshifted key identity, independently of the local input method.
  // Preserve it until release, even if the keyboard mapping changes.
  for (int level = 0; level < 2 && key.key_code == 0; ++level) {
    const KeySym symbol = NormalizeKeySym(XkbKeycodeToKeysym(
        display, static_cast<KeyCode>(x11_keycode), 0, level));
    if (symbol == XK_KP_Enter) {
      key = {0x0D, 0x1C, true};
    } else if (symbol == XK_ISO_Level3_Shift) {
      key.key_code = 0xA5;
    } else if (symbol == XK_grave) {
      key.key_code = 0xC0;
    } else if (const auto vk = x11KeySymToVkCode.find(symbol);
               vk != x11KeySymToVkCode.end()) {
      key.key_code = vk->second;
    }
  }
  if (!key.key_code) key.key_code = WindowsOemKeyFromLinuxEvdev(x11_keycode - 8);
  if (key.key_code <= 0) return {};
  if (!key.scan_code) {
    LookupWindowsKeyMetadataFromVk(key.key_code, &key.scan_code, &key.extended);
    if (!key.scan_code) {
      const int evdev = LinuxEvdevKeycodeFromWindowsVk(key.key_code);
      for (uint32_t scan = 1; scan <= 0x58; ++scan) {
        if (evdev >= 0 &&
            LinuxEvdevKeycodeFromWindowsScanCode(scan, false) == evdev) {
          key.scan_code = scan;
          break;
        }
      }
    }
  }
  return key;
}

void PlatformKeyboardCapturer::CaptureKey(int source_id, int x11_keycode,
                                          bool is_down, uint32_t time) {
  if (!capture_has_focus_ || xtest_devices_.count(source_id) ||
      x11_keycode < 8 || x11_keycode > 255)
    return;

  // The GUI stops capture on focus loss, but its event loop may lag behind
  // the native input thread. Never forward keys typed into another window.
  Window focus = None;
  int revert = 0;
  XGetInputFocus(capture_display_, &focus, &revert);
  if (focus != capture_focus_ ||
      !PointerOverWindow(capture_display_, focus, capture_filter_ && CaptureAllowed())) {
    ReleaseDeviceKeys(XIAllDevices);
    return;
  }

  const uint64_t identity = CaptureIdentity(source_id, x11_keycode);
  auto found = captured_keys_.find(identity);
  const auto mode = layout_mode_.load();
  if (!TranslatesLayoutKeys(mode)) ResetCompose();
  if (found != captured_keys_.end() && !found->second.key.key_code) {
    if (is_down) {
      found->second.last_down = time;
      if (TranslatesLayoutKeys(mode)) CaptureLayoutText(x11_keycode, mode);
    } else {
      captured_keys_.erase(found);
    }
    return;
  }
  if (found == captured_keys_.end()) {
    KeyboardKey key;
    const auto mapping = mapped_keys_->Read();
    const auto held_vk = [this](int vk) {
      return std::any_of(captured_keys_.begin(), captured_keys_.end(),
                         [vk](const auto& p) { return p.second.key.key_code == vk; });
    };
    const bool mapped = is_down && TranslatesLayoutKeys(mode) &&
        (mapping->ShortcutHeld(held_vk) || mapping->Matches(
            X11PhysicalKey(capture_display_, x11_keycode).key_code, capture_xkb_state_ & ControlMask,
            capture_xkb_state_ & ShiftMask, capture_xkb_state_ & Mod1Mask, capture_xkb_state_ & Mod4Mask));
    if (mapped) ResetCompose();
    if (!mapped && is_down && TranslatesLayoutKeys(mode) && on_text_ &&
        CaptureLayoutText(x11_keycode, mode, &key.key_code)) {
      captured_keys_.emplace(identity, CapturedKeyPress<uint32_t>{{}, time});
      return;
    }
    // A press can have reached the Slint fallback just before native capture
    // started. Forward its release too, so that handoff cannot leave a key down.
    // A layout-resolved VK has no physical US scan code. Let Windows map it.
    if (!key.key_code) key = X11PhysicalKey(capture_display_, x11_keycode);
    if (!key.key_code) return;
    found = captured_keys_.emplace(identity, CapturedKeyPress<uint32_t>{key, time}).first;
  }
  const KeyboardKey key = found->second.key;
  if (is_down) {
    found->second.last_down = time;
    if (on_key_action_) on_key_action_(key.key_code, true, key.scan_code, key.extended, user_ptr_);
  } else {
    captured_keys_.erase(found);
    ForwardRelease(key);
  }
}

void PlatformKeyboardCapturer::RunCapture() {
  const int fd = ConnectionNumber(capture_display_);
  while (running_) {
    while (running_ && XPending(capture_display_) > 0) {
      XEvent event{};
      XNextEvent(capture_display_, &event);
      if (event.type == xkb_event_base_) {
        auto* xkb = reinterpret_cast<XkbEvent*>(&event);
        if (xkb->any.xkb_type == XkbStateNotify) {
          const auto state = XkbBuildCoreState(xkb->state.mods, xkb->state.group);
          if (XkbGroupForCoreState(state) != XkbGroupForCoreState(capture_xkb_state_))
            ResetCompose();
          capture_xkb_state_ = state;
        } else if (xkb->any.xkb_type == XkbMapNotify) {
          XkbRefreshKeyboardMapping(&xkb->map);
          ResetCompose();
        }
      } else if (event.type == MappingNotify) {
        XRefreshKeyboardMapping(&event.xmapping);
      } else if (event.type == FocusOut) {
        // Keep focus changes in event order too: a fast switch away and back
        // may finish before either the GUI or XGetInputFocus observes it.
        capture_has_focus_ = false;
        ReleaseDeviceKeys(XIAllDevices);
        raw_presses_.fill({});
      } else if (event.type == FocusIn) {
        capture_has_focus_ = true;
      } else if (event.type == KeyPress && !event.xkey.send_event &&
                 event.xkey.keycode < raw_presses_.size() &&
                 event.xkey.time != raw_presses_[event.xkey.keycode].time) {
        // Server-generated repeats have no matching raw press. Subscribe to
        // core events on the focused window so Slint's core/XIM delivery is
        // preserved (selecting XI_KeyPress here would take precedence over it).
        const int source = raw_presses_[event.xkey.keycode].source_id;
        const uint64_t identity = CaptureIdentity(source, event.xkey.keycode);
        if (captured_keys_.count(identity))
          CaptureKey(source, event.xkey.keycode, true, event.xkey.time);
      } else if (event.type == GenericEvent &&
                 event.xcookie.extension == xi_opcode_ &&
                 XGetEventData(capture_display_, &event.xcookie)) {
        if (event.xcookie.evtype == XI_RawKeyPress ||
            event.xcookie.evtype == XI_RawKeyRelease) {
          const auto* key = static_cast<XIRawEvent*>(event.xcookie.data);
          const bool is_down = event.xcookie.evtype == XI_RawKeyPress;
          if (is_down && key->detail >= 0 &&
              static_cast<size_t>(key->detail) < raw_presses_.size()) {
            // Include filtered XTEST presses, so their core events cannot be
            // mistaken for repeats of a physically held key.
            raw_presses_[key->detail] = {key->time, key->sourceid};
          }
          CaptureKey(key->sourceid, key->detail, is_down, key->time);
        } else if (event.xcookie.evtype == XI_KeyRelease) {
          const auto* key = static_cast<XIDeviceEvent*>(event.xcookie.data);
          if (!key->send_event && key->deviceid == key->sourceid)
            ObserveKeyRelease(key->sourceid, key->detail, key->time);
        } else if (event.xcookie.evtype == XI_HierarchyChanged) {
          const auto* change = static_cast<XIHierarchyEvent*>(event.xcookie.data);
          for (int i = 0; i < change->num_info; ++i) {
            const auto& info = change->info[i];
            if (info.flags & (XISlaveRemoved | XISlaveDetached | XIDeviceDisabled))
              ReleaseDeviceKeys(info.deviceid);
          }
          if (!RefreshXTestDevices()) {
            LOG_ERROR("Failed to refresh XInput2 keyboard devices");
            running_ = false;
          }
        }
        XFreeEventData(capture_display_, &event.xcookie);
      }
    }
    if (!running_) break;
    struct pollfd pfd = {fd, POLLIN, 0};
    const int result = poll(&pfd, 1, 50);
    if ((result < 0 && errno != EINTR) ||
        (result > 0 && (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)))) {
      LOG_ERROR("XInput2 keyboard capture event connection failed");
      break;
    }
  }
  running_ = false;
}

int PlatformKeyboardCapturer::Hook(OnKeyAction on_key_action, void* user_ptr) {
  if (running_) return 0;
  Unhook();
  capture_display_ = XOpenDisplay(nullptr);
  if (!capture_display_ || !on_key_action) {
    LOG_ERROR("Cannot open X11 keyboard capture display or callback is empty");
    Unhook();
    return -1;
  }

  int event = 0, error = 0;
  // XI 2.1 supplies raw-event source IDs, needed to exclude XTEST devices.
  int major = 2, minor = 1;
  if (!XQueryExtension(capture_display_, "XInputExtension", &xi_opcode_,
                       &event, &error) ||
      XIQueryVersion(capture_display_, &major, &minor) != Success || major < 2 ||
      (major == 2 && minor < 1)) {
    LOG_WARN("XInput2 keyboard capture is unavailable");
    Unhook();
    return -1;
  }
  major = XkbMajorVersion;
  minor = XkbMinorVersion;
  int xkb_opcode = 0;
  if (!XkbQueryExtension(capture_display_, &xkb_opcode, &xkb_event_base_,
                         &error, &major, &minor) || !RefreshXTestDevices()) {
    LOG_WARN("Cannot initialize XKB or enumerate XInput2 keyboard devices");
    Unhook();
    return -1;
  }

  int revert = 0;
  XGetInputFocus(capture_display_, &capture_focus_, &revert);
  if (capture_focus_ == None || capture_focus_ == PointerRoot ||
      (expected_focus_ && capture_focus_ != expected_focus_)) {
    LOG_WARN("XInput2 keyboard capture requires a focused application window");
    Unhook();
    return -1;
  }
  capture_has_focus_ = true;

  std::array<unsigned char, XIMaskLen(XI_LASTEVENT)> raw{};
  std::array<unsigned char, XIMaskLen(XI_LASTEVENT)> hierarchy{};
  XISetMask(raw.data(), XI_RawKeyPress);
  XISetMask(raw.data(), XI_RawKeyRelease);
  XISetMask(hierarchy.data(), XI_HierarchyChanged);
  // Listen on the root so the stream window keeps its normal Slint/XIM
  // subscriptions. Only a slave-device release identifies its physical key.
  Bool detectable = False;
  if (XkbSetDetectableAutoRepeat(capture_display_, True, &detectable) && detectable)
    XISetMask(hierarchy.data(), XI_KeyRelease);
  XIEventMask masks[] = {
      {XIAllMasterDevices, static_cast<int>(raw.size()), raw.data()},
      {XIAllDevices, static_cast<int>(hierarchy.size()), hierarchy.data()}};
  for (int screen = 0; screen < ScreenCount(capture_display_); ++screen) {
    if (XISelectEvents(capture_display_, RootWindow(capture_display_, screen),
                       masks, 2) != Success) {
      LOG_WARN("Cannot subscribe to XInput2 keyboard events");
      Unhook();
      return -1;
    }
  }
  XSelectInput(capture_display_, capture_focus_, KeyPressMask | FocusChangeMask);
  const unsigned int watch = XkbMapNotifyMask | XkbStateNotifyMask;
  XkbSelectEvents(capture_display_, XkbUseCoreKbd, watch, watch);
  XkbStateRec state{};
  if (XkbGetState(capture_display_, XkbUseCoreKbd, &state) != Success) {
    Unhook();
    return -1;
  }
  capture_xkb_state_ = XkbBuildCoreState(state.mods, state.group);
  if (auto* context = xkb_context_new(XKB_CONTEXT_NO_FLAGS)) {
    const char* locale = std::setlocale(LC_CTYPE, nullptr);
    if (auto* table = xkb_compose_table_new_from_locale(
            context, locale ? locale : "C", XKB_COMPOSE_COMPILE_NO_FLAGS)) {
      compose_ = xkb_compose_state_new(table, XKB_COMPOSE_STATE_NO_FLAGS);
      xkb_compose_table_unref(table);
    }
    xkb_context_unref(context);
  }
  XSync(capture_display_, False);
  on_key_action_ = on_key_action;
  user_ptr_ = user_ptr;
  running_ = true;
  try {
    event_thread_ = std::thread([this] { RunCapture(); });
  } catch (const std::exception& error) {
    LOG_ERROR("Cannot start XInput2 keyboard capture thread: {}", error.what());
    Unhook();
    return -1;
  }
  LOG_INFO("XInput2 keyboard capture started");
  return 0;
}

int PlatformKeyboardCapturer::Unhook() {
  running_ = false;
  if (event_thread_.joinable()) event_thread_.join();
  xkb_compose_state_unref(compose_);
  compose_ = nullptr;
  // Closing the private connection removes every subscription and queued
  // event, so restarting capture cannot forward keys from the previous focus.
  if (capture_display_) {
    XCloseDisplay(capture_display_);
    capture_display_ = nullptr;
  }
  on_key_action_ = nullptr;
  user_ptr_ = nullptr;
  captured_keys_.clear();
  raw_presses_.fill({});
  xtest_devices_.clear();
  capture_focus_ = None;
  capture_has_focus_ = false;
  return 0;
}

bool PlatformKeyboardCapturer::UseWaylandPortal() {
  if (!IsWaylandSession()) return false;
  if (!wayland_init_attempted_) {
    wayland_init_attempted_ = true;
    use_wayland_portal_ = InitWaylandPortal();
  }
  return use_wayland_portal_;
}

bool PlatformKeyboardCapturer::NeedsKeyRepeatRelease() {
  if (!display_ || IsWaylandSession()) return false;

  // xorgxrdp can turn off core auto-repeat after the session starts. XTEST
  // presses of an already held key then produce no new application event.
  std::lock_guard<std::mutex> lock(x11_injection_mutex_);
  XKeyboardState state{};
  return x11_xtest_available_ && XGetKeyboardControl(display_, &state) &&
         state.global_auto_repeat == AutoRepeatModeOff;
}

int PlatformKeyboardCapturer::SendKeyboardCommand(int key_code, bool is_down,
                                          uint32_t scan_code, bool extended) {
  // Unicode packets are handled per peer before physical keyboard injection.
  if (key_code == kVkPacket) return -1;
  // A stale release must not start a new prompt after the last disconnect.
  if (!is_down && !wayland_init_attempted_ && IsWaylandSession()) return 0;
  if (UseWaylandPortal())
    return SendWaylandKeyboardCommand(key_code, is_down, scan_code, extended);
#if defined(CROSSDESK_HAS_WAYLAND_CAPTURER) && CROSSDESK_HAS_WAYLAND_CAPTURER
  // Only a missing portal permits the legacy backend, never a refusal.
  if (wayland_init_attempted_ && !wayland_portal_unavailable_) return -1;
#endif

  if (!display_) {
    LOG_ERROR("Display not initialized.");
    return -1;
  }

  std::lock_guard<std::mutex> lock(x11_injection_mutex_);
  if (!x11_xtest_available_) {
    LOG_ERROR("XTest extension not available for keyboard injection");
    return -2;
  }

  const KeyCode x11_keycode =
      ResolveX11Keycode(display_, key_code, scan_code, extended);
  if (x11_keycode == 0) {
    LOG_WARN(
        "Cannot map remote keyboard event to X11 keycode, vk_code={}, "
        "scan_code={}, extended={}",
        key_code, scan_code, extended);
    return -3;
  }

  if (!XTestFakeKeyEvent(display_, x11_keycode, is_down, CurrentTime)) {
    LOG_ERROR(
        "XTest keyboard injection failed, vk_code={}, scan_code={}, "
        "extended={}, x11_keycode={}, is_down={}",
        key_code, scan_code, extended, static_cast<int>(x11_keycode), is_down);
    return -4;
  }

  // Complete the request before reporting success to the keyboard-state
  // reconciler. This also makes X11 protocol errors observable immediately.
  XSync(display_, False);
  return 0;
}
}  // namespace crossdesk
