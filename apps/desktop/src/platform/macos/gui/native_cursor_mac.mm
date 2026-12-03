#include "platform/native_cursor.h"

#include "captured_cursor_image.h"

#import <AppKit/AppKit.h>
#import <objc/runtime.h>

#include <cstring>
#include <list>
#include <utility>

using crossdesk::CapturedCursorImage;
using crossdesk::NativeCursorBounds;
using crossdesk::NativeCursorKey;

namespace {

char cursor_state_key;

NSCursor* MakeCursor(const CapturedCursorImage& bitmap, int width, int height) {
  auto* rep = [[NSBitmapImageRep alloc]
      initWithBitmapDataPlanes:nullptr pixelsWide:bitmap.width pixelsHigh:bitmap.height
      bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO
      colorSpaceName:NSDeviceRGBColorSpace bitmapFormat:NSBitmapFormatAlphaNonpremultiplied
      bytesPerRow:bitmap.width * 4 bitsPerPixel:32];
  if (!rep.bitmapData) return nil;
  std::memcpy(rep.bitmapData, bitmap.rgba.data(), bitmap.rgba.size());
  const NSSize size = NSMakeSize(width, height);
  rep.size = size;
  auto* image = [[NSImage alloc] initWithSize:size];
  [image addRepresentation:rep];
  const auto hotspot = NSMakePoint(
      std::min<CGFloat>(std::nextafter(CGFloat(width), 0.0), CGFloat(bitmap.hotspot_x) * width / bitmap.width),
      std::min<CGFloat>(std::nextafter(CGFloat(height), 0.0), CGFloat(bitmap.hotspot_y) * height / bitmap.height));
  return [[NSCursor alloc] initWithImage:image hotSpot:hotspot];
}

NSCursor* TransparentCursor() {
  static NSCursor* const cursor = MakeCursor({1, 1, 0, 0, 1, {0, 0, 0, 0}}, 1, 1);
  return cursor;
}

}  // namespace

@interface CrossDeskNativeStreamCursor : NSObject {
 @public
  Class originalClass;
  Class cursorClass;
  BOOL observingFocus;
  std::list<std::pair<NativeCursorKey, NSCursor*>> bitmaps;
}
@property(nonatomic, weak) NSView* view;
@property(nonatomic, strong) NSCursor* cursor;
@property(nonatomic) NativeCursorBounds bounds;
- (BOOL)isEligible;
- (BOOL)containsMouse;
- (NSRect)cursorRect;
- (void)observeFocus;
- (void)stopObservingFocus;
- (void)focusChanged:(NSNotification*)notification;
@end

@implementation CrossDeskNativeStreamCursor
- (BOOL)isEligible {
  return self.cursor && NSApp.isActive && self.view.window.isKeyWindow;
}
- (NSRect)cursorRect {
  const auto bounds = self.bounds;
  NSView* view = self.view;
  const CGFloat y = view.isFlipped ? bounds.y : NSHeight(view.bounds) - bounds.y - bounds.height;
  return NSIntersectionRect(NSMakeRect(bounds.x, y, bounds.width, bounds.height), view.visibleRect);
}
- (BOOL)containsMouse {
  NSView* view = self.view;
  NSWindow* window = view.window;
  const NSPoint mouse = NSEvent.mouseLocation;
  return window && [NSWindow windowNumberAtPoint:mouse belowWindowWithWindowNumber:0] == window.windowNumber &&
      NSMouseInRect([view convertPoint:[window convertPointFromScreen:mouse] fromView:nil],
                    self.cursorRect, view.isFlipped);
}
- (void)observeFocus {
  if (observingFocus) return;
  observingFocus = YES;
  auto* center = NSNotificationCenter.defaultCenter;
  for (NSNotificationName name in @[NSWindowDidBecomeKeyNotification, NSWindowDidResignKeyNotification]) {
    [center addObserver:self selector:@selector(focusChanged:) name:name object:self.view.window];
  }
  for (NSNotificationName name in @[NSApplicationDidBecomeActiveNotification, NSApplicationDidResignActiveNotification]) {
    [center addObserver:self selector:@selector(focusChanged:) name:name object:NSApp];
  }
}
- (void)stopObservingFocus {
  [NSNotificationCenter.defaultCenter removeObserver:self];
  observingFocus = NO;
}
- (void)focusChanged:(NSNotification*)notification {
  NSView* view = self.view;
  [view.window invalidateCursorRectsForView:view];
  if (!self.containsMouse) return;
  if (self.isEligible) {
    [self.cursor set];
  } else if (self.cursor && NSCursor.currentCursor == self.cursor) {
    [NSCursor.arrowCursor set];
  }
}
@end

