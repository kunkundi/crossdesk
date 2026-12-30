#include "platform/window_drag.h"
#include "config_center/theme_preference.h"
#include "platform/macos/gui/window_colors.h"
#include "platform/macos/input/keyboard/mac_fullscreen_shortcut.h"
#include "platform/macos/input/mac_injected_event.h"
#include "rd_log.h"

#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>
#import <QuartzCore/CALayer.h>
#import <QuartzCore/CAMediaTimingFunction.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#import <objc/runtime.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <unistd.h>
#include <utility>

static char stream_transition_key;

namespace {
bool immersive_stream_fullscreen = true;

NSApplicationPresentationOptions StreamPresentationOptions(NSApplicationPresentationOptions options) {
  return (options & ~(NSApplicationPresentationAutoHideDock | NSApplicationPresentationAutoHideMenuBar |
                      NSApplicationPresentationAutoHideToolbar)) |
         NSApplicationPresentationHideDock | NSApplicationPresentationHideMenuBar;
}

void SetPresentationOptions(NSApplicationPresentationOptions options) {
  options &= ~NSApplicationPresentationFullScreen;
  if (options == NSApp.presentationOptions) return;
  @try {
    NSApp.presentationOptions = options;
  } @catch (NSException* exception) {
    NSLog(@"CrossDesk could not update fullscreen presentation: %@", exception.reason);
  }
}

bool gallery_fullscreen = false;
unsigned fullscreen_streams = 0;
std::optional<NSApplicationPresentationOptions> base_presentation;

NSApplicationPresentationOptions BasePresentation() {
  if (!base_presentation) {
    const auto current = NSApp.presentationOptions;
    base_presentation = (current & NSApplicationPresentationFullScreen)
        ? NSApplicationPresentationDefault : current;
  }
  return *base_presentation;
}

void ReconcilePresentation(NSWindow* ignoring_window = nil) {
  // AppKit owns presentation while another native fullscreen Space is active.
  NSWindow* key = NSApp.keyWindow;
  if (key && key != ignoring_window && (key.styleMask & NSWindowStyleMaskFullScreen)) {
    if (!gallery_fullscreen && fullscreen_streams == 0) base_presentation.reset();
    return;
  }
  if (!base_presentation) return;

  auto options = *base_presentation;
  if (gallery_fullscreen) {
    if (!(options & NSApplicationPresentationHideDock))
      options |= NSApplicationPresentationAutoHideDock;
    if (!(options & NSApplicationPresentationHideMenuBar))
      options |= NSApplicationPresentationAutoHideMenuBar;
  } else if (fullscreen_streams == 0) {
    // An unfocused Space still needs the original options when it closes.
    base_presentation.reset();
  }
  SetPresentationOptions(options);
}
}  // namespace

static NSTimeInterval StreamWindowAnimationDuration(NSTimeInterval duration) {
  return NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion ? 0 : duration;
}

static NSSize MaximizedStreamContentSize(NSWindow* window) {
  const NSRect available = window.screen.visibleFrame;
  if (window.styleMask & NSWindowStyleMaskFullScreen) {
    // Fall back to the windowed style if we missed the entry notification.
    const auto style = window.styleMask & ~NSWindowStyleMaskFullScreen;
    return [NSWindow contentRectForFrameRect:available styleMask:style].size;
  }
  // The native titlebar can include display tabs.
  const CGFloat title_height = NSHeight(window.frame) - NSHeight(window.contentView.bounds);
  return NSMakeSize(NSWidth(available), NSHeight(available) - title_height);
}

static void AnimateStreamWindowFrame(NSWindow* window, NSRect start,
                                     NSRect target, NSTimeInterval duration,
                                     BOOL displayDuringResize) {
  if (duration <= 0 || NSEqualRects(start, target)) {
    if (!NSEqualRects(window.frame, target)) [window setFrame:target display:YES];
    return;
  }
  if (!NSEqualRects(window.frame, start)) [window setFrame:start display:NO];
  [NSAnimationContext runAnimationGroup:^(NSAnimationContext* context) {
    context.duration = duration;
    context.timingFunction = [CAMediaTimingFunction functionWithName:kCAMediaTimingFunctionEaseInEaseOut];
    context.allowsImplicitAnimation = YES;
    [window.animator setFrame:target display:displayDuringResize];
  } completionHandler:nil];
}

@interface CrossDeskStreamTransitionDelegate : NSObject <NSWindowDelegate>
@property(nonatomic, weak) id<NSWindowDelegate> backendDelegate;
@property(nonatomic, copy) bool (^transitionChanged)(bool active);
@property(nonatomic, readonly) BOOL transitioning;
@property(nonatomic, readonly) BOOL animatingVideo;
@property(nonatomic, readonly) std::uint64_t activationOrder;
@property(nonatomic, readonly) BOOL fullscreenKeyDown;
@property(nonatomic, readonly) BOOL immersiveFullscreen;
@property(nonatomic, readonly) NSSize windowedContentSize;
@property(nonatomic, readonly) NSSize maximizedContentSize;
@property(nonatomic) NSPoint fileDropLocation;
@property(nonatomic) BOOL hasFileDropLocation;
- (void)recordActivation:(NSNotification*)notification;
- (void)updateFullscreenTiling:(NSWindow*)window;
- (void)prepareForClose:(NSWindow*)window;
- (void)resetFullscreenInput:(NSNotification*)notification;
- (void)installFullscreenShortcut:(std::function<bool()>)request forWindow:(NSWindow*)window;
- (void)minimizeFullscreenWindow:(NSWindow*)window;
- (CGFloat)videoInsetForContentSize:(NSSize)size inWindow:(NSWindow*)window;
@end

@implementation CrossDeskStreamTransitionDelegate {
  NSRect _windowedFrame;
  NSRect _windowedScreenFrame;
  NSRect _fullscreenFrame;
  CGFloat _titleHeight;
  NSImage* _windowedTitle;
  NSImageView* _exitingHeader;
  NSViewLayerContentsRedrawPolicy _savedRedrawPolicy;
  __weak NSView* _deferredOverlay;
  // AppKit minimizes asynchronously after leaving the fullscreen Space.
  // Keep the request until the Dock restores this particular window.
  BOOL _minimizedFromFullscreen;
  BOOL _holdsFullscreenPresentation;
  BOOL _closing;
  std::optional<bool> _immersiveForEntry;
  std::optional<NSWindowCollectionBehavior> _savedTiling;
  id _fullscreenKeyMonitor;
  id _topEdgeMonitor;
  BOOL _trackingTopEdgePress;
  crossdesk::MacFullscreenShortcut _fullscreenShortcut;
}

- (void)installFullscreenShortcut:(std::function<bool()>)request forWindow:(NSWindow*)window {
  // Slint's window events have no Globe modifier. Inspect this window's
  // AppKit events before Winit converts them to text in view-only/fallback mode.
  __weak NSWindow* weakWindow = window;
  __weak CrossDeskStreamTransitionDelegate* weakDelegate = self;
  _fullscreenKeyMonitor = [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskKeyDown | NSEventMaskKeyUp
      handler:^NSEvent*(NSEvent* event) {
        auto* delegate = weakDelegate;
        if (!delegate || !weakWindow.isKeyWindow || event.window != weakWindow) return event;
        CGEventRef cgEvent = event.CGEvent;
        if (!cgEvent || CGEventGetIntegerValueField(cgEvent, kCGEventSourceUserData) ==
                            crossdesk::kCrossDeskInjectedEvent) return event;
        const bool down = event.type == NSEventTypeKeyDown;
        return delegate->_fullscreenShortcut.Handle(event.keyCode, cgEvent, down, request) ? nil : event;
      }];
  [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(resetFullscreenInput:)
      name:NSWindowDidResignKeyNotification object:window];
}

