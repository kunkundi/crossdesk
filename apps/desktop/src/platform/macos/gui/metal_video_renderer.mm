#include "platform/macos/gui/metal_video_renderer.h"
#include "platform/macos/gui/fullscreen_video_layout.h"
#include "platform/macos/gui/window_colors.h"

#import <AppKit/AppKit.h>
#import <CoreVideo/CVMetalTextureCache.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAAnimation.h>
#import <QuartzCore/CABase.h>
#import <QuartzCore/CAMediaTimingFunction.h>
#import <QuartzCore/CAMetalLayer.h>
#import <QuartzCore/CATransaction.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <utility>

#include "platform/window_drag.h"
#include "rd_log.h"

// Input belongs to the Slint surface and the native window frame.
@interface CrossDeskDecorationView : NSView
@end

@implementation CrossDeskDecorationView
- (NSView*)hitTest:(NSPoint)point {
  return nil;
}
@end

@interface CrossDeskMetalVideoView : CrossDeskDecorationView
@property(nonatomic, readonly) CAMetalLayer* surface;
@property(nonatomic, copy) void (^viewportChanged)(void);
- (NSSize)updateViewport;
@end

// NSButton normally runs a private tracking loop and only sends a click.
// Forward the complete gesture, retaining the button action for accessibility.
@interface CrossDeskTabButton : NSButton {
 @public
  crossdesk::MacTabPointer pointer;
}
@end

@implementation CrossDeskTabButton {
  BOOL _trackingTab;
}

- (BOOL)mouseDownCanMoveWindow { return NO; }

- (BOOL)sendTabEvent:(crossdesk::MacTabEvent)kind event:(NSEvent*)event {
  const NSPoint point = [self convertPoint:event.locationInWindow fromView:nil];
  // A drop can replace the titlebar and its buttons.
  auto notify = pointer;
  return notify && notify(static_cast<int>(self.tag), kind, point.x, point.y,
                          NSPointInRect(point, self.bounds));
}

- (void)mouseDown:(NSEvent*)event {
  if (!pointer) {
    [super mouseDown:event];
    return;
  }
  _trackingTab = YES;
  [self sendTabEvent:crossdesk::MacTabEvent::Down event:event];
}

- (void)mouseDragged:(NSEvent*)event {
  if (!_trackingTab) return;
  if ([self sendTabEvent:crossdesk::MacTabEvent::Move event:event]) [NSCursor.closedHandCursor set];
}

- (void)mouseUp:(NSEvent*)event {
  if (!_trackingTab) return;
  _trackingTab = NO;
  [NSCursor.arrowCursor set];
  [self sendTabEvent:crossdesk::MacTabEvent::Up event:event];
}

- (void)viewWillMoveToWindow:(NSWindow*)window {
  if (!window && _trackingTab) {
    _trackingTab = NO;
    [NSCursor.arrowCursor set];
    if (pointer) pointer(static_cast<int>(self.tag), crossdesk::MacTabEvent::Cancel, 0, 0, false);
  }
  [super viewWillMoveToWindow:window];
}

@end

@interface CrossDeskDisplayTab : NSView
@property(nonatomic, strong) NSButton* selectorButton;
@property(nonatomic, strong) NSButton* openButton;
@property(nonatomic, strong) NSView* separator;
+ (NSFont*)labelFontForSelection:(BOOL)selected;
+ (NSImage*)openIcon;
- (void)layoutInStripOfHeight:(CGFloat)height;
@end

@implementation CrossDeskDisplayTab

+ (NSFont*)labelFontForSelection:(BOOL)selected {
  return [NSFont systemFontOfSize:12.5 weight:selected ? NSFontWeightMedium : NSFontWeightRegular];
}

+ (NSImage*)openIcon {
  // Use the same 16-unit path and 14-point image as Slint's DisplayTabs.
  NSImage* image = [NSImage imageWithSize:NSMakeSize(14, 14) flipped:YES drawingHandler:^BOOL(NSRect rect) {
    CGContextRef context = NSGraphicsContext.currentContext.CGContext;
    CGContextScaleCTM(context, NSWidth(rect) / 16, NSHeight(rect) / 16);
    const CGPoint arrow[] = {{9, 2}, {14, 2}, {14, 7}};
    const CGPoint shaft[] = {{14, 2}, {7, 9}};
    const CGPoint box[] = {{7, 4}, {3, 4}, {3, 13}, {12, 13}, {12, 9}};
    CGContextAddLines(context, arrow, std::size(arrow));
    CGContextAddLines(context, shaft, std::size(shaft));
    CGContextAddLines(context, box, std::size(box));
    CGContextSetLineWidth(context, 1.2 * 16 / 14);
    CGContextStrokePath(context);
    return YES;
  }];
  [image setTemplate:YES];
  return image;
}

- (void)layoutInStripOfHeight:(CGFloat)height {
  // Allow for compact titlebars while keeping the text and hit areas centered.
  const CGFloat tabHeight = std::min(height, std::clamp<CGFloat>(height - 6, 20, 29));
  NSRect frame = self.frame;
  frame.origin.y = (height - tabHeight) / 2;
  frame.size.height = tabHeight;
  self.frame = frame;
  _selectorButton.frame = self.bounds;
  _openButton.frame = NSMakeRect(NSWidth(frame) - 26, 0, 24, tabHeight);
  _separator.frame = NSMakeRect(NSMinX(frame) - 2, (height - 14) / 2, 1, 14);
}

@end

@interface CrossDeskStreamTitleView : NSView
@property(nonatomic, copy) BOOL (^windowLayoutHandler)(NSWindow* window);
@property(nonatomic, copy) void (^surfaceInvalidationHandler)(void);
@property(nonatomic, copy) void (^resizeVideoHandler)(NSWindow*);
@property(nonatomic) BOOL windowLayoutPending;
- (instancetype)initWithWindow:(NSWindow*)window;
- (crossdesk::MacMetalVideoRenderer::DisplayTabHover)hoveredDisplayTab;
- (void)setSelectedDisplay:(int)selected animated:(BOOL)animated;
- (void)setCreateDisplayLabel:(NSString*)label action:(std::function<void()>)create;
- (void)addDetachedFullscreenButton:(NSString*)label;
- (void)setDisplays:(const std::vector<std::string>&)labels fullNames:(const std::vector<std::string>&)fullNames selected:(int)selected
          canOpen:(BOOL)canOpen openLabel:(const std::string&)openLabel openHelp:(const std::string&)openHelp
          activate:(std::function<void(int, bool)>)activate pointer:(crossdesk::MacTabPointer)pointer;
@end

@implementation CrossDeskMetalVideoView

- (instancetype)initWithFrame:(NSRect)frame {
  self = [super initWithFrame:frame];
  if (self) {
    self.wantsLayer = YES;
    self.layer.backgroundColor = NSColor.blackColor.CGColor;
    self.layer.masksToBounds = YES;
    _surface = [CAMetalLayer layer];
    _surface.contentsGravity = kCAGravityResizeAspect;
    [self.layer addSublayer:_surface];
  }
  return self;
}

- (void)layout {
  [super layout];
  [self updateViewport];
}

- (NSSize)updateViewport {
  const NSSize content = self.window.contentView.bounds.size;
  bool transitioning = false;
  const CGFloat inset = crossdesk::StreamWindowVideoTransitionInset(
      (__bridge void*)self, content.width, content.height, &transitioning);
  NSRect viewport = self.bounds;
  viewport.size.height = std::max<CGFloat>(1, NSHeight(viewport) - inset);
  if (!NSEqualRects(_surface.frame, viewport)) {
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    _surface.frame = viewport;
    [CATransaction commit];
    if (self.viewportChanged) self.viewportChanged();
  }
  // Use one raster size throughout the zoom, including when no new video arrives.
  return transitioning && self.window.screen ? self.window.screen.frame.size : viewport.size;
}

- (BOOL)isOpaque {
  return YES;
}

@end

@implementation CrossDeskStreamTitleView {
  NSScrollView* _displayTabs;
  NSMutableArray<CrossDeskDisplayTab*>* _displayGroups;
  int _selectedDisplay;
  NSInteger _hoveredDisplay;
  std::function<void(int, bool)> _activateDisplay;
  NSView* _titlebarBackground;
  NSButton* _detachedFullscreenButton;
  NSButton* _createDisplayButton;
  std::function<void()> _createDisplay;
  __weak NSWindow* _streamWindow;
}

- (instancetype)initWithWindow:(NSWindow*)window {
  self = [super initWithFrame:NSMakeRect(0, 0, 1, 28)];
  if (self != nil) {
    // Keep the fill inside the titlebar. AppKit can expose the window
    // backing behind the floating controls while it composites two Space sizes.
    NSView* content = window.contentView;
    NSView* frame = content.superview;
    _titlebarBackground = [[CrossDeskDecorationView alloc] initWithFrame:NSZeroRect];
    _titlebarBackground.wantsLayer = YES;
    _titlebarBackground.layer.backgroundColor = crossdesk::TitlebarColor(window.effectiveAppearance).CGColor;
    _titlebarBackground.translatesAutoresizingMaskIntoConstraints = NO;
    _titlebarBackground.alphaValue =
        (window.styleMask & NSWindowStyleMaskFullScreen) ? 0 : 1;
    [frame addSubview:_titlebarBackground positioned:NSWindowBelow relativeTo:nil];
    [NSLayoutConstraint activateConstraints:@[
        [_titlebarBackground.leadingAnchor constraintEqualToAnchor:frame.leadingAnchor],
        [_titlebarBackground.trailingAnchor constraintEqualToAnchor:frame.trailingAnchor],
        [_titlebarBackground.topAnchor constraintEqualToAnchor:frame.topAnchor],
        [_titlebarBackground.bottomAnchor constraintEqualToAnchor:content.topAnchor],
    ]];

    // AppKit can move the title accessory to a toolbar window in fullscreen.
    // Keep observing the window that owns the video surface.
    _streamWindow = window;
    self.windowLayoutPending = YES;
    NSNotificationCenter* center = NSNotificationCenter.defaultCenter;
    [center addObserver:self selector:@selector(windowDidResize:)
                   name:NSWindowDidResizeNotification object:window];
    [center addObserver:self selector:@selector(windowDidUpdate:)
                   name:NSWindowDidUpdateNotification object:window];
    [center addObserver:self selector:@selector(windowBackingPropertiesChanged:)
                   name:NSWindowDidChangeBackingPropertiesNotification object:window];
    [center addObserver:self selector:@selector(windowDidToggleFullscreen:)
                   name:NSWindowDidEnterFullScreenNotification object:window];
    [center addObserver:self selector:@selector(windowWillExitFullscreen:)
                   name:NSWindowWillExitFullScreenNotification object:window];
    [center addObserver:self selector:@selector(windowDidToggleFullscreen:)
                   name:NSWindowDidExitFullScreenNotification object:window];
  }
  return self;
}

- (void)layoutDisplayTabs {
  NSRect tabs = self.bounds;
  if (_createDisplayButton) {
    tabs.size.width = std::max<CGFloat>(0, NSWidth(tabs) - 28);
    _createDisplayButton.frame = NSMakeRect(NSMaxX(tabs), (NSHeight(tabs) - 24) / 2, 24, 24);
  }
  _displayTabs.frame = tabs;
  if (_displayGroups.count < 2) return;
  // AppKit can resize the accessory independently of the stream window.
  // A shorter document in this unflipped scroll view sits at the bottom.
  NSView* strip = _displayTabs.documentView;
  const CGFloat height = NSHeight(self.bounds);
  if (NSHeight(strip.frame) == height) return;
  [strip setFrameSize:NSMakeSize(NSWidth(strip.frame), height)];
  for (CrossDeskDisplayTab* group in _displayGroups) [group layoutInStripOfHeight:height];
}

