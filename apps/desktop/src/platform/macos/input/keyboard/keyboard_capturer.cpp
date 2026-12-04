#include "keyboard_capturer.h"

#include <Carbon/Carbon.h>
#include <IOKit/hidsystem/IOLLEvent.h>
#include <IOKit/hidsystem/IOHIDLib.h>
#include <IOKit/hidsystem/IOHIDParameter.h>

#include <cstdint>
#include <string>
#include <unordered_map>

#include "keyboard_converter.h"
#include "../mac_injected_event.h"
#include "rd_log.h"

namespace crossdesk {

static OnKeyAction g_on_key_action = nullptr;
static void* g_user_ptr = nullptr;
static std::unordered_map<int, int> g_unmapped_keycode_to_vk;

namespace {

struct ModifierSide {
  CGKeyCode key;
  CGEventFlags mask;
};

struct ModifierPair {
  CGEventFlags aggregate;
  ModifierSide sides[2];
};

constexpr ModifierPair kModifierPairs[] = {
    {kCGEventFlagMaskShift, {{kVK_Shift, NX_DEVICELSHIFTKEYMASK},
                             {kVK_RightShift, NX_DEVICERSHIFTKEYMASK}}},
    {kCGEventFlagMaskControl, {{kVK_Control, NX_DEVICELCTLKEYMASK},
                               {kVK_RightControl, NX_DEVICERCTLKEYMASK}}},
    {kCGEventFlagMaskAlternate, {{kVK_Option, NX_DEVICELALTKEYMASK},
                                 {kVK_RightOption, NX_DEVICERALTKEYMASK}}},
    {kCGEventFlagMaskCommand, {{kVK_Command, NX_DEVICELCMDKEYMASK},
                               {kVK_RightCommand, NX_DEVICERCMDKEYMASK}}},
};

}  // namespace

static int VkCodeFromUnicode(UniChar ch) {
  if (ch >= 'a' && ch <= 'z') {
    return static_cast<int>(ch - 'a' + 'A');
  }
  if (ch >= 'A' && ch <= 'Z') {
    return static_cast<int>(ch);
  }
  if (ch >= '0' && ch <= '9') {
    return static_cast<int>(ch);
  }

  switch (ch) {
    case ' ':
      return 0x20;  // VK_SPACE
    case '-':
    case '_':
      return 0xBD;  // VK_OEM_MINUS
    case '=':
    case '+':
      return 0xBB;  // VK_OEM_PLUS
    case '[':
    case '{':
      return 0xDB;  // VK_OEM_4
    case ']':
    case '}':
      return 0xDD;  // VK_OEM_6
    case '\\':
    case '|':
      return 0xDC;  // VK_OEM_5
    case ';':
    case ':':
      return 0xBA;  // VK_OEM_1
    case '\'':
    case '"':
      return 0xDE;  // VK_OEM_7
    case ',':
    case '<':
      return 0xBC;  // VK_OEM_COMMA
    case '.':
    case '>':
      return 0xBE;  // VK_OEM_PERIOD
    case '/':
    case '?':
      return 0xBF;  // VK_OEM_2
    case '`':
    case '~':
      return 0xC0;  // VK_OEM_3
    default:
      return -1;
  }
}

static int ResolveVkCodeFromMacEvent(CGEventRef event, CGKeyCode key_code,
                                     bool is_key_down) {
  auto key_it = CGKeyCodeToVkCode.find(key_code);
  if (key_it != CGKeyCodeToVkCode.end()) {
    if (is_key_down) {
      g_unmapped_keycode_to_vk.erase(static_cast<int>(key_code));
    }
    return key_it->second;
  }

  int vk_code = -1;
  UniChar chars[4] = {0};
  UniCharCount char_count = 0;
  CGEventKeyboardGetUnicodeString(event, 4, &char_count, chars);
  if (char_count > 0) {
    vk_code = VkCodeFromUnicode(chars[0]);
  }

  if (vk_code < 0) {
    auto fallback_it =
        g_unmapped_keycode_to_vk.find(static_cast<int>(key_code));
    if (fallback_it != g_unmapped_keycode_to_vk.end()) {
      vk_code = fallback_it->second;
    }
  }

  if (vk_code >= 0) {
    if (is_key_down) {
      g_unmapped_keycode_to_vk[static_cast<int>(key_code)] = vk_code;
    } else {
      g_unmapped_keycode_to_vk.erase(static_cast<int>(key_code));
    }
  }

  return vk_code;
}

bool PlatformKeyboardCapturer::ConsumeLocalFullscreenKey(CGKeyCode key_code,
                                                        CGEventRef event,
                                                        bool is_down) {
  return fullscreen_shortcut_.Handle(key_code, event, is_down,
      [this] { return RequestLocalFullscreen(g_user_ptr); });
}

void PlatformKeyboardCapturer::ForwardModifierChange(CGKeyCode key_code,
                                                     CGEventFlags flags) {
  for (const auto& pair : kModifierPairs) {
    const auto& [left, right] = pair.sides;
    if (key_code != left.key && key_code != right.key) continue;
    const auto mask = left.mask | right.mask;
    const auto previous = captured_modifier_sides_ & mask;
    auto current = flags & mask;
    if (!current && (flags & pair.aggregate)) {
      // Some virtual keyboards report only the family flag. The event's
      // keycode identifies the edge while the family remains held.
      const auto side = key_code == left.key ? left.mask : right.mask;
      current = previous ^ side;
      if (!current) current = side;  // A repeated event for the sole held key.
    }
    const auto changed = previous ^ current;
    captured_modifier_sides_ ^= changed;
    for (const auto& side : pair.sides) {
      if (changed & side.mask) {
        g_on_key_action(CGKeyCodeToVkCode.at(side.key), (current & side.mask) != 0,
                        0, false, g_user_ptr);
      }
    }
    return;
  }
}

CGEventRef eventCallback(CGEventTapProxy proxy, CGEventType type,
                         CGEventRef event, void* userInfo) {
  (void)proxy;
  if (type == kCGEventTapDisabledByTimeout ||
      type == kCGEventTapDisabledByUserInput) {
    PlatformKeyboardCapturer* owner = (PlatformKeyboardCapturer*)userInfo;
    if (owner) owner->ReEnableEventTap(type == kCGEventTapDisabledByTimeout);
    return event;
  }
  if (!event) {
    return nullptr;
  }
  if (CGEventGetIntegerValueField(event, kCGEventSourceUserData) ==
      kCrossDeskInjectedEvent) {
    return event;
  }
  if (!g_on_key_action) {
    return event;
  }

  PlatformKeyboardCapturer* keyboard_capturer = (PlatformKeyboardCapturer*)userInfo;
  if (!keyboard_capturer) {
    LOG_ERROR("keyboard_capturer is nullptr");
    return event;
  }

  if (type == kCGEventKeyDown || type == kCGEventKeyUp) {
    const bool is_key_down = (type == kCGEventKeyDown);
    CGKeyCode key_code = static_cast<CGKeyCode>(
        CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode));
    if (keyboard_capturer->ConsumeLocalFullscreenKey(key_code, event, is_key_down)) {
      return nullptr;
    }
    if (key_code == kVK_ANSI_KeypadEnter) {
      // Keypad Enter shares VK_RETURN; the extended scan code keeps it
      // distinguishable from the main Enter key on the remote side.
      g_on_key_action(0x0D, is_key_down, 0x1C, true, g_user_ptr);
      return nullptr;
    }
    int vk_code = ResolveVkCodeFromMacEvent(event, key_code, is_key_down);
    if (vk_code >= 0) {
      g_on_key_action(vk_code, is_key_down, 0, false, g_user_ptr);
    }
  } else if (type == kCGEventFlagsChanged) {
    CGKeyCode key_code = static_cast<CGKeyCode>(
        CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode));
    if (key_code == kVK_Function) return event;

