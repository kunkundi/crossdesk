#include "keyboard_capturer.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <chrono>
#include <functional>
#include <future>
#include <string>
#include <utility>
#include <vector>

#include "../windows_raw_keyboard_guard.h"
#include "captured_key_press.h"
#include "rd_log.h"
#include "unicode_key_packet.h"
#include "windows_fullscreen_shortcut.h"
#include "windows_input_injector.h"
#include "windows_input_marker.h"
#include "windows_keyboard_input.h"
#include "windows_text_input.h"

namespace crossdesk {
namespace {

constexpr auto kStartTimeout = std::chrono::milliseconds(250);
constexpr DWORD kStopTimeoutMs = 50;
constexpr ULONGLONG kCallbackBudgetMs = 100;
constexpr UINT kHookRenewIntervalMs = 500;
constexpr ULONGLONG kHookStallTimeoutMs = 2000;
constexpr UINT kWindowKeyRelease = WM_APP + 1;  // Private capture-thread queue.

// CallNextHookEx can dispatch another input while a downstream hook is
// running. Each active call records the event the retiring hook should skip.
struct PassedKey {
  WPARAM message;
  KBDLLHOOKSTRUCT key;
  PassedKey* outer;

  bool Matches(WPARAM msg, const KBDLLHOOKSTRUCT& other) const {
    return message == msg && key.vkCode == other.vkCode &&
           key.scanCode == other.scanCode && key.flags == other.flags &&
           key.time == other.time && key.dwExtraInfo == other.dwExtraInfo;
  }
};
thread_local PassedKey* passing_key = nullptr;

// The hook accepts VKs below 0xFF. Use the spare slot for extended VK_RETURN.
constexpr int kKeypadEnterSlot = 0xFF;

int CaptureSlot(int vk, bool extended) {
  return vk == VK_RETURN && extended ? kKeypadEnterSlot : vk;
}

void MaskLocalWinPress() {
  // Windows already saw this Win down and must receive its real up. Give
  // the shell an unassigned key in between so it won't open Start on release.
  INPUT mask[2]{};
  for (auto& input : mask) {
    input.type = INPUT_KEYBOARD;
    input.ki.wVk = 0xE8;
    input.ki.dwExtraInfo = kInjectedKeyboardInputMarker;
  }
  mask[1].ki.dwFlags = KEYEVENTF_KEYUP;
  if (SendInput(2, mask, sizeof(INPUT)) == 1)
    SendInput(1, &mask[1], sizeof(INPUT));
}

int SideSpecificKey(int vk, UINT scan, bool extended) {
  if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU) {
    const UINT side = MapVirtualKeyW((scan & 0xFF) | (extended ? 0xE000 : 0),
                                     MAPVK_VSC_TO_VK_EX);
    if (side) return static_cast<int>(side);
  }
  return vk;
}

}  // namespace

// Only this state is shared with the hook thread. In particular it never owns
// the device manager, Slint callbacks or a pointer back to the capturer.
struct PlatformKeyboardCapturer::Capture {
  template <bool Alternate>
  static LRESULT CALLBACK KeyboardHookProc(int code, WPARAM message,
                                           LPARAM data);
  static thread_local Capture* active_capturer_;

  void CaptureThreadMain();
  bool RenewKeyboardHook();
  void RemoveKeyboardHook();
  void SnapshotLocalKeys();
  void ForwardLocalModifiers();
  void ReleaseCapturedKeys();
  void RecoverWindowKeyRelease(size_t slot, DWORD time);
  void ForwardKey(int code, bool down, uint32_t scan_code, bool extended);
  bool CaptureLayoutText(int code, uint32_t scan_code);
  void CancelDeadKey();
  bool HandleKeyboardInput(WPARAM message, const KBDLLHOOKSTRUCT& keyboard,
                           HWND foreground_window);

  void DropHooks();
  void ObserveWindowKeyRelease(const MSG& message);
  bool CaptureAllowed() const { return !filter_ || filter_(); }
  bool UsesLayoutText() const { return TranslatesLayoutKeys(layout_mode_); }
  bool PumpStalled() const {
    const auto last = last_hook_pump_tick_.load();
    return GetTickCount64() - last >= kHookStallTimeoutMs;
  }

