#include "mac_tray.h"

#if defined(__APPLE__)

#include <SDL3/SDL.h>

#import <Cocoa/Cocoa.h>
#import <CoreServices/CoreServices.h>

#include "localization.h"

#include <utility>

@interface CrossDeskMacTrayTarget : NSObject
- (instancetype)initWithOwner:(crossdesk::MacTrayImpl *)owner;
- (void)statusItemClicked:(id)sender;
- (void)showMainWindow:(id)sender;
- (void)openSettings:(id)sender;
- (void)exitApplication:(id)sender;
- (void)reopenApplication:(NSAppleEventDescriptor *)event
               withReply:(NSAppleEventDescriptor *)reply;
@end

namespace crossdesk {

namespace {
constexpr unsigned char kDockIcon[] = {
#include "crossdesk.icns.h"
};

constexpr unsigned char kStatusItemSvg[] = {
#include "status_item.svg.h"
};
}  // namespace

struct MacTrayImpl {
  explicit MacTrayImpl(::SDL_Window *window, std::string tray_tooltip,
                       int language_index_value)
      : app_window(window),
        tooltip(std::move(tray_tooltip)),
        language_index(language_index_value),
        target([[CrossDeskMacTrayTarget alloc] initWithOwner:this]) {
    ConfigureApplicationIcon();
    ScheduleStatusItem();
    InstallReopenHandler();
  }

  explicit MacTrayImpl(std::function<void()> show_window_callback,
                       std::function<void()> hide_window_callback,
                       std::function<void()> open_settings_callback,
                       std::function<void()> exit_callback,
                       std::string tray_tooltip, int language_index_value)
      : show_window(std::move(show_window_callback)),
        hide_window(std::move(hide_window_callback)),
        open_settings(std::move(open_settings_callback)),
        exit_app(std::move(exit_callback)),
        tooltip(std::move(tray_tooltip)),
        language_index(language_index_value),
        target([[CrossDeskMacTrayTarget alloc] initWithOwner:this]) {
    ConfigureApplicationIcon();
    ScheduleStatusItem();
    InstallReopenHandler();
  }

  ~MacTrayImpl() {
    *alive = false;
    [[NSAppleEventManager sharedAppleEventManager]
        removeEventHandlerForEventClass:kCoreEventClass
                            andEventID:kAEReopenApplication];
    RemoveTrayIcon();
    target = nil;
  }

  bool IsReady() const {
    return status_item != nil && [status_item button] != nil;
  }

  bool MinimizeToTray() {
    status_item_enabled = true;
    if ([NSApp isRunning] && !launch_observer && !status_item_creation_queued) {
      EnsureStatusItem();
    } else if (!status_item && !launch_observer && !status_item_creation_queued) {
      ScheduleStatusItem();
    }
    if (!IsReady()) return false;
    if (hide_window) {
      hide_window();
    } else if (app_window) {
      SDL_HideWindow(app_window);
    }
    SyncDockVisibility();
    return true;
  }