- (void)resizeSubviewsWithOldSize:(NSSize)oldSize {
  [super resizeSubviewsWithOldSize:oldSize];
  [self layoutDisplayTabs];
}

- (void)sizeTitleContent {
  const CGFloat width = _displayTabs
      ? std::min(NSWidth(_displayTabs.documentView.frame) + (_createDisplayButton ? 28 : 0), std::max<CGFloat>(140, NSWidth(_streamWindow.frame) - 140))
      : 1;
  if (NSWidth(self.frame) != width) [self setFrameSize:NSMakeSize(width, NSHeight(self.frame))];
  [self layoutDisplayTabs];
}

- (NSView*)hitTest:(NSPoint)point {
  NSView* hit = [super hitTest:point];
  NSClipView* clip = _displayTabs.contentView;
  // The titlebar's scroll view can claim clicks on its document after the
  // remote display list arrives. Let the visible button track the click.
  if (clip && (hit == _displayTabs || hit == clip)) {
    NSPoint inClip = [clip convertPoint:point fromView:self.superview];
    if (NSPointInRect(inClip, clip.bounds)) {
      NSView* tab = [_displayTabs.documentView hitTest:inClip];
      if ([tab isKindOfClass:NSButton.class]) return tab;
    }
  }
  return hit;
}

- (void)selectDisplay:(NSButton*)button {
  if (_activateDisplay) _activateDisplay(static_cast<int>(button.tag), false);
}

- (void)openDisplay:(NSButton*)button {
  if (button.enabled && _activateDisplay) _activateDisplay(static_cast<int>(button.tag), true);
}

- (void)createDisplay:(NSButton*)button {
  if (_createDisplay) _createDisplay();
}

- (void)setCreateDisplayLabel:(NSString*)label action:(std::function<void()>)create {
  [_createDisplayButton removeFromSuperview];
  _createDisplayButton = nil;
  _createDisplay = std::move(create);
  if (label.length) {
    NSButton* button = [NSButton buttonWithTitle:@"+" target:self action:@selector(createDisplay:)];
    button.bordered = NO;
    button.toolTip = label;
    button.accessibilityLabel = label;
    button.font = [NSFont systemFontOfSize:18 weight:NSFontWeightMedium];
    if (@available(macOS 11.0, *)) {
      button.image = [NSImage imageWithSystemSymbolName:@"plus" accessibilityDescription:label];
      button.imagePosition = NSImageOnly;
    }
    _createDisplayButton = button;
    [self addSubview:button];
  }
  [self sizeTitleContent];
}

- (void)addDetachedFullscreenButton:(NSString*)label {
  NSView* strip = _displayTabs.documentView;
  CGFloat x = NSWidth(strip.frame);
  NSButton* button = [NSButton buttonWithTitle:@"⛶" target:_streamWindow action:@selector(toggleFullScreen:)];
  button.bordered = NO;
  button.toolTip = label;
  button.accessibilityLabel = label;
  if (@available(macOS 11.0, *)) {
    button.image = [NSImage imageWithSystemSymbolName:@"arrow.up.left.and.arrow.down.right"
                             accessibilityDescription:label];
    button.imagePosition = NSImageOnly;
  }
  button.frame = NSMakeRect(x, 1, 24, 25);
  button.hidden = (_streamWindow.styleMask & NSWindowStyleMaskFullScreen) != 0;
  [strip addSubview:button];
  _detachedFullscreenButton = button;
  [strip setFrameSize:NSMakeSize(NSMaxX(button.frame) + 4, NSHeight(strip.frame))];
  [self sizeTitleContent];
}

- (NSButton*)displayButtonUnderPointer:(NSPoint*)screen {
  NSWindow* window = self.window;
  if (!_displayTabs || !window.isVisible || self.isHiddenOrHasHiddenAncestor) return nil;
  NSPoint point = window.mouseLocationOutsideOfEventStream;
  if (!NSPointInRect([self convertPoint:point fromView:nil], self.visibleRect)) return nil;
  NSView* hit = [self hitTest:[self.superview convertPoint:point fromView:nil]];
  if (![hit isKindOfClass:NSButton.class]) return nil;
  NSButton* button = (NSButton*)hit;
  if (button.target != self || button == _createDisplayButton) return nil;
  *screen = [window convertPointToScreen:point];
  return [NSWindow windowNumberAtPoint:*screen belowWindowWithWindowNumber:0] == window.windowNumber ? button : nil;
}

- (crossdesk::MacMetalVideoRenderer::DisplayTabHover)hoveredDisplayTab {
  NSPoint screen = NSZeroPoint;
  NSButton* button = [self displayButtonUnderPointer:&screen];
  const NSInteger hovered = button ? button.tag : -1;
  if (hovered != _hoveredDisplay && _displayGroups.count > 1) {
    _hoveredDisplay = hovered;
    [self setSelectedDisplay:_selectedDisplay animated:YES];
  }
  if (!button) return {};

  // The fullscreen titlebar can belong to a different AppKit window.
  NSWindow* window = self.window;
  NSRect title = [window convertRectToScreen:[self convertRect:self.bounds toView:nil]];
  NSView* content = _streamWindow.contentView;
  NSRect surface = [_streamWindow convertRectToScreen:[content convertRect:content.bounds toView:nil]];
  return {static_cast<float>(screen.x - NSMinX(surface)),
          static_cast<float>(std::max<CGFloat>(0, NSMaxY(surface) - NSMinY(title))),
          button.action == @selector(selectDisplay:) ? static_cast<int>(button.tag) : -1};
}

- (void)setSelectedDisplay:(int)selected animated:(BOOL)animated {
  _selectedDisplay = selected;
  NSAppearance* appearance = _streamWindow.effectiveAppearance;
  const bool multiple = _displayGroups.count > 1;
  const bool dark = crossdesk::IsDarkTitlebar(appearance);
  NSColor* background = multiple ? crossdesk::TitlebarRGB(dark ? 0x1d1f24 : 0xedf0f5)
                                 : crossdesk::TitlebarColor(appearance);
  NSColor* active = multiple ? crossdesk::TitlebarRGB(dark ? 0x363b46 : 0xffffff)
                             : crossdesk::TitlebarColor(appearance, true);
  NSColor* hover = crossdesk::TitlebarRGB(dark ? 0x2b2e36 : 0xe0e5ed);
  const BOOL fade = animated && !NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion;
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  _titlebarBackground.layer.backgroundColor = background.CGColor;
  for (CrossDeskDisplayTab* group in _displayGroups) {
    NSButton* tab = group.selectorButton;
    const bool current = tab.tag == selected;
    const bool hovered = multiple && tab.tag == _hoveredDisplay;
    group.separator.hidden = current || hovered || tab.tag - 1 == selected || tab.tag - 1 == _hoveredDisplay;
    CALayer* layer = group.layer;
    NSColor* fill = current ? active : hovered ? hover : background;
    if (animated && layer.backgroundColor && CGColorEqualToColor(layer.backgroundColor, fill.CGColor)) continue;
    if (multiple) {
      NSColor* text = current ? crossdesk::TitlebarRGB(dark ? 0xf0f4ff : 0x172236)
                              : crossdesk::TitlebarRGB(dark ? 0xc1c6d0 : 0x48515f);
      group.separator.layer.backgroundColor = [text colorWithAlphaComponent:0.18].CGColor;
      tab.font = [CrossDeskDisplayTab labelFontForSelection:current];
      tab.attributedTitle = [[NSAttributedString alloc] initWithString:tab.title attributes:@{
        NSFontAttributeName: tab.font, NSForegroundColorAttributeName: text
      }];
      NSButton* open = group.openButton;
      // Transparent buttons still track clicks and can reveal their own tooltip.
      open.transparent = !current && !hovered && !NSApp.fullKeyboardAccessEnabled;
      NSColor* icon = current ? crossdesk::TitlebarRGB(dark ? 0xaec6ee : 0x537be0) : text;
      open.contentTintColor = open.enabled ? icon : [icon colorWithAlphaComponent:0.55];
      layer.borderWidth = current ? 1 : 0;
      layer.borderColor = [NSColor colorWithWhite:dark ? 1 : 0 alpha:0.065].CGColor;
    }
    if (fade && layer.backgroundColor) {
      CABasicAnimation* animation = [CABasicAnimation animationWithKeyPath:@"backgroundColor"];
      animation.fromValue = (__bridge id)(layer.presentationLayer.backgroundColor ?: layer.backgroundColor);
      animation.toValue = (__bridge id)fill.CGColor;
      animation.duration = 0.14;
      animation.timingFunction = [CAMediaTimingFunction functionWithName:kCAMediaTimingFunctionEaseOut];
      [layer addAnimation:animation forKey:@"backgroundColor"];
    }
    layer.backgroundColor = fill.CGColor;
  }
  [CATransaction commit];
}

