#include "keyboard_capturer.h"

#include <IOKit/hidsystem/IOHIDLib.h>
#include <IOKit/hidsystem/IOHIDParameter.h>

#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <string>
#include <vector>

#include "keyboard_converter.h"
#include "../mac_injected_event.h"
#include "../macos_modifier_keys.h"
#include "rd_log.h"

namespace crossdesk {

static OnKeyAction g_on_key_action = nullptr;
static void* g_user_ptr = nullptr;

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

static int ResolveVkCodeFromMacEvent(CGEventRef event, CGKeyCode key_code) {
  const auto it = CGKeyCodeToVkCode.find(key_code);
  if (it != CGKeyCodeToVkCode.end()) return it->second;
  UniChar chars[4]{};
  UniCharCount count = 0;
  CGEventKeyboardGetUnicodeString(event, 4, &count, chars);
  return count ? VkCodeFromUnicode(chars[0]) : -1;
}

KeyboardKey PlatformKeyboardCapturer::ResolveTypingKey(CGKeyCode key, CGEventRef event) {
  // PC set 1 by Mac key position. A VK alone would be looked up again in
  // the Windows layout, e.g. sending French A as VK_Q would type Q.
  if (key == kVK_JIS_Yen) return {0xDC, 0x7D};         // IntlYen
  if (key == kVK_JIS_Underscore) return {0xE2, 0x73};  // IntlRo
  static constexpr uint8_t scans[] = {
      0x1E, 0x1F, 0x20, 0x21, 0x23, 0x22, 0x2C, 0x2D,  // A S D F H G Z X
      0x2E, 0x2F, 0x56, 0x30, 0x10, 0x11, 0x12, 0x13,  // C V ISO B Q W E R
      0x15, 0x14, 0x02, 0x03, 0x04, 0x05, 0x07, 0x06,  // Y T 1 2 3 4 6 5
      0x0D, 0x0A, 0x08, 0x0C, 0x09, 0x0B, 0x1B, 0x18,  // = 9 7 - 8 0 ] O
      0x16, 0x1A, 0x17, 0x19, 0x00, 0x26, 0x24, 0x28,  // U [ I P Return L J '
      0x25, 0x27, 0x2B, 0x33, 0x35, 0x31, 0x32, 0x34,  // K ; \ , / N M .
      0x00, 0x00, 0x29,                                // Tab Space Grave
  };
  if (key >= std::size(scans) || !scans[key]) return {};
  const int vk = ResolveVkCodeFromMacEvent(event, key);
  auto source = TISCopyCurrentKeyboardLayoutInputSource();
  if (!source) return {vk};
  auto id = TISGetInputSourceProperty(source, kTISPropertyInputSourceID);
  const bool us = id && (CFEqual(id, CFSTR("com.apple.keylayout.US")) ||
                         CFEqual(id, CFSTR("com.apple.keylayout.ABC")));
  uint32_t scan = us ? 0 : scans[key];
  if (!us && (key == kVK_ISO_Section || key == kVK_ANSI_Grave)) {
    // Quartz swaps these positions on ISO keyboards. Virtual keyboards
    // may report an ANSI type even when the layout puts '<' next to Shift.
    const auto type = CGEventGetIntegerValueField(event, kCGKeyboardEventKeyboardType);
    bool iso = KBGetLayoutType(static_cast<SInt16>(type)) == kKeyboardISO;
    auto data = static_cast<CFDataRef>(
        TISGetInputSourceProperty(source, kTISPropertyUnicodeKeyLayoutData));
    if (!iso && data) {
      const auto* layout = reinterpret_cast<const UCKeyboardLayout*>(CFDataGetBytePtr(data));
      UniChar chars[4]{};
      UniCharCount count = 0;
      UInt32 dead = 0;
      iso = UCKeyTranslate(layout, kVK_ANSI_Grave, kUCKeyActionDown, 0, type,
                           kUCKeyTranslateNoDeadKeysMask, &dead, 4, &count, chars) == noErr &&
            count == 1 && chars[0] == '<';
    }
    if (iso) scan = key == kVK_ISO_Section ? 0x29 : 0x56;
  }
  CFRelease(source);
  return {vk, scan};
}

bool PlatformKeyboardCapturer::ConsumeLocalFullscreenKey(CGKeyCode key_code,
                                                        CGEventRef event,
                                                        bool is_down) {
  return fullscreen_shortcut_.Handle(key_code, event, is_down,
      [this] { return RequestLocalFullscreen(g_user_ptr); });
}

CGEventFlags PlatformKeyboardCapturer::ModifierSides(CGEventFlags flags) const {
  CGEventFlags sides = 0;
  for (const auto& pair : kMacModifierPairs) {
    const auto& [left, right] = pair.sides;
    const auto mask = left.mask | right.mask;
    auto held = flags & mask;
    if (!held && (flags & pair.aggregate)) {
      held = forwarded_modifier_sides_ & mask;
      if (!held) held = captured_modifier_sides_ & mask;
      if (!held) held = left.mask;
    }
    sides |= held;
  }
  return sides;
}

void PlatformKeyboardCapturer::SyncModifiers(CGEventFlags allowed_inferred) {
  CGEventFlags desired = 0;
  for (auto& [native, press] : presses_) {
    press.inferred_modifiers &= allowed_inferred;
    desired |= press.inferred_modifiers;
  }
  for (const auto& pair : kMacModifierPairs) {
    for (const auto& side : pair.sides) {
      if (HasCapturedKey(side.key)) desired |= side.mask;
      if ((desired & ~forwarded_modifier_sides_) & side.mask)
        g_on_key_action(side.vk, true, 0, false, g_user_ptr);
    }
  }
  // When an event identifies the other side, keep the family held throughout.
  const auto released = forwarded_modifier_sides_ & ~desired;
  if (released) {
    for (const auto& pair : kMacModifierPairs) {
      for (const auto& side : pair.sides) {
        if (released & side.mask) g_on_key_action(side.vk, false, 0, false, g_user_ptr);
      }
    }
  }
  forwarded_modifier_sides_ = desired;
}

void PlatformKeyboardCapturer::ForwardKey(CGKeyCode native, KeyboardKey key,
                                         bool down, CGEventTimestamp time,
                                         CGEventFlags flags) {
  const auto it = presses_.find(native);
  if (it != presses_.end()) key = it->second.key;
  if (key.key_code <= 0) return;
  if (!down && it != presses_.end()) presses_.erase(it);
  if (IsKeyboardModifier(key.key_code)) {
    for (const auto& pair : kMacModifierPairs) {
      for (const auto& side : pair.sides) {
        if (side.key != native) continue;
        if (down) presses_.insert_or_assign(native, KeyPress{key, time});
        // A real edge takes ownership of this side. Keep an explicitly
        // reported opposite side if another chord still owns it.
        if (!down && !(forwarded_modifier_sides_ & side.mask))
          g_on_key_action(side.vk, false, 0, false, g_user_ptr);
        const auto family = pair.sides[0].mask | pair.sides[1].mask;
        SyncModifiers(~family | (flags & family & ~side.mask));
        return;
      }
    }
  }
  if (down) {
    // Posted shortcuts can carry Command/Ctrl only on the letter itself.
    // Hold their modifiers until the associated key(s) have been released.
    const auto sides = ModifierSides(flags);
    presses_.insert_or_assign(native, KeyPress{key, time, sides});
    if (sides || forwarded_modifier_sides_) SyncModifiers(sides);
  }
  g_on_key_action(key.key_code, down, key.scan_code, key.extended, g_user_ptr);
  if (!down && forwarded_modifier_sides_) SyncModifiers(~CGEventFlags{0});
}

bool PlatformKeyboardCapturer::CaptureSystemKey(CGKeyCode key, MacSystemKey action,
                                                CGEventRef event, bool down) {
  // A system action is a single tap. Own its repeat and release locally,
  // without keeping a synthetic Windows key held until the physical up.
  if (!down) return presses_.erase(key) != 0;
  if (CGEventGetIntegerValueField(event, kCGKeyboardEventAutorepeat))
    return HasCapturedKey(key);
  if (!on_system_key_ || !on_system_key_(action)) return false;
  presses_.insert_or_assign(key, KeyPress{{}, CGEventGetTimestamp(event)});
  dead_key_state_ = 0;
  return true;
}

static int64_t KeyZeroSource(CGKeyCode key, CGEventRef event) {
  if (key != kVK_ANSI_A || !event) return 0;
  return CGEventGetIntegerValueField(event, kCGEventSourceUnixProcessID);
}

std::optional<CGEventTimestamp> PlatformKeyboardCapturer::CapturedKeyTime(
    CGKeyCode key, CGEventRef event) const {
  if (key == kVK_ANSI_A && event) {
    const auto pid = KeyZeroSource(key, event);
    if (pid && pid == posted_text_.source) return posted_text_.last_down;
    if (pid != key_zero_source_ && layout_mode_.load() == KeyboardLayoutMode::PhysicalWithText)
      return std::nullopt;
  }
  const auto held = presses_.find(key);
  if (held == presses_.end()) return std::nullopt;
  return held->second.last_down;
}

bool PlatformKeyboardCapturer::CaptureLayoutText(CGKeyCode key, CGEventRef event, bool down) {
  const auto held = presses_.find(key);
  bool owns_text = held != presses_.end() && !held->second.key.key_code;
  const auto pid = KeyZeroSource(key, event);
  const bool owns_posted = pid && pid == posted_text_.source;
  if (!down) {
    if (owns_posted) {
      posted_text_ = {};
      return true;
    }
    if (owns_text) presses_.erase(held);
    return owns_text;
  }
  const auto flags = CGEventGetFlags(event);
  const auto mode = layout_mode_.load();
  const bool held_key = held != presses_.end() && !owns_text;
  const bool mixed = key == kVK_ANSI_A && mode == KeyboardLayoutMode::PhysicalWithText && on_text_;
  const bool typing_tool = mixed && pid;
  const bool shortcut = flags & (kCGEventFlagMaskCommand | kCGEventFlagMaskControl |
                                 kCGEventFlagMaskSecondaryFn | kCGEventFlagMaskNumericPad);
  bool continuing_text = false;
  if (key == kVK_ANSI_A && !held_key) key_zero_source_ = pid;
  if (mixed) {
    const bool repeat = CGEventGetIntegerValueField(event, kCGKeyboardEventAutorepeat);
    if (held_key && repeat && !owns_posted) return false;
    if (owns_text && !repeat) {
      // A layout-translated press can outlive a change of input mode.
      presses_.erase(held);
      owns_text = false;
    }
    // The first character or a shortcut may have used the physical key
    // path. Finish it on the next fresh down from that tool or the keyboard.
    const bool replaces_key = held_key && !repeat && key_zero_source_ &&
                              (!pid || pid == key_zero_source_);
    if (replaces_key) {
      ForwardKey(key, {}, false, CGEventGetTimestamp(event), 0);
      key_zero_source_ = pid;
    } else if (held_key && !pid) {
      return false;
    }
    const bool plain = !shortcut && !(flags & (kCGEventFlagMaskAlternate | kCGEventFlagMaskShift));
    continuing_text = repeat ? owns_posted : pid && plain && (owns_posted || replaces_key);
  } else if (held_key) {
    return false;
  }
  if (owns_posted && !continuing_text) posted_text_ = {};
  if (continuing_text) owns_text = true;
  const bool translate = TranslatesLayoutKeys(mode);
  const bool check_commit = key == kVK_ANSI_A && mode != KeyboardLayoutMode::Physical;
  if (!translate) dead_key_state_ = 0;
  if ((!translate && !check_commit) || !on_text_ || shortcut) {
    dead_key_state_ = 0;
    return owns_text;
  }
  auto source = TISCopyCurrentKeyboardLayoutInputSource();
  if (!source) return owns_text;
  const auto data = static_cast<CFDataRef>(
      TISGetInputSourceProperty(source, kTISPropertyUnicodeKeyLayoutData));
  if (data != text_layout_ && (!data || !text_layout_ || !CFEqual(data, text_layout_))) {
    if (data) CFRetain(data);
    if (text_layout_) CFRelease(text_layout_);
    text_layout_ = data;
    dead_key_state_ = 0;
  }
  CFRelease(source);
  if (!text_layout_) return owns_text;
  UniChar layout_chars[32];
  UniCharCount count = 0;
  UInt32 dead = dead_key_state_;
  // UCKeyTranslate expects Carbon modifiers. Shifting Quartz flags directly
  // turns Caps Lock into Command and makes a physical A look like posted text.
  const UInt32 modifiers = ((flags & kCGEventFlagMaskShift) ? shiftKey : 0) |
                           ((flags & kCGEventFlagMaskAlphaShift) ? alphaLock : 0) |
                           ((flags & kCGEventFlagMaskAlternate) ? optionKey : 0);
  const auto status = UCKeyTranslate(
      reinterpret_cast<const UCKeyboardLayout*>(CFDataGetBytePtr(text_layout_)), key,
      kUCKeyActionDown, modifiers >> 8,
      CGEventGetIntegerValueField(event, kCGKeyboardEventKeyboardType),
      0, &dead, 32, &count, layout_chars);

  // Posted Unicode often has key code zero, which also names the physical A
  // position. Preserve real keys, including composition after a dead key.
  std::vector<UniChar> posted;
  if (check_commit && !dead_key_state_) {
    UniCharCount length = 0;
    CGEventKeyboardGetUnicodeString(event, 0, &length, nullptr);
    if (typing_tool && length > kMaxTextInputBytes) return true;
    if (length && length <= kMaxTextInputBytes) {
      posted.resize(length);
      CGEventKeyboardGetUnicodeString(event, length, &length, posted.data());
      posted.resize(length);
      if (!continuing_text && status == noErr && length == count &&
          std::equal(posted.begin(), posted.end(), layout_chars))
        posted.clear();
    }
  }
  if (posted.empty()) {
    if (!translate || status != noErr || (!count && !dead)) return owns_text;
    const auto mapping = mapped_keys_->Read();
    const auto held_vk = [this](int vk) {
      return std::any_of(presses_.begin(), presses_.end(),
                         [vk](const auto& p) { return p.second.key.key_code == vk; });
    };
    if (!owns_text && (mapping->ShortcutHeld(held_vk) ||
        mapping->Matches(ResolveVkCodeFromMacEvent(event, key), false,
                         flags & kCGEventFlagMaskShift, flags & kCGEventFlagMaskAlternate, false))) {
      dead_key_state_ = 0;
      return false;
    }
    dead_key_state_ = dead;
  } else {
    dead_key_state_ = 0;
    count = posted.size();
    // Rejected Unicode still belongs to the typing tool. Never reinterpret
    // its placeholder key code as a physical A, or overwrite a held A.
    if (typing_tool) {
      posted_text_ = {pid, CGEventGetTimestamp(event)};
      owns_text = true;
    }
  }
  if (count) {
    const auto* chars = posted.empty() ? layout_chars : posted.data();
    if ((posted.empty() && chars[0] <= 0x20) ||
        (chars[0] >= 0x7f && chars[0] < 0xa0) ||
        (chars[0] >= 0xf700 && chars[0] <= 0xf8ff)) return owns_text;
    auto string = CFStringCreateWithCharactersNoCopy(nullptr, chars, count, kCFAllocatorNull);
    if (!string) return owns_text;
    std::string utf8(count * 3, '\0');
    CFIndex bytes = 0;
    const auto converted = CFStringGetBytes(string, CFRangeMake(0, count),
        kCFStringEncodingUTF8, 0, false, reinterpret_cast<UInt8*>(utf8.data()),
        utf8.size(), &bytes);
    CFRelease(string);
    if (converted != count || !bytes || bytes > kMaxTextInputBytes) return owns_text;
    utf8.resize(bytes);
    if (utf8.find('\0') != std::string::npos) return owns_text;
    if (forwarded_modifier_sides_) SyncModifiers(ModifierSides(flags));
    on_text_(std::move(utf8));
  }
  if (!typing_tool) presses_.insert_or_assign(key, KeyPress{{}, CGEventGetTimestamp(event)});
  return true;
}

void PlatformKeyboardCapturer::ObserveKeyRelease(CGKeyCode native, CGEventTimestamp time,
                                                 CGEventRef event) {
  const auto last = CapturedKeyTime(native, event);
  if (!last || !CapturedKeyPress<CGEventTimestamp>::IsLater(time, *last)) return;
  if (CaptureLayoutText(native, event, false)) return;
  ForwardKey(native, {}, false, time, 0);
}

void PlatformKeyboardCapturer::ObserveModifierFlags(CGEventFlags flags,
                                                    CGEventTimestamp time,
                                                    CGEventType type, int changing_key) {
  for (const auto& pair : kMacModifierPairs) {
    if (changing_key == pair.sides[0].key || changing_key == pair.sides[1].key)
      continue;  // ForwardModifierChange owns both edges of this family.
    const auto sides = flags & (pair.sides[0].mask | pair.sides[1].mask);
    if (!sides && (flags & pair.aggregate)) continue;  // Side is unknown.
    for (const auto& side : pair.sides) {
      if (!(captured_modifier_sides_ & side.mask) || (sides & side.mask)) continue;
      // A posted event can carry incomplete flags while hardware is held.
      if (CGEventSourceKeyState(kCGEventSourceStateHIDSystemState, side.key)) continue;
      ObserveKeyRelease(side.key, time);
      if (!presses_.count(side.key)) captured_modifier_sides_ &= ~side.mask;
    }
  }
  // A click or scroll can end a stale inferred hold, but cannot start one.
  if (forwarded_modifier_sides_ && type != kCGEventKeyDown &&
      type != kCGEventKeyUp && type != kCGEventFlagsChanged)
    SyncModifiers(ModifierSides(flags));
}

void PlatformKeyboardCapturer::ForwardModifierChange(CGKeyCode key_code,
                                                     CGEventFlags flags,
                                                     CGEventTimestamp time) {
  for (const auto& pair : kMacModifierPairs) {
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
    // The only explicit edge for a posted chord may be the modifier's up.
    if (!changed && !current && (forwarded_modifier_sides_ & mask))
      SyncModifiers(~mask);
    for (const auto& side : pair.sides) {
      if (changed & side.mask) {
        ForwardKey(side.key, {side.vk}, (current & side.mask) != 0, time, flags);
      } else if (side.key == key_code && (current & side.mask)) {
        // A new press after a missed release can leave the flags unchanged.
        const auto it = presses_.find(side.key);
        if (it != presses_.end()) it->second.last_down = time;
      }
    }
    return;
  }
}

void PlatformKeyboardCapturer::ForwardCapsLock(bool locked) {
  caps_lock_deadline_.reset();
  if (locked == caps_lock_flag_) return;
  caps_lock_flag_ = locked;
  g_on_key_action(kVkCapsLock, true, 0, false, g_user_ptr);
  g_on_key_action(kVkCapsLock, false, 0, false, g_user_ptr);
}

void PlatformKeyboardCapturer::ObserveCapsLock(CGKeyCode key, CGEventType type,
                                               CGEventRef event, CGEventFlags flags) {
  if (type != kCGEventFlagsChanged &&
      (type != kCGEventKeyDown || !caps_lock_deadline_)) return;
  const bool locked = (flags & kCGEventFlagMaskAlphaShift) != 0;
  const bool caps_key = type == kCGEventFlagsChanged && key == kVK_CapsLock;
  if (CGEventGetIntegerValueField(event, kCGEventSourceUnixProcessID) != 0) {
    // Posted events may carry incomplete flags. Only honor explicit lock changes.
    if (caps_key) ForwardCapsLock(locked);
    return;
  }

  // A key-down already carries the case for that key. Queue the lock first
  // even when the key will be translated to text or consumed as a shortcut.
  if (type == kCGEventKeyDown || (caps_key && !locked)) {
    ForwardCapsLock(locked);
    return;
  }

  // When Caps Lock switches input sources, a tap briefly sets AlphaShift.
  // macOS can then clear it or latch a hold on a flags event without the
  // Caps Lock keycode. Allow the roughly half-second hold gesture to settle.
  if (locked == caps_lock_flag_) {
    caps_lock_deadline_.reset();
  } else if (!caps_lock_deadline_) {
    caps_lock_deadline_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(550);
  }
}

void PlatformKeyboardCapturer::FlushPendingCapsLock(std::chrono::steady_clock::time_point now) {
  if (!caps_lock_deadline_ || now < *caps_lock_deadline_) return;
  if (!g_on_key_action || !CaptureAllowed()) {
    caps_lock_deadline_.reset();
    return;
  }
  // The combined session can still reflect the last event the tap consumed.
  const auto flags = CGEventSourceFlagsState(kCGEventSourceStateHIDSystemState);
  ForwardCapsLock((flags & kCGEventFlagMaskAlphaShift) != 0);
}

CGEventRef eventCallback(CGEventTapProxy proxy, CGEventType type,
                         CGEventRef event, void* userInfo) {
  (void)proxy;
  // IsHookActive() exposes a disabled tap to the session's key-release path.
  if (!event || type == kCGEventTapDisabledByTimeout ||
      type == kCGEventTapDisabledByUserInput) {
    return event;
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

  const auto time = CGEventGetTimestamp(event);
  const auto flags = CGEventGetFlags(event);
  if (!keyboard_capturer->CaptureAllowed()) {
    keyboard_capturer->ReleaseCapturedKeys(flags, time);
    return event;
  }
  if (type != kCGEventKeyDown && type != kCGEventKeyUp && type != kCGEventFlagsChanged) {
    keyboard_capturer->ObserveModifierFlags(flags, time, type);
    return event;
  }
  const auto key_code = static_cast<CGKeyCode>(
      CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode));
  // A press delivered locally before pointer entry still needs its local up.
  const bool was_captured = keyboard_capturer->CapturedKeyTime(key_code, event).has_value();
  keyboard_capturer->ObserveModifierFlags(flags, time, type,
      type == kCGEventFlagsChanged ? static_cast<int>(key_code) : -1);
  keyboard_capturer->ObserveCapsLock(key_code, type, event, flags);

  if (type == kCGEventKeyDown || type == kCGEventKeyUp) {
    const bool is_key_down = (type == kCGEventKeyDown);
    if (key_code == 0xA0 || key_code == 0x83) {
      const auto action = key_code == 0xA0 ? MacSystemKey::MissionControl
                                           : MacSystemKey::Launchpad;
      return keyboard_capturer->CaptureSystemKey(key_code, action, event, is_key_down)
                 ? nullptr : event;
    }
    if (keyboard_capturer->ConsumeLocalFullscreenKey(key_code, event, is_key_down)) {
      return nullptr;
    }
    // A local press, or an up already handled by the process tap, has no
    // corresponding remote release. Never start a hold from a repeat.
    if (!was_captured && (!is_key_down ||
        CGEventGetIntegerValueField(event, kCGKeyboardEventAutorepeat))) return event;
    if (keyboard_capturer->CaptureLayoutText(key_code, event, is_key_down)) return nullptr;
    if (keyboard_capturer->HasCapturedKey(key_code)) {
      // ForwardKey reuses the first down's VK and scan even across a
      // layout change or a release with no Unicode string.
      keyboard_capturer->ForwardKey(key_code, {}, is_key_down, time, flags);
    } else if (key_code == kVK_ANSI_KeypadEnter) {
      // Keypad Enter shares VK_RETURN; the extended scan code keeps it
      // distinguishable from the main Enter key on the remote side.
      keyboard_capturer->ForwardKey(key_code, {0x0D, 0x1C, true}, is_key_down, time, flags);
    } else {
      auto key = PlatformKeyboardCapturer::ResolveTypingKey(key_code, event);
      if (!key.key_code) key.key_code = ResolveVkCodeFromMacEvent(event, key_code);
      if (key.key_code <= 0) return event;
      keyboard_capturer->ForwardKey(key_code, key, is_key_down, time, flags);
    }
  } else if (type == kCGEventFlagsChanged) {
    if (key_code == kVK_Function) return event;
    if (key_code == kVK_CapsLock) return nullptr;

    keyboard_capturer->ForwardModifierChange(key_code, flags, time);
    if (!was_captured && !keyboard_capturer->HasCapturedKey(key_code)) return event;
  }

  return nullptr;
}

void PlatformKeyboardCapturer::ReleaseCapturedKeys(CGEventFlags flags, CGEventTimestamp time) {
  last_local_event_ = time;
  for (const auto& [native, press] : presses_) {
    const auto& key = press.key;
    if (key.key_code && !IsKeyboardModifier(key.key_code))
      g_on_key_action(key.key_code, false, key.scan_code, key.extended, g_user_ptr);
  }
  presses_.clear();
  key_zero_source_ = 0;
  posted_text_ = {};
  if (forwarded_modifier_sides_) SyncModifiers(0);
  dead_key_state_ = 0;
  fullscreen_shortcut_ = {};
  captured_modifier_sides_ = 0;
  caps_lock_deadline_.reset();
  caps_lock_flag_ = (flags & kCGEventFlagMaskAlphaShift) != 0;
}

// A key-up missed by the session tap may still be delivered to this process.
static CGEventRef ProcessReleaseCallback(CGEventTapProxy, CGEventType type,
                                         CGEventRef event, void* context) {
  if (!g_on_key_action || !event ||
      (type != kCGEventKeyUp && type != kCGEventFlagsChanged) ||
      CGEventGetIntegerValueField(event, kCGEventSourceUserData) ==
          kCrossDeskInjectedEvent) return event;
  auto* capture = static_cast<PlatformKeyboardCapturer*>(context);
  const auto time = CGEventGetTimestamp(event);
  if (type == kCGEventFlagsChanged)
    capture->ObserveModifierFlags(CGEventGetFlags(event), time, type);
  else
    capture->ObserveKeyRelease(static_cast<CGKeyCode>(
        CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode)), time, event);
  return event;
}

