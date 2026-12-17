// Display creation adapted from Snug 2.8.0 (MIT), VirtualDisplayService.swift.
// The private CoreGraphics declarations originate from FreeDisplay via Snug.
// See apps/desktop/resources/macos/Snug-LICENSE.txt.
#import <AppKit/AppKit.h>

#include "headless_display.h"
#include "display_info.h"
#include "display_resolution_mac.h"
#include "display_topology_mac.h"
#include "rd_log.h"

#include <algorithm>
#include <vector>

// Look up the classes at runtime so a macOS change cannot prevent app launch.
@interface CDVirtualDisplayDescriptor : NSObject
@property(copy) NSString* name;
@property CGSize sizeInMillimeters;
@property uint32_t maxPixelsWide, maxPixelsHigh, vendorID, productID, serialNum;
@end

@interface CDVirtualDisplayMode : NSObject
- (instancetype)initWithWidth:(NSUInteger)width height:(NSUInteger)height
                  refreshRate:(double)rate;
@end

@interface CDVirtualDisplaySettings : NSObject
@property BOOL hiDPI;
@property(copy) NSArray* modes;
@end

@interface CDVirtualDisplay : NSObject
- (instancetype)initWithDescriptor:(CDVirtualDisplayDescriptor*)descriptor;
- (BOOL)applySettings:(CDVirtualDisplaySettings*)settings;
@property(readonly) CGDirectDisplayID displayID;
@end