namespace {

CrossDeskNativeStreamCursor* State(NSView* view) {
  return objc_getAssociatedObject(view, &cursor_state_key);
}

void ResetCursorRects(NSView* view, SEL selector) {
  auto* state = State(view);
  if (state.isEligible && !NSIsEmptyRect(state.cursorRect)) {
    [view addCursorRect:state.cursorRect cursor:state.cursor];
  } else {
    const auto original = class_getMethodImplementation(state->originalClass, selector);
    reinterpret_cast<void (*)(id, SEL)>(original)(view, selector);
  }
}

void CursorUpdate(NSView* view, SEL selector, NSEvent* event) {
  auto* state = State(view);
  if (state.isEligible && state.containsMouse) {
    [state.cursor set];
  } else {
    const auto original = class_getMethodImplementation(state->originalClass, selector);
    reinterpret_cast<void (*)(id, SEL, NSEvent*)>(original)(view, selector, event);
  }
}

void MouseMovedOrEntered(NSView* view, SEL selector, NSEvent* event) {
  const auto original = class_getMethodImplementation(State(view)->originalClass, selector);
  reinterpret_cast<void (*)(id, SEL, NSEvent*)>(original)(view, selector, event);

  // System-owned areas can replace the cursor without changing Slint's hover
  // state or the remote image. Reapply it after Winit handles re-entry.
  auto* state = State(view);
  if (state.isEligible && state.containsMouse) [state.cursor set];
}

CrossDeskNativeStreamCursor* Install(NSView* view) {
  const Class original = object_getClass(view);
  if (original != view.class) return nil;  // A KVO view reports its original class.
  NSString* name = [@"CrossDeskNativeCursor_" stringByAppendingString:NSStringFromClass(original)];
  Class subclass = objc_lookUpClass(name.UTF8String);
  if (!subclass) {
    subclass = objc_allocateClassPair(original, name.UTF8String, 0);
    if (!subclass) return nil;
    class_addMethod(subclass, @selector(resetCursorRects), reinterpret_cast<IMP>(ResetCursorRects),
                    method_getTypeEncoding(class_getInstanceMethod(original, @selector(resetCursorRects))));
    class_addMethod(subclass, @selector(cursorUpdate:), reinterpret_cast<IMP>(CursorUpdate),
                    method_getTypeEncoding(class_getInstanceMethod(original, @selector(cursorUpdate:))));
    for (SEL selector : {@selector(mouseMoved:), @selector(mouseEntered:)}) {
      class_addMethod(subclass, selector, reinterpret_cast<IMP>(MouseMovedOrEntered),
                      method_getTypeEncoding(class_getInstanceMethod(original, selector)));
    }
    objc_registerClassPair(subclass);
  }

  auto* state = [CrossDeskNativeStreamCursor new];
  state.view = view;
  state->originalClass = original;
  state->cursorClass = subclass;
  objc_setAssociatedObject(view, &cursor_state_key, state, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
  object_setClass(view, subclass);
  return state;
}

NSCursor* GetBitmapCursor(CrossDeskNativeStreamCursor* state, const crossdesk::NativeCursorSpec& spec) {
  const auto& bitmap = *spec.bitmap;
  const NativeCursorKey key{spec.image_id, crossdesk::NativeCursorExtent(bitmap.width, spec.scale),
                           crossdesk::NativeCursorExtent(bitmap.height, spec.scale)};
  auto& entries = state->bitmaps;
  auto found = std::find_if(entries.begin(), entries.end(), [&](const auto& item) { return item.first == key; });
  if (found != entries.end()) {
    entries.splice(entries.begin(), entries, found);
    return entries.front().second;
  }
  auto* cursor = MakeCursor(bitmap, key.width, key.height);
  if (cursor) {
    entries.emplace_front(key, cursor);
    crossdesk::TrimNativeCursorCache(entries);
  }
  return cursor;
}

void SetCursorState(CrossDeskNativeStreamCursor* state, NSCursor* cursor, NativeCursorBounds bounds) {
  NSCursor* previous = state.cursor;
  if (previous == cursor && state.bounds == bounds) return;
  state.cursor = cursor;
  state.bounds = bounds;
  NSView* view = state.view;
  [view.window invalidateCursorRectsForView:view];
  if (state.isEligible && state.containsMouse) {
    [cursor set];
  } else if (previous && NSCursor.currentCursor == previous &&
             view.window.isKeyWindow) {
    [NSCursor.arrowCursor set];
  }
}

}  // namespace

namespace crossdesk {

NativeCursorMode ApplyNativeStreamCursor(void* opaque, const NativeCursorSpec& spec) {
  NSView* view = (__bridge NSView*)opaque;
  if (!view.window) return NativeCursorMode::System;
  auto* state = State(view);
  if (spec.mode == NativeCursorMode::System) {
    if (state) SetCursorState(state, nil, {});
    return NativeCursorMode::System;
  }
  if (!state) state = Install(view);
  if (!state) return NativeCursorMode::System;
  [state observeFocus];
  auto* cursor = spec.mode == NativeCursorMode::Transparent
      ? TransparentCursor() : GetBitmapCursor(state, spec);
  SetCursorState(state, cursor, spec.bounds);
  return cursor ? spec.mode : NativeCursorMode::System;
}

void ClearNativeStreamCursor(void* opaque) {
  NSView* view = (__bridge NSView*)opaque;
  auto* state = State(view);
  if (!state) return;
  SetCursorState(state, nil, {});
  [state stopObservingFocus];
  state->bitmaps.clear();
  // A KVO subclass may still inherit our methods. Keep their forwarding
  // state until the view can be detached without removing that subclass.
  if (object_getClass(view) == state->cursorClass) {
    object_setClass(view, state->originalClass);
    objc_setAssociatedObject(view, &cursor_state_key, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
  }
  [view.window invalidateCursorRectsForView:view];
}

}  // namespace crossdesk