- (void)setDisplays:(const std::vector<std::string>&)labels fullNames:(const std::vector<std::string>&)fullNames selected:(int)selected
          canOpen:(BOOL)canOpen openLabel:(const std::string&)openLabel openHelp:(const std::string&)openHelp
          activate:(std::function<void(int, bool)>)activate pointer:(crossdesk::MacTabPointer)pointer {
  const CGFloat oldOffset = _displayTabs.contentView.bounds.origin.x;
  [_displayTabs removeFromSuperview];
  _displayTabs = nil;
  _displayGroups = [NSMutableArray arrayWithCapacity:labels.size()];
  _hoveredDisplay = -1;
  _activateDisplay = std::move(activate);
  if (!labels.empty()) {
    _displayTabs = [[NSScrollView alloc] initWithFrame:self.bounds];
    _displayTabs.drawsBackground = NO;
    _displayTabs.autohidesScrollers = YES;
    _displayTabs.hasHorizontalScroller = YES;
    _displayTabs.scrollerStyle = NSScrollerStyleOverlay;
    NSView* strip = [[NSView alloc] initWithFrame:NSZeroRect];
    NSColor* textColor = NSColor.labelColor;
    const bool multiple = labels.size() > 1;
    NSImage* openIcon = multiple ? [CrossDeskDisplayTab openIcon] : nil;
    CGFloat x = multiple ? 3 : 0;
    for (size_t i = 0; i < labels.size(); ++i) {
      NSString* label = [NSString stringWithUTF8String:labels[i].c_str()];
      NSString* fullName = [NSString stringWithUTF8String:fullNames[i].c_str()];
      CrossDeskTabButton* tab = [[CrossDeskTabButton alloc] initWithFrame:NSZeroRect];
      tab.title = label;
      tab.target = self;
      tab.action = @selector(selectDisplay:);
      tab->pointer = pointer;
      tab.tag = i;
      tab.accessibilityLabel = fullName;
      if (!_activateDisplay) tab.toolTip = fullName;
      tab.font = multiple ? [CrossDeskDisplayTab labelFontForSelection:YES] : [NSFont systemFontOfSize:12];
      tab.contentTintColor = textColor;
      tab.attributedTitle = [[NSAttributedString alloc] initWithString:label attributes:@{
        NSFontAttributeName: tab.font, NSForegroundColorAttributeName: textColor
      }];
      tab.bordered = NO;
      tab.cell.lineBreakMode = NSLineBreakByTruncatingTail;
      // Reserve equal space on both sides, independent of the open button's visibility.
      const CGFloat width = multiple ? std::max<CGFloat>(112, std::ceil(tab.fittingSize.width) + 52)
                                     : std::clamp<CGFloat>(tab.fittingSize.width + 18, 56, 210);
      CrossDeskDisplayTab* group = [[CrossDeskDisplayTab alloc] initWithFrame:NSMakeRect(x, 1, width, 25)];
      group.wantsLayer = YES;
      group.layer.cornerRadius = multiple ? 7 : 6;
      if (!multiple) {
        group.layer.maskedCorners = kCALayerMinXMaxYCorner | kCALayerMaxXMaxYCorner;
      } else if (i > 0) {
        group.separator = [[CrossDeskDecorationView alloc] initWithFrame:NSZeroRect];
        group.separator.wantsLayer = YES;
        [strip addSubview:group.separator];
      }
      tab.frame = group.bounds;
      group.selectorButton = tab;
      [group addSubview:tab];
      [_displayGroups addObject:group];
      if (multiple) {
        NSString* actionLabel = [NSString stringWithUTF8String:openLabel.c_str()];
        NSButton* open = [NSButton buttonWithImage:openIcon target:self action:@selector(openDisplay:)];
        open.enabled = canOpen;
        open.bordered = NO;
        open.tag = i;
        open.accessibilityHelp = [NSString stringWithUTF8String:openHelp.c_str()];
        open.accessibilityLabel = [NSString stringWithFormat:@"%@ · %@", actionLabel, fullName];
        group.openButton = open;
        [group addSubview:open];
      }
      [strip addSubview:group];
      x += NSWidth(group.frame) + 4;
    }
    [strip setFrameSize:NSMakeSize(x, multiple ? 0 : 27)];
    _displayTabs.documentView = strip;
    [self addSubview:_displayTabs];
    [self setSelectedDisplay:selected animated:NO];
  }
  [self sizeTitleContent];
  [_displayTabs.contentView scrollToPoint:NSMakePoint(oldOffset, 0)];
}

- (BOOL)applyWindowLayout {
  NSWindow* window = _streamWindow;
  return window && self.windowLayoutHandler && self.windowLayoutHandler(window);
}

- (void)viewDidMoveToWindow {
  [super viewDidMoveToWindow];
  self.windowLayoutPending = YES;
  [self invalidateVideoSurface];
}

- (void)viewDidChangeEffectiveAppearance {
  [super viewDidChangeEffectiveAppearance];
  // CALayer stores resolved CGColors, so refresh them when AppKit switches.
  [self setSelectedDisplay:_selectedDisplay animated:NO];
  [self invalidateVideoSurface];
  self.windowLayoutPending = ![self applyWindowLayout];
}

- (void)windowDidResize:(NSNotification*)notification {
  if (_displayTabs) [self sizeTitleContent];
  if (self.resizeVideoHandler) self.resizeVideoHandler(notification.object);
  // The compositor scales the existing image during the Space animation.
  // The titlebar and cached frame only need refreshing at its final size.
  if (crossdesk::IsStreamWindowFullscreenTransitioning(
          (__bridge void*)_streamWindow.contentView)) return;
  [self invalidateVideoSurface];
  self.windowLayoutPending = YES;
  [self applyWindowLayout];
}

- (void)windowWillExitFullscreen:(NSNotification*)notification {
  // Restore the titlebar fill as the control window shrinks into place.
  _titlebarBackground.alphaValue = 0;
  [NSAnimationContext runAnimationGroup:^(NSAnimationContext* context) {
    context.duration = 0.16;
    _titlebarBackground.animator.alphaValue = 1;
  } completionHandler:nil];
}

- (void)windowDidToggleFullscreen:(NSNotification*)notification {
  const BOOL fullscreen = (_streamWindow.styleMask & NSWindowStyleMaskFullScreen) != 0;
  _detachedFullscreenButton.hidden = fullscreen;
  _titlebarBackground.alphaValue = fullscreen ? 0 : 1;
  [self invalidateVideoSurface];
  self.windowLayoutPending = ![self applyWindowLayout];
}

- (void)windowBackingPropertiesChanged:(NSNotification*)notification {
  (void)notification;
  [self invalidateVideoSurface];
}

- (void)windowDidUpdate:(NSNotification*)notification {
  if (!self.windowLayoutPending) return;
  self.windowLayoutPending = ![self applyWindowLayout];
  [self invalidateVideoSurface];
}

- (void)invalidateVideoSurface {
  if (self.surfaceInvalidationHandler != nil) {
    self.surfaceInvalidationHandler();
  }
}

- (BOOL)mouseDownCanMoveWindow {
  return YES;
}

- (void)dealloc {
  [[NSNotificationCenter defaultCenter] removeObserver:self];
  [_titlebarBackground removeFromSuperview];
}

@end

namespace crossdesk {
namespace {

// Six pending frames cover 50 ms of 120 Hz presentation. Metal can own two
// more slots while their command buffers complete.
constexpr size_t kMaxPendingFrames = 6;
constexpr size_t kFrameSlotCount = kMaxPendingFrames + 2;
constexpr auto kCatchUpBudget = std::chrono::milliseconds(50);

class NativeVideoFrameRef {
 public:
  NativeVideoFrameRef() = default;

  explicit NativeVideoFrameRef(const MiniRtcNativeVideoFrame* frame) {
    if (frame && frame->owner && frame->retain && frame->release) {
      frame_ = *frame;
      frame_.struct_size = sizeof(frame_);
      frame_.retain(frame_.owner);
      valid_ = true;
    }
  }

  NativeVideoFrameRef(const NativeVideoFrameRef& other)
      : NativeVideoFrameRef(other.Get()) {}

  NativeVideoFrameRef(NativeVideoFrameRef&& other) noexcept
      : frame_(other.frame_), valid_(std::exchange(other.valid_, false)) {
    other.frame_ = {};
  }

  NativeVideoFrameRef& operator=(NativeVideoFrameRef other) noexcept {
    Swap(other);
    return *this;
  }

  ~NativeVideoFrameRef() { Reset(); }

  void Reset() {
    if (valid_ && frame_.owner && frame_.release) {
      frame_.release(frame_.owner);
    }
    frame_ = {};
    valid_ = false;
  }

  void Swap(NativeVideoFrameRef& other) noexcept {
    std::swap(frame_, other.frame_);
    std::swap(valid_, other.valid_);
  }

  const MiniRtcNativeVideoFrame* Get() const {
    return valid_ ? &frame_ : nullptr;
  }
  explicit operator bool() const { return valid_; }

 private:
  MiniRtcNativeVideoFrame frame_{};
  bool valid_ = false;
};

const MiniRtcNativeVideoFrame* GetMacNativeFrame(
    const MiniRtcNativeVideoFrame& frame) {
  const MiniRtcNativeVideoFrame* native = &frame;
  if (native->struct_size < static_cast<uint32_t>(sizeof(*native)) ||
      native->type != MiniRtcNativeVideoFrameCVPixelBuffer ||
      !native->payload.cv_pixel_buffer || !native->owner || !native->retain ||
      !native->release || !native->copy_to_nv12 || native->width == 0 ||
      native->height == 0 || (native->width & 1U) != 0 ||
      (native->height & 1U) != 0 ||
      native->width > static_cast<uint32_t>(std::numeric_limits<int>::max()) ||
      native->height >
          static_cast<uint32_t>(std::numeric_limits<int>::max())) {
    return nullptr;
  }
  return native;
}

// Slint's winit backend creates AppKit windows with transparent backing so
// transparent Slint items can be composited. Keep the content out of the
// titlebar. The stream uses a black backing under its video and titlebar views.
bool ConfigureNativeWindowChrome(NSWindow* window,
                                 BOOL titlebar_transparent) {
  if (window == nil ||
      (window.styleMask & NSWindowStyleMaskTitled) == 0) {
    return false;
  }

  bool layout_changed = false;
  if ((window.styleMask & NSWindowStyleMaskFullSizeContentView) != 0) {
    window.styleMask &= ~NSWindowStyleMaskFullSizeContentView;
    layout_changed = true;
  }
  if (window.titlebarAppearsTransparent != titlebar_transparent) {
    window.titlebarAppearsTransparent = titlebar_transparent;
    layout_changed = true;
  }
  window.opaque = YES;
  window.backgroundColor =
      titlebar_transparent ? NSColor.blackColor : NSColor.windowBackgroundColor;

  // Removing FullSizeContentView changes the titlebar's layout guide. Commit
  // the public titlebar-accessory layout before the next frame is presented.
  if (layout_changed) {
    NSView* frame_view = window.contentView.superview;
    frame_view.needsLayout = YES;
    [frame_view layoutSubtreeIfNeeded];
  }
  return (window.styleMask & NSWindowStyleMaskFullSizeContentView) == 0 &&
         window.titlebarAppearsTransparent == titlebar_transparent &&
         window.opaque;
}

bool RestoreNativeWindowChrome(NSWindow* window) {
  return ConfigureNativeWindowChrome(window, NO);
}

bool ConfigureStreamWindowChrome(NSWindow* window) {
  if (window.styleMask & NSWindowStyleMaskFullScreen) {
    window.backgroundColor = NSColor.blackColor;
    return true;
  }
  return ConfigureNativeWindowChrome(window, YES);
}

NSTitlebarAccessoryViewController* InstallStreamTitlebar(NSWindow* window) {
  auto* controller = [[NSTitlebarAccessoryViewController alloc] init];
  controller.layoutAttribute = NSLayoutAttributeLeading;
  auto* title = [[CrossDeskStreamTitleView alloc] initWithWindow:window];
  controller.view = title;
  [window addTitlebarAccessoryViewController:controller];
  window.titleVisibility = NSWindowTitleHidden;

  NSView* frame = window.contentView.superview;
  frame.needsLayout = YES;
  [frame layoutSubtreeIfNeeded];
  title.windowLayoutHandler = ^BOOL(NSWindow* owner) {
    const bool restored = ConfigureStreamWindowChrome(owner);
    owner.titleVisibility = NSWindowTitleHidden;
    return restored && owner.titleVisibility == NSWindowTitleHidden;
  };
  return controller;
}

size_t AlignUp(size_t value, size_t alignment) {
  if (alignment <= 1) {
    return value;
  }
  return ((value + alignment - 1) / alignment) * alignment;
}

enum class SlotUse {
  available,
  pending,
  in_flight,
};

struct Nv12Color {
  uint32_t full_range = 0;
  uint32_t bt709 = 0;
  float detail = 0;
};

struct FrameSlot {
  Nv12Color color;
  id<MTLBuffer> y_buffer = nil;
  id<MTLBuffer> uv_buffer = nil;
  id<MTLTexture> y_texture = nil;
  id<MTLTexture> uv_texture = nil;
  CVMetalTextureRef y_cv_texture = nullptr;
  CVMetalTextureRef uv_cv_texture = nullptr;
  NativeVideoFrameRef native_frame;
  size_t y_stride = 0;
  size_t uv_stride = 0;
  int width = 0;
  int height = 0;
  std::string remote_id;
  uint64_t sequence = 0;
  VideoLatencyFrame timing;
  SlotUse use = SlotUse::available;
  bool valid = false;