namespace crossdesk {
namespace {

constexpr uint32_t kVendor = 0x4352;
constexpr uint32_t kProduct = 1;
constexpr uint32_t kHeadlessSerial = 1;
constexpr uint32_t kPrivacySerial = 2;
constexpr uint32_t kMaxDisplayWidth = 3840;

bool MatchesDisplay(CGDirectDisplayID id, uint32_t serial) {
  return CGDisplayVendorNumber(id) == kVendor && CGDisplayModelNumber(id) == kProduct &&
         CGDisplaySerialNumber(id) == serial;
}

CDVirtualDisplay* CreateDisplay(unsigned serial) {
  Class descriptor_class = NSClassFromString(@"CGVirtualDisplayDescriptor");
  Class mode_class = NSClassFromString(@"CGVirtualDisplayMode");
  Class settings_class = NSClassFromString(@"CGVirtualDisplaySettings");
  Class display_class = NSClassFromString(@"CGVirtualDisplay");
  if (!descriptor_class || !mode_class || !settings_class || !display_class)
    return nil;

  @try {
    CDVirtualDisplayDescriptor* descriptor = [[descriptor_class alloc] init];
    descriptor.name = @(kCrossDeskVirtualDisplayName);
    descriptor.maxPixelsWide = kMaxDisplayWidth;
    descriptor.maxPixelsHigh = kMaxDisplayWidth * 9 / 16;
    descriptor.sizeInMillimeters = CGSizeMake(509, 286);
    // Stable identity, distinct from standalone Snug screens.
    descriptor.vendorID = kVendor;
    descriptor.productID = kProduct;
    descriptor.serialNum = serial;

    CDVirtualDisplay* screen = [(CDVirtualDisplay*)[display_class alloc]
        initWithDescriptor:descriptor];
    if (!screen) return nil;
    CDVirtualDisplaySettings* settings = [[settings_class alloc] init];
    settings.hiDPI = NO;
    NSMutableArray* modes = [NSMutableArray array];
    NSMutableArray* standardModes = [NSMutableArray array];
    // Keep 1080p60 first as the preferred mode.
    for (NSUInteger width : {1920u, kMaxDisplayWidth, 2560u, 1600u, 1280u}) {
      for (int refresh : {60, 120, 144}) {
        CDVirtualDisplayMode* mode = [(CDVirtualDisplayMode*)[mode_class alloc]
            initWithWidth:width height:width * 9 / 16 refreshRate:refresh];
        if (mode) {
          [modes addObject:mode];
          if (refresh == 60) [standardModes addObject:mode];
        }
      }
    }
    settings.modes = modes;
    if ([screen applySettings:settings]) return screen;
    settings.modes = standardModes;
    return [screen applySettings:settings] ? screen : nil;
  } @catch (NSException* exception) {
    LOG_WARN("macOS virtual display API failed: {}", exception.name.UTF8String);
    return nil;
  }
}

// A monitorless Mac can report a 1080p synthetic output instead of an empty
// list. Leave all other outputs (including sleeping panels and Snug) alone.
bool IsSystemPlaceholder(CGDirectDisplayID id) {
  return !CGDisplayIsBuiltin(id) && CGDisplayVendorNumber(id) == 0x756e6b6e &&
         CGDisplayModelNumber(id) == 0x76697274;  // 'unkn' / 'virt'
}

}  // namespace

CFTypeRef CreateMacPrivacyVirtualDisplay(CGDirectDisplayID& id) {
  auto* screen = CreateDisplay(kPrivacySerial);
  if (!screen) return nullptr;
  id = screen.displayID;
  return CFBridgingRetain(screen);
}

MacHeadlessDisplay::~MacHeadlessDisplay() { Release(); }

const char* MacHeadlessDisplay::NameFor(CGDirectDisplayID id) {
  return MatchesDisplay(id, kHeadlessSerial) ? kCrossDeskVirtualDisplayName : nullptr;
}

bool MacHeadlessDisplay::IsPrivacyDisplay(CGDirectDisplayID id) {
  return MatchesDisplay(id, kPrivacySerial);
}

void MacHeadlessDisplay::Release() {
  if (display_) {
    // Snug waits at least 2.5 s before retiring a newly created screen. A
    // rapid settings toggle must not tear it down mid-registration in WindowServer.
    CFTypeRef retiring = display_;
    display_ = nullptr;
    LOG_INFO("Retiring macOS headless virtual display: id={}", display_id_);
    display_id_ = kCGNullDirectDisplay;
    const auto delay = std::chrono::duration_cast<std::chrono::nanoseconds>(
        release_after_ - std::chrono::steady_clock::now());
    if (delay.count() > 0) {
      dispatch_after(dispatch_time(DISPATCH_TIME_NOW, delay.count()),
                     dispatch_get_main_queue(), ^{ CFRelease(retiring); });
    } else {
      CFRelease(retiring);
    }
  }
  next_check_ = {};
}

void MacHeadlessDisplay::Update(bool enabled, bool capturing, int frame_rate) {
  if (!enabled && !capturing) {
    Release();
    return;
  }
  if (!enabled && !display_) return;
  const auto now = std::chrono::steady_clock::now();
  if (now < next_check_) return;
  next_check_ = now + std::chrono::seconds(2);

  std::vector<CGDirectDisplayID> ids;
  if (!GetMacOnlineDisplays(ids)) return;
  // The privacy guard temporarily disables the original outputs and restores
  // them before releasing its own screen. Leave that transition alone.
  if (std::any_of(ids.begin(), ids.end(), IsPrivacyDisplay)) return;
  // An exclusive display can evict our screen during a live session. AppKit
  // may have announced the switch before the new output became available.
  if (display_ && (std::find(ids.begin(), ids.end(), display_id_) == ids.end() ||
                   !NameFor(display_id_))) {
    const auto retired = display_id_;
    Release();
    next_check_ = now + std::chrono::seconds(2);
    [NSNotificationCenter.defaultCenter postNotificationName:@"CrossDeskHeadlessDisplayLost"
                                                      object:nil
                                                    userInfo:@{@"retiredDisplayID": @(retired)}];
    return;  // Let the new layout settle before considering another screen.
  }
  if (!enabled) return;
  for (const auto id : ids) {
    if (id == display_id_ || IsSystemPlaceholder(id)) continue;
    // Keep a still-online negotiated display until the last viewer leaves.
    if (display_ && !capturing) Release();
    return;
  }
  if (display_) {
    if (CGDisplayIsActive(display_id_) != 1) return;
    const int refresh = std::max(60, frame_rate);
    CGDisplayModeRef current = CGDisplayCopyDisplayMode(display_id_);
    if (current) {
      const bool needs_change = std::abs(CGDisplayModeGetRefreshRate(current) - refresh) >= 0.5;
      CGDisplayModeRelease(current);
      if (!needs_change) return;
      MacResolutionModes modes(display_id_);
      if (const auto mode = modes.AtRefreshRate(refresh))
        CGDisplaySetDisplayMode(display_id_, mode, nullptr);
    }
    return;
  }
  @autoreleasepool {
    CDVirtualDisplay* screen = CreateDisplay(kHeadlessSerial);
    if (screen) {
      display_ = CFBridgingRetain(screen);
      display_id_ = screen.displayID;
      release_after_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(2500);
      LOG_INFO("Created macOS headless virtual display: id={}", display_id_);
    } else {
      LOG_WARN("Could not create macOS headless virtual display; keeping system output");
    }
  }
  // Allow WindowServer to publish the new screen; rate-limit failed attempts.
  next_check_ = now + std::chrono::seconds(8);
}

}  // namespace crossdesk
