/* Copyright (c) 2026 by DI JUNKUN, All Rights Reserved. */

#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>

#include <algorithm>
#include <chrono>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <mach/mach_time.h>
#include <utility>
#include <unistd.h>

#include "privacy_backend.h"
#include "privacy_capture_state.h"
#include "privacy_cover_view.h"
#include "privacy_display_off.h"
#include "privacy_cursor_mac.h"
#include "privacy_screen_mode.h"
#include "rd_log.h"
#include "../input/mac_injected_event.h"

// These windows never take keyboard focus. Remote clicks pass through them;
// physical input is intercepted independently on the controller's run loop.
@interface CrossDeskPrivacyPanel : NSPanel
@end
@implementation CrossDeskPrivacyPanel
- (BOOL)canBecomeKeyWindow { return NO; }
- (BOOL)canBecomeMainWindow { return NO; }
@end

namespace crossdesk {
namespace {
using Clock = std::chrono::steady_clock;
constexpr auto kFilterTimeout = std::chrono::seconds(3);
constexpr auto kDiscoveryGrace = std::chrono::milliseconds(250);
std::mutex tasks_mutex;
std::deque<std::function<void()>> tasks;
std::mutex capture_mutex;
MacPrivacyCaptureState capture_state;

void OnMain(std::function<void()> task) {
  {
    std::lock_guard lock(tasks_mutex);
    tasks.push_back(std::move(task));
  }
  dispatch_async(dispatch_get_main_queue(), ^{ FlushMacPrivacyTasks(); });
}

void RequireNewFilterLocked() {
  ++capture_state.revision;
  capture_state.filter_deadline = Clock::now() + kFilterTimeout;
}

void NotifyCaptureChanged() {
  dispatch_async(dispatch_get_main_queue(), ^{
    [NSNotificationCenter.defaultCenter postNotificationName:@"CrossDeskPrivacyCoversChanged"
                                                     object:nil];
  });
}

void PublishCovers(std::vector<uint32_t> windows, uint32_t cursor_window = 0, uint32_t target = 0) {
  {
    std::lock_guard lock(capture_mutex);
    capture_state.excluded_windows = std::move(windows);
    capture_state.cursor_window = cursor_window;
    capture_state.display_off_target = target;
    RequireNewFilterLocked();
  }
  NotifyCaptureChanged();
}

struct Monitor {
  CGDirectDisplayID id = 0;
  CGRect bounds{};  // CoreGraphics desktop coordinates (points).
  NSRect frame{};   // AppKit desktop coordinates (bottom left).
  CrossDeskPrivacyPanel* __strong cover = nil;
  CGWindowID window_id = 0;
};
struct WindowState {
  std::mutex mutex;
  std::vector<Monitor> monitors;
  bool recovered = true;
  bool recovering = false;
  bool covers_shown = false;
  bool check_queued = false;
  bool probe_pending = false;
  bool verification_pending = false;
  Clock::time_point next_probe{};
  PrivacyScreenText text;
  MacPrivacyCursor cursor;
  Clock::time_point topology_pending_since{};
  std::string failure;
  Clock::time_point checked = Clock::now();
};

CrossDeskPrivacyPanel* MakePanel(NSRect frame, NSInteger level) {
  auto* panel = [[CrossDeskPrivacyPanel alloc]
      initWithContentRect:frame
                styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel
                  backing:NSBackingStoreBuffered defer:NO];
  panel.releasedWhenClosed = NO;
  panel.hidesOnDeactivate = NO;
  panel.opaque = YES;
  panel.backgroundColor = NSColor.blackColor;
  panel.hasShadow = NO;
  panel.ignoresMouseEvents = YES;
  panel.level = level;
  panel.animationBehavior = NSWindowAnimationBehaviorNone;
  panel.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces |
      NSWindowCollectionBehaviorFullScreenAuxiliary |
      NSWindowCollectionBehaviorStationary |
      NSWindowCollectionBehaviorIgnoresCycle;
  // Let screenshot tools that honor window sharing omit the local cover.
  // CrossDesk still explicitly excludes it from every ScreenCaptureKit stream.
  panel.sharingType = NSWindowSharingNone;
  return panel;
}

// Run on the AppKit thread. Keep existing covers opaque when moving or
// resizing them; a new display joins an already-private desktop covered.
void SyncPrivacyDisplays(WindowState& state, NSArray<NSScreen*>* screens) {
  // AppKit can briefly have no screens during a mode change. Keep the old
  // panels until the new desktop is known; health checks bound this wait.
  if (!screens.count) return;
  bool windows_changed = false;
  std::vector<CGDirectDisplayID> ids;
  for (NSScreen* screen in screens) {
    const auto id = [screen.deviceDescription[@"NSScreenNumber"] unsignedIntValue];
    ids.push_back(id);
    const auto bounds = CGDisplayBounds(id);
    const auto frame = screen.frame;
    const auto existing = std::find_if(state.monitors.begin(), state.monitors.end(),
        [id](const Monitor& m) { return m.id == id; });
    if (existing != state.monitors.end()) {
      if (!NSEqualRects(existing->frame, frame) || !CGRectEqualToRect(existing->bounds, bounds)) {
        [existing->cover setFrame:frame display:YES];
        existing->frame = frame;
        existing->bounds = bounds;
      }
      continue;
    }
    const auto& text = state.text;
    NSView* content = CreateMacPrivacyCoverView(NSMakeRect(0, 0, frame.size.width, frame.size.height),
        [NSString stringWithUTF8String:(text.allow_local_unlock ? text.unlock_hint : text.locked_hint).c_str()],
        text.allow_local_unlock, text.black_screen);
    if (!content) {
      state.failure = "Could not load the CrossDesk privacy screen logo";
      return;
    }
    // Cover high-level input method panels while keeping the system cursor plane above us.
    auto* cover = MakePanel(frame, CGWindowLevelForKey(kCGCursorWindowLevelKey) - 1);
    cover.contentView = content;
    cover.alphaValue = state.covers_shown ? 1 : 0;
    [cover orderFrontRegardless];
    state.monitors.push_back(
        {id, bounds, frame, cover, static_cast<CGWindowID>(cover.windowNumber)});
    windows_changed = true;
  }
  const auto removed = std::remove_if(state.monitors.begin(), state.monitors.end(), [&](const Monitor& m) {
    if (std::find(ids.begin(), ids.end(), m.id) != ids.end()) return false;
    [m.cover orderOut:nil];
    [m.cover close];
    return true;
  });
  if (windows_changed || removed != state.monitors.end()) {
    state.monitors.erase(removed, state.monitors.end());
    std::vector<uint32_t> covers;
    for (const auto& m : state.monitors)
      covers.push_back(m.window_id);
    PublishCovers(std::move(covers), state.cursor.WindowId());
  }
}

PrivacyHealth UnverifiedCoverage() {
  return {{}, false, false, true};
}

PrivacyHealth GetPrivacyDisplays(std::vector<CGDirectDisplayID>& displays) {
  NSDictionary* session = CFBridgingRelease(CGSessionCopyCurrentDictionary());
  NSNumber* on_console = session[(__bridge NSString*)kCGSessionOnConsoleKey];
  if (!on_console) return UnverifiedCoverage();
  if (!on_console.boolValue) return {"macOS session is not on console; privacy screen unavailable"};
  uint32_t count = 0;
  if (CGGetActiveDisplayList(0, nullptr, &count) != kCGErrorSuccess || !count)
    return UnverifiedCoverage();
  // Leave a slot to detect a display connecting between the two calls.
  const uint32_t capacity = count + 1;
  displays.resize(capacity);
  if (CGGetActiveDisplayList(capacity, displays.data(), &count) != kCGErrorSuccess ||
      !count || count == capacity)
    return UnverifiedCoverage();
  displays.resize(count);
  return {};
}

PrivacyHealth CheckCoverWindow(CGWindowID id, std::optional<CGRect> display_bounds) {
  NSArray<NSDictionary*>* windows = CFBridgingRelease(CGWindowListCopyWindowInfo(
      kCGWindowListOptionIncludingWindow, id));
  if (!windows) return UnverifiedCoverage();
  NSDictionary* window = windows.firstObject;
  if (![window[(__bridge NSString*)kCGWindowIsOnscreen] boolValue])
    return {"Privacy cover disappeared; privacy screen unavailable"};
  if (display_bounds) {
    NSNumber* alpha = window[(__bridge NSString*)kCGWindowAlpha];
    NSDictionary* frame = window[(__bridge NSString*)kCGWindowBounds];
    CGRect bounds{};
    if (!alpha || !frame || CGRectIsEmpty(*display_bounds) ||
        !CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)frame, &bounds))
      return UnverifiedCoverage();
    if (alpha.doubleValue < 1.0 || !CGRectContainsRect(bounds, *display_bounds))
      return {"Privacy cover is not visible across the display"};
  }
  return {};
}