    const CGEventFlags current_flags = CGEventGetFlags(event);
    if (key_code == kVK_CapsLock) {
      const bool caps_lock_state =
          (current_flags & kCGEventFlagMaskAlphaShift) != 0;
      if (caps_lock_state != keyboard_capturer->caps_lock_flag_) {
        keyboard_capturer->caps_lock_flag_ = caps_lock_state;
        // Each lock-state change represents a complete press of Caps Lock.
        const int vk_code = CGKeyCodeToVkCode.at(kVK_CapsLock);
        g_on_key_action(vk_code, true, 0, false, g_user_ptr);
        g_on_key_action(vk_code, false, 0, false, g_user_ptr);
      }
      return nullptr;
    }

    keyboard_capturer->ForwardModifierChange(key_code, current_flags);
  }

  return nullptr;
}

PlatformKeyboardCapturer::PlatformKeyboardCapturer()
    : event_tap_(nullptr), run_loop_source_(nullptr) {}

PlatformKeyboardCapturer::~PlatformKeyboardCapturer() { Unhook(); }

int PlatformKeyboardCapturer::Hook(OnKeyAction on_key_action, void* user_ptr) {
  if (event_tap_) {
    return 0;
  }

  g_unmapped_keycode_to_vk.clear();
  g_on_key_action = on_key_action;
  g_user_ptr = user_ptr;

  CGEventMask eventMask = (1 << kCGEventKeyDown) | (1 << kCGEventKeyUp) |
                          (1 << kCGEventFlagsChanged);

  event_tap_ = CGEventTapCreate(kCGSessionEventTap, kCGHeadInsertEventTap,
                                kCGEventTapOptionDefault, eventMask,
                                eventCallback, this);

  if (!event_tap_) {
    LOG_ERROR("CGEventTapCreate failed");
    return -1;
  }

  run_loop_source_ =
      CFMachPortCreateRunLoopSource(kCFAllocatorDefault, event_tap_, 0);
  if (!run_loop_source_) {
    LOG_ERROR("CFMachPortCreateRunLoopSource failed");
    CFRelease(event_tap_);
    event_tap_ = nullptr;
    return -1;
  }

  CFRunLoopAddSource(CFRunLoopGetCurrent(), run_loop_source_,
                     kCFRunLoopCommonModes);

  const CGEventFlags current_flags =
      CGEventSourceFlagsState(kCGEventSourceStateCombinedSessionState);
  caps_lock_flag_ = (current_flags & kCGEventFlagMaskAlphaShift) != 0;
  captured_modifier_sides_ = 0;
  for (const auto& pair : kModifierPairs) {
    auto held = current_flags & (pair.sides[0].mask | pair.sides[1].mask);
    if (!held && (current_flags & pair.aggregate)) {
      for (const auto& side : pair.sides) {
        if (CGEventSourceKeyState(kCGEventSourceStateCombinedSessionState, side.key))
          held |= side.mask;
      }
    }
    captured_modifier_sides_ |= held;
  }

  CGEventTapEnable(event_tap_, true);
  return 0;
}

