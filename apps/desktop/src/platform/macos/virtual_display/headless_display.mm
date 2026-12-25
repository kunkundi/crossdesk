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
#include <cmath>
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

CDVirtualDisplay* CreateDisplay(unsigned serial, const MacViewportConfig& config = {}) {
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
    if (config.scale) {
      if (!ValidMacViewport(config.modes.front(), config.scale)) return nil;
      descriptor.maxPixelsWide = descriptor.maxPixelsHigh = 0;
      for (size_t i = 0; i < config.modes.size(); ++i) {
        if (!IncludeMacViewport(config, i)) continue;
        const auto& mode = config.modes[i];
        descriptor.maxPixelsWide = std::max(descriptor.maxPixelsWide, uint32_t(mode.width * config.scale));
        descriptor.maxPixelsHigh = std::max(descriptor.maxPixelsHigh, uint32_t(mode.height * config.scale));
      }
      descriptor.sizeInMillimeters = CGSizeMake(config.modes[0].width * 0.26,
                                                config.modes[0].height * 0.26);
    }
    // Stable identity, distinct from standalone Snug screens.
    descriptor.vendorID = kVendor;
    descriptor.productID = kProduct;
    descriptor.serialNum = serial;

    CDVirtualDisplay* screen = [(CDVirtualDisplay*)[display_class alloc]
        initWithDescriptor:descriptor];
    if (!screen) return nil;
    CDVirtualDisplaySettings* settings = [[settings_class alloc] init];
    settings.hiDPI = config.scale == 2;
    NSMutableArray* modes = [NSMutableArray array];
    const auto add = [&](int width, int height, int hz) {
      CDVirtualDisplayMode* mode = [(CDVirtualDisplayMode*)[mode_class alloc]
          initWithWidth:width height:height refreshRate:hz];
      if (mode) [modes addObject:mode];
    };
    if (config.scale) {
      // Install one bounded, deduplicated table at creation. Replacing a
      // live table can abort WindowServer during mode-list generation.
      const int hz = config.refresh == 120 || config.refresh == 144 ? config.refresh : 60;
      for (size_t i = 0; i < config.modes.size(); ++i) {
        if (!IncludeMacViewport(config, i)) continue;
        add(config.modes[i].width, config.modes[i].height, hz);
      }
      // HiDPI outputs already expose two densities. A 1x window can have
      // just one mode at its aspect ratio. Offer smaller desktops within
      // the same pixel budget without touching the live mode table.
      if (config.scale == 1) {
        const auto first = config.modes.front();
        for (int percent : {125, 150, 200}) {
          const int width = int(std::lround(first.width * 50.0 / percent)) * 2;
          const int height = int(std::lround(double(width) * first.height / first.width / 2)) * 2;
          const DisplayResolution mode{width, height};
          if (ValidMacViewport(mode, 1) && SameDisplayAspect(first, mode) &&
              std::find(config.modes.begin(), config.modes.end(), mode) == config.modes.end())
            add(width, height, hz);
        }
      }
    } else {
      // Keep 1080p60 first as the preferred mode.
      for (int width : {1920, int(kMaxDisplayWidth), 2560, 1600, 1280})
        for (int refresh : {60, 120, 144}) add(width, width * 9 / 16, refresh);
    }
    if (!modes.count) return nil;
    settings.modes = modes;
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

bool CanCreateMacVirtualDisplay() {
  return NSClassFromString(@"CGVirtualDisplayDescriptor") &&
         NSClassFromString(@"CGVirtualDisplayMode") &&
         NSClassFromString(@"CGVirtualDisplaySettings") &&
         [NSClassFromString(@"CGVirtualDisplay") instancesRespondToSelector:@selector(applySettings:)];
}

bool SetMacViewportMode(CGDirectDisplayID id, DisplayResolution size, int scale) {
  if (!ValidMacViewport(size, scale) || !MacHeadlessDisplay::IsPrivacyDisplay(id)) return false;
  MacResolutionModes available(id);
  const DisplayResolution pixels{size.width * scale, size.height * scale};
  const auto matches = [&](CGDisplayModeRef mode) {
    return MacDisplayResolution(mode) == size && MacDisplayPixelSize(mode) == pixels;
  };
  if (matches(available.current)) return true;
  for (auto mode : available.Choices(pixels)) {
    if (!matches(mode) || CGDisplaySetDisplayMode(id, mode, nullptr) != kCGErrorSuccess) continue;
    MacResolutionModes after(id);
    if (matches(after.current)) return true;
    if (available.current) CGDisplaySetDisplayMode(id, available.current, nullptr);
    return false;
  }
  return false;
}

CFTypeRef CreateMacPrivacyVirtualDisplay(CGDirectDisplayID& id, const MacViewportConfig& config) {
  auto* screen = CreateDisplay(kPrivacySerial, config);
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