PrivacyHealth CheckAppKitCoverage(WindowState& state) {
  std::vector<CGDirectDisplayID> displays;
  auto health = GetPrivacyDisplays(displays);
  if (!health.failure.empty() || health.verification_pending) return health;
  const auto& monitors = state.monitors;
  const bool settled = monitors.size() == displays.size() &&
      std::all_of(monitors.begin(), monitors.end(), [&](const Monitor& m) {
        return std::find(displays.begin(), displays.end(), m.id) != displays.end() &&
               CGRectEqualToRect(CGDisplayBounds(m.id), m.bounds);
      });
  if (!settled) {
    // CoreGraphics and AppKit can report the same hotplug on different ticks.
    // Continue protecting the known displays while their layouts converge.
    const auto now = Clock::now();
    if (state.topology_pending_since == Clock::time_point{}) state.topology_pending_since = now;
    if (now - state.topology_pending_since >= std::chrono::seconds(3))
      return {"Privacy cover topology did not settle after a display change"};
    return UnverifiedCoverage();
  }
  state.topology_pending_since = {};
  for (const auto& m : monitors) {
    if (!m.cover.visible || !m.cover.isOnActiveSpace ||
        !NSEqualRects(m.cover.frame, m.frame) || m.cover.alphaValue != 1.0)
      return {"Privacy cover is not visible across the display"};

    // WindowServer must still have the cover on screen, even if another
    // window is in front of it.
    const auto window = CheckCoverWindow(m.window_id, std::nullopt);
    if (!window.failure.empty()) return window;
    if (window.verification_pending) health = window;
  }
  return health;
}