  void SyncDockVisibility() {
    // Cmd-H hides the application as a whole. Keep its Dock entry available
    // so it can be unhidden; only closing individual windows enters tray mode.
    if ([NSApp isHidden]) return;

    bool has_window = false;
    for (NSWindow *window in [NSApp windows]) {
      // A miniaturized NSWindow may no longer be eligible to become main,
      // but it still needs a Dock entry from which the user can restore it.
      if ([window isMiniaturized] ||
          ([window canBecomeMainWindow] && [window isVisible])) {
        has_window = true;
        break;
      }
    }
    const NSApplicationActivationPolicy policy = has_window
        ? NSApplicationActivationPolicyRegular
        : NSApplicationActivationPolicyAccessory;
    if ([NSApp activationPolicy] != policy) {
      [NSApp setActivationPolicy:policy];
    }
    if (has_window && !had_dock_window) {
      NSDockTile *tile = [NSApp dockTile];
      [tile display];
      // The Dock can replace the first drawing with the executable's file icon
      // while registering the tile. Redraw once after that transition.
      dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC),
                     dispatch_get_main_queue(), ^{
        if ([NSApp activationPolicy] == NSApplicationActivationPolicyRegular) {
          [tile display];
        }
      });
    }
    had_dock_window = has_window;
  }

  void RemoveTrayIcon() {
    status_item_enabled = false;
    if (launch_observer) {
      [[NSNotificationCenter defaultCenter] removeObserver:launch_observer];
      launch_observer = nil;
    }
    if (!status_item) {
      return;
    }

    [[NSStatusBar systemStatusBar] removeStatusItem:status_item];
    status_item = nil;
  }

  void ShowWindow() {
    // Restore normal application behavior before showing or focusing a window.
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    if (show_window) {
      show_window();
    } else if (app_window) {
      SDL_ShowWindow(app_window);
      SDL_RaiseWindow(app_window);
    }
    [NSApp activateIgnoringOtherApps:YES];
  }

  void ShowMenu() {
    EnsureStatusItem();
    if (!status_item) {
      return;
    }

    NSMenu *menu = [[NSMenu alloc] initWithTitle:@"CrossDesk"];
    [menu setAppearance:[NSAppearance appearanceNamed:NSAppearanceNameAqua]];

    NSString *show_main_window_title =
        NSStringFromUtf8(localization::show_main_window
                             [localization::detail::ClampLanguageIndex(
                                 language_index)]);
    NSMenuItem *show_main_window_item =
        [[NSMenuItem alloc] initWithTitle:show_main_window_title
                                  action:@selector(showMainWindow:)
                           keyEquivalent:@""];
    [show_main_window_item setTarget:target];
    [menu addItem:show_main_window_item];

    NSString *settings_title =
        NSStringFromUtf8(localization::settings
                             [localization::detail::ClampLanguageIndex(
                                 language_index)]);
    NSMenuItem *settings_item =
        [[NSMenuItem alloc] initWithTitle:settings_title
                                  action:@selector(openSettings:)
                           keyEquivalent:@""];
    [settings_item setTarget:target];
    [menu addItem:settings_item];
    [menu addItem:[NSMenuItem separatorItem]];

    NSString *exit_title =
        NSStringFromUtf8(localization::exit_program
                             [localization::detail::ClampLanguageIndex(
                                 language_index)]);
    NSMenuItem *exit_item = [[NSMenuItem alloc] initWithTitle:exit_title
                                                       action:@selector(exitApplication:)
                                                keyEquivalent:@""];
    [exit_item setTarget:target];
    [menu addItem:exit_item];

    NSStatusBarButton *button = [status_item button];
    if (!button) {
      return;
    }

    const NSRect bounds = [button bounds];
    [menu popUpMenuPositioningItem:nil
                        atLocation:NSMakePoint(NSMinX(bounds), NSMinY(bounds))
                            inView:button];
  }

  void RequestExit() {
    if (exit_app) {
      exit_app();
      return;
    }
    SDL_Event event;
    event.type = SDL_EVENT_QUIT;
    SDL_PushEvent(&event);
  }

  void OpenSettings() {
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    if (open_settings) {
      open_settings();
    } else {
      ShowWindow();
      return;
    }
    [NSApp activateIgnoringOtherApps:YES];
  }

  void RequestReopen(NSAppleEventDescriptor *event) {
    if (reopen_request == MacTray::ReopenRequest::MainWindow) return;
    // Dock and Launch Services both send kAEReopenApplication. Only an icon
    // click from the Dock should switch to a remote session.
    const pid_t pid = [event attributeDescriptorForKeyword:keySenderPIDAttr].int32Value;
    NSRunningApplication *sender = [NSRunningApplication runningApplicationWithProcessIdentifier:pid];
    reopen_request = [sender.bundleIdentifier isEqualToString:@"com.apple.dock"]
        ? MacTray::ReopenRequest::Dock : MacTray::ReopenRequest::MainWindow;
  }

  MacTray::ReopenRequest TakeReopenRequest() {
    if (!reopen_handler_ready) {
      // AppKit may replace handlers even after its did-finish-launching
      // notification. The first GUI tick runs after finishLaunching returns.
      InstallReopenHandler();
      reopen_handler_ready = true;
    }
    return std::exchange(reopen_request, MacTray::ReopenRequest::None);
  }

 private:
  void InstallReopenHandler() {
    // Finder/Dock normally sends a reopen Apple event instead of launching a
    // second process. Queue it for the UI tick, just like the IPC notification.
    [[NSAppleEventManager sharedAppleEventManager]
        setEventHandler:target
            andSelector:@selector(reopenApplication:withReply:)
          forEventClass:kCoreEventClass
             andEventID:kAEReopenApplication];
  }

  void ConfigureApplicationIcon() {
    // Standalone builds need their own icon regardless of the launch directory.
    NSData *dock_data = [NSData dataWithBytes:kDockIcon length:sizeof(kDockIcon)];
    NSImage *dock_icon = [[NSImage alloc] initWithData:dock_data];
    if (dock_icon) {
      [NSApp setApplicationIconImage:dock_icon];
    }
  }

  void EnqueueStatusItemCreation() {
    if (status_item || status_item_creation_queued) {
      return;
    }
    status_item_creation_queued = true;
    MacTrayImpl *self_ptr = this;
    const auto alive_flag = alive;
    dispatch_async(dispatch_get_main_queue(), ^{
      if (!*alive_flag) {
        return;
      }
      self_ptr->status_item_creation_queued = false;
      if (!self_ptr->status_item_enabled) {
        return;
      }
      self_ptr->EnsureStatusItem();
      self_ptr->SyncDockVisibility();
    });
  }

  void ScheduleStatusItem() {
    if (status_item || launch_observer || status_item_creation_queued) {
      return;
    }
    // Winit's NSApplicationDidFinishLaunchingNotification observer orders every
    // visible NSWindow in [NSApp windows] to the front, which would expose
    // AppKit's offscreen NSStatusBarWindow replicant at (0, 0). Defer status
    // item creation until after DidFinishLaunching observers finish.
    if ([NSApp isRunning]) {
      EnqueueStatusItemCreation();
      return;
    }
    MacTrayImpl *self_ptr = this;
    const auto alive_flag = alive;
    launch_observer = [[NSNotificationCenter defaultCenter]
        addObserverForName:NSApplicationDidFinishLaunchingNotification
                    object:NSApp
                     queue:nil
                usingBlock:^(NSNotification *) {
                  if (!*alive_flag) {
                    return;
                  }
                  if (self_ptr->launch_observer) {
                    [[NSNotificationCenter defaultCenter]
                        removeObserver:self_ptr->launch_observer];
                    self_ptr->launch_observer = nil;
                  }
                  if (self_ptr->status_item_enabled) {
                    self_ptr->EnqueueStatusItemCreation();
                  }
                }];
  }

  void EnsureStatusItem() {
    if (status_item || !status_item_enabled) {
      return;
    }

    ConfigureApplicationIcon();

    status_item = [[NSStatusBar systemStatusBar]
        statusItemWithLength:NSSquareStatusItemLength];
    NSStatusBarButton *button = [status_item button];
    if (!button) {
      return;
    }

    [button setToolTip:NSStringFromUtf8(tooltip)];

    NSData *image_data = [NSData dataWithBytes:kStatusItemSvg
                                        length:sizeof(kStatusItemSvg)];
    NSImage *status_icon = [[NSImage alloc] initWithData:image_data];
    if (status_icon) {
      [status_icon setTemplate:YES];
      [button setImage:status_icon];
      [button setImagePosition:NSImageOnly];
    } else {
      [button setTitle:@"CD"];
    }

    [button setTarget:target];
    [button setAction:@selector(statusItemClicked:)];
    [button sendActionOn:NSEventMaskLeftMouseUp | NSEventMaskRightMouseUp];
  }

  NSString *NSStringFromUtf8(const std::string &text) {
    return [NSString stringWithUTF8String:text.c_str()];
  }

  ::SDL_Window *app_window = nullptr;
  std::function<void()> show_window;
  std::function<void()> hide_window;
  std::function<void()> open_settings;
  std::function<void()> exit_app;
  std::string tooltip;
  int language_index = 0;
  std::shared_ptr<bool> alive = std::make_shared<bool>(true);
  id launch_observer = nil;
  bool status_item_enabled = true;
  bool status_item_creation_queued = false;
  NSStatusItem *status_item = nil;
  CrossDeskMacTrayTarget *target = nil;
  bool had_dock_window = false;
  MacTray::ReopenRequest reopen_request = MacTray::ReopenRequest::None;
  bool reopen_handler_ready = false;
};