- (BOOL)fullscreenKeyDown { return _fullscreenShortcut.InProgress(); }
- (void)resetFullscreenInput:(NSNotification*)notification {
  _fullscreenShortcut = {};
  _trackingTopEdgePress = NO;
  NSWindow* window = notification.object;
  if (!_transitioning && (window.styleMask & NSWindowStyleMaskFullScreen)) {
    // Restore desktop presentation when the user swipes to another Space.
    ReconcilePresentation(window);
  }
}

- (void)monitorFullscreenTopEdge:(NSWindow*)window {
  // AppKit can delay or swallow a click in the top point of a fullscreen
  // window. Route the entire press to Winit, even if it leaves that strip.
  __weak NSView* weakView = window.contentView;
  __weak CrossDeskStreamTransitionDelegate* weakDelegate = self;
  _topEdgeMonitor = [NSEvent addLocalMonitorForEventsMatchingMask:
      NSEventMaskLeftMouseDown | NSEventMaskLeftMouseDragged | NSEventMaskLeftMouseUp
      handler:^NSEvent*(NSEvent* event) {
        auto* delegate = weakDelegate;
        NSView* view = weakView;
        NSWindow* target = view.window;
        if (!delegate || !target.isKeyWindow || event.window != target) return event;
        if (event.type == NSEventTypeLeftMouseDown) {
          delegate->_trackingTopEdgePress = NO;
          if (delegate.transitioning || !NSApp.isActive || !target.onActiveSpace) return event;
          NSRect edge = view.bounds;
          if (!view.isFlipped) edge.origin.y = NSMaxY(edge) - 1;
          edge.size.height = 1;
          const NSPoint point = [view convertPoint:event.locationInWindow fromView:nil];
          if (!NSMouseInRect(point, edge, view.isFlipped)) return event;
          delegate->_trackingTopEdgePress = YES;
          [view mouseDown:event];
        } else if (!delegate->_trackingTopEdgePress) {
          return event;
        } else if (event.type == NSEventTypeLeftMouseUp) {
          delegate->_trackingTopEdgePress = NO;
          [view mouseUp:event];
        } else {
          [view mouseDragged:event];
        }
        return nil;
      }];
}

- (void)updateFullscreenTiling:(NSWindow*)window {
  // AppKit checks tiling eligibility before the user selects Split View.
  // Keep the current Space's policy until the window leaves fullscreen.
  if (!window || _closing || _immersiveForEntry.has_value()) return;
  constexpr auto tilingMask = NSWindowCollectionBehaviorFullScreenAllowsTiling |
                              NSWindowCollectionBehaviorFullScreenDisallowsTiling;
  const auto behavior = window.collectionBehavior;
  auto tiling = behavior & tilingMask;
  if (immersive_stream_fullscreen) {
    if (!_savedTiling) _savedTiling = tiling;
    tiling = NSWindowCollectionBehaviorFullScreenDisallowsTiling;
  } else if (_savedTiling) {
    tiling = *_savedTiling;
    _savedTiling.reset();
  }
  if (tiling != (behavior & tilingMask))
    window.collectionBehavior = (behavior & ~tilingMask) | tiling;
}

- (void)releaseFullscreenPresentation:(NSWindow*)window {
  if (_topEdgeMonitor) {
    [NSEvent removeMonitor:_topEdgeMonitor];
    _topEdgeMonitor = nil;
    _trackingTopEdgePress = NO;
  }
  _immersiveForEntry.reset();
  [self updateFullscreenTiling:window];
  if (!_holdsFullscreenPresentation) return;
  _holdsFullscreenPresentation = NO;
  --fullscreen_streams;
  ReconcilePresentation(window);
}

- (void)dealloc {
  [NSNotificationCenter.defaultCenter removeObserver:self];
  if (_fullscreenKeyMonitor) [NSEvent removeMonitor:_fullscreenKeyMonitor];
  [self releaseFullscreenPresentation:nil];
}

- (void)recordActivation:(NSNotification*)notification {
  static std::uint64_t sequence = 0;
  _activationOrder = ++sequence;
  NSWindow* window = notification.object;
  if (!_closing && !_transitioning && _holdsFullscreenPresentation &&
      (window.styleMask & NSWindowStyleMaskFullScreen) && self.immersiveFullscreen) {
    SetPresentationOptions(StreamPresentationOptions(BasePresentation()));
  }
}

- (BOOL)immersiveFullscreen { return _immersiveForEntry.value_or(false); }

- (BOOL)immersiveForFullscreenEntry {
  // AppKit can ask for presentation options before it posts the will-enter
  // notification. Both callbacks must use the same mode for this Space.
  if (!_immersiveForEntry.has_value()) _immersiveForEntry = immersive_stream_fullscreen;
  return *_immersiveForEntry;
}

- (CGFloat)videoInsetForContentSize:(NSSize)size inWindow:(NSWindow*)window {
  if (!_animatingVideo) return 0;
  // The real titlebar changes style immediately. Interpolate its occupied
  // space with the actual window size so the picture follows the same path.
  const CGFloat dw = NSWidth(_fullscreenFrame) - NSWidth(_windowedFrame);
  const CGFloat dh = NSHeight(_fullscreenFrame) - NSHeight(_windowedFrame);
  if (dw == 0 && dh == 0) return 0;
  const CGFloat progress = std::abs(dw) >= std::abs(dh)
      ? (size.width - NSWidth(_windowedFrame)) / dw
      : (NSHeight(window.frame) - NSHeight(_windowedFrame)) / dh;
  const CGFloat from = NSHeight(_windowedFrame) - _titleHeight;
  const CGFloat height = from + std::clamp<CGFloat>(progress, 0, 1) *
                                    (NSHeight(_fullscreenFrame) - from);
  return std::clamp<CGFloat>(size.height - height, -_titleHeight, _titleHeight);
}

- (BOOL)respondsToSelector:(SEL)selector {
  return [super respondsToSelector:selector] ||
         [self.backendDelegate respondsToSelector:selector];
}

- (id)forwardingTargetForSelector:(SEL)selector {
  if ([self.backendDelegate respondsToSelector:selector]) return self.backendDelegate;
  return [super forwardingTargetForSelector:selector];
}

// Winit queues paths without a position. Preserve AppKit's release point
// on this window even if the user moves the pointer before the queue drains.
- (BOOL)performDragOperation:(id<NSDraggingInfo>)sender {
  self.fileDropLocation = sender.draggingLocation;
  self.hasFileDropLocation = YES;
  return [(id<NSDraggingDestination>)self.backendDelegate performDragOperation:sender];
}