struct DisplayCover {
  CGDirectDisplayID display;
  CGWindowID window;
};

PrivacyHealth CheckWindowServerCoverage(const std::vector<DisplayCover>& covers) {
  std::vector<CGDirectDisplayID> displays;
  auto health = GetPrivacyDisplays(displays);
  if (!health.failure.empty() || health.verification_pending) return health;
  for (const auto display : displays) {
    const auto cover = std::find_if(covers.begin(), covers.end(),
        [display](const DisplayCover& entry) { return entry.display == display; });
    if (cover == covers.end()) return {"An active display has no privacy cover"};
    const auto window = CheckCoverWindow(cover->window, CGDisplayBounds(display));
    if (!window.failure.empty()) return window;
    if (window.verification_pending) health = window;
  }
  return health;
}

// The caller holds the state lock. Snapshot only IDs so WindowServer queries
// never hold up AppKit or the controller thread that handles local input.
void QueueCoverageProbe(const std::shared_ptr<WindowState>& state, Clock::time_point now) {
  if (state->next_probe == Clock::time_point{}) state->verification_pending = true;
  if (state->probe_pending || now < state->next_probe) return;
  state->probe_pending = true;
  state->next_probe = now + std::chrono::seconds(1);
  const auto checked = state->checked;
  std::vector<DisplayCover> covers;
  for (const auto& m : state->monitors) covers.push_back({m.id, m.window_id});
  const std::weak_ptr<WindowState> weak_state = state;
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
    @autoreleasepool {
      const auto health = CheckWindowServerCoverage(covers);
      if (auto current = weak_state.lock()) {
        std::lock_guard lock(current->mutex);
        current->probe_pending = false;
        // A later AppKit check, shutdown or reconnect supersedes this snapshot.
        if (!current->recovered && !current->recovering && current->checked == checked &&
            current->failure.empty()) {
          current->failure = health.failure;
          current->verification_pending = health.verification_pending;
        }
      }
    }
  });
}