  // Single producer (hook) and single consumer (UI). The hook must not wait
  // for a queue mutex, allocate text, or enter the Slint event loop.
  struct Event {
    KeyboardInput key{};
    char text[64]{};
    int length = 0;
    bool fullscreen = false;
    bool display_switch = false;
    LocalDisplaySwitchRequest switch_request{};
  };
  bool Enqueue(const Event& event);
  void PublishInput();
  std::array<Event, 512> events_;
  unsigned pending_ = 0;
  std::atomic<unsigned> written_{0};
  std::atomic<unsigned> read_{0};
  ULONGLONG slow_callback_ms_ = 0;
  bool overflow_ = false;

  std::function<bool()> filter_;
  std::shared_ptr<KeyboardMappingSnapshot> mapped_keys_;
  std::shared_ptr<const std::atomic<int>> switchable_display_count_;
  std::atomic<KeyboardLayoutMode> layout_mode_{KeyboardLayoutMode::Physical};
  bool text_enabled_ = false;
  bool fullscreen_enabled_ = false;
  bool display_switch_enabled_ = false;
  HWND capture_window_ = nullptr;
  DWORD capture_window_thread_ = 0;
  std::atomic<bool> hook_active_{false};
  std::atomic<bool> stop_requested_{false};
  std::atomic<ULONGLONG> last_hook_pump_tick_{0};
  std::atomic<HHOOK> keyboard_hook_{nullptr};
  bool alternate_hook_ = false;
  WindowsRawKeyboardGuard raw_keyboard_guard_;
  WindowsFullscreenShortcut fullscreen_shortcut_;
  std::atomic<HHOOK> retired_hook_{nullptr};
  std::array<bool, 256> local_keys_down_{};
  std::array<CapturedKeyPress<DWORD>, 256> captured_keys_{};
  std::bitset<256> text_keys_;
  UnicodeKeyPacket packet_;
  HKL dead_key_layout_ = nullptr;
  bool caps_lock_ = false;
  std::array<CapturedKeyPress<DWORD>, 256> shortcut_presses_{};
  std::atomic<DWORD> capture_thread_id_{0};
  std::promise<bool> started_;
};

thread_local PlatformKeyboardCapturer::Capture*
    PlatformKeyboardCapturer::Capture::active_capturer_ = nullptr;

PlatformKeyboardCapturer::~PlatformKeyboardCapturer() {
  on_key_action_ = nullptr;
  Unhook();
}

void PlatformKeyboardCapturer::SetLayoutMode(KeyboardLayoutMode mode) {
  KeyboardCapturer::SetLayoutMode(mode);
  if (capture_) capture_->layout_mode_ = mode;
}

bool PlatformKeyboardCapturer::ShouldRetryHook() const {
  // The retiring worker still owns the process-wide raw keyboard registration.
  return retiring_.expired();
}

bool PlatformKeyboardCapturer::IsHookActive() const {
  return capture_ && !capture_->stop_requested_ && capture_->hook_active_ &&
         GetForegroundWindow() == capture_->capture_window_ && !capture_->PumpStalled();
}

int PlatformKeyboardCapturer::Hook(OnKeyAction on_key_action, void* user_ptr) {
  if (capture_) return IsHookActive() ? 0 : -1;
  if (!on_key_action || !ShouldRetryHook()) return -1;
  const HWND window = GetForegroundWindow();
  DWORD process_id = 0;
  const DWORD window_thread = GetWindowThreadProcessId(window, &process_id);
  if (!window || process_id != GetCurrentProcessId()) return -1;

  auto capture = std::make_shared<Capture>();
  capture->capture_window_ = window;
  capture->capture_window_thread_ = window_thread;
  capture->caps_lock_ = (GetKeyState(VK_CAPITAL) & 1) != 0;
  capture->filter_ = capture_filter_;  // Windows filter captures only the HWND.
  capture->mapped_keys_ = mapped_keys_;
  capture->switchable_display_count_ = switchable_display_count_;
  capture->layout_mode_ = layout_mode_.load();
  capture->text_enabled_ = !!on_text_;
  capture->fullscreen_enabled_ = !!on_local_fullscreen_;
  capture->display_switch_enabled_ = !!on_local_display_switch_;
  auto started = capture->started_.get_future();
  capture_thread_ = std::thread(&Capture::CaptureThreadMain, capture);
  capture_ = std::move(capture);
  const bool ready = started.wait_for(kStartTimeout) == std::future_status::ready;
  if (!ready || !started.get()) {
    if (!ready) LOG_WARN("Keyboard hook startup timed out");
    Unhook();
    return -1;
  }
  on_key_action_ = on_key_action;
  user_ptr_ = user_ptr;
  return 0;
}