bool PlatformKeyboardCapturer::ReEnableEventTap(bool timed_out) {
  if (!event_tap_) return false;

  CGEventTapEnable(event_tap_, true);
  if (CGEventTapIsEnabled(event_tap_)) {
    LOG_WARN("keyboard event tap re-armed after {}",
             timed_out ? "a timeout" : "user input");
    return true;
  }
  LOG_ERROR("keyboard event tap stayed disabled after {}",
            timed_out ? "a timeout" : "user input");
  return false;
}

int PlatformKeyboardCapturer::Unhook() {
  fullscreen_shortcut_ = {};
  g_unmapped_keycode_to_vk.clear();
  g_on_key_action = nullptr;
  g_user_ptr = nullptr;

  if (event_tap_) {
    CGEventTapEnable(event_tap_, false);
  }

  if (run_loop_source_) {
    CFRunLoopRemoveSource(CFRunLoopGetCurrent(), run_loop_source_,
                          kCFRunLoopCommonModes);
    CFRelease(run_loop_source_);
    run_loop_source_ = nullptr;
  }

  if (event_tap_) {
    CFRelease(event_tap_);
    event_tap_ = nullptr;
  }

  return 0;
}

inline bool IsFunctionKey(int key_code) {
  switch (key_code) {
    case 0x7A:
    case 0x78:
    case 0x63:
    case 0x76:
    case 0x60:
    case 0x61:
    case 0x62:
    case 0x64:
    case 0x65:
    case 0x6D:
    case 0x67:
    case 0x6F:
      return true;
    default:
      return false;
  }
}