- (NSApplicationPresentationOptions)window:(NSWindow*)window
    willUseFullScreenPresentationOptions:(NSApplicationPresentationOptions)options {
  if ([self.backendDelegate respondsToSelector:_cmd])
    options = [self.backendDelegate window:window willUseFullScreenPresentationOptions:options];
  if (_closing) return options;
  return [self immersiveForFullscreenEntry] ? StreamPresentationOptions(options) : options;
}

- (NSArray<NSWindow*>*)customWindowsToEnterFullScreenForWindow:(NSWindow*)window
                                                      onScreen:(NSScreen*)screen {
  return @[window];
}

- (NSImageView*)showTitleInContent:(NSView*)content
                           exiting:(BOOL)exiting
                          duration:(NSTimeInterval)duration {
  if (!_windowedTitle || duration <= 0) return nil;
  NSImageView* header = [NSImageView imageViewWithImage:_windowedTitle];
  header.imageScaling = NSImageScaleAxesIndependently;
  header.wantsLayer = YES;
  header.layer.masksToBounds = YES;
  header.layer.maskedCorners = kCALayerMinXMaxYCorner | kCALayerMaxXMaxYCorner;
  header.layer.cornerRadius = _titleHeight * 0.5;
  header.layer.cornerCurve = kCACornerCurveContinuous;
  header.translatesAutoresizingMaskIntoConstraints = NO;
  header.alphaValue = exiting ? 0 : 1;
  [content addSubview:header];
  [NSLayoutConstraint activateConstraints:@[
      [header.leadingAnchor constraintEqualToAnchor:content.leadingAnchor],
      [header.trailingAnchor constraintEqualToAnchor:content.trailingAnchor],
      [header.topAnchor constraintEqualToAnchor:content.topAnchor],
      [header.heightAnchor constraintEqualToConstant:_titleHeight],
  ]];
  [content layoutSubtreeIfNeeded];
  [NSAnimationContext runAnimationGroup:^(NSAnimationContext* context) {
    context.duration = duration * (exiting ? 1 : 0.4);
    header.animator.alphaValue = exiting ? 1 : 0;
  } completionHandler:^{
    if (!exiting) [header removeFromSuperview];
  }];
  return header;
}

- (void)window:(NSWindow*)window
    startCustomAnimationToEnterFullScreenOnScreen:(NSScreen*)screen
                                     withDuration:(NSTimeInterval)duration {
  const NSRect start = window.frame;
  _windowedFrame = start;
  _windowedScreenFrame = window.screen.frame;
  duration = StreamWindowAnimationDuration(duration);
  NSView* content = window.contentView;
  NSView* frame = content.superview;
  NSRect titleRect = frame.bounds;
  const CGFloat contentTop = NSMaxY([content convertRect:content.bounds toView:frame]);
  titleRect.size.height = NSMaxY(titleRect) - contentTop;
  titleRect.origin.y = contentTop;
  NSImage* title = nil;
  if (duration > 0 && !NSIsEmptyRect(titleRect)) {
    NSBitmapImageRep* rep = [frame bitmapImageRepForCachingDisplayInRect:titleRect];
    if (rep) {
      [frame cacheDisplayInRect:titleRect toBitmapImageRep:rep];
      title = [[NSImage alloc] initWithSize:titleRect.size];
      [title addRepresentation:rep];
      // Stretch only the empty fill so the title and traffic lights keep their shape.
      const CGFloat right = NSHeight(titleRect);
      if (NSWidth(titleRect) > right + 1) {
        title.capInsets = NSEdgeInsetsMake(0, NSWidth(titleRect) - right - 1, 0, right);
        title.resizingMode = NSImageResizingModeStretch;
      }
    }
  }

  // AppKit's default moving snapshot has a bright one-pixel rim over black
  // video. Animate the actual fullscreen window. Applying the style first
  // lets AppKit choose the destination frame, including the camera housing.
  window.styleMask |= NSWindowStyleMaskFullScreen;
  const NSRect target = window.frame;
  _fullscreenFrame = target;
  _titleHeight = std::max<CGFloat>(0, NSHeight(titleRect));
  _windowedTitle = title;
  _animatingVideo = duration > 0 && !NSEqualRects(start, target);
  if (_animatingVideo) [self showTitleInContent:content exiting:NO duration:duration];
  AnimateStreamWindowFrame(window, start, target, duration, _deferredOverlay == nil);
}

- (NSArray<NSWindow*>*)customWindowsToExitFullScreenForWindow:(NSWindow*)window {
  // Let AppKit choose the restore frame if the display configuration changed.
  if (NSIsEmptyRect(_windowedFrame) || !NSEqualRects(_windowedScreenFrame, window.screen.frame)) {
    return nil;
  }
  return @[window];
}

- (void)window:(NSWindow*)window
    startCustomAnimationToExitFullScreenWithDuration:(NSTimeInterval)duration {
  // Keep fullscreen geometry until the window has shrunk. Otherwise AppKit
  // can constrain an intermediate frame to the desktop's menu bar or Dock.
  const NSRect start = window.frame;
  duration = StreamWindowAnimationDuration(duration);
  _animatingVideo = duration > 0 && !NSEqualRects(start, _windowedFrame);
  if (_animatingVideo)
    _exitingHeader = [self showTitleInContent:window.contentView exiting:YES duration:duration];
  AnimateStreamWindowFrame(window, start, _windowedFrame, duration, _deferredOverlay == nil);
}

- (void)windowWillEnterFullScreen:(NSNotification*)notification {
  // Winit saves isZoomed here. Hiding the Dock first changes visibleFrame
  // and makes the maximized window look like an ordinary window.
  if ([self.backendDelegate respondsToSelector:_cmd])
    [self.backendDelegate windowWillEnterFullScreen:notification];
  [self beginTransition:notification.object entering:YES];
}

- (void)windowWillExitFullScreen:(NSNotification*)notification {
  if ([self.backendDelegate respondsToSelector:_cmd])
    [self.backendDelegate windowWillExitFullScreen:notification];
  [self beginTransition:notification.object entering:NO];
}

- (void)beginTransition:(NSWindow*)window entering:(BOOL)entering {
  NSView* content = window.contentView;
  if (_transitioning || _closing) return;
  _savedRedrawPolicy = content.layerContentsRedrawPolicy;
  _transitioning = YES;
  if (entering && !_holdsFullscreenPresentation) {
    // A session can enter fullscreen before its first resolution request.
    // Capture both restore sizes before hiding the titlebar, menu bar and Dock.
    _windowedContentSize = content.bounds.size;
    _maximizedContentSize = MaximizedStreamContentSize(window);
    _holdsFullscreenPresentation = YES;
    ++fullscreen_streams;
    // Apply before AppKit switches Spaces so the menu bar's rollover area is
    // disabled as well as its drawing.
    const auto base = BasePresentation();
    if ([self immersiveForFullscreenEntry]) SetPresentationOptions(StreamPresentationOptions(base));
  }
  if (self.transitionChanged(true)) {
    // Metal follows the window through native constraints. Winit only needs
    // the final overlay size once the fullscreen controls become visible.
    content.layerContentsRedrawPolicy = NSViewLayerContentsRedrawBeforeViewResize;
    if (content.postsFrameChangedNotifications) {
      _deferredOverlay = content;
      content.postsFrameChangedNotifications = NO;
    }
  } else {
    content.layerContentsRedrawPolicy = NSViewLayerContentsRedrawDuringViewResize;
  }
}