int PlatformKeyboardCapturer::Unhook() {
  if (!capture_) return 0;
  const bool cancelled = capture_->stop_requested_.exchange(true);
  const DWORD id = capture_->capture_thread_id_.load();
  if (id) PostThreadMessageW(id, WM_QUIT, 0, 0);

  if (WaitForSingleObject(capture_thread_.native_handle(), kStopTimeoutMs) == WAIT_OBJECT_0) {
    capture_thread_.join();
    // Complete delivery to the current session's queue before it is cleared.
    if (!cancelled && !capture_->PumpStalled()) DrainPendingInput();
  } else {
    // The worker can still be inside a system call. Disarm both registrations
    // now and let it restore raw input on exit, without blocking the UI.
    capture_->DropHooks();
    retiring_ = capture_;
    capture_thread_.detach();
    LOG_WARN("Keyboard capture did not stop within {} ms, thread_id={}", kStopTimeoutMs, id);
  }
  capture_.reset();
  on_key_action_ = nullptr;
  user_ptr_ = nullptr;
  return 0;
}

bool PlatformKeyboardCapturer::Capture::Enqueue(const Event& event) {
  if (stop_requested_) return false;
  if (pending_ - read_.load(std::memory_order_acquire) == events_.size()) {
    // An uncertain key-up requires the UI's full release and fallback path.
    overflow_ = true;
    stop_requested_ = true;
    return false;
  }
  events_[pending_++ % events_.size()] = event;
  return true;
}

void PlatformKeyboardCapturer::Capture::PublishInput() {
  // Publish the entire callback only after it has met its deadline. A late
  // key that Windows already passed through must not also reach the peer.
  const auto previous = written_.load(std::memory_order_relaxed);
  if (previous == pending_ || stop_requested_) return;
  written_.store(pending_, std::memory_order_release);
  if (previous == read_.load(std::memory_order_acquire))
    PostThreadMessageW(capture_window_thread_, kWindowsKeyboardInputReady, 0, 0);
}

void PlatformKeyboardCapturer::DrainPendingInput() {
  if (!capture_ || !on_key_action_) return;
  auto& capture = *capture_;
  const auto end = capture.written_.load(std::memory_order_acquire);
  auto read = capture.read_.load(std::memory_order_relaxed);
  for (; read != end; ++read) {
    const auto& event = capture.events_[read % capture.events_.size()];
    if (event.fullscreen) {
      RequestLocalFullscreen(user_ptr_);
    } else if (event.display_switch) {
      RequestLocalDisplaySwitch(event.switch_request, user_ptr_);
    } else if (event.length) {
      on_text_(std::string(event.text, event.length));
    } else {
      const auto& key = event.key;
      on_key_action_(key.key_code, key.is_down, key.scan_code, key.extended, user_ptr_);
    }
  }
  capture.read_.store(read, std::memory_order_release);
}

void PlatformKeyboardCapturer::Capture::SnapshotLocalKeys() {
  // Keep local release ownership even if focus changed during installation
  // or recovery. Focus may return before the UI stops capture; forgetting a
  // held local modifier here would swallow its release and leave Windows stuck.
  local_keys_down_.fill(false);
  shortcut_presses_.fill({});
  for (int code = VK_BACK; code < 0xFF; ++code)
    local_keys_down_[code] = (GetAsyncKeyState(code) & 0x8000) != 0;
  // GetAsyncKeyState reports both Enter keys as VK_RETURN. Allow an
  // inherited release from either until the hook observes its side.
  local_keys_down_[kKeypadEnterSlot] = local_keys_down_[VK_RETURN];
  fullscreen_shortcut_.Reset(local_keys_down_[VK_LCONTROL] && local_keys_down_[VK_RMENU]);
  if (GetForegroundWindow() == capture_window_ && CaptureAllowed()) ForwardLocalModifiers();
}