bool PlatformKeyboardCapturer::HandleWindowKey(CGEventRef event) {
  if (!event || !keys_.port || !g_on_key_action) return false;
  const auto type = CGEventGetType(event);
  if (type != kCGEventKeyDown && type != kCGEventKeyUp && type != kCGEventFlagsChanged)
    return false;

  // The session tap consumes captured presses. A key that still reaches the
  // focused window can be missing from the tap even while it reports enabled.
  // Do not recapture a local press if the pointer returned to the stream
  // between the tap and AppKit dispatch.
  const auto time = CGEventGetTimestamp(event);
  if (last_local_event_ && time <= last_local_event_) return false;
  const auto key = static_cast<CGKeyCode>(
      CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode));
  const auto last = CapturedKeyTime(key, event);
  if (last && !CapturedKeyPress<CGEventTimestamp>::IsLater(time, *last))
    return false;
  return eventCallback(nullptr, type, event, this) == nullptr;
}

bool PlatformKeyboardCapturer::EventTap::Install(CFMachPortRef tap) {
  if (!tap) return false;
  port = tap;
  source = CFMachPortCreateRunLoopSource(kCFAllocatorDefault, port, 0);
  if (!source) {
    Reset();
    return false;
  }
  CFRunLoopAddSource(CFRunLoopGetCurrent(), source, kCFRunLoopCommonModes);
  CGEventTapEnable(port, true);
  return true;
}

