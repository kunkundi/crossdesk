/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-25
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "mac_window_layout.h"

#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>

#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <iterator>
#include <map>
#include <vector>

#include "rd_log.h"

namespace crossdesk {
namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

// AppKit's origin is at the bottom left, AX and CoreGraphics use the top left.
CGRect DesktopFrame(NSRect frame) {
  return CGRectMake(NSMinX(frame), NSMaxY(NSScreen.screens.firstObject.frame) - NSMaxY(frame),
                    NSWidth(frame), NSHeight(frame));
}

CGRect WorkArea(CGDirectDisplayID id, CGSize expected = {}) {
  for (NSScreen* screen in NSScreen.screens) {
    if ([screen.deviceDescription[@"NSScreenNumber"] unsignedIntValue] != id) continue;
    if (expected.width && !CGSizeEqualToSize(screen.frame.size, expected)) return {};
    return DesktopFrame(screen.visibleFrame);
  }
  return {};
}

CGRect Project(CGRect frame, CGRect from, CGRect to) {
  const double x = to.size.width / from.size.width, y = to.size.height / from.size.height;
  return CGRectMake(to.origin.x + std::round((frame.origin.x - from.origin.x) * x),
                    to.origin.y + std::round((frame.origin.y - from.origin.y) * y),
                    std::max(1., std::round(frame.size.width * x)),
                    std::max(1., std::round(frame.size.height * y)));
}

// If an app enforces a minimum size, keep its centre as close as possible
// to the projected one. Always leave the title bar reachable.
CGPoint FitOrigin(CGRect target, CGSize actual, CGRect area) {
  const auto fit = [](double centre, double extent, double start, double limit) {
    return std::clamp(std::round(centre - extent / 2), start, std::max(start, limit - extent));
  };
  return {fit(CGRectGetMidX(target), actual.width, CGRectGetMinX(area), CGRectGetMaxX(area)),
          fit(CGRectGetMidY(target), actual.height, CGRectGetMinY(area), CGRectGetMaxY(area))};
}

id Attribute(AXUIElementRef window, CFStringRef key) {
  CFTypeRef value = nullptr;
  AXUIElementCopyAttributeValue(window, key, &value);
  return CFBridgingRelease(value);
}

bool Read(AXUIElementRef window, CFStringRef key, AXValueType type, void* out) {
  id raw = Attribute(window, key);
  return raw && CFGetTypeID((__bridge CFTypeRef)raw) == AXValueGetTypeID() &&
         AXValueGetValue((__bridge AXValueRef)raw, type, out);
}

bool Write(AXUIElementRef window, CFStringRef key, AXValueType type, const void* data) {
  AXValueRef value = AXValueCreate(type, data);
  if (!value) return false;
  const auto result = AXUIElementSetAttributeValue(window, key, value);
  CFRelease(value);
  return result == kAXErrorSuccess;
}

bool NormalWindow(AXUIElementRef window) {
  return [Attribute(window, kAXSubroleAttribute) isEqual:(__bridge NSString*)kAXStandardWindowSubrole] &&
         ![Attribute(window, kAXMinimizedAttribute) boolValue] &&
         ![Attribute(window, CFSTR("AXFullScreen")) boolValue];
}

struct AppWindow {
  // Retain the AX object, never identify windows by title or a recycled index.
  __strong id element;
  CGRect original;
  bool resizable;