void PlatformKeyboardCapturer::Capture::ForwardKey(int code, bool down,
                                         uint32_t scan_code, bool extended) {
  const int slot = CaptureSlot(code, extended);
  auto& key = captured_keys_[slot].key;
  const bool repeat = key.key_code != 0;
  key = down ? KeyboardKey{code, scan_code, extended} : KeyboardKey{};
  const bool packet = code == VK_PACKET && text_enabled_ &&
                      layout_mode_ != KeyboardLayoutMode::Physical;
  if (!packet) packet_.Reset();
  if (packet && down && (!repeat || text_keys_.test(slot))) {
    CancelDeadKey();
    text_keys_.set(slot);
    Event event;
    event.length = packet_.Decode(scan_code, event.text);
    if (event.length) Enqueue(event);
    return;
  }
  if (code == VK_CAPITAL && down && !repeat) caps_lock_ = !caps_lock_;
  // Keep both edges with the original handler if modifiers or mode change
  // while the physical key is held. Text commits have no remote held state.
  if (text_keys_.test(slot)) {
    if (!down) text_keys_.reset(slot);
    else if (UsesLayoutText()) CaptureLayoutText(code, scan_code);
    return;
  }
  if (down && !repeat && UsesLayoutText() && text_enabled_ &&
      CaptureLayoutText(code, scan_code)) {
    text_keys_.set(slot);
    return;
  }
  Enqueue(Event{KeyboardInput{code, down, scan_code, extended}});
}

void PlatformKeyboardCapturer::Capture::CancelDeadKey() {
  if (!dead_key_layout_) return;
  BYTE state[256]{};
  wchar_t buffer[16];
  ToUnicodeEx(VK_SPACE, MapVirtualKeyExW(VK_SPACE, MAPVK_VK_TO_VSC, dead_key_layout_),
              state, buffer, 16, 0, dead_key_layout_);
  dead_key_layout_ = nullptr;
}

bool PlatformKeyboardCapturer::Capture::CaptureLayoutText(int code, uint32_t scan_code) {
  if (IsKeyboardModifier(code)) return false;
  const auto held = [this](int vk) { return captured_keys_[vk].key.key_code != 0; };
  const bool altgr = fullscreen_shortcut_.AltGrHeld() && held(VK_RMENU);
  const bool shortcut = held(VK_LWIN) || held(VK_RWIN) || held(VK_RCONTROL) ||
      held(VK_LMENU) || (!altgr && (held(VK_LCONTROL) || held(VK_RMENU)));
  // Keep navigation, keypad and function keys on the physical input path.
  const bool character_key = code == VK_SPACE || (code >= '0' && code <= '9') ||
      (code >= 'A' && code <= 'Z') || (code >= VK_OEM_1 && code <= VK_OEM_3) ||
      (code >= VK_OEM_4 && code <= VK_OEM_8) || code == VK_OEM_102;
  const auto mapping = mapped_keys_->Read();
  if (shortcut || !character_key || mapping->ShortcutHeld(held) || mapping->Matches(
          code, held(VK_LCONTROL) || held(VK_RCONTROL), held(VK_LSHIFT) || held(VK_RSHIFT),
          held(VK_LMENU) || held(VK_RMENU), held(VK_LWIN) || held(VK_RWIN))) {
    CancelDeadKey();
    return false;
  }

  const HKL layout = GetKeyboardLayout(capture_window_thread_);
  if (layout != dead_key_layout_) CancelDeadKey();
  if (!layout || (code == VK_SPACE && !dead_key_layout_ && !altgr)) return false;

  // The hook swallows these keys before Windows updates its asynchronous
  // state. Translate on the capture thread with the foreground window's layout.
  BYTE state[256]{};
  state[VK_CAPITAL] = caps_lock_;
  for (int vk : {VK_LSHIFT, VK_RSHIFT, VK_LCONTROL, VK_RMENU})
    state[vk] = held(vk) ? 0x80 : 0;
  state[VK_SHIFT] = state[VK_LSHIFT] | state[VK_RSHIFT];
  state[VK_CONTROL] = state[VK_LCONTROL];
  state[VK_MENU] = state[VK_RMENU];
  state[code] = 0x80;
  wchar_t chars[16];
  const int count = ToUnicodeEx(code, scan_code, state, chars, 16, 0, layout);
  if (count < 0) {
    dead_key_layout_ = layout;
    return true;
  }
  if (!count) return false;
  // Require the same VK and shift level. AltGr, dead-key compositions
  // and repeats of text presses must stay text.
  const bool composing = dead_key_layout_ != nullptr;
  dead_key_layout_ = nullptr;
  if (count == 1 && !altgr && !composing && !text_keys_.test(code) &&
      ImeTypingKey(chars[0], state[VK_SHIFT] != 0, layout_mode_.load(), caps_lock_) == code)
    return false;
  if (std::any_of(chars, chars + count, [](wchar_t c) {
        return c < L' ' || (c >= 0x7f && c <= 0x9f);
      })) return false;
  Event event;
  const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, chars,
      count, event.text, sizeof(event.text), nullptr, nullptr);
  if (!bytes) return false;
  event.length = bytes;
  Enqueue(event);
  return true;
}

