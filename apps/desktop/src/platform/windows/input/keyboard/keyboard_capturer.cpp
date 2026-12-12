#include "keyboard_capturer.h"

#include <algorithm>
#include <string>
#include <vector>

#include "rd_log.h"
#include "windows_input_injector.h"
#include "windows_input_marker.h"
#include "windows_keyboard_input.h"
#include "windows_text_input.h"

namespace crossdesk {
namespace {

constexpr UINT kHookRenewIntervalMs = 500;
constexpr ULONGLONG kHookStallTimeoutMs = 2000;
constexpr auto kHookStartupTimeout = std::chrono::seconds(2);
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

thread_local PlatformKeyboardCapturer*
    PlatformKeyboardCapturer::active_capturer_ = nullptr;

PlatformKeyboardCapturer::~PlatformKeyboardCapturer() {
  // Owners retire a stalled instance to a background reaper before deleting it.
  // If a direct caller violates that protocol, keep the worker's `this` alive.
  if (!UnhookFor(std::chrono::milliseconds(250))) WaitForExit();
}

bool PlatformKeyboardCapturer::IsHookActive() const {
  if (stop_requested_.load() || !hook_active_.load()) return false;
  // The UI checks capture health while the stream owns focus. If the hook
  // bound to another foreground window during startup, let the UI rearm it.
  if (GetForegroundWindow() != capture_window_) return false;
  const auto last_pump_tick = last_hook_pump_tick_.load();
  return GetTickCount64() - last_pump_tick < kHookStallTimeoutMs;
}

int PlatformKeyboardCapturer::Hook(OnKeyAction on_key_action, void* user_ptr) {
  if (retired_.load()) return -1;
  if (capture_thread_.joinable()) {
    return IsHookActive() ? 0 : -1;
  }

  // Only a new capture session may clear a stop request, never hook renewal.
  stop_requested_.store(false);

  // Hook() is called only while the stream has focus. Pin capture to that
  // window so a focus change cannot steal input before the UI stops capture.
  const HWND foreground_window = GetForegroundWindow();
  DWORD process_id = 0;
  capture_window_thread_ = GetWindowThreadProcessId(foreground_window, &process_id);
  if (!on_key_action || !foreground_window ||
      process_id != GetCurrentProcessId()) {
    return -1;
  }
  capture_window_ = foreground_window;
  caps_lock_ = (GetKeyState(VK_CAPITAL) & 1) != 0;
  on_key_action_ = on_key_action;
  user_ptr_ = user_ptr;
  {
    std::lock_guard<std::mutex> lock(capture_state_mutex_);
    capture_thread_id_ = 0;
    window_key_releases_.clear();
    capture_start_complete_ = false;
    capture_start_succeeded_ = false;
    capture_thread_exited_ = false;
  }

  capture_thread_ = std::thread(&PlatformKeyboardCapturer::CaptureThreadMain, this);

  std::unique_lock<std::mutex> lock(capture_state_mutex_);
  if (!capture_start_condition_.wait_for(
          lock, kHookStartupTimeout,
          [this] { return capture_start_complete_; })) {
    lock.unlock();
    stop_requested_.store(true);
    hook_active_.store(false);
    DWORD capture_thread_id = 0;
    {
      std::lock_guard state_lock(capture_state_mutex_);
      capture_thread_id = capture_thread_id_;
    }
    if (capture_thread_id) PostThreadMessageW(capture_thread_id, WM_QUIT, 0, 0);
    if (!UnhookFor(std::chrono::milliseconds(250))) return -1;
    return -1;
  }
  const bool capture_started = capture_start_succeeded_;
  lock.unlock();

  if (!capture_started) {
    stop_requested_.store(true);
    hook_active_.store(false);
    if (!UnhookFor(std::chrono::milliseconds(250))) return -1;
    return -1;
  }
  return 0;
}

int PlatformKeyboardCapturer::Unhook() {
  return UnhookFor(std::chrono::milliseconds(250)) ? 0 : -1;
}

bool PlatformKeyboardCapturer::UnhookFor(std::chrono::milliseconds timeout) {
  // An in-flight renewal can set hook_active_ again after this thread stops it.
  // Keep interception disabled independently until the next Hook().
  stop_requested_.store(true);
  hook_active_.store(false);
  DWORD capture_thread_id = 0;
  {
    std::lock_guard<std::mutex> lock(capture_state_mutex_);
    capture_thread_id = capture_thread_id_;
  }
  if (capture_thread_id != 0 &&
      !PostThreadMessageW(capture_thread_id, WM_QUIT, 0, 0)) {
    LOG_WARN("Failed to stop keyboard hook thread, thread_id={}, error={}",
             capture_thread_id, GetLastError());
  }
  if (capture_thread_.joinable()) {
    std::unique_lock<std::mutex> lock(capture_state_mutex_);
    if (!capture_exit_condition_.wait_for(
            lock, timeout, [this] { return capture_thread_exited_; })) {
      retired_.store(true);
      return false;
    }
    lock.unlock();
    capture_thread_.join();
  }
  ClearAfterCaptureExit();
  return true;
}

void PlatformKeyboardCapturer::WaitForExit() {
  if (capture_thread_.joinable()) capture_thread_.join();
  ClearAfterCaptureExit();
}

void PlatformKeyboardCapturer::ClearAfterCaptureExit() {
  on_key_action_ = nullptr;
  user_ptr_ = nullptr;
  capture_window_ = nullptr;
  local_keys_down_.fill(false);
  captured_keys_.fill({});
  text_keys_.reset();
  fullscreen_shortcut_.Reset();
  callback_lifetime_.reset();
  retired_.store(false);
}

void PlatformKeyboardCapturer::SnapshotLocalKeys() {
  // Keep local release ownership even if focus changed during installation
  // or recovery. Focus may return before the UI stops capture; forgetting a
  // held local modifier here would swallow its release and leave Windows stuck.
  local_keys_down_.fill(false);
  fullscreen_press_ = {};
  for (int code = VK_BACK; code < 0xFF; ++code)
    local_keys_down_[code] = (GetAsyncKeyState(code) & 0x8000) != 0;
  // GetAsyncKeyState reports both Enter keys as VK_RETURN. Allow an
  // inherited release from either until the hook observes its side.
  local_keys_down_[kKeypadEnterSlot] = local_keys_down_[VK_RETURN];
  fullscreen_shortcut_.Reset(local_keys_down_[VK_LCONTROL] && local_keys_down_[VK_RMENU]);
  if (GetForegroundWindow() == capture_window_ && CaptureAllowed()) ForwardLocalModifiers();
}

void PlatformKeyboardCapturer::ForwardKey(int code, bool down,
                                         uint32_t scan_code, bool extended) {
  const int slot = CaptureSlot(code, extended);
  auto& key = captured_keys_[slot].key;
  const bool repeat = key.key_code != 0;
  key = down ? KeyboardKey{code, scan_code, extended} : KeyboardKey{};
  if (code == VK_CAPITAL && down && !repeat) caps_lock_ = !caps_lock_;
  // Keep both edges with the original handler if modifiers or mode change
  // while the physical key is held. Text commits have no remote held state.
  if (text_keys_.test(slot)) {
    if (!down) text_keys_.reset(slot);
    else if (UsesLayoutText()) CaptureLayoutText(code, scan_code);
    return;
  }
  if (down && !repeat && UsesLayoutText() && on_text_ &&
      CaptureLayoutText(code, scan_code)) {
    text_keys_.set(slot);
    return;
  }
  on_key_action_(code, down, scan_code, extended, user_ptr_);
}

void PlatformKeyboardCapturer::CancelDeadKey() {
  if (!dead_key_layout_) return;
  BYTE state[256]{};
  wchar_t buffer[16];
  ToUnicodeEx(VK_SPACE, MapVirtualKeyExW(VK_SPACE, MAPVK_VK_TO_VSC, dead_key_layout_),
              state, buffer, 16, 0, dead_key_layout_);
  dead_key_layout_ = nullptr;
}

bool PlatformKeyboardCapturer::CaptureLayoutText(int code, uint32_t scan_code) {
  if (IsKeyboardModifier(code)) return false;
  const auto held = [this](int vk) { return captured_keys_[vk].key.key_code != 0; };
  const bool altgr = fullscreen_shortcut_.AltGrHeld() && held(VK_RMENU);
  const bool shortcut = held(VK_LWIN) || held(VK_RWIN) || held(VK_RCONTROL) ||
      held(VK_LMENU) || (!altgr && (held(VK_LCONTROL) || held(VK_RMENU)));
  // Keep navigation, keypad and function keys on the physical input path.
  const bool character_key = code == VK_SPACE || (code >= '0' && code <= '9') ||
      (code >= 'A' && code <= 'Z') || (code >= VK_OEM_1 && code <= VK_OEM_3) ||
      (code >= VK_OEM_4 && code <= VK_OEM_8) || code == VK_OEM_102;
  if (shortcut || !character_key) {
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
  dead_key_layout_ = nullptr;
  if (std::any_of(chars, chars + count, [](wchar_t c) {
        return c < L' ' || (c >= 0x7f && c <= 0x9f);
      })) return false;
  char utf8[sizeof(chars) * 2];
  const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, chars,
      count, utf8, sizeof(utf8), nullptr, nullptr);
  if (!bytes) return false;
  on_text_(std::string(utf8, bytes));
  return true;
}

void PlatformKeyboardCapturer::ForwardLocalModifiers() {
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

void PlatformKeyboardCapturer::ReleaseCapturedKeys() {
  CancelDeadKey();
  for (const bool modifiers : {false, true}) {
    for (const auto& press : captured_keys_) {
      const auto key = press.key;
      if (key.key_code != 0 && IsKeyboardModifier(key.key_code) == modifiers)
        ForwardKey(key.key_code, false, key.scan_code, key.extended);
    }
  }
}

bool PlatformKeyboardCapturer::RenewKeyboardHook() {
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
  bool reset_keys = keyboard_hook_ && raw_keyboard_suspended;
  if (retired_hook_) {
    if (!UnhookWindowsHookEx(retired_hook_)) {
      const DWORD error = GetLastError();
      if (error != ERROR_INVALID_HOOK_HANDLE) {
        hook_active_.store(false);
        LOG_WARN("Failed to retire keyboard hook, error={}", error);
        return false;
      }
      reset_keys = true;
      LOG_WARN("Recovered keyboard hook, error={}", error);
    }
    retired_hook_ = nullptr;
  }
  // The callback needs to know which registration Windows invoked.
  const bool alternate = !alternate_hook_;
  const HOOKPROC callback = alternate ? KeyboardHookProc<true> : KeyboardHookProc<false>;
  const HHOOK replacement = SetWindowsHookExW(
      WH_KEYBOARD_LL, callback, GetModuleHandleW(nullptr), 0);
  if (!replacement) {
    hook_active_.store(false);
    LOG_WARN("Failed to install keyboard hook, error={}", GetLastError());
    return false;
  }
  retired_hook_ = keyboard_hook_;
  keyboard_hook_ = replacement;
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

void PlatformKeyboardCapturer::RemoveKeyboardHook() {
  if (keyboard_hook_) UnhookWindowsHookEx(keyboard_hook_);
  keyboard_hook_ = nullptr;
  if (retired_hook_) UnhookWindowsHookEx(retired_hook_);
  retired_hook_ = nullptr;
  if (!raw_keyboard_guard_.Restore())
    LOG_WARN("Failed to restore raw keyboard registration, error={}",
             GetLastError());
}

void PlatformKeyboardCapturer::CaptureThreadMain() {
  const DWORD thread_id = GetCurrentThreadId();

  MSG message{};
  PeekMessageW(&message, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
  active_capturer_ = this;
  // Raw Input observes shortcuts but cannot prevent Alt+Tab, Win+D, etc.
  // from acting on the controller. Keep the hook off the UI/network thread:
  // its callback only queues events for SessionDeviceManager to forward.
  const bool installed = RenewKeyboardHook();
  const UINT_PTR timer = installed && !stop_requested_.load()
                             ? SetTimer(nullptr, 0, kHookRenewIntervalMs, nullptr)
                             : 0;
  const bool capture_started = installed && timer != 0 && !stop_requested_.load();
  if (installed && !timer && !stop_requested_.load()) {
    LOG_WARN("Failed to create keyboard hook renewal timer, error={}",
             GetLastError());
  }
  hook_active_.store(capture_started);
  if (capture_started) SnapshotLocalKeys();
  const bool keep_running = capture_started && !stop_requested_.load();
  hook_active_.store(keep_running);
  {
    std::lock_guard<std::mutex> lock(capture_state_mutex_);
    capture_thread_id_ = thread_id;
    capture_start_succeeded_ = keep_running;
    capture_start_complete_ = true;
  }
  capture_start_condition_.notify_one();

  if (!keep_running) {
    if (timer) KillTimer(nullptr, timer);
    RemoveKeyboardHook();
    active_capturer_ = nullptr;
    {
      std::lock_guard<std::mutex> lock(capture_state_mutex_);
      capture_thread_id_ = 0;
      capture_thread_exited_ = true;
    }
    capture_exit_condition_.notify_all();
    return;
  }

  LOG_INFO("Keyboard hook capture started, thread_id={}", thread_id);
  while (!stop_requested_.load()) {
    const BOOL get_message_result = GetMessageW(&message, nullptr, 0, 0);
    if (stop_requested_.load() || get_message_result <= 0) {
      if (get_message_result < 0) {
        LOG_WARN("Keyboard hook message loop failed, thread_id={}, "
                 "error={}",
                 thread_id, GetLastError());
      }
      break;
    }
    last_hook_pump_tick_.store(GetTickCount64());
    if (!message.hwnd && message.message == kWindowKeyRelease) {
      DrainWindowKeyReleases();
      continue;
    }
    if (message.message == WM_TIMER && message.wParam == timer) {
      DrainWindowKeyReleases();
      if (!RenewKeyboardHook()) break;
      continue;
    }
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }

  hook_active_.store(false);
  CancelDeadKey();
  KillTimer(nullptr, timer);
  RemoveKeyboardHook();
  active_capturer_ = nullptr;
  {
    std::lock_guard<std::mutex> lock(capture_state_mutex_);
    capture_thread_id_ = 0;
    capture_thread_exited_ = true;
  }
  capture_exit_condition_.notify_all();
  LOG_INFO("Keyboard hook capture stopped, thread_id={}", thread_id);
}

template <bool Alternate>
LRESULT CALLBACK PlatformKeyboardCapturer::KeyboardHookProc(
    int code, WPARAM message, LPARAM data) {
  if (code != HC_ACTION || !active_capturer_ || !data ||
      active_capturer_->stop_requested_.load())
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
  const bool swallow = active_capturer_->HandleKeyboardInput(
      message, key, GetForegroundWindow());
  // A stop request can arrive while the callback is processing this edge.
  // Prefer the native window path rather than swallowing input without a live
  // session to receive the queued copy.
  if (active_capturer_->stop_requested_.load())
    return CallNextHookEx(nullptr, code, message, data);
  if (swallow) return 1;
  if (retiring || !active_capturer_->retired_hook_)
    return CallNextHookEx(nullptr, code, message, data);

  PassedKey event{message, key, passing_key};
  passing_key = &event;
  const LRESULT result = CallNextHookEx(nullptr, code, message, data);
  passing_key = event.outer;
  return result;
}

void PlatformKeyboardCapturer::ObserveWindowKeyRelease(const MSG& message) {
  // Called on the UI thread. Only accept releases delivered to this stream.
  if ((message.message != WM_KEYUP && message.message != WM_SYSKEYUP) ||
      !hook_active_.load() || !capture_window_ || !message.hwnd ||
      (message.hwnd != capture_window_ && !IsChild(capture_window_, message.hwnd)) ||
      message.wParam < VK_BACK || message.wParam >= 0xFF) return;

  const WORD flags = HIWORD(message.lParam);
  const bool extended = (flags & KF_EXTENDED) != 0;
  const int key = SideSpecificKey(static_cast<int>(message.wParam), LOBYTE(flags), extended);
  const int slot = CaptureSlot(key, extended);
  std::lock_guard lock(capture_state_mutex_);
  if (!capture_thread_id_ || stop_requested_.load()) return;

  const bool wake = window_key_releases_.empty();
  const auto previous = std::find_if(window_key_releases_.begin(), window_key_releases_.end(),
                                     [slot](const auto& entry) { return entry.first == slot; });
  if (previous != window_key_releases_.end()) {
    if (!CapturedKeyPress<DWORD>::IsLater(message.time, previous->second)) return;
    window_key_releases_.erase(previous);
  }
  window_key_releases_.emplace_back(slot, message.time);
  // The renewal timer also drains these records if posting the wake fails.
  if (wake) PostThreadMessageW(capture_thread_id_, kWindowKeyRelease, 0, 0);
}

void PlatformKeyboardCapturer::DrainWindowKeyReleases() {
  decltype(window_key_releases_) releases;
  {
    std::lock_guard lock(capture_state_mutex_);
    releases.swap(window_key_releases_);
  }
  for (const auto& [slot, time] : releases) RecoverWindowKeyRelease(slot, time);
}

void PlatformKeyboardCapturer::RecoverWindowKeyRelease(size_t slot, DWORD time) {
  if (slot >= captured_keys_.size()) return;
  const auto& press = slot == 'F' && fullscreen_shortcut_.InProgress()
                    ? fullscreen_press_ : captured_keys_[slot];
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

bool PlatformKeyboardCapturer::HandleKeyboardInput(
    WPARAM message, const KBDLLHOOKSTRUCT& keyboard, HWND foreground_window) {
  if (stop_requested_.load() || !hook_active_.load() || !on_key_action_ ||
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
    if (is_down && key_code == 'F' && fullscreen_shortcut_.InProgress())
      fullscreen_press_.last_down = keyboard.time;
    if (!fullscreen_shortcut_.InProgress() || (key_code == 'F' && !is_down))
      fullscreen_shortcut_.Reset(local_keys_down_[VK_LCONTROL] && local_keys_down_[VK_RMENU]);
    ReleaseCapturedKeys();
    return false;
  }
  if (is_down) ForwardLocalModifiers();
  if (is_down) captured_keys_[slot].last_down = keyboard.time;
  const auto held = [this](int vk) { return captured_keys_[vk].key.key_code != 0; };
  const bool repeat =
      is_down && (captured_keys_[slot].key.key_code != 0 || local_keys_down_[slot]);
  if (fullscreen_shortcut_.Handle(key_code, is_down, repeat, keyboard.time, held,
                                  [this] { return RequestLocalFullscreen(user_ptr_); })) {
    fullscreen_press_ = {is_down ? KeyboardKey{key_code, keyboard.scanCode, extended}
                                 : KeyboardKey{}, keyboard.time};
    return true;
  }
  // Let Windows track Ctrl on both edges, including repeats after a missed
  // first press. Its state can then repair a missed key-up without cancelling
  // a genuine Ctrl+drag. The other keys in shortcuts are still intercepted.
  // A repeat may be the first down the hook saw. Windows still needs the up
  // for the original press. Its VK_RETURN state combines both Enter keys.
  const bool release_local = !is_down &&
      (local_keys_down_[slot] || !captured_keys_[slot].key.key_code ||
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