  bool Place(CGRect original_area, CGRect area, bool restore) const {
    const auto window = (__bridge AXUIElementRef)element;
    if (!NormalWindow(window)) return false;
    CGRect target = restore ? original : Project(original, original_area, area);
    if (!restore) {
      target.size.width = std::min(target.size.width, area.size.width);
      target.size.height = std::min(target.size.height, area.size.height);
    }
    CGSize actual;
    if (!Read(window, kAXSizeAttribute, kAXValueTypeCGSize, &actual)) return false;
    // Some apps limit growth to the space left at the current origin.
    // Move first when growing, then account for the size the app accepted.
    if (resizable && !CGSizeEqualToSize(actual, target.size)) {
      if (target.size.width > actual.width || target.size.height > actual.height) {
        const auto anchor = restore ? original.origin : FitOrigin(target, target.size, area);
        Write(window, kAXPositionAttribute, kAXValueTypeCGPoint, &anchor);
      }
      Write(window, kAXSizeAttribute, kAXValueTypeCGSize, &target.size);
      if (!Read(window, kAXSizeAttribute, kAXValueTypeCGSize, &actual)) return false;
    }
    const auto point = restore ? original.origin : FitOrigin(target, actual, area);
    return Write(window, kAXPositionAttribute, kAXValueTypeCGPoint, &point);
  }
};

bool OnDisplay(CGRect bounds, CGRect desktop) {
  const auto overlap = CGRectIntersection(bounds, desktop);
  return !CGRectIsEmpty(overlap) &&
         overlap.size.width * overlap.size.height >= bounds.size.width * bounds.size.height / 2;
}

// Restrict AX enumeration to visible layer-zero windows on this desktop.
// A process can also own windows on other displays and in other Spaces.
std::vector<AppWindow> CaptureWindows(CGRect desktop, Clock::time_point deadline) {
  std::vector<AppWindow> result;
  if (!AXIsProcessTrusted()) return result;
  NSArray* entries = CFBridgingRelease(CGWindowListCopyWindowInfo(
      kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID));
  std::map<pid_t, std::vector<CGRect>> visible;
  for (NSDictionary* item in entries) {
    const auto pid = [item[(__bridge NSString*)kCGWindowOwnerPID] intValue];
    if (pid <= 0 || pid == getpid() || [item[(__bridge NSString*)kCGWindowLayer] intValue] != 0) continue;
    CGRect bounds;
    if (CGRectMakeWithDictionaryRepresentation(
          (__bridge CFDictionaryRef)item[(__bridge NSString*)kCGWindowBounds], &bounds) &&
        OnDisplay(bounds, desktop)) visible[pid].push_back(bounds);
  }
  for (const auto& [pid, frames] : visible) {
    if (Clock::now() >= deadline) break;
    id app = CFBridgingRelease(AXUIElementCreateApplication(pid));
    if (!app) continue;
    AXUIElementSetMessagingTimeout((__bridge AXUIElementRef)app, 0.06f);
    NSArray* windows = Attribute((__bridge AXUIElementRef)app, kAXWindowsAttribute);
    for (id element in windows) {
      if (Clock::now() >= deadline) break;
      const auto window = (__bridge AXUIElementRef)element;
      AXUIElementSetMessagingTimeout(window, 0.06f);
      CGRect rect;
      Boolean movable = false, resizable = false;
      if (!NormalWindow(window) ||
          !Read(window, kAXPositionAttribute, kAXValueTypeCGPoint, &rect.origin) ||
          !Read(window, kAXSizeAttribute, kAXValueTypeCGSize, &rect.size) ||
          AXUIElementIsAttributeSettable(window, kAXPositionAttribute, &movable) || !movable) continue;
      const auto matches = [&](CGRect frame) {
        return std::abs(frame.origin.x - rect.origin.x) <= 2 &&
               std::abs(frame.origin.y - rect.origin.y) <= 2 &&
               std::abs(frame.size.width - rect.size.width) <= 2 &&
               std::abs(frame.size.height - rect.size.height) <= 2;
      };
      if (std::none_of(frames.begin(), frames.end(), matches)) continue;
      AXUIElementIsAttributeSettable(window, kAXSizeAttribute, &resizable);
      result.push_back({element, rect, bool(resizable)});
    }
  }
  return result;
}

// Serialize slow accessibility calls, including a quick reconnect during restore.
dispatch_queue_t LayoutQueue() {
  static dispatch_queue_t queue = dispatch_queue_create("cn.crossdesk.window-layout", DISPATCH_QUEUE_SERIAL);
  return queue;
}
}  // namespace