  void ReleaseResources() {
    y_texture = nil;
    uv_texture = nil;
    if (y_cv_texture) {
      CFRelease(y_cv_texture);
      y_cv_texture = nullptr;
    }
    if (uv_cv_texture) {
      CFRelease(uv_cv_texture);
      uv_cv_texture = nullptr;
    }
    native_frame.Reset();
    color = {};
    y_buffer = nil;
    uv_buffer = nil;
    y_stride = 0;
    uv_stride = 0;
    width = 0;
    height = 0;
    valid = false;
  }

  ~FrameSlot() { ReleaseResources(); }
};

struct SharedFrameState {
  mutable std::mutex mutex;
  std::array<FrameSlot, kFrameSlotCount> slots;
  std::string selected_stream;
  uint64_t next_sequence = 1;
  uint64_t content_generation = 1;
  using Clock = VideoLatencyFrame::Clock;
  Clock::time_point catch_up_deadline{};
  Clock::time_point last_backlog{};

  // Prefer the first free slots so steady playback only allocates the surfaces
  // it needs. Keep the latest valid snapshot if another slot is writable.
  FrameSlot* WritableSlot() {
    FrameSlot* available = nullptr;
    FrameSlot* oldest_pending = nullptr;
    size_t pending = 0;
    for (auto& slot : slots) {
      if (slot.use == SlotUse::pending) {
        ++pending;
        if (!oldest_pending || slot.sequence < oldest_pending->sequence) {
          oldest_pending = &slot;
        }
      } else if (slot.use == SlotUse::available &&
                 (!available || (available->valid &&
                  available->sequence == next_sequence - 1))) {
        available = &slot;
      }
    }
    return available && pending < kMaxPendingFrames ? available : oldest_pending;
  }

  // Called after acquiring a drawable, with mutex held. Preserve order during
  // short bursts, and skip obsolete frames on a stall or a resolution change.
  size_t SelectForDrawable(size_t newest, bool allow_catch_up) {
    const auto& latest = slots[newest];
    const auto now = Clock::now();
    size_t oldest = newest;
    for (size_t i = 0; i < slots.size(); ++i) {
      const auto& slot = slots[i];
      if (i == newest || !slot.valid || slot.use != SlotUse::pending ||
          slot.remote_id != latest.remote_id) continue;
      if (slot.sequence < slots[oldest].sequence) oldest = i;
      if (slot.width != latest.width || slot.height != latest.height ||
          now - slot.timing.received_time > kCatchUpBudget) allow_catch_up = false;
    }
    if (oldest == newest) {
      if (now < catch_up_deadline) catch_up_deadline = {};
      return newest;
    }

    // When output is persistently slower than input, a single emptying of the
    // queue must not restart FIFO playback. Resume after pressure has subsided.
    if (catch_up_deadline == Clock::time_point{} || now - last_backlog >= kCatchUpBudget)
      catch_up_deadline = now + kCatchUpBudget;
    last_backlog = now;
    if (now < catch_up_deadline) {
      if (allow_catch_up) return oldest;
      // A resize or stale batch ends this burst; the next frame starts fresh.
      catch_up_deadline = {};
    }

    for (auto& slot : slots) {
      if (slot.use == SlotUse::pending && slot.remote_id == latest.remote_id &&
          slot.sequence < latest.sequence) {
        slot.timing.MarkStage(VideoFrameStage::replaced);
        slot.use = SlotUse::available;
        slot.valid = false;
      }
    }
    return newest;
  }

  // Keep the newest completed frame available for a cached redraw. Return old
  // VideoToolbox surfaces to the decoder and trim CPU buffers borrowed for a burst.
  void CompleteFrame(size_t index, uint64_t sequence) {
    std::lock_guard lock(mutex);
    auto& completed = slots[index];
    if (completed.sequence != sequence || completed.use != SlotUse::in_flight) return;
    completed.use = SlotUse::available;
    if (!completed.valid) {
      completed.ReleaseResources();
      return;
    }
    // Two in-flight GPU frames and one incoming frame cover steady playback.
    constexpr size_t reusable_cpu_slots = 3;
    for (size_t i = 0; i < slots.size(); ++i) {
      auto& slot = slots[i];
      if (slot.use == SlotUse::available && slot.remote_id == completed.remote_id &&
          slot.sequence < sequence &&
          (slot.native_frame || (i >= reusable_cpu_slots && slot.y_buffer != nil))) {
        slot.ReleaseResources();
      }
    }
  }
};

bool AllocateSlot(id<MTLDevice> device, FrameSlot& slot, int width,
                  int height) {
  if (slot.y_buffer != nil && slot.uv_buffer != nil &&
      slot.y_texture != nil && slot.uv_texture != nil &&
      slot.width == width && slot.height == height) {
    return true;
  }

  slot.ReleaseResources();

  const size_t y_alignment = std::max<size_t>(
      1, [device minimumLinearTextureAlignmentForPixelFormat:MTLPixelFormatR8Unorm]);
  const size_t uv_alignment = std::max<size_t>(
      1, [device minimumLinearTextureAlignmentForPixelFormat:MTLPixelFormatRG8Unorm]);
  slot.y_stride = AlignUp(static_cast<size_t>(width), y_alignment);
  slot.uv_stride = AlignUp(static_cast<size_t>(width), uv_alignment);

  const size_t y_length = slot.y_stride * static_cast<size_t>(height);
  const size_t uv_length =
      slot.uv_stride * static_cast<size_t>(height / 2);
  const MTLResourceOptions options =
      MTLResourceStorageModeShared | MTLResourceCPUCacheModeWriteCombined;
  slot.y_buffer = [device newBufferWithLength:y_length options:options];
  slot.uv_buffer = [device newBufferWithLength:uv_length options:options];
  if (slot.y_buffer == nil || slot.uv_buffer == nil) {
    slot.ReleaseResources();
    return false;
  }

  MTLTextureDescriptor* y_descriptor =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR8Unorm
                                                         width:width
                                                        height:height
                                                     mipmapped:NO];
  // A linear texture must match its backing buffer's storage and CPU cache mode.
  y_descriptor.resourceOptions = options;
  y_descriptor.usage = MTLTextureUsageShaderRead;
  slot.y_texture = [slot.y_buffer newTextureWithDescriptor:y_descriptor
                                                   offset:0
                                              bytesPerRow:slot.y_stride];

  MTLTextureDescriptor* uv_descriptor =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRG8Unorm
                                                         width:width / 2
                                                        height:height / 2
                                                     mipmapped:NO];
  uv_descriptor.resourceOptions = options;
  uv_descriptor.usage = MTLTextureUsageShaderRead;
  slot.uv_texture = [slot.uv_buffer newTextureWithDescriptor:uv_descriptor
                                                     offset:0
                                                bytesPerRow:slot.uv_stride];
  if (slot.y_texture == nil || slot.uv_texture == nil) {
    slot.ReleaseResources();
    return false;
  }

  slot.width = width;
  slot.height = height;
  return true;
}

NSString* Nv12ShaderSource() {
  return @R"metal(
#include <metal_stdlib>
using namespace metal;

struct RasterData {
  float4 position [[position]];
  float2 texcoord;
};

vertex RasterData nv12_vertex(uint vertex_id [[vertex_id]]) {
  constexpr float2 positions[] = {
    float2(-1.0, -1.0), float2( 1.0, -1.0),
    float2(-1.0,  1.0), float2( 1.0,  1.0)
  };
  constexpr float2 texcoords[] = {
    float2(0.0, 1.0), float2(1.0, 1.0),
    float2(0.0, 0.0), float2(1.0, 0.0)
  };
  RasterData out;
  out.position = float4(positions[vertex_id], 0.0, 1.0);
  out.texcoord = texcoords[vertex_id];
  return out;
}

struct Nv12Color {
  uint full_range;
  uint bt709;
  float detail;
};

half4 nv12_rgb(float y, float2 uv, constant Nv12Color& color) {
  uv -= 128.0 / 255.0;
  if (!color.full_range) {
    y = (y - 16.0 / 255.0) * (255.0 / 219.0);
    uv *= 255.0 / 224.0;
  }
  const float3 rgb = color.bt709
      ? float3(y + 1.5748 * uv.y, y - .187324 * uv.x - .468124 * uv.y, y + 1.8556 * uv.x)
      : float3(y + 1.402 * uv.y, y - .344136 * uv.x - .714136 * uv.y, y + 1.772 * uv.x);
  return half4(half3(saturate(rgb)), 1.0h);
}

fragment half4 nv12_fragment(
    RasterData in [[stage_in]],
    texture2d<float, access::sample> y_texture [[texture(0)]],
    texture2d<float, access::sample> uv_texture [[texture(1)]],
    constant Nv12Color& color [[buffer(0)]]) {
  constexpr sampler video_sampler(coord::normalized,
                                  address::clamp_to_edge,
                                  filter::linear);
  float y = y_texture.sample(video_sampler, in.texcoord).r;
  // The compositor enlarges a source-sized drawable. Restore some luma
  // contrast before interpolation, without sharpening chroma or flat areas.
  if (color.detail > 0.0) {
    float4 adjacent = float4(
        y_texture.sample(video_sampler, in.texcoord, int2(-1, 0)).r,
        y_texture.sample(video_sampler, in.texcoord, int2( 1, 0)).r,
        y_texture.sample(video_sampler, in.texcoord, int2( 0,-1)).r,
        y_texture.sample(video_sampler, in.texcoord, int2( 0, 1)).r);
    float low = min(y, min(min(adjacent.x, adjacent.y), min(adjacent.z, adjacent.w)));
    float high = max(y, max(max(adjacent.x, adjacent.y), max(adjacent.z, adjacent.w)));
    float edge = smoothstep(8.0 / 255.0, 32.0 / 255.0, high - low);
    float delta = color.detail * edge * (4.0 * y - dot(adjacent, float4(1.0)));
    // Limit both the correction and overshoot around high-contrast glyphs.
    y = clamp(y + clamp(delta, -16.0 / 255.0, 16.0 / 255.0),
              low - 10.0 / 255.0, high + 10.0 / 255.0);
  }
  return nv12_rgb(y, uv_texture.sample(video_sampler, in.texcoord).rg, color);
}

struct EdgeVertex {
  float4 position [[position]];
  half4 tint;
};

// Blur a coarse strip at each source edge and interpolate its colors across
// the margin. The number of samples is independent of the drawable size.
vertex EdgeVertex edge_vertex(
    uint vertex_id [[vertex_id]], uint side [[instance_id]],
    texture2d<float> luma [[texture(0)]], texture2d<float> chroma [[texture(1)]],
    constant Nv12Color& color [[buffer(0)]], constant float4& layout [[buffer(1)]]) {
  constexpr sampler s(coord::normalized, address::clamp_to_edge, filter::linear);
  constexpr float weights[] = {1, 8, 28, 56, 70, 56, 28, 8, 1};
  const bool horizontal = layout.y > 0;
  const float step = layout.z;
  const float along = float(vertex_id / 2) * step;
  const float inner = float(vertex_id % 2);
  const float inset = horizontal ? layout.y : layout.x;
  const float across = side ? 1 - inner * inset : inner * inset;
  const float2 position = horizontal ? float2(along, across) : float2(across, along);
  float3 yuv = 0;
  for (int j = 0; j < 9; ++j) {
    const float depth = (j + 0.5) * step * 0.5;
    for (int i = 0; i < 9; ++i) {
      float2 p = float2(along + (i - 4) * step, side ? 1 - depth : depth);
      if (!horizontal) p = p.yx;
      const float weight = weights[i] * weights[j] / 65536.0;
      yuv += weight * float3(luma.sample(s, p, level(0)).r, chroma.sample(s, p, level(0)).rg);
    }
  }
  EdgeVertex out;
  out.position = float4(position * float2(2, -2) + float2(-1, 1), 0, 1);
  out.tint = nv12_rgb(yuv.x, yuv.yz, color);
  out.tint.rgb *= inner ? 0.48h : 0.32h;
  return out;
}

fragment half4 edge_fragment(EdgeVertex in [[stage_in]]) {
  return in.tint;
}
)metal";
}

}  // namespace