CGEventFlags ToCGEventFlags(uint32_t injected_flags) {
  CGEventFlags flags = 0;
  if ((injected_flags & kMacInjectedModifierShift) != 0) {
    flags |= kCGEventFlagMaskShift;
  }
  if ((injected_flags & kMacInjectedModifierControl) != 0) {
    flags |= kCGEventFlagMaskControl;
  }
  if ((injected_flags & kMacInjectedModifierOption) != 0) {
    flags |= kCGEventFlagMaskAlternate;
  }
  if ((injected_flags & kMacInjectedModifierCommand) != 0) {
    flags |= kCGEventFlagMaskCommand;
  }
  return flags;
}

static bool ToggleMacCapsLockState(bool& caps_locked) {
  io_service_t service = IOServiceGetMatchingService(
      kIOMainPortDefault, IOServiceMatching(kIOHIDSystemClass));
  if (!service) {
    return false;
  }
  io_connect_t connect = IO_OBJECT_NULL;
  kern_return_t kr = IOServiceOpen(service, mach_task_self(),
                                   kIOHIDParamConnectType, &connect);
  IOObjectRelease(service);
  if (kr != KERN_SUCCESS || connect == IO_OBJECT_NULL) {
    return false;
  }
  bool locked = false;
  kr = IOHIDGetModifierLockState(connect, kIOHIDCapsLockState, &locked);
  if (kr == KERN_SUCCESS) {
    caps_locked = !locked;
    kr = IOHIDSetModifierLockState(connect, kIOHIDCapsLockState, caps_locked);
  }
  IOServiceClose(connect);
  return kr == KERN_SUCCESS;
}