struct MacWindowLayout::State {
  CGDirectDisplayID source = 0, target = 0, settled_display = 0;
  CGRect original{}, current{}, candidate{};
  CGSize expected{};
  bool started = false;
  bool restoring = false;
  bool single_screen = false;
  Clock::time_point deadline{}, settle{};
  struct Local {
    __weak NSWindow* window;
    CGRect frame;
    bool slint_managed = false;
  };
  std::vector<Local> local;
  std::vector<AppWindow> apps;
  std::atomic<bool> ready{false};
  std::atomic<unsigned> generation{0};
  std::atomic<Clock::time_point> release_at{Clock::time_point::max()};
};

bool MacWindowLayout::Capture(CGDirectDisplayID display) {
  if (state_ && (state_->restoring || !state_->ready)) return false;
  // During virtual output replacement, never take a new baseline on the
  // intermediate, briefly re-enabled physical panel.
  if (state_ && state_->settled_display != display) return true;
  const auto area = WorkArea(display);
  if (CGRectIsEmpty(area)) return true;
  const bool initial = !state_;
  if (initial) {
    state_ = std::make_shared<State>();
    state_->source = display;
    state_->original = state_->current = area;
    state_->single_screen = NSScreen.screens.count == 1;
  } else if (!state_->single_screen || !CGRectEqualToRect(area, state_->current)) {
    // A temporary isolated display can also contain windows from unrelated monitors.
    return true;
  }

  auto state = state_;
  state->settled_display = 0;
  state->ready = false;
  const auto desktop = CGDisplayBounds(display);
  for (NSWindow* window in NSApp.windows) {
    if (!window.visible || window.miniaturized || window.level != NSNormalWindowLevel ||
        [window isKindOfClass:NSPanel.class] || window.sheetParent || !window.movable ||
        (window.styleMask & NSWindowStyleMaskFullScreen) || !window.onActiveSpace) continue;
    const auto frame = DesktopFrame(window.frame);
    if (!OnDisplay(frame, desktop)) continue;
    if (std::any_of(state->local.begin(), state->local.end(),
                    [&](const auto& local) { return local.window == window; })) continue;
    state->local.push_back({window, initial ? frame : Project(frame, area, state->original)});
  }
  const auto deadline = Clock::now() + (initial ? 1200ms : 350ms);
  dispatch_async(LayoutQueue(), ^{
    @autoreleasepool {
      // New windows have no pre-session frame. Map their first placement
      // back to the original desktop, and never overwrite an existing one.
      for (auto& entry : CaptureWindows(desktop, deadline)) {
        const auto same = [&](const AppWindow& known) {
          return CFEqual((__bridge CFTypeRef)known.element, (__bridge CFTypeRef)entry.element);
        };
        if (std::any_of(state->apps.begin(), state->apps.end(), same)) continue;
        if (!initial) entry.original = Project(entry.original, area, state->original);
        state->apps.push_back(entry);
      }
      state->ready = true;
    }
  });
  return false;
}

void MacWindowLayout::Pause() {
  if (!state_ || state_->restoring) return;
  state_->started = true;
  ++state_->generation;
  state_->target = 0;
  state_->settled_display = 0;
}

void MacWindowLayout::Follow(CGDirectDisplayID display, int width, int height) {
  if (!state_ || state_->restoring) return;
  state_->target = display;
  state_->expected = CGSizeMake(width, height);
  state_->candidate = {};
  state_->deadline = Clock::now() + 3s;
  ++state_->generation;
}

void MacWindowLayout::Restore(bool force) {
  if (!state_) return;
  if (!state_->started) {
    // A disconnect during discovery did not change the desktop.
    state_.reset();
    return;
  }
  if (!state_->restoring) {
    state_->restoring = true;
    state_->target = state_->source;
    state_->expected = {};
    state_->candidate = {};
    state_->deadline = Clock::now() + 6s;
    ++state_->generation;
  }
  if (force) {
    state_->deadline = Clock::now();
    Poll();
    // Forced recovery precedes a screen lock or process exit. Give the
    // serialized AX writes a bounded opportunity to finish before either.
    auto finished = dispatch_semaphore_create(0);
    dispatch_async(LayoutQueue(), ^{ dispatch_semaphore_signal(finished); });
    dispatch_semaphore_wait(finished, dispatch_time(DISPATCH_TIME_NOW, 800 * NSEC_PER_MSEC));
    state_.reset();
  }
}