MacTabHit MacDisplayTabHit(void* slint_view, int x, int y, float tab_height) {
  NSWindow* window = ((__bridge NSView*)slint_view).window;
  if (!window.isVisible || window.isMiniaturized || !NSScreen.screens.count) return MacTabHit::Outside;
  NSPoint point = NSMakePoint(x, NSMaxY(NSScreen.screens.firstObject.frame) - y);
  if (!NSPointInRect(point, window.frame)) return MacTabHit::Outside;
  // In fullscreen AppKit may move the tab strip to a separate toolbar window.
  NSInteger top = [NSWindow windowNumberAtPoint:point belowWindowWithWindowNumber:0];
  for (NSTitlebarAccessoryViewController* controller in window.titlebarAccessoryViewControllers) {
    NSWindow* owner = controller.view.window;
    if (owner && owner != window && owner.windowNumber == top) return MacTabHit::Titlebar;
  }
  if (top != window.windowNumber) return MacTabHit::Outside;
  NSRect content = [window convertRectToScreen:window.contentLayoutRect];
  return point.y >= NSMaxY(content) - tab_height ? MacTabHit::Titlebar : MacTabHit::Content;
}

bool ConfigureDetachedDisplayTab(void* slint_view, const std::string& label,
                                 const std::string& full_name, const std::string& fullscreen_label,
                                 MacTabPointer pointer) {
  @autoreleasepool {
    NSWindow* window = ((__bridge NSView*)slint_view).window;
    if (!window.contentView.superview || !(window.styleMask & NSWindowStyleMaskTitled)) return false;
    CrossDeskStreamTitleView* title = nil;
    for (NSTitlebarAccessoryViewController* controller in window.titlebarAccessoryViewControllers) {
      if ([controller.view isKindOfClass:CrossDeskStreamTitleView.class]) {
        title = static_cast<CrossDeskStreamTitleView*>(controller.view);
        break;
      }
    }
    if (!title) {
      ConfigureStreamWindowChrome(window);
      title = static_cast<CrossDeskStreamTitleView*>(InstallStreamTitlebar(window).view);
    }
    [title setDisplays:{label} fullNames:{full_name} selected:0 canOpen:NO openLabel:{} openHelp:{}
              activate:{} pointer:std::move(pointer)];
    [title addDetachedFullscreenButton:[NSString stringWithUTF8String:fullscreen_label.c_str()]];
    return true;
  }
}

void ToggleMacDisplayWindowFullscreen(void* slint_view) {
  [((__bridge NSView*)slint_view).window toggleFullScreen:nil];
}

struct MacMetalVideoRenderer::Impl {
  id<MTLDevice> device = nil;
  id<MTLCommandQueue> command_queue = nil;
  id<MTLRenderPipelineState> pipeline = nil;
  id<MTLRenderPipelineState> edge_pipeline = nil;
  CVMetalTextureCacheRef texture_cache = nullptr;
  std::shared_ptr<SharedFrameState> frames =
      std::make_shared<SharedFrameState>();
  NSView* slint_view = nil;
  CrossDeskMetalVideoView* video_view = nil;
  NSLayoutConstraint* video_top = nil;
  NSTitlebarAccessoryViewController* title_accessory_controller = nil;
  CAMetalLayer* metal_layer = nil;
  struct DrawableRequest {
    id<CAMetalDrawable> drawable = nil;
    double wait_ms = 0;
    bool complete = false;
  };
  std::shared_ptr<DrawableRequest> drawable_request;
  std::function<void()> drawable_ready;
  std::atomic<bool> attached{false};
  std::string rendered_stream;
  uint64_t rendered_content_generation = 0;
  std::shared_ptr<std::atomic<bool>> native_surface_needs_redraw =
      std::make_shared<std::atomic<bool>>(true);
  std::atomic<bool> native_path_logged{false};
  std::atomic<bool> native_fallback_logged{false};

  Impl() {
    @autoreleasepool {
      const char* requested = std::getenv("CROSSDESK_MACOS_VIDEO_RENDERER");
      const std::string_view mode = requested ? requested : "auto";
      if (mode == "software") {
        LOG_INFO("macOS Metal video disabled by CROSSDESK_MACOS_VIDEO_RENDERER, "
                 "using Slint pixel buffers");
        return;
      }
      if (!mode.empty() && mode != "auto" && mode != "cpu-upload") {
        LOG_WARN("Unknown CROSSDESK_MACOS_VIDEO_RENDERER '{}', using auto", mode);
      }

      device = MTLCreateSystemDefaultDevice();
      if (device == nil) {
        LOG_ERROR("Metal video renderer unavailable: no Metal device");
        return;
      }
      command_queue = [device newCommandQueue];
      if (command_queue == nil) {
        LOG_ERROR("Metal video renderer unavailable: command queue creation failed");
        return;
      }
      if (mode == "cpu-upload") {
        LOG_INFO("macOS native CVPixelBuffer textures disabled by "
                 "CROSSDESK_MACOS_VIDEO_RENDERER, using CPU NV12 upload to Metal");
      } else {
        const CVReturn cache_status = CVMetalTextureCacheCreate(
            kCFAllocatorDefault, nullptr, device, nullptr, &texture_cache);
        if (cache_status != kCVReturnSuccess || !texture_cache) {
          LOG_WARN("Metal CV texture cache unavailable ({}), using CPU NV12 upload",
                   cache_status);
        }
      }

      NSError* library_error = nil;
      id<MTLLibrary> library =
          [device newLibraryWithSource:Nv12ShaderSource()
                               options:nil
                                 error:&library_error];
      if (library == nil) {
        const char* message = library_error.localizedDescription.UTF8String;
        LOG_ERROR("Metal NV12 shader compilation failed: {}",
                  message ? message : "unknown error");
        return;
      }

      id<MTLFunction> vertex = [library newFunctionWithName:@"nv12_vertex"];
      id<MTLFunction> fragment =
          [library newFunctionWithName:@"nv12_fragment"];
      MTLRenderPipelineDescriptor* descriptor =
          [[MTLRenderPipelineDescriptor alloc] init];
      descriptor.label = @"CrossDesk NV12";
      descriptor.vertexFunction = vertex;
      descriptor.fragmentFunction = fragment;
      // Render directly into the single-sample CAMetalLayer drawable.
      descriptor.rasterSampleCount = NSUInteger{1};
      descriptor.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;

      NSError* pipeline_error = nil;
      pipeline = [device newRenderPipelineStateWithDescriptor:descriptor
                                                        error:&pipeline_error];
      if (pipeline == nil) {
        const char* message = pipeline_error.localizedDescription.UTF8String;
        LOG_ERROR("Metal NV12 pipeline creation failed: {}",
                  message ? message : "unknown error");
        return;
      }
      descriptor.label = @"CrossDesk fullscreen margins";
      descriptor.vertexFunction = [library newFunctionWithName:@"edge_vertex"];
      descriptor.fragmentFunction = [library newFunctionWithName:@"edge_fragment"];
      edge_pipeline = [device newRenderPipelineStateWithDescriptor:descriptor error:&pipeline_error];
      if (!edge_pipeline) {
        LOG_WARN("Metal fullscreen background unavailable: {}", pipeline_error.localizedDescription.UTF8String);
      }
    }
  }

  ~Impl() {
    DetachViews();
    frames.reset();
    if (texture_cache) {
      CVMetalTextureCacheFlush(texture_cache, 0);
      CFRelease(texture_cache);
      texture_cache = nullptr;
    }
  }

  bool Ready() const {
    return device != nil && command_queue != nil && pipeline != nil;
  }

  // Wait off the AppKit thread during Space transitions and while draining a
  // burst at the screen's refresh cadence. Only one request can be outstanding.
  void RequestDrawable() {
    if (drawable_request) return;
    drawable_request = std::make_shared<DrawableRequest>();
    std::weak_ptr<DrawableRequest> weak_request = drawable_request;
    CAMetalLayer* layer = metal_layer;
    const auto notify = drawable_ready;
    const auto dirty = native_surface_needs_redraw;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), ^{
      @autoreleasepool {
        const auto start = VideoLatencyFrame::Clock::now();
        id<CAMetalDrawable> drawable = [layer nextDrawable];
        const double elapsed = std::chrono::duration<double, std::milli>(
            VideoLatencyFrame::Clock::now() - start).count();
        dispatch_async(dispatch_get_main_queue(), ^{
          // Detaching cancels this request, including a queued UI wakeup.
          if (auto request = weak_request.lock()) {
            request->drawable = drawable;
            request->wait_ms = elapsed;
            request->complete = true;
            dirty->store(true, std::memory_order_release);
            if (drawable && notify) notify();
          }
        });
      }
    });
  }

  id<CAMetalDrawable> TakeRequestedDrawable(double& wait_ms) {
    if (drawable_request) {
      if (!drawable_request->complete) return nil;
      auto ready = std::move(drawable_request);
      id<CAMetalDrawable> drawable = ready->drawable;
      const CGSize size = metal_layer.drawableSize;
      if (drawable && drawable.texture.width == size.width &&
          drawable.texture.height == size.height) {
        wait_ms = ready->wait_ms;
        return drawable;
      }
    }
    RequestDrawable();
    return nil;
  }

  void DetachViews() {
    @autoreleasepool {
      attached.store(false, std::memory_order_release);
      drawable_request.reset();
      drawable_ready = {};
      NSWindow* window = slint_view.window;
      ((CrossDeskStreamTitleView*)title_accessory_controller.view).resizeVideoHandler = nil;
      if (video_view != nil) {
        [video_view removeFromSuperview];
      }
      if (title_accessory_controller != nil && window != nil) {
        const NSUInteger index = [window.titlebarAccessoryViewControllers
            indexOfObjectIdenticalTo:title_accessory_controller];
        if (index != NSNotFound) {
          [window removeTitlebarAccessoryViewControllerAtIndex:index];
        }
      }
      const bool configured_titlebar = title_accessory_controller != nil;
      title_accessory_controller = nil;
      if (configured_titlebar && window != nil && !IsStreamWindowFullscreen((__bridge void *)slint_view)) {
        RestoreNativeWindowChrome(window);
        window.titleVisibility = NSWindowTitleVisible;
        NSView* frame_view = window.contentView.superview;
        frame_view.needsLayout = YES;
        [frame_view layoutSubtreeIfNeeded];
      }
      video_top = nil;
      video_view = nil;
      slint_view = nil;
      metal_layer = nil;
      rendered_stream.clear();
      rendered_content_generation = 0;
      native_surface_needs_redraw->store(true, std::memory_order_release);
    }
  }

  MacMetalVideoRenderer::RenderResult MissingDrawableResult() const {
    native_surface_needs_redraw->store(true, std::memory_order_release);
    NSWindow* window = slint_view.window;
    if (window == nil || !window.isVisible || window.isMiniaturized) {
      return MacMetalVideoRenderer::RenderResult::idle;
    }
    return MacMetalVideoRenderer::RenderResult::failed;
  }

  void RestoreVideoViewOrder() {
    if (slint_view == nil || video_view == nil) {
      return;
    }
    NSView* parent = slint_view.superview;
    if (parent == nil || video_view.superview != parent) {
      return;
    }

    NSArray<NSView*>* siblings = parent.subviews;
    const NSUInteger video_index = [siblings indexOfObjectIdenticalTo:video_view];
    const NSUInteger slint_index = [siblings indexOfObjectIdenticalTo:slint_view];
    if (video_index != NSNotFound && slint_index != NSNotFound &&
        video_index + 1 == slint_index) {
      return;
    }

    // AppKit may insert an appearance material view between these siblings
    // while switching themes. Keep the video immediately below Slint so that
    // native window chrome stays below the video instead of covering it.
    [parent addSubview:video_view
             positioned:NSWindowBelow
             relativeTo:slint_view];
    native_surface_needs_redraw->store(true, std::memory_order_release);
  }

  CGSize UpdateVideoGeometry(double top_inset_points) {
    if (slint_view == nil || video_view == nil || metal_layer == nil) {
      return CGSizeZero;
    }
    NSView* parent = slint_view.superview;
    if (parent == nil) {
      return CGSizeZero;
    }
    RestoreVideoViewOrder();

    const CGFloat inset = std::clamp<CGFloat>(
        top_inset_points, 0.0, NSHeight(slint_view.bounds));
    if (video_top.constant != inset) {
      video_top.constant = inset;
      [parent layoutSubtreeIfNeeded];
      native_surface_needs_redraw->store(true, std::memory_order_release);
    }

    const CGFloat scale = std::max<CGFloat>(
        1.0, slint_view.window ? slint_view.window.backingScaleFactor : 1.0);
    metal_layer.contentsScale = scale;
    const NSSize limit = [video_view updateViewport];
    return CGSizeMake(limit.width * scale, limit.height * scale);
  }
};