class MacPrivacyBackend final : public PrivacyBackend {
 public:
  MacPrivacyBackend() : state_(std::make_shared<WindowState>()) {
    loop_ = CFRunLoopGetCurrent();
    CFRetain(loop_);
    CFRunLoopSourceContext context{};
    wake_source_ = CFRunLoopSourceCreate(nullptr, 0, &context);
    CFRunLoopAddSource(loop_, wake_source_, kCFRunLoopDefaultMode);
  }
  ~MacPrivacyBackend() override {
    Recover();
    CFRunLoopRemoveSource(loop_, wake_source_, kCFRunLoopDefaultMode);
    CFRelease(wake_source_);
    CFRelease(loop_);
  }
  PrivacyCapabilities Query() override { return QueryForMode(false); }
  PrivacyCapabilities QueryForMode(bool display_off) override {
    if (display_off && !IsPrivacyScreenModeSupported(PrivacyScreenMode::display_off))
      return {false, false, "Turning off physical displays requires macOS 14 or newer"};
    if (!CGPreflightScreenCaptureAccess())
      return {false, false, "Grant Screen Recording permission to use privacy screen"};
    if (!AXIsProcessTrusted())
      return {false, false, "Grant Accessibility permission to protect local input and enable local recovery"};
    if (!display_off && !MacPrivacyCursor::Supported())
      return {false, false, "Background cursor control unavailable on this macOS version"};
    return {true, true, "macOS privacy screen available (ScreenCaptureKit)"};
  }
  bool Enable(bool block_input, const PrivacyScreenText& text, std::string& error) override {
    const auto caps = QueryForMode(text.display_off);
    if (!caps.overlay) { error = caps.reason; return false; }
    block_input_ = block_input;
    allow_local_unlock_ = text.allow_local_unlock;
    emergency_ = false;
    tap_failed_ = false;
    CGEventMask mask = CGEventMaskBit(kCGEventKeyDown) | CGEventMaskBit(kCGEventKeyUp) |
        CGEventMaskBit(kCGEventFlagsChanged) | CGEventMaskBit(kCGEventLeftMouseDown) |
        CGEventMaskBit(kCGEventLeftMouseUp) | CGEventMaskBit(kCGEventRightMouseDown) |
        CGEventMaskBit(kCGEventRightMouseUp) | CGEventMaskBit(kCGEventMouseMoved) |
        CGEventMaskBit(kCGEventLeftMouseDragged) | CGEventMaskBit(kCGEventRightMouseDragged) |
        CGEventMaskBit(kCGEventOtherMouseDown) | CGEventMaskBit(kCGEventOtherMouseUp) |
        CGEventMaskBit(kCGEventOtherMouseDragged) | CGEventMaskBit(kCGEventScrollWheel) |
        CGEventMaskBit(14); // NX_SYSDEFINED: media/brightness keys.
    tap_ = CGEventTapCreate(kCGHIDEventTap, kCGHeadInsertEventTap,
                           kCGEventTapOptionDefault, mask, Input, this);
    if (!tap_) { error = "Cannot install macOS privacy input tap"; return false; }
    tap_source_ = CFMachPortCreateRunLoopSource(nullptr, tap_, 0);
    if (!tap_source_) { error = "Cannot create macOS privacy input run loop"; return false; }
    CFRunLoopAddSource(loop_, tap_source_, kCFRunLoopDefaultMode);
    CGEventTapEnable(tap_, true);
    if (text.display_off) return display_off_.Start(error);
    {
      std::lock_guard lock(state_->mutex);
      state_->recovered = false;
      state_->failure.clear();
      state_->verification_pending = false;
      state_->next_probe = {};
      state_->checked = Clock::now();
    }
    auto state = state_;
    OnMain([state, text] {
      @autoreleasepool {
        std::lock_guard lock(state->mutex);
        if (!state->cursor.Prepare()) {
          state->failure = "Cannot prepare the privacy cursor";
          return;
        }
        state->text = text;
        SyncPrivacyDisplays(*state, NSScreen.screens);
        state->checked = Clock::now();
      }
    });
    return true;
  }
  void UpdateText(const PrivacyScreenText& text) override {
    allow_local_unlock_ = text.allow_local_unlock;
    auto state = state_;
    OnMain([state, text] {
      std::lock_guard lock(state->mutex);
      state->text = text;
      for (const auto& monitor : state->monitors) {
        if (!UpdateMacPrivacyCoverView(monitor.cover.contentView,
            [NSString stringWithUTF8String:(text.allow_local_unlock ? text.unlock_hint : text.locked_hint).c_str()],
            text.allow_local_unlock, text.black_screen)) {
          state->failure = "Could not load the CrossDesk privacy screen logo";
          break;
        }
      }
    });
  }
  void Recover() override {
    if (tap_) { CGEventTapEnable(tap_, false); CFMachPortInvalidate(tap_); }
    if (tap_source_) {
      CFRunLoopRemoveSource(loop_, tap_source_, kCFRunLoopDefaultMode);
      CFRelease(tap_source_); tap_source_ = nullptr;
    }
    if (tap_) { CFRelease(tap_); tap_ = nullptr; }
    const bool had_target = display_off_.target() != 0;
    display_off_.Stop();
    if (had_target) PublishCovers({});
    {
      std::lock_guard lock(state_->mutex);
      if (state_->recovered || state_->recovering) return;
      state_->recovering = true;
    }
    auto state = state_;
    OnMain([state] {
      std::lock_guard lock(state->mutex);
      for (auto& m : state->monitors) {
        [m.cover orderOut:nil]; [m.cover close]; m.cover = nil;
      }
      state->monitors.clear();
      state->covers_shown = false;
      state->topology_pending_since = {};
      state->cursor.Restore();
      PublishCovers({});
      state->failure.clear();
      state->recovering = false;
      state->recovered = true;
    });
  }
  bool IsRecovered() const override {
    std::lock_guard lock(state_->mutex);
    return state_->recovered && !tap_ && display_off_.recovered();
  }
  bool RecoveryPending() const override {
    std::lock_guard lock(state_->mutex);
    return state_->recovering || !display_off_.recovered();
  }
  PrivacyHealth Poll() override {
    if (emergency_) { emergency_ = false; return {{}, true}; }
    if (tap_ && (tap_failed_ || !CGEventTapIsEnabled(tap_) || !AXIsProcessTrusted()))
      return {"Local input protection interrupted; privacy screen unavailable", false};
    if (display_off_.running()) {
      const auto now = Clock::now();
      if (!display_off_.target()) {
        if (!display_off_.PollStart()) return {"macOS could not isolate the desktop on a virtual display", false};
        if (!display_off_.target()) return {{}, false, false};
        PublishCovers({}, 0, display_off_.target());
        next_isolation_check_ = now + std::chrono::milliseconds(100);
      } else if (now >= next_isolation_check_) {
        next_isolation_check_ = now + std::chrono::milliseconds(100);
        if (!display_off_.Healthy()) return {"Physical display isolation was lost", false};
      }
      const auto capture = GetMacPrivacyCaptureState();
      const bool ready = capture.applied_revision == capture.revision;
      if (!ready && now > capture.filter_deadline + std::chrono::seconds(7))
        return {"ScreenCaptureKit could not capture the privacy display", false};
      return {{}, false, ready};
    }
    const auto now = Clock::now();
    auto state = state_;
    std::unique_lock lock(state->mutex, std::try_to_lock);
    // An AppKit check already in progress may itself be waiting on WindowServer.
    // Return to the event tap instead of blocking local input handling on it.
    if (!lock.owns_lock())
      return {{}, false, false, now - last_verified_ > std::chrono::seconds(1)};
    if (state->recovered || state->recovering) return {};
    if (!state->failure.empty()) return {state->failure, false};
    const auto age = now - state->checked;
    if (age > std::chrono::seconds(1)) {
      if (!state->covers_shown)
        return {"macOS privacy window checks stopped responding; privacy screen unavailable", false};
      QueueCoverageProbe(state, now);
    }
    const auto check_interval = std::chrono::milliseconds(state->verification_pending ? 500 : 100);
    if (!state->check_queued && age > check_interval) {
      state->check_queued = true;
      OnMain([state] {
        std::lock_guard lock(state->mutex);
        if (!state->recovered && !state->recovering && state->failure.empty()) {
          SyncPrivacyDisplays(*state, NSScreen.screens);
          const auto capture = GetMacPrivacyCaptureState();
          if (!state->covers_shown && !state->monitors.empty() &&
              capture.revision == capture.applied_revision) {
            if (!state->cursor.Hide()) {
              state->failure = "Cannot hide the local privacy cursor";
              state->checked = Clock::now();
              state->check_queued = false;
              return;
            }
            for (auto& m : state->monitors) {
              m.cover.alphaValue = 1;
              [m.cover displayIfNeeded];
              [m.cover orderFrontRegardless];
            }
            state->covers_shown = true;
          }
          if (state->failure.empty() && state->covers_shown &&
              capture.revision != capture.applied_revision && Clock::now() >= capture.filter_deadline)
            state->failure = "ScreenCaptureKit did not update the privacy cover filter";
          if (state->failure.empty() && state->covers_shown) {
            if (state->cursor.Healthy()) {
              const auto health = CheckAppKitCoverage(*state);
              state->failure = health.failure;
              state->verification_pending = health.verification_pending;
            } else {
              state->failure = "Cannot keep the local privacy cursor hidden";
            }
          }
        }
        state->checked = Clock::now();
        state->next_probe = {};
        state->check_queued = false;
      });
    }
    const auto capture = GetMacPrivacyCaptureState();
    const bool ready = state->covers_shown && !state->verification_pending &&
                       state->topology_pending_since == Clock::time_point{} &&
                       capture.revision == capture.applied_revision;
    // Only AppKit can verify the cursor. Report a prolonged delay even when
    // WindowServer confirms coverage, and leave the working covers in place.
    const bool pending = state->verification_pending || age > std::chrono::seconds(10);
    last_verified_ = pending ? Clock::time_point{} : now;
    return {{}, false, ready, pending};
  }
  void WaitForEvents(unsigned timeout_ms) override {
    @autoreleasepool {
      CFRunLoopRunInMode(kCFRunLoopDefaultMode, timeout_ms / 1000.0, true);
    }
  }
  void Wake() override { CFRunLoopSourceSignal(wake_source_); CFRunLoopWakeUp(loop_); }
 private:
  static CGEventRef Input(CGEventTapProxy, CGEventType type, CGEventRef event, void* context) {
    auto* self = static_cast<MacPrivacyBackend*>(context);
    if (type == kCGEventTapDisabledByTimeout || type == kCGEventTapDisabledByUserInput) {
      self->tap_failed_ = true;
      CGEventTapEnable(self->tap_, true); // Keep the local recovery chord usable.
      return event;
    }
    if (!event) return event;
    if (CGEventGetIntegerValueField(event, kCGEventSourceUserData) == kCrossDeskInjectedEvent &&
        CGEventGetIntegerValueField(event, kCGEventSourceUnixProcessID) == getpid()) return event;
    const auto flags = CGEventGetFlags(event);
    const auto chord = kCGEventFlagMaskControl | kCGEventFlagMaskAlternate | kCGEventFlagMaskShift;
    if (self->allow_local_unlock_ && type == kCGEventKeyDown && (flags & chord) == chord &&
        CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode) == 53) {
      self->emergency_ = true;
      return nullptr;
    }
    return self->block_input_ ? nullptr : event;
  }
  MacDisplayLease display_off_;
  Clock::time_point last_verified_{};
  Clock::time_point next_isolation_check_{};
  std::shared_ptr<WindowState> state_;
  CFRunLoopRef loop_ = nullptr;
  CFRunLoopSourceRef wake_source_ = nullptr;
  CFMachPortRef tap_ = nullptr;
  CFRunLoopSourceRef tap_source_ = nullptr;
  bool block_input_ = false;
  bool allow_local_unlock_ = true;
  bool emergency_ = false;
  bool tap_failed_ = false;
};
}  // namespace