void MacWindowLayout::Poll() {
  const auto state = state_;
  if (!state) return;
  const auto now = Clock::now();
  if (!state->target) {
    if (now >= state->release_at.load()) state_.reset();
    return;
  }
  auto area = WorkArea(state->target, state->expected);
  if (now < state->deadline) {
    if (CGRectIsEmpty(area)) return;
    // The Dock can move after the display is already producing frames.
    if (!CGRectEqualToRect(state->candidate, area)) {
      state->candidate = area;
      state->settle = now + 180ms;
      return;
    }
    if (now < state->settle) return;
  }
  state->settled_display = state->target;
  state->target = 0;
  const bool restore = state->restoring;
  if (CGRectIsEmpty(area)) {
    if (!restore) return;
    area = state->original;
  }
  state->current = area;
  // The main and gallery windows apply their own placement through Slint.
  for (const auto& local : state->local) {
    NSWindow* window = local.window;
    if (local.slint_managed || !window.visible || window.miniaturized ||
        !window.movable || (window.styleMask & NSWindowStyleMaskFullScreen)) continue;
    auto frame = local.frame;
    if (!restore) {
      const auto target = Project(local.frame, state->original, area);
      if (window.styleMask & NSWindowStyleMaskResizable) {
        frame.size.width = std::max(window.minSize.width, std::min(target.size.width, area.size.width));
        frame.size.height = std::max(window.minSize.height, std::min(target.size.height, area.size.height));
      } else {
        frame.size = window.frame.size;
      }
      frame.origin = FitOrigin(target, frame.size, area);
    }
    [window setFrame:DesktopFrame(frame) display:NO animate:NO];
  }
  const unsigned generation = state->generation;
  dispatch_async(LayoutQueue(), ^{
    @autoreleasepool {
      size_t placed = 0;
      for (const auto& window : state->apps) {
        if (generation != state->generation) return;
        if (window.Place(state->original, area, restore)) ++placed;
      }
      // WindowServer can publish old CG bounds just after AX has acknowledged
      // a restore. Avoid using that mixed snapshot on an immediate reconnect.
      if (restore) state->release_at = Clock::now() + 80ms;
      LOG_INFO("macOS window layout: restore={} work_area={}x{} placed={}/{}", restore,
               area.size.width, area.size.height, placed, state->apps.size());
    }
  });
}

bool MacWindowLayout::Following() const {
  return state_ && state_->started && (!state_->restoring || state_->target);
}

std::optional<CGRect> MacWindowLayout::FrameFor(void* view, bool resizable) {
  if (!Following() || !view) return {};
  NSWindow* window = ((__bridge NSView*)view).window;
  if (!window) return {};
  const auto area = state_->current;
  auto& windows = state_->local;
  auto local = std::find_if(windows.begin(), windows.end(),
                            [&](const auto& entry) { return entry.window == window; });
  if (local == windows.end()) {
    // A tray window can reopen at its old coordinates, outside a narrower
    // desktop. Avoid pulling it across displays on a multi-monitor host.
    const auto frame = DesktopFrame(window.frame);
    if (resizable || (!state_->single_screen && !OnDisplay(frame, area))) return {};
    windows.push_back({window, Project(frame, area, state_->original)});
    local = std::prev(windows.end());
  }
  local->slint_managed = true;
  const auto target = Project(local->frame, state_->original, area);
  auto size = window.frame.size;
  if (resizable) {
    size.width = std::min(target.size.width, area.size.width);
    size.height = std::min(target.size.height, area.size.height);
  }
  return CGRect{FitOrigin(target, size, area), size};
}

}  // namespace crossdesk