MacMetalVideoRenderer::MacMetalVideoRenderer()
    : impl_(std::make_unique<Impl>()) {}

MacMetalVideoRenderer::~MacMetalVideoRenderer() = default;

bool MacMetalVideoRenderer::IsReady() const {
  return impl_ && impl_->Ready();
}

bool MacMetalVideoRenderer::IsActive() const {
  return IsReady() && IsAttached();
}

bool MacMetalVideoRenderer::SetSelectedStream(std::string remote_id) {
  if (!impl_) {
    return false;
  }
  std::lock_guard lock(impl_->frames->mutex);
  if (impl_->frames->selected_stream == remote_id) {
    return false;
  }
  impl_->frames->selected_stream = std::move(remote_id);
  ++impl_->frames->content_generation;
  for (auto& slot : impl_->frames->slots) {
    if (slot.use == SlotUse::pending) {
      slot.use = SlotUse::available;
    }
  }
  impl_->native_surface_needs_redraw->store(true,
                                            std::memory_order_release);
  return true;
}

void MacMetalVideoRenderer::DiscardStream(std::string_view remote_id) {
  if (!impl_ || remote_id.empty()) {
    return;
  }
  std::lock_guard lock(impl_->frames->mutex);
  bool discarded = false;
  for (auto& slot : impl_->frames->slots) {
    if (!slot.valid || slot.remote_id != remote_id) {
      continue;
    }
    slot.valid = false;
    if (slot.use == SlotUse::pending) {
      slot.use = SlotUse::available;
    }
    discarded = true;
  }
  if (discarded || impl_->frames->selected_stream == remote_id) {
    ++impl_->frames->content_generation;
    impl_->native_surface_needs_redraw->store(true,
                                              std::memory_order_release);
  }
}

MacMetalVideoRenderer::SubmitResult MacMetalVideoRenderer::SubmitNv12(std::string_view remote_id,
                                                                      const uint8_t* data,
                                                                      size_t size, int width,
                                                                      int height,
                                                                      VideoLatencyFrame timing) {
  return SubmitNv12Internal(remote_id, data, size, width, height, true, timing);
}

MacMetalVideoRenderer::SubmitResult MacMetalVideoRenderer::SubmitNativeFrame(
    std::string_view remote_id, const MiniRtcNativeVideoFrame& frame, VideoLatencyFrame timing) {
  if (!IsReady()) {
    return SubmitResult::failed;
  }
  const MiniRtcNativeVideoFrame* native = GetMacNativeFrame(frame);
  if (!native) {
    return SubmitResult::failed;
  }

  {
    std::lock_guard lock(impl_->frames->mutex);
    if (impl_->frames->selected_stream != remote_id) {
      return SubmitResult::not_selected;
    }
  }

  const int width = static_cast<int>(native->width);
  const int height = static_cast<int>(native->height);
  const auto submit_cpu_fallback = [&]() {
    if (impl_->texture_cache && !impl_->native_fallback_logged.exchange(true)) {
      LOG_WARN("macOS native CVPixelBuffer upload unavailable; using CPU NV12 "
               "fallback");
    }
    const size_t y_size = static_cast<size_t>(width) * height;
    thread_local std::vector<unsigned char> packed_nv12;
    packed_nv12.resize(y_size + y_size / 2);
    if (native->copy_to_nv12(native->owner, packed_nv12.data(),
                             packed_nv12.size()) != 0) {
      return SubmitResult::failed;
    }
    return SubmitNv12(remote_id, packed_nv12.data(), packed_nv12.size(), width, height, timing);
  };

  if (!impl_->texture_cache) return submit_cpu_fallback();

  CVPixelBufferRef pixel_buffer =
      static_cast<CVPixelBufferRef>(native->payload.cv_pixel_buffer);
  const OSType pixel_format = CVPixelBufferGetPixelFormatType(pixel_buffer);
  if (!CVPixelBufferIsPlanar(pixel_buffer) ||
      CVPixelBufferGetPlaneCount(pixel_buffer) < 2 ||
      CVPixelBufferGetWidth(pixel_buffer) != native->width ||
      CVPixelBufferGetHeight(pixel_buffer) != native->height ||
      (pixel_format != kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange &&
       pixel_format != kCVPixelFormatType_420YpCbCr8BiPlanarFullRange)) {
    return submit_cpu_fallback();
  }

  NativeVideoFrameRef retained(native);
  if (!retained) {
    return submit_cpu_fallback();
  }

  CVMetalTextureRef y_cv_texture = nullptr;
  CVReturn y_status = CVMetalTextureCacheCreateTextureFromImage(
      kCFAllocatorDefault, impl_->texture_cache, pixel_buffer, nullptr,
      MTLPixelFormatR8Unorm, native->width, native->height, 0,
      &y_cv_texture);
  if (y_status != kCVReturnSuccess || !y_cv_texture) {
    return submit_cpu_fallback();
  }

  CVMetalTextureRef uv_cv_texture = nullptr;
  CVReturn uv_status = CVMetalTextureCacheCreateTextureFromImage(
      kCFAllocatorDefault, impl_->texture_cache, pixel_buffer, nullptr,
      MTLPixelFormatRG8Unorm, native->width / 2U, native->height / 2U, 1,
      &uv_cv_texture);
  if (uv_status != kCVReturnSuccess || !uv_cv_texture) {
    CFRelease(y_cv_texture);
    return submit_cpu_fallback();
  }

  id<MTLTexture> y_texture = CVMetalTextureGetTexture(y_cv_texture);
  id<MTLTexture> uv_texture = CVMetalTextureGetTexture(uv_cv_texture);
  if (y_texture == nil || uv_texture == nil) {
    CFRelease(y_cv_texture);
    CFRelease(uv_cv_texture);
    return submit_cpu_fallback();
  }

  auto& frames = *impl_->frames;
  std::lock_guard lock(frames.mutex);
  if (frames.selected_stream != remote_id) {
    CFRelease(y_cv_texture);
    CFRelease(uv_cv_texture);
    return SubmitResult::not_selected;
  }

  FrameSlot* target = frames.WritableSlot();
  if (!target) {
    CFRelease(y_cv_texture);
    CFRelease(uv_cv_texture);
    timing.MarkStage(VideoFrameStage::busy);
    return SubmitResult::dropped;
  }

  if (target->use == SlotUse::pending) {
    target->timing.MarkStage(VideoFrameStage::replaced);
  }
  target->ReleaseResources();
  target->y_cv_texture = y_cv_texture;
  target->uv_cv_texture = uv_cv_texture;
  target->y_texture = y_texture;
  target->uv_texture = uv_texture;
  target->native_frame = std::move(retained);
  CFTypeRef matrix = CVBufferCopyAttachment(pixel_buffer, kCVImageBufferYCbCrMatrixKey, nullptr);
  target->color = {pixel_format == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange,
                   matrix && CFEqual(matrix, kCVImageBufferYCbCrMatrix_ITU_R_709_2)};
  if (matrix) CFRelease(matrix);
  target->width = width;
  target->height = height;
  target->remote_id.assign(remote_id);
  target->sequence = frames.next_sequence++;
  target->timing = timing;
  target->use = SlotUse::pending;
  target->valid = true;
  timing.MarkStage(VideoFrameStage::accepted);
  if (!impl_->native_path_logged.exchange(true, std::memory_order_acq_rel)) {
    LOG_INFO("macOS VideoToolbox-to-Metal native NV12 path enabled");
  }
  return SubmitResult::submitted;
}

MacMetalVideoRenderer::SubmitResult MacMetalVideoRenderer::SubmitCachedNv12(
    std::string_view remote_id, const uint8_t* data, size_t size, int width, int height,
    VideoLatencyFrame timing) {
  return SubmitNv12Internal(remote_id, data, size, width, height, false, timing);
}