void PlatformKeyboardCapturer::Capture::ForwardLocalModifiers() {
  // Only Windows-visible presses can be checked with GetAsyncKeyState.
  // A modifier held exclusively by the hook would read as up even while held.
  for (const int code : {VK_LSHIFT, VK_RSHIFT, VK_LCONTROL, VK_RCONTROL,
                         VK_LMENU, VK_RMENU, VK_LWIN, VK_RWIN}) {
    if (!local_keys_down_[code]) continue;
    // A release in another desktop can be invisible to this hook.
    const auto captured = captured_keys_[code].key;
    if ((GetAsyncKeyState(code) & 0x8000) == 0) {
      local_keys_down_[code] = false;
      if (captured.key_code)
        ForwardKey(code, false, captured.scan_code, captured.extended);
      continue;
    }
    if (captured.key_code) continue;
    if (code == VK_LWIN || code == VK_RWIN) MaskLocalWinPress();
    const UINT scan = MapVirtualKeyW(code, MAPVK_VK_TO_VSC_EX);
    captured_keys_[code].last_down = GetTickCount();
    ForwardKey(code, true, scan & 0xFF, (scan & 0xFF00) != 0);
  }
}

void PlatformKeyboardCapturer::Capture::ReleaseCapturedKeys() {
  packet_.Reset();
  CancelDeadKey();
  for (const bool modifiers : {false, true}) {
    for (const auto& press : captured_keys_) {
      const auto key = press.key;
      if (key.key_code != 0 && IsKeyboardModifier(key.key_code) == modifiers)
        ForwardKey(key.key_code, false, key.scan_code, key.extended);
    }
  }
}

bool PlatformKeyboardCapturer::Capture::RenewKeyboardHook() {
  if (stop_requested_.load()) return false;
  bool raw_keyboard_suspended = false;
  if (!raw_keyboard_guard_.Suspend(raw_keyboard_suspended)) {
    hook_active_.store(false);
    LOG_WARN("Failed to suspend raw keyboard registration, error={}",
             GetLastError());
    return false;
  }
  // Windows may already have assigned an input edge to the old hook when
  // its replacement is installed. Keep that hook through one more pump
  // interval so its pending callbacks can finish.
  bool reset_keys = keyboard_hook_.load() && raw_keyboard_suspended;
  if (const auto retired = retired_hook_.exchange(nullptr)) {
    if (!UnhookWindowsHookEx(retired)) {
      const DWORD error = GetLastError();
      if (error != ERROR_INVALID_HOOK_HANDLE) {
        hook_active_.store(false);
        retired_hook_ = retired;
        LOG_WARN("Failed to retire keyboard hook, error={}", error);
        return false;
      }
      reset_keys = true;
      LOG_WARN("Recovered keyboard hook, error={}", error);
    }
  }
  // The callback needs to know which registration Windows invoked.
  if (stop_requested_) return false;
  const bool alternate = !alternate_hook_;
  const HOOKPROC callback = alternate ? KeyboardHookProc<true> : KeyboardHookProc<false>;
  const HHOOK replacement = SetWindowsHookExW(
      WH_KEYBOARD_LL, callback, GetModuleHandleW(nullptr), 0);
  if (!replacement) {
    hook_active_.store(false);
    LOG_WARN("Failed to install keyboard hook, error={}", GetLastError());
    return false;
  }
  retired_hook_ = keyboard_hook_.exchange(replacement);
  if (stop_requested_) {
    DropHooks();
    return false;
  }
  alternate_hook_ = alternate;
  if (raw_keyboard_suspended && !retired_hook_)
    LOG_INFO("Suspended raw keyboard input for shortcut capture");
  if (reset_keys) {
    // Events may have escaped while the hook was unavailable or a backend
    // re-enabled raw input. Cancel uncertain presses and adopt local state.
    ReleaseCapturedKeys();
    SnapshotLocalKeys();
    LOG_WARN("Reset captured keys after keyboard capture recovery");
  } else if (retired_hook_) {
    if (GetForegroundWindow() == capture_window_ && CaptureAllowed()) {
      ForwardLocalModifiers();
    } else {
      // A key may have been released in a different window or input desktop.
      ReleaseCapturedKeys();
    }
  }
  last_hook_pump_tick_.store(GetTickCount64());
  hook_active_.store(true);
  return true;
}