- (void)finishTransition:(NSWindow*)window {
  _animatingVideo = NO;
  [_exitingHeader removeFromSuperview];
  _exitingHeader = nil;
  if (_transitioning) window.contentView.layerContentsRedrawPolicy = _savedRedrawPolicy;
  _transitioning = NO;
  // AppKit posts the accumulated frame change when notifications resume.
  _deferredOverlay.postsFrameChangedNotifications = YES;
  _deferredOverlay = nil;
  self.transitionChanged(false);
}

- (void)miniaturizeWhenReady:(NSWindow*)window deadline:(NSTimeInterval)deadline {
  if (!_minimizedFromFullscreen || window.isMiniaturized) return;
  if (!window.isVisible || _transitioning || (window.styleMask & NSWindowStyleMaskFullScreen)) {
    _minimizedFromFullscreen = NO;
    return;
  }

  NSButton* button = [window standardWindowButton:NSWindowMiniaturizeButton];
  if (!button || button.isEnabled) {
    [window miniaturize:nil];
  } else if (NSProcessInfo.processInfo.systemUptime < deadline) {
    // AppKit can leave the minimize button disabled after the exit notification.
    __weak CrossDeskStreamTransitionDelegate* weakSelf = self;
    __weak NSWindow* weakWindow = window;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 50 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
      NSWindow* target = weakWindow;
      if (target) [weakSelf miniaturizeWhenReady:target deadline:deadline];
    });
  } else {
    _minimizedFromFullscreen = NO;
  }
}

- (void)windowDidEnterFullScreen:(NSNotification*)notification {
  NSWindow* window = notification.object;
  [self finishTransition:window];
  if (!_closing) {
    if (self.immersiveFullscreen && !_topEdgeMonitor) [self monitorFullscreenTopEdge:window];
    const NSSize content = window.contentView.bounds.size;
    const CGFloat scale = window.backingScaleFactor;
    float primaryScale = 1.0f;
    const auto target = crossdesk::MacPrimaryDesktopResolution(primaryScale);
    using crossdesk::get_logger;
    LOG_INFO("macOS fullscreen: content={}x{} scale={} primary target={}x{} scale={}",
             std::lround(content.width * scale), std::lround(content.height * scale),
             scale, target.width, target.height, primaryScale);
  }
  if ([self.backendDelegate respondsToSelector:_cmd])
    [self.backendDelegate windowDidEnterFullScreen:notification];
}

- (void)restoreWindowedPresentation:(NSWindow*)window {
  // Restore the work area before Slint and Winit read the final zoom state.
  [self releaseFullscreenPresentation:window];
  _windowedFrame = NSZeroRect;
  _windowedTitle = nil;
}

- (void)windowDidExitFullScreen:(NSNotification*)notification {
  NSWindow* window = notification.object;
  [self restoreWindowedPresentation:window];
  if ([self.backendDelegate respondsToSelector:_cmd])
    [self.backendDelegate windowDidExitFullScreen:notification];
  // Slint refreshes its window state on resize. Software rendering delivered
  // the last frame change during the animation, while the Dock was hidden.
  // Metal already delivers it when finishTransition resumes notifications.
  if (!_deferredOverlay && window.contentView.postsFrameChangedNotifications)
    [NSNotificationCenter.defaultCenter postNotificationName:NSViewFrameDidChangeNotification
                                                      object:window.contentView];
  [self finishTransition:window];
  if (_minimizedFromFullscreen) {
    const NSTimeInterval deadline = NSProcessInfo.processInfo.systemUptime + 2;
    __weak CrossDeskStreamTransitionDelegate* weakSelf = self;
    __weak NSWindow* weakWindow = window;
    dispatch_async(dispatch_get_main_queue(), ^{
      NSWindow* target = weakWindow;
      if (target) [weakSelf miniaturizeWhenReady:target deadline:deadline];
    });
  }
}

- (void)minimizeFullscreenWindow:(NSWindow*)window {
  if (_transitioning || _minimizedFromFullscreen) return;
  _minimizedFromFullscreen = YES;
  [window toggleFullScreen:nil];
}

- (void)didDeminiaturize:(NSNotification*)notification {
  if (!_minimizedFromFullscreen) return;
  _minimizedFromFullscreen = NO;
  [notification.object toggleFullScreen:nil];
}

- (void)windowDidFailToEnterFullScreen:(NSWindow*)window {
  [self restoreWindowedPresentation:window];
  [self finishTransition:window];
  if ([self.backendDelegate respondsToSelector:_cmd])
    [self.backendDelegate windowDidFailToEnterFullScreen:window];
}

- (void)windowDidFailToExitFullScreen:(NSWindow*)window {
  _minimizedFromFullscreen = NO;
  [self finishTransition:window];
  if ([self.backendDelegate respondsToSelector:_cmd])
    [self.backendDelegate windowDidFailToExitFullScreen:window];
}

- (void)prepareForClose:(NSWindow*)window {
  _closing = YES;
  _minimizedFromFullscreen = NO;
  [self releaseFullscreenPresentation:window];
}

- (void)windowClosing:(NSNotification*)notification {
  [self prepareForClose:notification.object];
}
@end