void PlatformKeyboardCapturer::EventTap::Reset() {
  if (!port) return;
  CGEventTapEnable(port, false);
  if (source) {
    CFRunLoopRemoveSource(CFRunLoopGetCurrent(), source, kCFRunLoopCommonModes);
    CFRelease(source);
    source = nullptr;
  }
  CFMachPortInvalidate(port);
  CFRelease(port);
  port = nullptr;
}

PlatformKeyboardCapturer::PlatformKeyboardCapturer() = default;

PlatformKeyboardCapturer::~PlatformKeyboardCapturer() { Unhook(); }

int PlatformKeyboardCapturer::Hook(OnKeyAction on_key_action, void* user_ptr) {
  if (keys_.port) return 0;

  g_on_key_action = on_key_action;
  g_user_ptr = user_ptr;

  // Quartz can remove disallowed events from a mask and still return a valid
  // port. Keep flags and pointer events from hiding a lack of keyboard access.
  constexpr auto key_mask = CGEventMaskBit(kCGEventKeyDown) | CGEventMaskBit(kCGEventKeyUp);
  constexpr auto modifier_mask = CGEventMaskBit(kCGEventFlagsChanged) |
      CGEventMaskBit(kCGEventLeftMouseDown) | CGEventMaskBit(kCGEventRightMouseDown) |
      CGEventMaskBit(kCGEventOtherMouseDown) | CGEventMaskBit(kCGEventScrollWheel);
  auto install = [this](EventTap& tap, CGEventMask mask) {
    return tap.Install(CGEventTapCreate(kCGSessionEventTap, kCGHeadInsertEventTap,
                                        kCGEventTapOptionDefault, mask, eventCallback, this));
  };
  if (!install(keys_, key_mask) || !install(modifiers_, modifier_mask)) {
    LOG_ERROR("Failed to install macOS {} event tap", keys_.port ? "modifier" : "keyboard");
    Unhook();
    return -1;
  }

  const CGEventFlags current_flags =
      CGEventSourceFlagsState(kCGEventSourceStateCombinedSessionState);
  caps_lock_flag_ = (current_flags & kCGEventFlagMaskAlphaShift) != 0;
  captured_modifier_sides_ = 0;
  for (const auto& pair : kMacModifierPairs) {
    auto held = current_flags & (pair.sides[0].mask | pair.sides[1].mask);
    if (!held && (current_flags & pair.aggregate)) {
      for (const auto& side : pair.sides) {
        if (CGEventSourceKeyState(kCGEventSourceStateCombinedSessionState, side.key))
          held |= side.mask;
      }
    }
    captured_modifier_sides_ |= held;
  }

  if (on_key_action) {
    constexpr auto release_mask = CGEventMaskBit(kCGEventKeyUp) | CGEventMaskBit(kCGEventFlagsChanged);
    releases_.Install(CGEventTapCreateForPid(getpid(), kCGTailAppendEventTap,
        kCGEventTapOptionListenOnly, release_mask, ProcessReleaseCallback, this));
  }
  return 0;
}