void PlatformKeyboardCapturer::Capture::DropHooks() {
  if (const auto current = keyboard_hook_.exchange(nullptr)) UnhookWindowsHookEx(current);
  if (const auto retired = retired_hook_.exchange(nullptr)) UnhookWindowsHookEx(retired);
}

void PlatformKeyboardCapturer::Capture::RemoveKeyboardHook() {
  DropHooks();
  if (!raw_keyboard_guard_.Restore())
    LOG_WARN("Failed to restore raw keyboard registration, error={}",
             GetLastError());
}

void PlatformKeyboardCapturer::Capture::CaptureThreadMain() {
  const DWORD thread_id = GetCurrentThreadId();

  MSG message{};
  PeekMessageW(&message, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
  capture_thread_id_ = thread_id;
  active_capturer_ = this;
  // Raw Input observes shortcuts but cannot prevent Alt+Tab, Win+D, etc.
  // from acting on the controller. Keep the hook off the UI/network thread:
  // its callback only queues events for SessionDeviceManager to forward.
  const bool installed = RenewKeyboardHook();
  const UINT_PTR timer = installed
                             ? SetTimer(nullptr, 0, kHookRenewIntervalMs, nullptr)
                             : 0;
  const bool capture_started = installed && timer != 0;
  if (installed && !timer) {
    LOG_WARN("Failed to create keyboard hook renewal timer, error={}",
             GetLastError());
  }
  hook_active_.store(capture_started);
  if (capture_started && !stop_requested_) SnapshotLocalKeys();
  started_.set_value(capture_started && !stop_requested_);

  if (capture_started)
    LOG_INFO("Keyboard hook capture started, thread_id={}", thread_id);
  while (capture_started && !stop_requested_) {
    PublishInput();  // Initial modifiers, renewed hooks and window releases.
    const BOOL get_message_result = GetMessageW(&message, nullptr, 0, 0);
    if (get_message_result <= 0) {
      if (get_message_result < 0) {
        LOG_WARN("Keyboard hook message loop failed, thread_id={}, "
                 "error={}",
                 thread_id, GetLastError());
      }
      break;
    }
    if (stop_requested_ || PumpStalled()) break;
    last_hook_pump_tick_.store(GetTickCount64());
    if (!message.hwnd && message.message == kWindowKeyRelease) {
      RecoverWindowKeyRelease(message.wParam, static_cast<DWORD>(message.lParam));
      continue;
    }
    if (message.message == WM_TIMER && message.wParam == timer) {
      if (!RenewKeyboardHook()) break;
      continue;
    }
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }

  hook_active_.store(false);
  CancelDeadKey();
  if (timer) KillTimer(nullptr, timer);
  RemoveKeyboardHook();
  active_capturer_ = nullptr;
  capture_thread_id_ = 0;
  if (slow_callback_ms_)
    LOG_WARN("Keyboard hook callback exceeded its budget, elapsed_ms={}", slow_callback_ms_);
  if (overflow_) LOG_WARN("Keyboard hook input queue full, stopped capture");
  if (capture_started)
    LOG_INFO("Keyboard hook capture stopped, thread_id={}", thread_id);
}

template <bool Alternate>
LRESULT CALLBACK PlatformKeyboardCapturer::Capture::KeyboardHookProc(
    int code, WPARAM message, LPARAM data) {
  if (code != HC_ACTION || !active_capturer_ || !data ||
      active_capturer_->stop_requested_ || active_capturer_->PumpStalled())
    return CallNextHookEx(nullptr, code, message, data);
  const auto& key = *reinterpret_cast<const KBDLLHOOKSTRUCT*>(data);
  const bool retiring = Alternate != active_capturer_->alternate_hook_;
  if (retiring) {
    for (auto* event = passing_key; event; event = event->outer) {
      if (event->Matches(message, key)) {
        event->message = WM_NULL;  // This registration sees the event only once.
        return CallNextHookEx(nullptr, code, message, data);
      }
    }
  }
  const auto started = GetTickCount64();
  const bool intercepted = active_capturer_->HandleKeyboardInput(
      message, key, GetForegroundWindow());
  const auto elapsed = GetTickCount64() - started;
  if (elapsed >= kCallbackBudgetMs) {
    active_capturer_->slow_callback_ms_ = elapsed;
    active_capturer_->stop_requested_ = true;
  }
  active_capturer_->PublishInput();
  if (intercepted && !active_capturer_->stop_requested_) return 1;
  if (retiring || !active_capturer_->retired_hook_)
    return CallNextHookEx(nullptr, code, message, data);

  PassedKey event{message, key, passing_key};
  passing_key = &event;
  const LRESULT result = CallNextHookEx(nullptr, code, message, data);
  passing_key = event.outer;
  return result;
}

void PlatformKeyboardCapturer::ObserveWindowKeyRelease(const MSG& message) {
  if (capture_) capture_->ObserveWindowKeyRelease(message);
}

void PlatformKeyboardCapturer::Capture::ObserveWindowKeyRelease(const MSG& message) {
  // Called on the UI thread. Only accept releases delivered to this stream.
  if ((message.message != WM_KEYUP && message.message != WM_SYSKEYUP) ||
      !hook_active_.load() || !capture_window_ || !message.hwnd ||
      (message.hwnd != capture_window_ && !IsChild(capture_window_, message.hwnd)) ||
      message.wParam < VK_BACK || message.wParam >= 0xFF) return;

  const WORD flags = HIWORD(message.lParam);
  const bool extended = (flags & KF_EXTENDED) != 0;
  const int key = SideSpecificKey(static_cast<int>(message.wParam), LOBYTE(flags), extended);
  const int slot = CaptureSlot(key, extended);
  const DWORD id = capture_thread_id_.load();
  // Carry the release in the message itself. If the queue cannot accept it,
  // fall back to window input and release uncertain holds on the next UI tick.
  if (id && !stop_requested_ &&
      !PostThreadMessageW(id, kWindowKeyRelease, slot, message.time))
    stop_requested_ = true;
}

void PlatformKeyboardCapturer::Capture::RecoverWindowKeyRelease(size_t slot, DWORD time) {
  if (slot >= captured_keys_.size()) return;
  const auto& press = fullscreen_shortcut_.Owns(static_cast<int>(slot))
                    ? shortcut_presses_[slot] : captured_keys_[slot];
  if (!press.ConfirmsRelease(time)) return;
  // The normal hook path consumes the press. On focus loss it releases the
  // whole chord, so this key must still be present when that path runs.
  const auto key = press.key;

  KBDLLHOOKSTRUCT release{};
  release.vkCode = key.key_code;
  release.scanCode = key.scan_code;
  release.flags = LLKHF_UP | (key.extended ? LLKHF_EXTENDED : 0);
  release.time = time;
  HandleKeyboardInput(WM_KEYUP, release, GetForegroundWindow());
}

bool PlatformKeyboardCapturer::Capture::HandleKeyboardInput(
    WPARAM message, const KBDLLHOOKSTRUCT& keyboard, HWND foreground_window) {
  if (stop_requested_.load() || !hook_active_.load() ||
      !capture_window_ || keyboard.vkCode < VK_BACK || keyboard.vkCode >= 0xFF ||
      keyboard.dwExtraInfo == kInjectedKeyboardInputMarker) {
    return false;
  }
  // Do not reject LLKHF_INJECTED wholesale: an upstream remote session or
  // accessibility tool can be the controller's keyboard source.

  bool is_down = false;
  if (message == WM_KEYDOWN || message == WM_SYSKEYDOWN) {
    is_down = true;
  } else if (message != WM_KEYUP && message != WM_SYSKEYUP) {
    return false;
  }

  const bool extended = (keyboard.flags & LLKHF_EXTENDED) != 0;
  const int key_code = SideSpecificKey(static_cast<int>(keyboard.vkCode),
                                       keyboard.scanCode, extended);

  const int slot = CaptureSlot(key_code, extended);
  if (!UsesLayoutText()) CancelDeadKey();
  if (foreground_window != capture_window_ || !CaptureAllowed()) {
    // Focus or the pointer can leave before the UI thread stops the hook.
    local_keys_down_[slot] = is_down;
    if (is_down && fullscreen_shortcut_.Owns(key_code))
      shortcut_presses_[slot].last_down = keyboard.time;
    if (!is_down && fullscreen_shortcut_.Owns(key_code)) {
      fullscreen_shortcut_.Release(key_code);
      shortcut_presses_[slot] = {};
    }
    if (!fullscreen_shortcut_.InProgress())
      fullscreen_shortcut_.Reset(local_keys_down_[VK_LCONTROL] && local_keys_down_[VK_RMENU]);
    ReleaseCapturedKeys();
    return false;
  }
  if (is_down) ForwardLocalModifiers();
  // A local key-up on another desktop can be missed. The hook sees the
  // Windows state before this down, so an up key starts a fresh press.
  const bool modifier = IsKeyboardModifier(key_code);
  if (is_down && !modifier && local_keys_down_[slot] && GetAsyncKeyState(key_code) >= 0)
    local_keys_down_[slot] = false;

  const auto held = [this](int vk) { return captured_keys_[vk].key.key_code != 0; };
  const bool captured = held(slot);
  const bool repeat = is_down && (captured || local_keys_down_[slot]);
  if (fullscreen_shortcut_.Handle(
          key_code, is_down, repeat, keyboard.time, held,
          [this](const WindowsFullscreenShortcut::Action& action) {
            Event event;
            if (action.kind == WindowsFullscreenShortcut::ActionKind::fullscreen) {
              event.fullscreen = true;
              return fullscreen_enabled_ && Enqueue(event);
            }
            if (!display_switch_enabled_) return false;
            LocalDisplaySwitchRequest req{};
            if (action.kind ==
                WindowsFullscreenShortcut::ActionKind::previous_display) {
              req.kind = LocalDisplaySwitchRequest::Kind::previous;
            } else if (action.kind ==
                       WindowsFullscreenShortcut::ActionKind::next_display) {
              req.kind = LocalDisplaySwitchRequest::Kind::next;
            } else {
              req.kind = LocalDisplaySwitchRequest::Kind::index;
              req.index = action.display_index;
            }
            const int count =
                switchable_display_count_
                    ? switchable_display_count_->load(std::memory_order_relaxed)
                    : 0;
            if (!KeyboardCapturer::CanSwitchLocalDisplayCount(count, req))
              return false;
            event.display_switch = true;
            event.switch_request = req;
            return Enqueue(event);
          })) {
    shortcut_presses_[slot] = {
        is_down ? KeyboardKey{key_code, keyboard.scanCode, extended}
                : KeyboardKey{},
        keyboard.time};
    return true;
  }
  // Keep repeats and releases with the window that received the press.
  // Inherited modifiers are shared so shortcuts and drags can cross windows.
  if (!modifier && !captured && (repeat || !is_down)) {
    local_keys_down_[slot] = is_down;
    return false;
  }
  if (is_down) captured_keys_[slot].last_down = keyboard.time;
  // Let Windows track Ctrl on both edges, including repeats after a missed
  // first press. Its state can then repair a missed key-up without cancelling
  // a genuine Ctrl+drag. The other keys in shortcuts are still intercepted.
  // A repeat may be the first down the hook saw. Windows still needs the up
  // for the original press. Its VK_RETURN state combines both Enter keys.
  const bool release_local = !is_down &&
      (local_keys_down_[slot] || !captured ||
       (key_code != VK_RETURN && GetAsyncKeyState(key_code) < 0));
  const bool pass_to_windows =
      key_code == VK_LCONTROL || key_code == VK_RCONTROL || release_local;
  if (pass_to_windows) local_keys_down_[slot] = is_down;
  ForwardKey(key_code, is_down, keyboard.scanCode, extended);
  return !pass_to_windows;
}

// Apply remote keyboard commands to the local machine.
int PlatformKeyboardCapturer::SendKeyboardCommand(int key_code, bool is_down,
                                          uint32_t scan_code, bool extended) {
  const INPUT input =
      BuildWindowsKeyboardInput(key_code, is_down, scan_code, extended);

  const UINT sent = SendInputOnUserDesktop(input);
  if (sent != 1) {
    const DWORD error = GetLastError();
    LOG_WARN("SendInput failed for key_code={}, is_down={}, err={}", key_code,
             is_down, error);
    SetLastError(error);
    return -1;
  }

  return 0;
}

int PlatformKeyboardCapturer::SendTextCommand(const std::string& text) {
  std::vector<INPUT> inputs;
  if (!BuildWindowsTextInputs(text, inputs)) return -1;

  // One batch keeps surrogate pairs and key releases together with the text.
  const UINT count = static_cast<UINT>(inputs.size());
  const UINT sent = SendWindowsTextInputs(
      inputs, [](INPUT* batch, UINT size) {
        return SendInputOnUserDesktop(batch, size);
      });
  if (sent != count) {
    const DWORD error = GetLastError();
    LOG_WARN(
        "SendInput failed for committed text, sent={}, expected={}, err={}",
        sent, count, error);
    SetLastError(error);
    return -1;
  }
  return 0;
}
}  // namespace crossdesk