namespace crossdesk {
namespace {

__weak NSWindow *gallery_window = nil;
NSRect gallery_restore_frame = NSZeroRect;
NSWindowStyleMask gallery_restore_style = NSWindowStyleMaskTitled;
struct FileDialogRequest {
  std::string title;
  std::function<void(std::string)> completion;
  std::string filename;
};
std::shared_ptr<FileDialogRequest> file_dialog_request;
NSSavePanel *file_dialog = nil;
NSOpenPanel *prepared_file_dialog = nil;
uint64_t file_dialog_prepare_generation = 0;

NSOpenPanel *CreateFileDialog() {
  NSOpenPanel *panel = [NSOpenPanel openPanel];
  panel.canChooseFiles = YES;
  panel.canChooseDirectories = NO;
  panel.allowsMultipleSelection = NO;
  panel.resolvesAliases = YES;
  return panel;
}

void SetTitlebarButtonsHidden(NSWindow *window, BOOL hidden) {
  [window standardWindowButton:NSWindowCloseButton].hidden = hidden;
  [window standardWindowButton:NSWindowMiniaturizeButton].hidden = hidden;
  [window standardWindowButton:NSWindowZoomButton].hidden = hidden;
}

void HideMainWindowZoomButton(NSWindow *window) {
  NSButton *button = [window standardWindowButton:NSWindowZoomButton];
  button.target = nil;
  button.action = nil;
  button.enabled = NO;
  button.hidden = YES;
}

void CenterWindowOnScreen(NSWindow *window, NSScreen *screen) {
  if (window == nil || screen == nil) {
    return;
  }
  const NSRect available_frame = screen.visibleFrame;
  const NSRect window_frame = window.frame;
  const NSPoint centered_origin = NSMakePoint(
      NSMidX(available_frame) - NSWidth(window_frame) * 0.5,
      NSMidY(available_frame) - NSHeight(window_frame) * 0.5);
  [window setFrameOrigin:centered_origin];
}

} // namespace

bool StartNativeWindowDrag() {
  @autoreleasepool {
    NSEvent *event = [[NSApplication sharedApplication] currentEvent];
    if (event == nil || event.type != NSEventTypeLeftMouseDown ||
        event.window == nil) {
      return false;
    }

    [event.window performWindowDragWithEvent:event];
    return true;
  }
}

float MainWindowInitialPositionYOffset() {
  @autoreleasepool {
    const NSRect content = NSMakeRect(0, 0, 640, 486);
    const NSRect frame = [NSWindow frameRectForContentRect:content
        styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                  NSWindowStyleMaskMiniaturizable];
    return float(NSMaxY(frame) - NSMaxY(content));
  }
}

bool CenterNativeWindowOnScreen(void *opaque_slint_view) {
  @autoreleasepool {
    NSView *slint_view = (__bridge NSView *)opaque_slint_view;
    NSWindow *window = slint_view.window;
    NSScreen *screen = window.screen ?: NSScreen.mainScreen;
    if (!window || !screen) return false;
    CenterWindowOnScreen(window, screen);
    return true;
  }
}

static NSSize FullscreenContentSize(NSScreen* screen) {
  NSSize size = screen.frame.size;
  if (@available(macOS 12.0, *)) {
    const auto insets = screen.safeAreaInsets;
    size.width -= insets.left + insets.right;
    size.height -= insets.top + insets.bottom;
  }
  return size;
}

DisplayResolution MacPrimaryDesktopResolution(float& scale) {
  @autoreleasepool {
    // AppKit lists the primary display first. mainScreen follows the key window.
    NSScreen *primary = NSScreen.screens.firstObject;
    if (!primary) return {};
    scale = static_cast<float>(primary.backingScaleFactor);
    const NSSize size = FullscreenContentSize(primary);
    return {int(std::lround(size.width * scale)), int(std::lround(size.height * scale))};
  }
}

bool MacStreamViewportModes(void* stream_view, float windowed_titlebar_height, bool logical,
                            std::vector<DisplayResolution>& modes) {
  @autoreleasepool {
    NSView* view = (__bridge NSView*)stream_view;
    NSWindow* window = view.window;
    NSScreen* screen = window.screen;
    if (!screen || window.isMiniaturized || view.inLiveResize) return false;
    auto* delegate = (CrossDeskStreamTransitionDelegate*)
        objc_getAssociatedObject(window, &stream_transition_key);
    if (delegate.transitioning) return false;

    // These are only extra timings for the driver. The actual request uses
    // the video rectangle shared by the renderer and pointer mapping.
    const auto add = [&](NSSize size, CGFloat top) {
      const CGFloat scale = logical ? 1 : window.backingScaleFactor;
      const DisplayResolution mode{int(std::lround(size.width * scale)) & ~1,
                                   int(std::lround((size.height - top) * scale)) & ~1};
      if (ValidVirtualFollowResolution(mode) && (modes.empty() || !(modes.back() == mode)))
        modes.push_back(mode);
    };
    // The requested size already gets a timing. Use the two wire hints for
    // the other sizes so leaving fullscreen can reuse a shared privacy VDD.
    if ((window.styleMask & NSWindowStyleMaskFullScreen) && delegate.windowedContentSize.width > 0) {
      add(delegate.windowedContentSize, windowed_titlebar_height);
      add(delegate.maximizedContentSize, windowed_titlebar_height);
    } else {
      add(FullscreenContentSize(screen), 0);
      add(MaximizedStreamContentSize(window), windowed_titlebar_height);
    }
    return true;
  }
}

void SetMacApplicationTheme(ThemePreference preference) {
  NSAppearance *appearance = nil;  // Inherit system changes by default.
  if (preference == ThemePreference::light)
    appearance = [NSAppearance appearanceNamed:NSAppearanceNameAqua];
  else if (preference == ThemePreference::dark)
    appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
  if (NSApp.appearance != appearance) NSApp.appearance = appearance;
}

bool ConfigureOpaqueWindowChrome(void *opaque_slint_view) {
  @autoreleasepool {
    NSView *slint_view = (__bridge NSView *)opaque_slint_view;
    NSWindow *window = slint_view.window;
    if (window == nil ||
        (window.styleMask & NSWindowStyleMaskTitled) == 0) {
      return false;
    }

    // Winit creates a transparent AppKit backing even when Slint paints an
    // opaque client area. macOS 27 can expose that backing in the titlebar.
    window.styleMask &= ~NSWindowStyleMaskFullSizeContentView;
    window.titlebarAppearsTransparent = YES;
    window.opaque = YES;
    window.backgroundColor = [NSColor colorWithName:nil dynamicProvider:^NSColor *(NSAppearance *appearance) {
      return TitlebarColor(appearance);
    }];
    NSView *frame_view = window.contentView.superview;
    frame_view.needsLayout = YES;
    [frame_view layoutSubtreeIfNeeded];
    return true;
  }
}

bool ConfigureMainWindowChrome(void *opaque_slint_view, bool gallery) {
  @autoreleasepool {
    NSView *slint_view = (__bridge NSView *)opaque_slint_view;
    NSWindow *window = slint_view.window;
    if (window == nil ||
        (window.styleMask & NSWindowStyleMaskTitled) == 0) {
      return false;
    }

    NSButton *zoom_button =
        [window standardWindowButton:NSWindowZoomButton];
    if (zoom_button == nil) return false;
    // Keep the connection/DeskHub and remote-control windows independently
    // switchable even when the user prefers opening documents in tabs.
    window.tabbingMode = NSWindowTabbingModeDisallowed;
    window.excludedFromWindowsMenu = NO;
    if (gallery) gallery_window = window;
    if (gallery && gallery_fullscreen) return true;
    if (gallery)
      window.styleMask |= NSWindowStyleMaskResizable;
    else
      window.styleMask &= ~NSWindowStyleMaskResizable;
    window.collectionBehavior =
        (window.collectionBehavior & ~(NSWindowCollectionBehaviorFullScreenPrimary |
                                       NSWindowCollectionBehaviorFullScreenAuxiliary |
                                       NSWindowCollectionBehaviorFullScreenAllowsTiling)) |
        NSWindowCollectionBehaviorFullScreenNone;

    HideMainWindowZoomButton(window);
    return ConfigureOpaqueWindowChrome(opaque_slint_view);
  }
}

bool SetGalleryWindowFullscreen(bool fullscreen) {
  @autoreleasepool {
    if (!gallery_window) return false;
    if (gallery_fullscreen == fullscreen) return true;
    if (fullscreen) {
      NSScreen *screen = gallery_window.screen ?: NSScreen.mainScreen;
      if (!screen) return false;
      gallery_restore_frame = gallery_window.frame;
      gallery_restore_style = gallery_window.styleMask;
      BasePresentation();
      gallery_fullscreen = true;
      gallery_window.styleMask |= NSWindowStyleMaskFullSizeContentView;
      gallery_window.titleVisibility = NSWindowTitleHidden;
      gallery_window.movable = NO;
      SetTitlebarButtonsHidden(gallery_window, YES);
      ReconcilePresentation();
      // Let the next event-loop frame paint the updated Slint layout. A
      // synchronous draw here exposes stale grid geometry during the resize.
      [gallery_window setFrame:screen.frame display:NO animate:NO];
    } else {
      gallery_fullscreen = false;
      ReconcilePresentation();
      gallery_window.styleMask = gallery_restore_style;
      gallery_window.titleVisibility = NSWindowTitleVisible;
      gallery_window.movable = YES;
      [gallery_window standardWindowButton:NSWindowCloseButton].hidden = NO;
      [gallery_window standardWindowButton:NSWindowMiniaturizeButton].hidden = NO;
      // DeskHub uses its in-app fullscreen action.
      HideMainWindowZoomButton(gallery_window);
      [gallery_window setFrame:gallery_restore_frame display:NO animate:NO];
    }
    gallery_window.contentView.needsDisplay = YES;
    return true;
  }
}
bool IsGalleryWindowFullscreen() { return gallery_fullscreen; }
bool IsGalleryWindowActive() { return gallery_window && [NSApp isActive] && [gallery_window isKeyWindow]; }

void SetMacStreamImmersiveFullscreen(bool enabled) {
  if (immersive_stream_fullscreen == enabled) return;
  immersive_stream_fullscreen = enabled;
  for (NSWindow* window in NSApp.windows) {
    auto* delegate = (CrossDeskStreamTransitionDelegate*)objc_getAssociatedObject(window, &stream_transition_key);
    [delegate updateFullscreenTiling:window];
  }
}

void ReleaseMacStreamFullscreenPresentation(void* opaque_view) {
  NSWindow* window = ((__bridge NSView*)opaque_view).window;
  if (!window) return;
  auto* delegate = (CrossDeskStreamTransitionDelegate*)objc_getAssociatedObject(window, &stream_transition_key);
  [delegate prepareForClose:window];
}

bool MaximizeGalleryWindowWithoutAnimation() {
  @autoreleasepool {
    if (!gallery_window || gallery_fullscreen) return false;
    NSScreen *screen = gallery_window.screen ?: NSScreen.mainScreen;
    if (!screen) return false;
    [gallery_window setFrame:screen.visibleFrame display:YES animate:NO];
    return true;
  }
}

bool IsGalleryWindowMaximized() {
  @autoreleasepool {
    if (!gallery_window || gallery_fullscreen) return false;
    NSScreen *screen = gallery_window.screen;
    if (!screen) return false;
    // isZoomed can report true for a constrained compact window. Only treat
    // the ordinary window as maximized when it fills the usable screen.
    const NSRect frame = gallery_window.frame;
    const NSRect available = screen.visibleFrame;
    return std::abs(frame.origin.x - available.origin.x) < 1 &&
           std::abs(frame.origin.y - available.origin.y) < 1 &&
           std::abs(frame.size.width - available.size.width) < 1 &&
           std::abs(frame.size.height - available.size.height) < 1;
  }
}

bool ConfigureStreamWindowLiveResize(void *opaque_slint_view,
                                     std::function<bool(bool)> transition_changed,
                                     std::function<bool()> request_fullscreen) {
  @autoreleasepool {
    NSView *slint_view = (__bridge NSView *)opaque_slint_view;
    NSWindow *window = slint_view.window;
    NSView *content_view = window.contentView;
    if (content_view == nil) {
      return false;
    }
    // The session title identifies the window in the Window menu. Its visible
    // titlebar is reserved for display tabs, even while host info is in flight.
    window.titleVisibility = NSWindowTitleHidden;

    // Customize the fullscreen animations. Winit still handles native
    // fullscreen state, closing, input and resizing.
    auto* delegate = (CrossDeskStreamTransitionDelegate*)
        objc_getAssociatedObject(window, &stream_transition_key);
    if (!delegate) {
      delegate = [[CrossDeskStreamTransitionDelegate alloc] init];
      [delegate installFullscreenShortcut:std::move(request_fullscreen) forWindow:window];
      objc_setAssociatedObject(window, &stream_transition_key, delegate, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
      NSNotificationCenter* center = NSNotificationCenter.defaultCenter;
      [center addObserver:delegate selector:@selector(recordActivation:)
                     name:NSWindowDidBecomeKeyNotification object:window];
      if (window.isKeyWindow) [delegate recordActivation:nil];
      [center addObserver:delegate selector:@selector(didDeminiaturize:)
                     name:NSWindowDidDeminiaturizeNotification object:window];
      [center addObserver:delegate selector:@selector(windowClosing:)
                     name:NSWindowWillCloseNotification object:window];
    }
    delegate.transitionChanged = ^bool(bool active) { return transition_changed(active); };
    if (window.delegate != delegate) {
      delegate.backendDelegate = window.delegate;
      window.delegate = delegate;
    }

    // During an ordinary edge resize, scale one cached frame and redraw once
    // the new window size has settled.
    window.preservesContentDuringLiveResize = YES;
    content_view.layerContentsRedrawPolicy =
        NSViewLayerContentsRedrawBeforeViewResize;
    content_view.layerContentsPlacement =
        NSViewLayerContentsPlacementScaleProportionallyToFit;
    window.tabbingMode = NSWindowTabbingModeDisallowed;
    window.excludedFromWindowsMenu = NO;
    window.collectionBehavior =
        (window.collectionBehavior & ~(NSWindowCollectionBehaviorFullScreenAuxiliary |
                                       NSWindowCollectionBehaviorFullScreenNone)) |
        NSWindowCollectionBehaviorFullScreenPrimary;
    [delegate updateFullscreenTiling:window];
    content_view.needsDisplay = YES;
    return true;
  }
}

bool IsStreamWindowFullscreenTransitioning(void* opaque_view) {
  NSView* view = (__bridge NSView*)opaque_view;
  auto* delegate = (CrossDeskStreamTransitionDelegate*)
      objc_getAssociatedObject(view.window, &stream_transition_key);
  return delegate.transitioning;
}

bool IsStreamWindowFullscreenKeyDown(void* opaque_view) {
  NSView* view = (__bridge NSView*)opaque_view;
  auto* delegate = (CrossDeskStreamTransitionDelegate*)objc_getAssociatedObject(view.window, &stream_transition_key);
  return delegate.fullscreenKeyDown;
}

float StreamWindowVideoTransitionInset(void* opaque_view, float width, float height,
                                      bool* transitioning) {
  NSView* view = (__bridge NSView*)opaque_view;
  auto* delegate = (CrossDeskStreamTransitionDelegate*)
      objc_getAssociatedObject(view.window, &stream_transition_key);
  if (transitioning) *transitioning = delegate.animatingVideo;
  return [delegate videoInsetForContentSize:NSMakeSize(width, height) inWindow:view.window];
}

int MacWindowShortcut(int fallback) {
  // The window text may already contain an Option character. Resolve the
  // original letter and modifiers from the same event as the session hook.
  NSEvent* event = NSApp.currentEvent;
  if (event.type != NSEventTypeKeyDown && event.type != NSEventTypeKeyUp) return fallback;
  int vk = fallback > 0 ? fallback & shortcuts::kKeyMask : 0;
  NSString* plain = [event charactersByApplyingModifiers:0];
  if (plain.length == 1) {
    const auto c = [plain characterAtIndex:0];
    if (c >= 'a' && c <= 'z') vk = c - 'a' + 'A';
    if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) vk = c;
  }
  if (!vk || !event.CGEvent) return fallback;
  return MacFullscreenShortcut::Chord(vk, event.CGEvent);
}

bool IsMacCrossDeskKeyboardEvent() {
  NSEvent* event = NSApp.currentEvent;
  if (!event || (event.type != NSEventTypeKeyDown &&
                 event.type != NSEventTypeKeyUp &&
                 event.type != NSEventTypeFlagsChanged)) return false;
  CGEventRef key = event.CGEvent;
  if (!key || CGEventGetIntegerValueField(key, kCGEventSourceUnixProcessID) !=
                  getpid()) return false;
  const auto marker = CGEventGetIntegerValueField(key, kCGEventSourceUserData);
  return marker == kCrossDeskInjectedEvent;
}

bool IsStreamWindowActive(void *opaque_slint_view) {
  NSView *view = (__bridge NSView *)opaque_slint_view;
  return [NSApp isActive] && view.window.isKeyWindow;
}

bool IsMacStreamKeyboardTarget(void* slint_view) {
  NSWindow* window = ((__bridge NSView*)slint_view).window;
  if (!NSApp.isActive || !window.isKeyWindow) return false;
  const NSPoint mouse = NSEvent.mouseLocation;
  return NSPointInRect(mouse, window.frame) &&
      [NSWindow windowNumberAtPoint:mouse belowWindowWithWindowNumber:0] == window.windowNumber;
}

std::uint64_t StreamWindowActivationOrder(void* opaque_view) {
  NSView* view = (__bridge NSView*)opaque_view;
  auto* delegate = (CrossDeskStreamTransitionDelegate*)
      objc_getAssociatedObject(view.window, &stream_transition_key);
  return delegate.activationOrder;
}

static bool PointInStreamView(NSView* view, NSPoint position, float& x, float& y) {
  const NSPoint local = [view convertPoint:position fromView:nil];
  const NSRect bounds = view.bounds;
  if (!NSPointInRect(local, bounds)) return false;
  x = local.x - NSMinX(bounds);
  y = view.isFlipped ? local.y - NSMinY(bounds) : NSMaxY(bounds) - local.y;
  return true;
}

bool MacFileDragScreenPoint(void* slint_view, float x, float y, int& screen_x, int& screen_y) {
  NSView* view = (__bridge NSView*)slint_view;
  if (!view.window || !NSScreen.screens.count) return false;
  const auto bounds = view.bounds;
  NSPoint local = NSMakePoint(NSMinX(bounds) + x, view.isFlipped ? NSMinY(bounds) + y : NSMaxY(bounds) - y);
  NSPoint screen = x == -1 && y == -1 ? NSEvent.mouseLocation
      : [view.window convertPointToScreen:[view convertPoint:local toView:nil]];
  screen_x = std::floor(screen.x);
  screen_y = std::floor(NSMaxY(NSScreen.screens.firstObject.frame) - screen.y);
  return true;
}

std::int64_t MacDisplayDragWindow(int screen_x, int screen_y, bool& external) {
  if (!NSScreen.screens.count) return 0;
  const NSPoint screen = NSMakePoint(screen_x, NSMaxY(NSScreen.screens.firstObject.frame) - screen_y);
  const NSInteger top = [NSWindow windowNumberAtPoint:screen belowWindowWithWindowNumber:0];
  external = top > 0 && ![NSApp windowWithWindowNumber:top];
  return top;
}

bool MacDisplayDragPosition(void* slint_view, std::int64_t window_number,
                            int screen_x, int screen_y, float& x, float& y) {
  NSView* view = (__bridge NSView*)slint_view;
  if (window_number <= 0 || view.window.windowNumber != window_number) return false;
  const NSPoint screen = NSMakePoint(screen_x, NSMaxY(NSScreen.screens.firstObject.frame) - screen_y);
  return PointInStreamView(view, [view.window convertPointFromScreen:screen], x, y);
}

bool MacFileDropPosition(void* slint_view, float& x, float& y) {
  NSView* view = (__bridge NSView*)slint_view;
  if (!view.window) return false;
  auto* delegate = (CrossDeskStreamTransitionDelegate*)
      objc_getAssociatedObject(view.window, &stream_transition_key);
  const NSPoint position = delegate.hasFileDropLocation ? delegate.fileDropLocation
                                                      : view.window.mouseLocationOutsideOfEventStream;
  return PointInStreamView(view, position, x, y);
}

bool GetMacStreamPointerPosition(void* slint_view, float& x, float& y) {
  NSView* view = (__bridge NSView*)slint_view;
  return view.window && PointInStreamView(view, view.window.mouseLocationOutsideOfEventStream, x, y);
}

static bool PlaceMacStreamPointer(void* slint_view, CGFloat x, CGFloat y, bool edge_exit) {
  @autoreleasepool {
    NSView *view = (__bridge NSView *)slint_view;
    NSWindow *window = view.window;
    if (!window || !IsStreamWindowActive(slint_view) || !std::isfinite(x) || !std::isfinite(y))
      return false;
    NSPoint current = [view convertPoint:window.mouseLocationOutsideOfEventStream fromView:nil];
    if (!NSPointInRect(current, view.bounds) ||
        [NSWindow windowNumberAtPoint:NSEvent.mouseLocation belowWindowWithWindowNumber:0]
            != window.windowNumber) return false;
    const CGFloat scale = window.backingScaleFactor;
    NSRect bounds = view.bounds;
    if (NSIsEmptyRect(bounds) || scale <= 0) return false;
    if (!edge_exit) {
      x = std::clamp<CGFloat>(x, 0, std::max<CGFloat>(0, NSWidth(bounds) - 1 / scale));
      y = std::clamp<CGFloat>(y, 0, std::max<CGFloat>(0, NSHeight(bounds) - 1 / scale));
    }
    NSPoint local = NSMakePoint(NSMinX(bounds) + x,
        view.isFlipped ? NSMinY(bounds) + y : NSMaxY(bounds) - y);
    NSPoint client = [view convertPoint:local toView:nil];
    NSPoint screen = [window convertPointToScreen:client];
    NSArray<NSScreen*>* screens = NSScreen.screens;
    if (edge_exit) {
      bool on_display = false;
      for (NSScreen* display in screens) {
        if (NSPointInRect(screen, display.frame)) {
          on_display = true;
          break;
        }
      }
      if (!on_display) return false;
    } else if ([NSWindow windowNumberAtPoint:screen belowWindowWithWindowNumber:0] != window.windowNumber) {
      return false;
    }
    NSScreen *primary = screens.firstObject;
    if (!primary) return false;
    const CGPoint target = CGPointMake(screen.x, NSMaxY(primary.frame) - screen.y);
    if (CGWarpMouseCursorPosition(target) != kCGErrorSuccess) return false;
    if (edge_exit) return true;
    // Quartz warps do not post a mouse event. Feed AppKit a move so hover and
    // the next button event use the new location even if the mouse stays still.
    NSEvent *move = [NSEvent mouseEventWithType:NSEventTypeMouseMoved location:client
        modifierFlags:NSEvent.modifierFlags timestamp:NSProcessInfo.processInfo.systemUptime
        windowNumber:window.windowNumber context:nil eventNumber:0 clickCount:0 pressure:0];
    [NSApp postEvent:move atStart:YES];
    return true;
  }
}

bool PlaceMacStreamControlPointer(void* slint_view, float x, float y) {
  return PlaceMacStreamPointer(slint_view, x, y, false);
}

bool PlaceMacStreamEdgePointer(void* slint_view, float x, float y) {
  return PlaceMacStreamPointer(slint_view, x, y, true);
}

bool IsStreamWindowFullscreen(void *opaque_slint_view) {
  NSView *view = (__bridge NSView *)opaque_slint_view;
  return (view.window.styleMask & NSWindowStyleMaskFullScreen) != 0;
}

void MinimizeMacStreamWindow(void* slint_view) {
  NSWindow* window = ((__bridge NSView*)slint_view).window;
  if (window.styleMask & NSWindowStyleMaskFullScreen) {
    auto* delegate = (CrossDeskStreamTransitionDelegate*)
        objc_getAssociatedObject(window, &stream_transition_key);
    [delegate minimizeFullscreenWindow:window];
  } else {
    [window miniaturize:nil];
  }
}

void ShowFileTransferNotification(void* slint_view,
                                  const std::function<void()>& show) {
  @autoreleasepool {
    NSWindow *previous_key = NSApp.keyWindow;
    NSView *view = (__bridge NSView *)slint_view;
    NSWindow *notification = view.window;
    notification.excludedFromWindowsMenu = YES;
    notification.hidesOnDeactivate = NO;
    notification.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces |
        NSWindowCollectionBehaviorFullScreenAuxiliary |
        NSWindowCollectionBehaviorIgnoresCycle;
    show();
    // Winit's show path calls makeKeyAndOrderFront even for frameless windows.
    // Restore the input owner synchronously before the next event-loop turn.
    if (notification.isKeyWindow) {
      if (previous_key && previous_key != notification) [previous_key makeKeyWindow];
      else [notification resignKeyWindow];
    }
  }
}

void PrepareNativeFileDialog() {
  const auto generation = ++file_dialog_prepare_generation;
  // Creating NSOpenPanel initializes the system file browser and can take
  // hundreds of milliseconds. Do that once after the main window is visible,
  // without showing a panel, changing focus, or blocking the initial frame.
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC),
      dispatch_get_main_queue(), ^{
        if (generation != file_dialog_prepare_generation ||
            file_dialog_request || prepared_file_dialog) return;
        NSOpenPanel *panel = CreateFileDialog();
        if (generation == file_dialog_prepare_generation &&
            !file_dialog_request && !prepared_file_dialog)
          prepared_file_dialog = panel;
      });
}