void FlushMacPrivacyTasks() {
  if (![NSThread isMainThread]) return;
  std::deque<std::function<void()>> pending;
  {
    std::lock_guard lock(tasks_mutex);
    pending.swap(tasks);
  }
  @autoreleasepool { for (auto& task : pending) task(); }
}
MacPrivacyCaptureState GetMacPrivacyCaptureState() {
  std::lock_guard lock(capture_mutex);
  return capture_state;
}
void RetryMacPrivacyCoverDiscovery(uint64_t revision, const std::vector<uint32_t>& missing) {
  // Some systems omit non-shareable panels from SCShareableContent. Allow
  // normal enumeration retries first, then restore discoverability only for
  // missing covers. The capturer must still confirm the complete filter.
  {
    std::lock_guard lock(capture_mutex);
    const auto started = capture_state.filter_deadline - kFilterTimeout;
    if (capture_state.revision != revision || capture_state.applied_revision == revision ||
        Clock::now() - started < kDiscoveryGrace ||
        (missing.size() == 1 && missing.front() == capture_state.cursor_window))
      return;
  }
  OnMain([revision, missing] {
    const auto current = GetMacPrivacyCaptureState();
    if (current.revision != revision || current.applied_revision == revision) return;
    for (const auto id : missing) {
      NSWindow* window = [NSApp windowWithWindowNumber:id];
      if (![window isKindOfClass:CrossDeskPrivacyPanel.class] ||
          window.sharingType != NSWindowSharingNone)
        continue;
      window.sharingType = NSWindowSharingReadOnly;
      LOG_WARN("Retrying ScreenCaptureKit discovery for privacy cover {} with read-only sharing", id);
    }
  });
}
std::optional<uint64_t> MacDisplayWindowCaptureRevision(bool privacy_engaged) {
  std::lock_guard lock(capture_mutex);
  // The capture manager checks the slot during isolation. Cover privacy
  // requires a settled exclusion filter for every independent stream.
  if (privacy_engaged && !capture_state.display_off_target &&
      (capture_state.excluded_windows.empty() ||
       capture_state.applied_revision != capture_state.revision))
    return std::nullopt;
  return capture_state.revision;
}
uint64_t RequestMacViewportCapture(uint32_t follow_target, uint32_t expected_display) {
  std::lock_guard lock(capture_mutex);
  // Both leases name the same isolated output after a guard-side swap.
  if (capture_state.display_off_target && follow_target)
    capture_state.display_off_target = follow_target;
  capture_state.follow_target = follow_target;
  capture_state.expected_display = expected_display;
  capture_state.requested_at = mach_absolute_time();
  capture_state.frame_revision = 0;
  RequireNewFilterLocked();
  NotifyCaptureChanged();
  return capture_state.revision;
}

void NoteMacViewportFrame(uint64_t revision, uint32_t display, uint64_t display_time) {
  std::lock_guard lock(capture_mutex);
  if (display && display == capture_state.expected_display &&
      revision == capture_state.revision && revision == capture_state.applied_revision &&
      display_time >= capture_state.requested_at) {
    capture_state.frame_revision = revision;
    capture_state.expected_display = 0;
  }
}

void InvalidateMacPrivacyCaptureFilter() {
  std::lock_guard lock(capture_mutex);
  RequireNewFilterLocked();
}
bool AcknowledgeMacPrivacyCapture(uint64_t revision) {
  std::lock_guard lock(capture_mutex);
  if (revision != capture_state.revision) return false;
  capture_state.applied_revision = revision;
  return true;
}
std::unique_ptr<PrivacyBackend> CreateMacPrivacyBackend() {
  return std::make_unique<MacPrivacyBackend>();
}
}  // namespace crossdesk