MacMetalVideoRenderer::SubmitResult MacMetalVideoRenderer::SubmitNv12Internal(
    std::string_view remote_id, const uint8_t* data, size_t size, int width, int height,
    bool replace_pending, VideoLatencyFrame timing) {
  if (!IsReady()) {
    return SubmitResult::failed;
  }

  auto& frames = *impl_->frames;
  std::lock_guard lock(frames.mutex);
  if (frames.selected_stream != remote_id) {
    return SubmitResult::not_selected;
  }
  if (data == nullptr || width <= 0 || height <= 0 || (width & 1) != 0 ||
      (height & 1) != 0) {
    return SubmitResult::failed;
  }
  const size_t y_size = static_cast<size_t>(width) * height;
  const size_t required_size = y_size + y_size / 2;
  if (size < required_size) {
    return SubmitResult::failed;
  }

  if (!replace_pending) {
    for (const auto& slot : frames.slots) {
      if (slot.valid && slot.remote_id == remote_id && slot.use != SlotUse::available)
        return SubmitResult::dropped;
    }
  }
  FrameSlot* target = frames.WritableSlot();
  if (target == nullptr) {
    timing.MarkStage(VideoFrameStage::busy);
    return SubmitResult::dropped;
  }
  const VideoLatencyFrame replaced_timing =
      target->use == SlotUse::pending ? target->timing : VideoLatencyFrame{};
  if (!AllocateSlot(impl_->device, *target, width, height)) {
    // A resize can release the previous textures before allocation fails.
    target->use = SlotUse::available;
    replaced_timing.MarkStage(VideoFrameStage::replaced);
    return SubmitResult::failed;
  }
  replaced_timing.MarkStage(VideoFrameStage::replaced);

  auto* y_destination = static_cast<uint8_t*>(target->y_buffer.contents);
  auto* uv_destination = static_cast<uint8_t*>(target->uv_buffer.contents);
  const uint8_t* uv_source = data + y_size;
  for (int row = 0; row < height; ++row) {
    std::memcpy(y_destination + static_cast<size_t>(row) * target->y_stride,
                data + static_cast<size_t>(row) * width, width);
  }
  for (int row = 0; row < height / 2; ++row) {
    std::memcpy(uv_destination + static_cast<size_t>(row) * target->uv_stride,
                uv_source + static_cast<size_t>(row) * width, width);
  }

  target->remote_id.assign(remote_id);
  target->sequence = frames.next_sequence++;
  target->timing = timing;
  target->use = SlotUse::pending;
  target->valid = true;
  timing.MarkStage(VideoFrameStage::accepted);
  return SubmitResult::submitted;
}

bool MacMetalVideoRenderer::Attach(void* opaque_slint_view,
                                   std::function<void()> drawable_ready, bool main_window) {
  if (!IsReady() || opaque_slint_view == nullptr) {
    return false;
  }
  @autoreleasepool {
    NSView* requested_view = (__bridge NSView*)opaque_slint_view;
    if (impl_->slint_view == requested_view && impl_->video_view != nil &&
        impl_->video_view.superview != nil) {
      if (main_window && !IsStreamWindowFullscreen(opaque_slint_view)) {
        ConfigureStreamWindowChrome(requested_view.window);
        requested_view.window.titleVisibility = NSWindowTitleHidden;
      }
      return true;
    }
    NSWindow* window = requested_view.window;
    if (requested_view.superview == nil || window == nil) {
      return false;
    }
    // Both windows put Slint above the video. A software surface (including
    // Skia's fallback after wgpu initialization fails) covers it with opaque
    // pixels. An unconfigured Metal layer left by wgpu is not sufficient.
    bool has_metal_overlay = false;
    for (CALayer* layer in requested_view.layer.sublayers) {
      if ([layer isKindOfClass:CAMetalLayer.class] && ((CAMetalLayer*)layer).device) {
        has_metal_overlay = true;
        break;
      }
    }
    if (!has_metal_overlay) return false;

    impl_->DetachViews();
    impl_->drawable_ready = std::move(drawable_ready);
    if (main_window) ConfigureStreamWindowChrome(window);
    impl_->slint_view = requested_view;
    impl_->slint_view.wantsLayer = YES;
    impl_->slint_view.layer.opaque = NO;
    impl_->slint_view.layer.backgroundColor = NSColor.clearColor.CGColor;

    impl_->video_view =
        [[CrossDeskMetalVideoView alloc] initWithFrame:requested_view.frame];
    impl_->video_view.translatesAutoresizingMaskIntoConstraints = NO;
    impl_->metal_layer = impl_->video_view.surface;
    impl_->metal_layer.device = impl_->device;
    impl_->metal_layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
    impl_->metal_layer.framebufferOnly = YES;
    impl_->metal_layer.opaque = YES;
    impl_->metal_layer.backgroundColor = NSColor.blackColor.CGColor;
    // Two drawables keep one frame in the compositor while the next renders.
    // The default of three lets a slow GPU frame sit an extra display interval
    // before it reaches the screen, which is pure added latency for live video.
    impl_->metal_layer.maximumDrawableCount = 2;
    impl_->metal_layer.displaySyncEnabled = YES;

    NSView* video = impl_->video_view;
    if (main_window) {
      [requested_view.superview addSubview:video positioned:NSWindowBelow relativeTo:requested_view];
    } else {
      // Keep the detached video inside its client area, below Slint's overlays.
      [requested_view addSubview:video positioned:NSWindowBelow relativeTo:nil];
      video.layer.zPosition = -1;  // Under Slint's Metal surface, including the cursor.
    }
    impl_->video_top =
        [video.topAnchor constraintEqualToAnchor:requested_view.topAnchor];
    [NSLayoutConstraint activateConstraints:@[
        impl_->video_top,
        [video.bottomAnchor constraintEqualToAnchor:requested_view.bottomAnchor],
        [video.leadingAnchor constraintEqualToAnchor:requested_view.leadingAnchor],
        [video.trailingAnchor constraintEqualToAnchor:requested_view.trailingAnchor],
    ]];

    const auto surface_dirty_flag = impl_->native_surface_needs_redraw;
    void (^invalidateSurface)(void) = ^{
      surface_dirty_flag->store(true, std::memory_order_release);
    };
    if (main_window) {
      impl_->title_accessory_controller = InstallStreamTitlebar(window);
      auto* title_view = static_cast<CrossDeskStreamTitleView*>(impl_->title_accessory_controller.view);
      title_view.surfaceInvalidationHandler = invalidateSurface;
      title_view.resizeVideoHandler = ^(NSWindow* resized_window) {
        // Native zoom runs a nested AppKit loop. Resize notifications continue
        // while the usual main-queue wakeup for a decoded frame is waiting.
        if (impl_->rendered_stream.empty() || resized_window.isMiniaturized ||
            !(resized_window.occlusionState & NSWindowOcclusionStateVisible)) return;
        const CGSize size = impl_->metal_layer.drawableSize;
        DrawFrame(impl_->rendered_stream, size.width, size.height, false);
      };
    } else {
      // Detached windows own their title accessory separately. Refit a cached
      // frame on fullscreen changes even when the remote desktop is idle.
      impl_->video_view.viewportChanged = invalidateSurface;
    }
    impl_->RestoreVideoViewOrder();
    impl_->UpdateVideoGeometry(0.0);
    impl_->native_surface_needs_redraw->store(true,
                                              std::memory_order_release);
    const bool attached = impl_->video_view.superview != nil;
    impl_->attached.store(attached, std::memory_order_release);
    return attached;
  }
}

void MacMetalVideoRenderer::Detach() {
  if (impl_) {
    impl_->DetachViews();
  }
}

void MacMetalVideoRenderer::SetDisplayTabs(const std::vector<std::string>& labels,
                                           const std::vector<std::string>& full_names, int selected,
                                           bool can_open, const std::string& open_label,
                                           const std::string& open_help,
                                           std::function<void(int, bool)> activate, MacTabPointer pointer) {
  auto* title = static_cast<CrossDeskStreamTitleView*>(impl_->title_accessory_controller.view);
  [title setDisplays:labels fullNames:full_names selected:selected canOpen:can_open openLabel:open_label
            openHelp:open_help activate:std::move(activate) pointer:std::move(pointer)];
}

void MacMetalVideoRenderer::SetCreateDisplayButton(const std::string& label, std::function<void()> create) {
  auto* title = static_cast<CrossDeskStreamTitleView*>(impl_->title_accessory_controller.view);
  [title setCreateDisplayLabel:[NSString stringWithUTF8String:label.c_str()] action:std::move(create)];
}

void MacMetalVideoRenderer::SetSelectedDisplayTab(int selected) {
  auto* title = static_cast<CrossDeskStreamTitleView*>(impl_->title_accessory_controller.view);
  [title setSelectedDisplay:selected animated:YES];
}

MacMetalVideoRenderer::DisplayTabHover MacMetalVideoRenderer::HoveredDisplayTab() const {
  auto* title = static_cast<CrossDeskStreamTitleView*>(impl_->title_accessory_controller.view);
  return title ? [title hoveredDisplayTab] : DisplayTabHover{};
}

bool MacMetalVideoRenderer::IsAttached() const {
  return impl_ && impl_->attached.load(std::memory_order_acquire);
}

bool MacMetalVideoRenderer::NeedsSurfaceRedraw() const {
  if (!IsReady() || !IsAttached()) {
    return false;
  }

  @autoreleasepool {
    NSWindow* window = impl_->slint_view.window;
    if (window == nil || !window.isVisible || window.isMiniaturized) {
      return false;
    }
  }

  return impl_->native_surface_needs_redraw->load(
      std::memory_order_acquire);
}

MacMetalVideoRenderer::RenderOutcome MacMetalVideoRenderer::RenderLatest(
    std::string_view remote_id, double top_inset_points) {
  if (!IsReady() || !IsAttached()) {
    return {RenderResult::failed};
  }

  @autoreleasepool {
    const CGSize raster_limit = impl_->UpdateVideoGeometry(top_inset_points);
    return DrawFrame(remote_id, raster_limit.width, raster_limit.height, true);
  }
}