void OpenNativeFileDialog(const std::string& title,
                          std::function<void(std::string)> completion) {
  if (file_dialog_request) {
    completion({});
    return;
  }
  const auto request = std::make_shared<FileDialogRequest>(
      FileDialogRequest{title, std::move(completion)});
  file_dialog_request = request;
  // Leave the current Slint callback before AppKit creates or shows the panel.
  // runModal would let display-link callbacks reenter Slint's timer dispatch.
  dispatch_async(dispatch_get_main_queue(), ^{
    if (file_dialog_request != request) return;
    NSOpenPanel *panel = prepared_file_dialog ?: CreateFileDialog();
    prepared_file_dialog = nil;
    file_dialog = panel;

    NSString *prompt =
        [[NSString alloc] initWithBytes:request->title.data()
                                 length:request->title.size()
                               encoding:NSUTF8StringEncoding];
    panel.title = prompt ?: @"";
    panel.message = prompt ?: @"";

    // tinyfiledialogs uses an external osascript process on macOS, so its
    // chooser can appear without becoming the active window. Keep the picker
    // inside CrossDesk and explicitly activate both the app and panel.
    [NSApp activateIgnoringOtherApps:YES];
    NSWindow *owner = NSApp.keyWindow ?: NSApp.mainWindow;
    if (owner != nil) {
      [owner makeKeyAndOrderFront:nil];
    }
    NSScreen *target_screen = owner.screen ?: NSScreen.mainScreen;
    CenterWindowOnScreen(panel, target_screen);
    __weak NSOpenPanel *weak_panel = panel;
    [panel beginWithCompletionHandler:^(NSModalResponse result) {
      // Cancellation can complete a request before AppKit calls this block.
      if (file_dialog_request != request) return;
      NSOpenPanel *finished_panel = weak_panel;
      const char *selected = result == NSModalResponseOK
          ? finished_panel.URL.fileSystemRepresentation : nullptr;
      const std::string path = selected ? selected : "";
      [finished_panel orderOut:nil];
      file_dialog = nil;
      // AppKit has returned the panel to its configuration phase. Keep the
      // browser alive for the next selection instead of rebuilding it.
      prepared_file_dialog = finished_panel;
      file_dialog_request.reset();
      auto finished = std::move(request->completion);
      finished(path);
    }];
    if (file_dialog_request == request) [panel makeKeyAndOrderFront:nil];
  });
}