MacTray::MacTray(::SDL_Window *app_window, const std::string &tooltip,
                 int language_index)
    : impl_(
          std::make_unique<MacTrayImpl>(app_window, tooltip, language_index)) {}

MacTray::MacTray(std::function<void()> show_window,
                 std::function<void()> hide_window,
                 std::function<void()> open_settings,
                 std::function<void()> exit_app, const std::string &tooltip,
                 int language_index)
    : impl_(std::make_unique<MacTrayImpl>(
          std::move(show_window), std::move(hide_window),
          std::move(open_settings), std::move(exit_app), tooltip,
          language_index)) {}

MacTray::~MacTray() = default;

void MacActivateWindow(void *appkit_view) {
  // IPC/Finder activation bypasses the tray's ShowWindow(), including when
  // MinimizeToTray() previously removed the app from the Dock.
  [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
  NSView *view = (__bridge NSView *)appkit_view;
  NSWindow *window = [view window];
  [window deminiaturize:nil];
  [NSApp activateIgnoringOtherApps:YES];
  [window makeKeyAndOrderFront:nil];
}

bool MacTray::IsReady() const { return impl_->IsReady(); }

bool MacTray::MinimizeToTray() { return impl_->MinimizeToTray(); }

void MacTray::SyncDockVisibility() { impl_->SyncDockVisibility(); }

void MacTray::RemoveTrayIcon() { impl_->RemoveTrayIcon(); }

MacTray::ReopenRequest MacTray::TakeReopenRequest() { return impl_->TakeReopenRequest(); }

}  // namespace crossdesk

@implementation CrossDeskMacTrayTarget {
  crossdesk::MacTrayImpl *owner_;
}

- (instancetype)initWithOwner:(crossdesk::MacTrayImpl *)owner {
  self = [super init];
  if (self) {
    owner_ = owner;
  }
  return self;
}

- (void)statusItemClicked:(id)sender {
  (void)sender;
  if (!owner_) {
    return;
  }
  owner_->ShowMenu();
}

- (void)reopenApplication:(NSAppleEventDescriptor *)event
               withReply:(NSAppleEventDescriptor *)reply {
  (void)reply;
  if (owner_) owner_->RequestReopen(event);
}

- (void)exitApplication:(id)sender {
  (void)sender;
  if (owner_) {
    owner_->RequestExit();
  }
}

- (void)showMainWindow:(id)sender {
  (void)sender;
  if (owner_) {
    owner_->ShowWindow();
  }
}

- (void)openSettings:(id)sender {
  (void)sender;
  if (owner_) {
    owner_->OpenSettings();
  }
}

@end

#endif  // __APPLE__