int PlatformKeyboardCapturer::Unhook() {
  releases_.Reset();
  modifiers_.Reset();
  keys_.Reset();
  caps_lock_deadline_.reset();
  last_local_event_ = 0;
  presses_.clear();
  key_zero_source_ = 0;
  posted_text_ = {};
  forwarded_modifier_sides_ = 0;
  if (text_layout_) CFRelease(text_layout_);
  text_layout_ = nullptr;
  dead_key_state_ = 0;
  fullscreen_shortcut_ = {};
  g_on_key_action = nullptr;
  g_user_ptr = nullptr;

  return 0;
}

static bool IsF1ToF12(CGKeyCode key_code) {
  switch (key_code) {
    case kVK_F1:
    case kVK_F2:
    case kVK_F3:
    case kVK_F4:
    case kVK_F5:
    case kVK_F6:
    case kVK_F7:
    case kVK_F8:
    case kVK_F9:
    case kVK_F10:
    case kVK_F11:
    case kVK_F12:
      return true;
    default:
      return false;
  }
}

// Quartz can copy the previous key's Fn, NumericPad and Help bits from the
// HID source. Derive them from the current key on both down and up instead.
static CGEventFlags KeyClassFlags(CGKeyCode key_code) {
  if (IsF1ToF12(key_code)) return kCGEventFlagMaskSecondaryFn;
  switch (key_code) {
    case kVK_LeftArrow:
    case kVK_RightArrow:
    case kVK_DownArrow:
    case kVK_UpArrow:
      return kCGEventFlagMaskNumericPad | kCGEventFlagMaskSecondaryFn;
    case kVK_Help:
      return kCGEventFlagMaskHelp | kCGEventFlagMaskSecondaryFn;
    case kVK_F13:
    case kVK_F14:
    case kVK_F15:
    case kVK_F16:
    case kVK_F17:
    case kVK_F18:
    case kVK_F19:
    case kVK_Home:
    case kVK_End:
    case kVK_PageUp:
    case kVK_PageDown:
    case kVK_ForwardDelete:
    case kVK_ANSI_KeypadClear:
      return kCGEventFlagMaskSecondaryFn;
    case kVK_ANSI_Keypad0:
    case kVK_ANSI_Keypad1:
    case kVK_ANSI_Keypad2:
    case kVK_ANSI_Keypad3:
    case kVK_ANSI_Keypad4:
    case kVK_ANSI_Keypad5:
    case kVK_ANSI_Keypad6:
    case kVK_ANSI_Keypad7:
    case kVK_ANSI_Keypad8:
    case kVK_ANSI_Keypad9:
    case kVK_ANSI_KeypadDecimal:
    case kVK_ANSI_KeypadMultiply:
    case kVK_ANSI_KeypadPlus:
    case kVK_ANSI_KeypadDivide:
    case kVK_ANSI_KeypadMinus:
    case kVK_ANSI_KeypadEnter:
      return kCGEventFlagMaskNumericPad;
    default:
      return 0;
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

static bool NextMacCapsLockState(bool cg_event_locked, bool hid_locked) {
  // On headless Macs without a physical HID keyboard, IOHID can keep reporting
  // false after Caps Lock is enabled. The CG event source still reflects the
  // visible state, so include both observations when deciding the next state.
  return !(cg_event_locked || hid_locked);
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
    caps_locked = NextMacCapsLockState(caps_locked, locked);
    kr = IOHIDSetModifierLockState(connect, kIOHIDCapsLockState, caps_locked);
  }
  IOServiceClose(connect);
  return kr == KERN_SUCCESS;
}

static void PostKeyboardEvent(CGEventRef event) {
  CGEventSetIntegerValueField(event, kCGEventSourceUserData, kCrossDeskInjectedEvent);
  CGEventPost(kCGHIDEventTap, event);
  CFRelease(event);
}

int PlatformKeyboardCapturer::SendKeyboardCommand(int key_code, bool is_down,
                                                 uint32_t scan_code,
                                                 bool extended) {
  // Direct callers have one input stream. Remote sessions supply their own
  // modifiers through SendKeyWithModifiers, including on cleanup and retry.
  auto next = standalone_modifiers_;
  const auto flags = ToCGEventFlags(next.Update(key_code, is_down));
  const int result = SendKeyWithModifiers({key_code, scan_code, extended}, is_down, flags);
  if (result == 0) standalone_modifiers_ = next;
  return result;
}

bool PlatformKeyboardCapturer::InjectedCapsLockActive() const {
  // CGEventPost is asynchronous. An immediate release or a key in the same
  // batch must not post the old lock state back to the session.
  if (std::chrono::steady_clock::now() < caps_lock_settle_until_)
    return injected_caps_lock_;
  return (CGEventSourceFlagsState(kCGEventSourceStateCombinedSessionState) &
          kCGEventFlagMaskAlphaShift) != 0;
}

int PlatformKeyboardCapturer::SendKeyWithModifiers(const KeyboardKey& key, bool is_down,
                                                   CGEventFlags modifiers) {
  bool caps_locked = InjectedCapsLockActive();
  const auto key_it = vkCodeToCGKeyCode.find(key.key_code);
  if (key_it != vkCodeToCGKeyCode.end()) {
    const bool keypad_enter =
        key.key_code == 0x0D && key.extended && (key.scan_code & 0xFFu) == 0x1C;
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

    if (cg_key_code == kVK_CapsLock && is_down) {
      if (!ToggleMacCapsLockState(caps_locked)) {
        CFRelease(event);
        LOG_ERROR("ToggleMacCapsLockState failed");
        return -1;
      }
      injected_caps_lock_ = caps_locked;
      caps_lock_settle_until_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
    }

    if (caps_locked) {
      modifiers |= kCGEventFlagMaskAlphaShift;
    }
    CGEventSetFlags(event, modifiers | KeyClassFlags(cg_key_code));
    PostKeyboardEvent(event);

    // F1-F12 keys often require the FN key to be pressed on Mac keyboards, so
    // we simulate the FN key release when an F1-F12 key is released.
    if (IsF1ToF12(cg_key_code) && !is_down) {
      CGEventRef fn_release_event =
          CGEventCreateKeyboardEvent(nullptr, kVK_Function, false);
      if (!fn_release_event) {
        LOG_ERROR("CGEventCreateKeyboardEvent failed for fn release");
        return -1;
      }
      CGEventSetFlags(fn_release_event, modifiers);
      PostKeyboardEvent(fn_release_event);
    }
  } else if ((key.key_code >= 0x83 && key.key_code <= 0x87) ||  // F20-F24
             (key.key_code >= 0xAD && key.key_code <= 0xB3)) {  // Volume and media
    if (caps_locked) modifiers |= kCGEventFlagMaskAlphaShift;
    auto event = CreateExtendedKeyEvent(key.key_code, is_down, modifiers);
    if (!event) return -1;
    PostKeyboardEvent(event);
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
  // Zero flags would unlock the session on a Mac without a HID keyboard.
  // Text commits must still exclude shortcut modifiers and key-class flags.
  const CGEventFlags flags = InjectedCapsLockActive() ? kCGEventFlagMaskAlphaShift : 0;
  for (CFIndex index = 0; index < length;) {
    const UniChar character = characters[index];
    // Tab and Return need native key codes, but belong to the text commit
    // and must never invoke a shortcut with a held modifier.
    CGKeyCode key = 0;
    if (character == '\t') key = kVK_Tab;
    if (character == '\n' || character == '\r') key = kVK_Return;
    // Keep surrogate pairs together. Separate events let apps handle long
    // dictation results without CGEvent's small inline Unicode buffer limit.
    const CFIndex count = CFStringIsSurrogateHighCharacter(character) &&
                                  index + 1 < length ? 2 : 1;
    CGEventRef down = CGEventCreateKeyboardEvent(nullptr, key, true);
    CGEventRef up = CGEventCreateKeyboardEvent(nullptr, key, false);
    if (!down || !up) {
      if (down) CFRelease(down);
      if (up) CFRelease(up);
      return -1;
    }
    for (CGEventRef event : {down, up}) {
      CGEventSetFlags(event, flags);
      if (!key) CGEventKeyboardSetUnicodeString(event, count, characters.data() + index);
      PostKeyboardEvent(event);
    }
    index += count;
    if (character == '\r' && index < length && characters[index] == '\n') ++index;
  }
  return 0;
}

}  // namespace crossdesk