void SaveNativeFileDialog(const std::string& title, const std::string& filename,
                          std::function<void(std::string)> completion) {
  if (file_dialog_request) { completion({}); return; }
  const auto request = std::make_shared<FileDialogRequest>(
      FileDialogRequest{title, std::move(completion), filename});
  file_dialog_request = request;
  dispatch_async(dispatch_get_main_queue(), ^{
    if (file_dialog_request != request) return;
    NSSavePanel *panel = [NSSavePanel savePanel];
    file_dialog = panel;
    panel.title = [NSString stringWithUTF8String:request->title.c_str()];
    panel.nameFieldStringValue = [NSString stringWithUTF8String:request->filename.c_str()];
    panel.allowedContentTypes = @[UTTypeZIP];
    panel.allowsOtherFileTypes = NO;
    panel.canCreateDirectories = YES;
    [NSApp activateIgnoringOtherApps:YES];
    NSWindow *owner = NSApp.keyWindow ?: NSApp.mainWindow;
    CenterWindowOnScreen(panel, owner.screen ?: NSScreen.mainScreen);
    __weak NSSavePanel *weak_panel = panel;
    [panel beginWithCompletionHandler:^(NSModalResponse result) {
      if (file_dialog_request != request) return;
      NSSavePanel *finished_panel = weak_panel;
      const char *selected = result == NSModalResponseOK
          ? finished_panel.URL.fileSystemRepresentation : nullptr;
      const std::string path = selected ? selected : "";
      [finished_panel orderOut:nil];
      file_dialog = nil;
      file_dialog_request.reset();
      auto finished = std::move(request->completion);
      finished(path);
    }];
    if (file_dialog_request == request) [panel makeKeyAndOrderFront:nil];
  });
}

void CancelNativeFileDialog() {
  ++file_dialog_prepare_generation;
  prepared_file_dialog = nil;
  const auto request = std::move(file_dialog_request);
  if (!request) return;
  NSSavePanel *panel = file_dialog;
  file_dialog = nil;
  [panel cancel:nil];
  [panel orderOut:nil];
  auto finished = std::move(request->completion);
  finished({});
}

} // namespace crossdesk
