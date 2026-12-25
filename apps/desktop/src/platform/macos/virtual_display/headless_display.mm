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
constexpr uint32_t kExtensionSerial = 3;
constexpr uint32_t kAlternateExtensionSerial = 4;
constexpr uint32_t kAlternatePrivacySerial = 5;
constexpr uint32_t kMaxDisplayWidth = 3840;

bool MatchesDisplay(CGDirectDisplayID id, uint32_t serial) {
  return CGDisplayVendorNumber(id) == kVendor && CGDisplayModelNumber(id) == kProduct &&
         CGDisplaySerialNumber(id) == serial;
}

// Only install modes once, before exposing this display. WindowServer can
// abort if an active virtual display's mode table is replaced.
struct ViewportModes {
  std::vector<DisplayResolution> sizes;
  int max_width = 0;
  int max_height = 0;

  explicit ViewportModes(const MacViewportConfig& config) {
    const int scale = config.scale;
    const auto requested = config.requested;
    if (!ValidMacViewport(requested, scale)) return;
    const auto add = [&](DisplayResolution mode) {
      if (!ValidMacViewport(mode, scale)) return;
      // The framebuffer must fit the combined maxima, even across aspects.
      const int w = std::max(max_width, mode.width * scale);
      const int h = std::max(max_height, mode.height * scale);
      if (w * h > kMaxMacViewportPixels) return;
      for (auto prior : sizes) {
        if (prior == mode) return;
        // WindowServer generates the other density of a HiDPI timing.
        if (scale == 2 && (prior == DisplayResolution{mode.width * 2, mode.height * 2} ||
                           mode == DisplayResolution{prior.width * 2, prior.height * 2})) return;
      }
      sizes.push_back(mode);
      max_width = w;
      max_height = h;
    };
    add(requested);
    // Only previously applied sizes may cross orientations. Keep unverified
    // controller hints in the requested orientation.
    for (auto hint : config.hints)
      if ((hint.width < hint.height) == (requested.width < requested.height)) add(hint);
    for (auto mode : config.history.modes) add(mode);

    if (scale != 2) return;
    // Small HiDPI modes can be unusable unless advertised as native. Prefer
    // the most recent one if the requested size does not need that slot.
    // The guard selects and verifies the request before isolating the screen.
    constexpr DisplayResolution kDesktopMode{1024, 640};
    const auto regular = [](DisplayResolution mode) {
      return mode.width >= kDesktopMode.width && mode.height >= kDesktopMode.height;
    };
    if (regular(requested)) {
      for (auto mode : config.history.modes) {
        if (!mode.width || regular(mode)) continue;
        const auto it = std::find(sizes.begin(), sizes.end(), mode);
        if (it == sizes.end()) continue;
        std::iter_swap(sizes.begin(), it);
        break;
      }
    }
    // With only one regular desktop timing alongside a compact native mode,
    // macOS can hide the regular mode (e.g. 602x1218 and 1344x720). Include
    // a compatible timing within the existing framebuffer in that case.
    if (!regular(sizes.front()) && std::count_if(sizes.begin(), sizes.end(), regular) == 1)
      add(kDesktopMode);
  }
};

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
    const ViewportModes viewports(config);
    if (config.scale) {
      if (viewports.sizes.empty()) return nil;
      descriptor.maxPixelsWide = viewports.max_width;
      descriptor.maxPixelsHigh = viewports.max_height;
      const auto native = viewports.sizes.front();
      descriptor.sizeInMillimeters = CGSizeMake(native.width * 0.26, native.height * 0.26);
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
      const int hz = config.refresh == 120 || config.refresh == 144 ? config.refresh : 60;
      for (auto mode : viewports.sizes) add(mode.width, mode.height, hz);
      // HiDPI outputs already expose two densities. A 1x window can have
      // just one mode at its aspect ratio. Offer smaller desktops within
      // the same pixel budget without touching the live mode table.
      if (config.scale == 1) {
        const auto first = config.requested;
        for (int percent : {125, 150, 200}) {
          const int width = int(std::lround(first.width * 50.0 / percent)) * 2;
          const int height = int(std::lround(double(width) * first.height / first.width / 2)) * 2;
          const DisplayResolution mode{width, height};
          if (ValidMacViewport(mode, 1) && SameDisplayAspect(first, mode) &&
              std::find(viewports.sizes.begin(), viewports.sizes.end(), mode) == viewports.sizes.end())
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
  if (!ValidMacViewport(size, scale) ||
      (!MacHeadlessDisplay::IsPrivacyDisplay(id) && !MacHeadlessDisplay::IsExtension(id))) return false;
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
  auto* screen = CreateDisplay(config.source && MatchesDisplay(config.source, kPrivacySerial)
                                   ? kAlternatePrivacySerial : kPrivacySerial, config);
  if (!screen) return nullptr;
  id = screen.displayID;
  return CFBridgingRetain(screen);
}

MacHeadlessDisplay::~MacHeadlessDisplay() { Release(); }

const char* MacHeadlessDisplay::NameFor(CGDirectDisplayID id) {
  return MatchesDisplay(id, kHeadlessSerial) ? kCrossDeskVirtualDisplayName : nullptr;
}

bool MacHeadlessDisplay::IsPrivacyDisplay(CGDirectDisplayID id) {
  return MatchesDisplay(id, kPrivacySerial) || MatchesDisplay(id, kAlternatePrivacySerial);
}

bool MacHeadlessDisplay::IsExtension(CGDirectDisplayID id) {
  return MatchesDisplay(id, kExtensionSerial) || MatchesDisplay(id, kAlternateExtensionSerial);
}

bool MacHeadlessDisplay::CreateExtension() {
  return CreateReplacement(0, {});
}

void MacHeadlessDisplay::Swap(MacHeadlessDisplay& other) {
  std::swap(display_, other.display_);
  std::swap(display_id_, other.display_id_);
  std::swap(release_after_, other.release_after_);
}

bool MacHeadlessDisplay::CreateReplacement(CGDirectDisplayID current, const MacViewportConfig& config) {
  if (display_ || (current && !IsExtension(current))) return false;
  const auto serial = current && MatchesDisplay(current, kExtensionSerial)
                          ? kAlternateExtensionSerial : kExtensionSerial;
  std::vector<CGDirectDisplayID> online;
  if (!GetMacOnlineDisplays(online) || std::any_of(online.begin(), online.end(),
      [serial](auto id) { return MatchesDisplay(id, serial); })) return false;
  @autoreleasepool {
    auto* screen = CreateDisplay(serial, config);
    if (!screen) return false;
    display_ = CFBridgingRetain(screen);
    display_id_ = screen.displayID;
    release_after_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(2500);
    return true;
  }
}

CGDirectDisplayID MacHeadlessDisplay::ExtensionId() const {
  if (!display_ || CGDisplayIsActive(display_id_) != 1 || CGDisplayIsInMirrorSet(display_id_) ||
      !IsExtension(display_id_)) return kCGNullDirectDisplay;
  return display_id_;
}

void MacHeadlessDisplay::Release() {
  if (display_) {
    // Snug waits at least 2.5 s before retiring a newly created screen. A
    // rapid settings toggle must not tear it down mid-registration in WindowServer.
    CFTypeRef retiring = display_;
    display_ = nullptr;
    LOG_INFO("Retiring macOS virtual display: id={}", display_id_);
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
    // An extension can still be retiring when the last controller leaves.
    if (id == display_id_ || IsExtension(id) || IsSystemPlaceholder(id)) continue;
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