MacMetalVideoRenderer::RenderOutcome MacMetalVideoRenderer::DrawFrame(
    std::string_view remote_id, double raster_width, double raster_height,
    bool allow_cached_frame) {
  if (raster_width <= 0 || raster_height <= 0) return {RenderResult::idle};
  @autoreleasepool {
    const bool stream_changed = impl_->rendered_stream != remote_id;
    size_t slot_index = kFrameSlotCount;
    uint64_t sequence = 0;
    int source_width = 0;
    int source_height = 0;
    bool matching_frame_in_flight = false;
    uint64_t content_generation = 0;
    bool redraw_cached_frame = false;
    // Called only while holding frames->mutex. Select again after nextDrawable:
    // a decoder callback may replace the pending slot while that call waits.
    const auto select_latest = [&] {
      slot_index = kFrameSlotCount;
      sequence = 0;
      matching_frame_in_flight = false;
      for (size_t index = 0; index < impl_->frames->slots.size(); ++index) {
        const auto& slot = impl_->frames->slots[index];
        matching_frame_in_flight |= slot.valid &&
            slot.use == SlotUse::in_flight && slot.remote_id == remote_id;
        if (slot.valid && slot.use == SlotUse::pending &&
            slot.remote_id == remote_id && slot.sequence > sequence) {
          slot_index = index;
          sequence = slot.sequence;
        }
      }
      if (slot_index == kFrameSlotCount && redraw_cached_frame) {
        for (size_t index = 0; index < impl_->frames->slots.size(); ++index) {
          const auto& slot = impl_->frames->slots[index];
          if (slot.valid && slot.use == SlotUse::available &&
              slot.remote_id == remote_id &&
              (slot_index == kFrameSlotCount || slot.sequence > sequence)) {
            slot_index = index;
            sequence = slot.sequence;
          }
        }
      }
    };
    {
      std::lock_guard lock(impl_->frames->mutex);
      if (impl_->frames->selected_stream != remote_id) {
        return {RenderResult::idle};
      }
      content_generation = impl_->frames->content_generation;
      if (impl_->rendered_content_generation != content_generation)
        impl_->frames->catch_up_deadline = {};
      redraw_cached_frame = allow_cached_frame && (stream_changed ||
          impl_->native_surface_needs_redraw->load(std::memory_order_acquire) ||
          impl_->rendered_content_generation != content_generation);
      select_latest();
      if (slot_index == kFrameSlotCount && !redraw_cached_frame) {
        return {RenderResult::idle};
      }
      if (slot_index != kFrameSlotCount) {
        source_width = impl_->frames->slots[slot_index].width;
        source_height = impl_->frames->slots[slot_index].height;
      }
    }

    // During Space transitions the compositor must be able to refit the last
    // video frame as the window changes aspect. Add margins only at rest.
    void* view = (__bridge void*)impl_->slint_view;
    const bool transitioning = IsStreamWindowFullscreenTransitioning(view);
    const bool backdrop = impl_->edge_pipeline && !transitioning && IsStreamWindowFullscreen(view);
    const auto layout = MacVideoRaster(source_width, source_height, raster_width, raster_height, backdrop);
    if (source_width > 0 && source_height > 0) {
      const CGSize size = CGSizeMake(layout.width + 2 * layout.inset_x, layout.height + 2 * layout.inset_y);
      if (!CGSizeEqualToSize(impl_->metal_layer.drawableSize, size))
        impl_->metal_layer.drawableSize = size;
    }
    double drawable_wait_ms = 0;
    id<CAMetalDrawable> drawable = nil;
    if (impl_->drawable_request || transitioning) {
      drawable = impl_->TakeRequestedDrawable(drawable_wait_ms);
      if (!drawable) return {RenderResult::idle};
    } else {
      const auto start = VideoLatencyFrame::Clock::now();
      drawable = [impl_->metal_layer nextDrawable];
      drawable_wait_ms = std::chrono::duration<double, std::milli>(
          VideoLatencyFrame::Clock::now() - start).count();
      if (!drawable) return {impl_->MissingDrawableResult()};
    }

    id<MTLTexture> y_texture = nil;
    id<MTLTexture> uv_texture = nil;
    Nv12Color color;
    VideoLatencyFrame timing;
    bool more_pending = false;
    {
      std::lock_guard lock(impl_->frames->mutex);
      // Discard/reselect can invalidate a stream even if its name is reused.
      // Never carry the old stream's clear or texture into the new generation.
      if (impl_->frames->selected_stream != remote_id ||
          impl_->frames->content_generation != content_generation) {
        impl_->native_surface_needs_redraw->store(true,
                                                 std::memory_order_release);
        return {RenderResult::idle};
      }
      select_latest();
      if (slot_index != kFrameSlotCount) {
        const auto& latest = impl_->frames->slots[slot_index];
        if (latest.width != source_width || latest.height != source_height) {
          impl_->native_surface_needs_redraw->store(true, std::memory_order_release);
          return {RenderResult::idle};
        }
        const size_t newest = slot_index;
        slot_index = impl_->frames->SelectForDrawable(newest, allow_cached_frame);
        more_pending = slot_index != newest;
        auto& slot = impl_->frames->slots[slot_index];
        sequence = slot.sequence;
        slot.use = SlotUse::in_flight;
        y_texture = slot.y_texture;
        uv_texture = slot.uv_texture;
        timing = slot.timing;
        color = slot.color;
      }
    }
    if (slot_index == kFrameSlotCount) {
      if (!redraw_cached_frame) return {RenderResult::idle};
      MTLRenderPassDescriptor* clear_pass =
          [MTLRenderPassDescriptor renderPassDescriptor];
      clear_pass.colorAttachments[0].texture = drawable.texture;
      clear_pass.colorAttachments[0].loadAction = MTLLoadActionClear;
      clear_pass.colorAttachments[0].storeAction = MTLStoreActionStore;
      clear_pass.colorAttachments[0].clearColor =
          MTLClearColorMake(0.0, 0.0, 0.0, 1.0);
      id<MTLCommandBuffer> clear_command =
          [impl_->command_queue commandBuffer];
      id<MTLRenderCommandEncoder> clear_encoder =
          [clear_command renderCommandEncoderWithDescriptor:clear_pass];
      if (clear_command == nil || clear_encoder == nil) {
        impl_->native_surface_needs_redraw->store(true,
                                                 std::memory_order_release);
        return {RenderResult::failed};
      }
      [clear_encoder endEncoding];
      [clear_command presentDrawable:drawable];
      [clear_command commit];
      impl_->rendered_stream.assign(remote_id);
      impl_->rendered_content_generation = content_generation;
      impl_->native_surface_needs_redraw->store(
          matching_frame_in_flight, std::memory_order_release);
      return {RenderResult::empty};
    }

    MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = drawable.texture;
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    pass.colorAttachments[0].clearColor = MTLClearColorMake(0.0, 0.0, 0.0, 1.0);

    id<MTLCommandBuffer> command_buffer = [impl_->command_queue commandBuffer];
    id<MTLRenderCommandEncoder> encoder =
        [command_buffer renderCommandEncoderWithDescriptor:pass];
    if (command_buffer == nil || encoder == nil) {
      std::lock_guard lock(impl_->frames->mutex);
      auto& slot = impl_->frames->slots[slot_index];
      if (slot.sequence == sequence && slot.use == SlotUse::in_flight) {
        slot.use = SlotUse::available;
      }
      impl_->native_surface_needs_redraw->store(true,
                                                std::memory_order_release);
      return {RenderResult::failed};
    }

    // Leave native-size and reduced video unchanged. Fade the filter in
    // over the first 25% of enlargement to avoid a jump on window resize.
    const double enlargement = std::min(raster_width / y_texture.width,
                                        raster_height / y_texture.height);
    color.detail = 0.18f * std::clamp((enlargement - 1.0) * 4.0, 0.0, 1.0);
    if (layout.HasBars()) {
      const float margins[4] = {float(layout.inset_x) / drawable.texture.width,
                                float(layout.inset_y) / drawable.texture.height,
                                1.0f / kBackdropSegments, 0};
      [encoder setRenderPipelineState:impl_->edge_pipeline];
      [encoder setVertexBytes:&color length:sizeof(color) atIndex:0];
      [encoder setVertexBytes:margins length:sizeof(margins) atIndex:1];
      [encoder setVertexTexture:y_texture atIndex:0];
      [encoder setVertexTexture:uv_texture atIndex:1];
      [encoder drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0
                 vertexCount:2 * (kBackdropSegments + 1) instanceCount:2];
      [encoder setViewport:MTLViewport{double(layout.inset_x), double(layout.inset_y),
                                       double(layout.width), double(layout.height), 0, 1}];
    }
    [encoder setRenderPipelineState:impl_->pipeline];
    [encoder setFragmentBytes:&color length:sizeof(color) atIndex:0];
    [encoder setFragmentTexture:y_texture atIndex:0];
    [encoder setFragmentTexture:uv_texture atIndex:1];
    [encoder drawPrimitives:MTLPrimitiveTypeTriangleStrip
                vertexStart:0
                vertexCount:4];
    [encoder endEncoding];

    NSWindow* window = impl_->video_view.window;
    const bool visible_at_submit = window != nil && window.isVisible &&
        !window.isMiniaturized && !impl_->video_view.isHiddenOrHasHiddenAncestor &&
        (window.occlusionState & NSWindowOcclusionStateVisible) != 0;
    std::shared_ptr<SharedFrameState> completion_frames = impl_->frames;
    [command_buffer addCompletedHandler:^(id<MTLCommandBuffer> completed) {
      completion_frames->CompleteFrame(slot_index, sequence);
      // Some macOS/display environments return zero for every presentedTime,
      // even while the video is visible. Keep a labelled GPU-end estimate so
      // that missing presentation feedback does not leave latency blank. A
      // real presentedTime takes precedence in VideoLatencyStats. Never use
      // callback arrival time, which can be delayed by seconds.
      const auto now = VideoLatencyFrame::Clock::now();
      const double gpu_end = completed.GPUEndTime;
      const auto rendered_at = VideoLatencyFrame::FromHostTime(
          gpu_end, CACurrentMediaTime(), now);
      const bool gpu_completed =
          completed.status == MTLCommandBufferStatusCompleted;
      if (gpu_completed && visible_at_submit) {
        timing.MarkStage(VideoFrameStage::gpu_completed, now);
      }
      if (gpu_completed && visible_at_submit && rendered_at) {
        timing.MarkEstimated(*rendered_at);
      }
    }];
    [drawable addPresentedHandler:^(id<MTLDrawable> presented) {
      // presentedTime uses the Core Animation host clock. Translate its age
      // into our steady clock, excluding callback scheduling delay. Capturing
      // timing by value keeps this safe after a session/renderer is destroyed.
      const double presented_time = presented.presentedTime;
      const auto now = VideoLatencyFrame::Clock::now();
      const double host_now = CACurrentMediaTime();
      const auto presented_at = VideoLatencyFrame::FromHostTime(
          presented_time, host_now, now);
      if (visible_at_submit && presented_at) {
        timing.MarkPresented(*presented_at);
      }
    }];
    [command_buffer presentDrawable:drawable];
    timing.MarkStage(VideoFrameStage::committed, VideoLatencyFrame::Clock::now(),
                     drawable_wait_ms);
    [command_buffer commit];
    impl_->rendered_stream.assign(remote_id);
    impl_->rendered_content_generation = content_generation;
    impl_->native_surface_needs_redraw->store(more_pending, std::memory_order_release);
    // Finish even the last burst before idle, without blocking input while
    // the compositor holds both drawables.
    if (more_pending && impl_->drawable_ready) impl_->RequestDrawable();
    return {RenderResult::rendered, source_width, source_height, sequence};
  }
}

bool MacMetalVideoRenderer::CopyLatestNv12(
    std::string_view remote_id, std::vector<unsigned char>* output,
    int* width, int* height) const {
  if (!impl_ || output == nullptr || width == nullptr || height == nullptr) {
    return false;
  }

  NativeVideoFrameRef native_frame;
  {
    std::lock_guard lock(impl_->frames->mutex);
    const FrameSlot* newest = nullptr;
    for (const auto& slot : impl_->frames->slots) {
      if (!slot.valid || slot.remote_id != remote_id || slot.sequence == 0 ||
          (!slot.native_frame &&
           (slot.y_buffer == nil || slot.uv_buffer == nil))) {
        continue;
      }
      if (newest == nullptr || slot.sequence > newest->sequence) {
        newest = &slot;
      }
    }
    if (newest == nullptr || newest->width <= 0 || newest->height <= 0) {
      return false;
    }

    *width = newest->width;
    *height = newest->height;
    native_frame = newest->native_frame;
    if (!native_frame) {
      const size_t y_size =
          static_cast<size_t>(newest->width) * newest->height;
      output->resize(y_size + y_size / 2);
      auto* y_source =
          static_cast<const uint8_t*>(newest->y_buffer.contents);
      auto* uv_source =
          static_cast<const uint8_t*>(newest->uv_buffer.contents);
      for (int row = 0; row < newest->height; ++row) {
        std::memcpy(output->data() +
                        static_cast<size_t>(row) * newest->width,
                    y_source + static_cast<size_t>(row) * newest->y_stride,
                    newest->width);
      }
      uint8_t* uv_destination = output->data() + y_size;
      for (int row = 0; row < newest->height / 2; ++row) {
        std::memcpy(uv_destination +
                        static_cast<size_t>(row) * newest->width,
                    uv_source + static_cast<size_t>(row) * newest->uv_stride,
                    newest->width);
      }
      return true;
    }
  }

  const MiniRtcNativeVideoFrame* native = native_frame.Get();
  const size_t y_size = static_cast<size_t>(native->width) * native->height;
  output->resize(y_size + y_size / 2);
  return native->copy_to_nv12(native->owner, output->data(), output->size()) ==
         0;
}

}  // namespace crossdesk