int PlatformKeyboardCapturer::SendKeyboardCommand(int key_code, bool is_down,
                                                 uint32_t scan_code,
                                                 bool extended) {
  auto key_it = vkCodeToCGKeyCode.find(key_code);
  if (key_it != vkCodeToCGKeyCode.end()) {
    const bool keypad_enter =
        key_code == 0x0D && extended && (scan_code & 0xFFu) == 0x1C;
    const CGKeyCode cg_key_code = keypad_enter
        ? static_cast<CGKeyCode>(kVK_ANSI_KeypadEnter)
        : static_cast<CGKeyCode>(key_it->second);

    CGEventSourceRef source =
        CGEventSourceCreate(kCGEventSourceStateHIDSystemState);
    if (!source) {
      LOG_ERROR("CGEventSourceCreate failed");
      return -1;
    }
    CGEventRef event = CGEventCreateKeyboardEvent(source, cg_key_code, is_down);
    CFRelease(source);
    if (!event) {
      LOG_ERROR("CGEventCreateKeyboardEvent failed");
      return -1;
    }

    bool caps_locked =
        (CGEventSourceFlagsState(kCGEventSourceStateCombinedSessionState) &
         kCGEventFlagMaskAlphaShift) != 0;
    if (cg_key_code == kVK_CapsLock && is_down &&
        !ToggleMacCapsLockState(caps_locked)) {
      CFRelease(event);
      LOG_ERROR("ToggleMacCapsLockState failed");
      return -1;
    }

    CGEventFlags flags =
        ToCGEventFlags(injected_modifier_state_.Update(key_code, is_down));
    if (caps_locked) {
      flags |= kCGEventFlagMaskAlphaShift;
    }
    if (keypad_enter) flags |= kCGEventFlagMaskNumericPad;
    // Physical arrow events carry both flags. macOS uses them to match the
    // user's Mission Control and Spaces shortcuts in the normal event stream.
    if (cg_key_code == kVK_LeftArrow || cg_key_code == kVK_RightArrow ||
        cg_key_code == kVK_DownArrow || cg_key_code == kVK_UpArrow) {
      flags |= kCGEventFlagMaskNumericPad | kCGEventFlagMaskSecondaryFn;
    }
    CGEventSetFlags(event, flags);
    CGEventSetIntegerValueField(event, kCGEventSourceUserData,
                               kCrossDeskInjectedEvent);
    CGEventPost(kCGHIDEventTap, event);
    CFRelease(event);

    // F1-F12 keys often require the FN key to be pressed on Mac keyboards, so
    // we simulate the FN key release when an F1-F12 key is released.
    if (IsFunctionKey(cg_key_code) && !is_down) {
      CGEventRef fn_release_event =
          CGEventCreateKeyboardEvent(NULL, fn_key_code_, false);
      if (!fn_release_event) {
        LOG_ERROR("CGEventCreateKeyboardEvent failed for fn release");
        return -1;
      }
      CGEventSetIntegerValueField(fn_release_event, kCGEventSourceUserData,
                                 kCrossDeskInjectedEvent);
      CGEventPost(kCGHIDEventTap, fn_release_event);
      CFRelease(fn_release_event);
    }
  }

  return 0;
}
int PlatformKeyboardCapturer::SendTextCommand(const std::string& text) {
  if (text.empty() || text.size() > kMaxTextInputBytes) return -1;
  CFStringRef string = CFStringCreateWithBytes(
      kCFAllocatorDefault, reinterpret_cast<const UInt8*>(text.data()),
      text.size(), kCFStringEncodingUTF8, false);
  if (!string) return -1;
  const CFIndex length = CFStringGetLength(string);
  std::vector<UniChar> characters(length);
  CFStringGetCharacters(string, CFRangeMake(0, length), characters.data());
  CFRelease(string);
  for (CFIndex index = 0; index < length;) {
    const UniChar character = characters[index];
    if (character == '\n' || character == '\r' || character == '\t') {
      const int key = character == '\t' ? 0x09 : 0x0D;
      SendKeyboardCommand(key, true, 0, false);
      SendKeyboardCommand(key, false, 0, false);
      ++index;
      if (character == '\r' && index < length && characters[index] == '\n') ++index;
      continue;
    }
    // Keep surrogate pairs together. Separate events let apps handle long
    // dictation results without CGEvent's small inline Unicode buffer limit.
    const CFIndex count = CFStringIsSurrogateHighCharacter(character) &&
                                  index + 1 < length ? 2 : 1;
    CGEventRef down = CGEventCreateKeyboardEvent(nullptr, 0, true);
    CGEventRef up = CGEventCreateKeyboardEvent(nullptr, 0, false);
    if (!down || !up) {
      if (down) CFRelease(down);
      if (up) CFRelease(up);
      return -1;
    }
    for (CGEventRef event : {down, up}) {
      CGEventSetFlags(event, 0);
      CGEventKeyboardSetUnicodeString(event, count, characters.data() + index);
      CGEventSetIntegerValueField(event, kCGEventSourceUserData,
                                 kCrossDeskInjectedEvent);
      CGEventPost(kCGHIDEventTap, event);
      CFRelease(event);
    }
    index += count;
  }
  return 0;
}

}  // namespace crossdesk
