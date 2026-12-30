/*
 *  Copyright (c) 2024 The WebRTC project authors. All Rights Reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#include "screen_capturer_sck.h"
#include "display_topology_mac.h"
#include "../virtual_display/headless_display.h"

#include <AppKit/AppKit.h>
#include <ApplicationServices/ApplicationServices.h>
#include <CoreGraphics/CoreGraphics.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/graphics/IOGraphicsLib.h>
#include <IOSurface/IOSurface.h>
#include <ScreenCaptureKit/ScreenCaptureKit.h>
#include <chrono>
#include <cstring>
#include <limits>
#include <map>
#include <set>
#include <mutex>
#include <vector>
#include "display_info.h"
#include <display_stream_id.h>
#include "rd_log.h"
#include "sdr_color.h"
#include "video_resolution_limit.h"
#include "privacy_controller.h"
#include "../privacy/privacy_capture_state.h"
#include "../privacy/privacy_display_off.h"
#include <algorithm>

using namespace crossdesk;

class ScreenCapturerSckImpl;

static const int kFullDesktopScreenId = -1;
static constexpr auto kCaptureStartTimeout = std::chrono::seconds(5);

enum class CaptureInterruption { failure, display_loss, user_stop };

static CaptureInterruption ClassifyCaptureError(NSError* error) {
  if ([error.domain isEqualToString:SCStreamErrorDomain]) {
    if (error.code == SCStreamErrorUserStopped) return CaptureInterruption::user_stop;
    if (error.code == SCStreamErrorNoCaptureSource || error.code == SCStreamErrorNoDisplayList)
      return CaptureInterruption::display_loss;
  }
  return CaptureInterruption::failure;
}

static std::string NSErrorToString(NSError *error) {
  if (!error) {
    return "";
  }

  const char *description = [error.localizedDescription UTF8String];
  const char *domain = [error.domain UTF8String];
  return std::string(domain ? domain : "NSError") + ":" +
      std::to_string(error.code) + " " + (description ? description : "");
}

static void RetainCapturedPixelBuffer(void *owner) {
  if (owner) {
    CVPixelBufferRetain(static_cast<CVPixelBufferRef>(owner));
  }
}

static void ReleaseCapturedPixelBuffer(void *owner) {
  if (owner) {
    CVPixelBufferRelease(static_cast<CVPixelBufferRef>(owner));
  }
}

static int CopyCapturedPixelBufferToNv12(void *owner, uint8_t *destination,
                                         size_t destination_size) {
  auto pixel_buffer = static_cast<CVPixelBufferRef>(owner);
  if (!pixel_buffer || !destination ||
      !CVPixelBufferIsPlanar(pixel_buffer) ||
      CVPixelBufferGetPlaneCount(pixel_buffer) < 2) {
    return -1;
  }
  const OSType pixel_format = CVPixelBufferGetPixelFormatType(pixel_buffer);
  if (pixel_format != kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange &&
      pixel_format != kCVPixelFormatType_420YpCbCr8BiPlanarFullRange) {
    return -1;
  }

  const size_t width = CVPixelBufferGetWidth(pixel_buffer);
  const size_t height = CVPixelBufferGetHeight(pixel_buffer);
  const size_t required_size = width * height * 3U / 2U;
  if (destination_size < required_size ||
      CVPixelBufferLockBaseAddress(pixel_buffer,
                                   kCVPixelBufferLock_ReadOnly) !=
          kCVReturnSuccess) {
    return -1;
  }

  const auto *y_plane = static_cast<const uint8_t *>(
      CVPixelBufferGetBaseAddressOfPlane(pixel_buffer, 0));
  const auto *uv_plane = static_cast<const uint8_t *>(
      CVPixelBufferGetBaseAddressOfPlane(pixel_buffer, 1));
  const size_t y_stride = CVPixelBufferGetBytesPerRowOfPlane(pixel_buffer, 0);
  const size_t uv_stride = CVPixelBufferGetBytesPerRowOfPlane(pixel_buffer, 1);
  int result = 0;
  if (!y_plane || !uv_plane || y_stride < width || uv_stride < width) {
    result = -1;
  } else {
    for (size_t row = 0; row < height; ++row) {
      std::memcpy(destination + row * width, y_plane + row * y_stride, width);
    }
    uint8_t *uv_destination = destination + width * height;
    for (size_t row = 0; row < height / 2U; ++row) {
      std::memcpy(uv_destination + row * width,
                  uv_plane + row * uv_stride, width);
    }
  }
  CVPixelBufferUnlockBaseAddress(pixel_buffer, kCVPixelBufferLock_ReadOnly);
  if (result == 0) {
    CFTypeRef matrix = CVBufferCopyAttachment(
        pixel_buffer, kCVImageBufferYCbCrMatrixKey, nullptr);
    const minirtc::SdrColor color{
        pixel_format == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange,
        matrix && CFEqual(matrix, kCVImageBufferYCbCrMatrix_ITU_R_709_2)};
    if (matrix) CFRelease(matrix);
    color.Normalize(destination, width, height);
  }
  return result;
}

// The ScreenCaptureKit API was available in macOS 12.3, but full-screen capture
// was reported to be broken before macOS 13 - see http://crbug.com/40234870.
// `SCContentFilter.contentRect`, `SCContentFilter.pointPixelScale`, and
// `SCStreamConfiguration.captureResolution` require macOS 14. This capturer
// runs on macOS 13+, so derive display geometry from CoreGraphics instead.
@interface SckHelper : NSObject <SCStreamDelegate, SCStreamOutput>

- (instancetype)initWithCapturer:(ScreenCapturerSckImpl *)capturer;

- (void)onShareableContentCreated:(SCShareableContent *)content generation:(uint64_t)generation
                       revision:(uint64_t)revision error:(NSError*)error;

// Called just before the capturer is destroyed. This avoids a dangling pointer,
// and prevents any new calls into a deleted capturer. If any method-call on the
// capturer is currently running on a different thread, this blocks until it
// completes.
- (void)releaseCapturer;
- (void)privacyCoversChanged:(NSNotification*)notification;
- (void)scheduleHealthCheck:(uint64_t)session;
- (void)updateConstantFrameTimer:(BOOL)enabled fps:(int)fps;
- (void)configurationFinished:(SCStream*)stream generation:(uint64_t)generation
                     revision:(uint64_t)revision complete:(BOOL)complete
                configuration:(SCStreamConfiguration*)configuration error:(NSError*)error;
@end

class ScreenCapturerSckImpl : public ScreenCapturer {
 public:
  explicit ScreenCapturerSckImpl();

  ScreenCapturerSckImpl(const ScreenCapturerSckImpl &) = delete;
  ScreenCapturerSckImpl &operator=(const ScreenCapturerSckImpl &) = delete;
  ~ScreenCapturerSckImpl();

 public:
  int Init(const int fps, cb_desktop_data cb) override;
  void SetCaptureFrameRate(int fps) override;
  void SetConstantFrameRate(bool enabled) override;
  void SetPrivacyController(PrivacyController* privacy) override { privacy_ = privacy; }

  int Start(bool show_cursor) override;

  int SwitchTo(int monitor_index) override;

  int Destroy() override;

  int Stop() override;

  int Pause(int monitor_index) override { return 0; }

  int Resume(int monitor_index) override { return 0; }

  std::vector<DisplayInfo> GetDisplayInfoList() override {
    std::lock_guard<std::mutex> lock(lock_);
    std::vector<DisplayInfo> displays;
    displays.reserve(slots_.size());
    for (const auto& slot : slots_) {
      displays.push_back(slot.info);
      if (!slot.id) displays.back().stream = {};
    }
    if (capture_requested_ && !stream_running_ && !displays.empty() &&
        (!managed_ || !current_display_ || recovery_pending_)) {
      // Preserve the negotiated slot, but suspend input until SCK has a target.
      MacCaptureOutput::Suspend(displays[current_monitor_index_]);
    }
    return displays;
  }
  int ResetToInitialMonitor() override;
  bool RefreshIdleDisplays(const std::function<bool(size_t)>& accept) override;

 private:
  std::vector<MacCaptureOutput> slots_;
  int fps_ = 60;
  bool constant_fps_ = false;
  bool show_cursor_ = false;
  bool capture_requested_ = false;
  // Start() accepts an asynchronous request. Only its completion marks the
  // native stream running; recovery stays active until Stop()/Destroy().
  bool stream_running_ = false;
  bool received_frame_ = false;
  bool recovery_pending_ = false;
  bool awaiting_recovery_filter_ = false;
  unsigned recovery_attempt_ = 0;
  uint64_t capture_session_ = 0;
  using Clock = std::chrono::steady_clock;
  Clock::time_point capture_attempt_started_{};
  Clock::time_point configuration_started_{};
  Clock::time_point suspended_since_{};
  Clock::time_point next_recovery_{};
  Clock::time_point refresh_displays_after_{};
  // ARC holds one SCK surface for late viewers and receiver recovery.
  id __strong idle_image_ = nil;
  Clock::time_point last_delivery_{};
  void SetCaptureDisplays(const std::vector<CGDirectDisplayID>& display_ids);
  bool invalid_stream_id_logged_ = false;
  bool native_output_logged_ = false;
  // Only the primary capturer owns privacy transitions. Independent streams
  // follow the published covers and must keep their requested physical target.
  PrivacyController* privacy_ = nullptr;
  uint64_t configuration_generation_ = 0;
  bool configuration_in_flight_ = false;
  bool reconfigure_pending_ = false;
  SCStreamConfiguration* __strong applied_configuration_ = nil;
  uint64_t applied_filter_revision_ = 0;

 public:
  // Called by SckHelper when shareable content is returned by ScreenCaptureKit. `content` will be
  // nil if an error occurred. May run on an arbitrary thread.
  void OnShareableContentCreated(SCShareableContent *content, uint64_t generation,
                                uint64_t revision, NSError* error);
  void ConfigurationFinished(SCStream* source, uint64_t generation, uint64_t revision,
                             bool complete, SCStreamConfiguration* configuration,
                             NSError* error);
  void RetryPrivacyFilter();
  bool CheckCaptureHealth(uint64_t session);
  void RepeatConstantFrame();
  void CaptureConfigurationChanged() { StartOrReconfigureCapturer(); }
  struct Probe {
    std::atomic<bool> done{false};
    bool valid = false;
    uint64_t privacy = 0;
    std::set<CGDirectDisplayID> shareable;
  };
  std::shared_ptr<Probe> probe_;
  Clock::time_point settle_after_{};
  bool managed_ = false;
  bool topology_changed_ = false;
  Clock::time_point probe_started_{};
  std::string FrameStream() const {
    const size_t index = current_monitor_index_;
    if (!current_display_) return {};
    if (!managed_) return current_stream_id_;
    return index < slots_.size() ? slots_[index].info.stream.stream_id : "";
  }
  bool RefreshActiveDisplays(size_t baseline, bool connected, bool force);
  void ScreenParametersChanged(CGDirectDisplayID retired) {
    bool reconfigure = false;
    std::vector<CGDirectDisplayID> online;
    const bool complete = GetMacOnlineDisplays(online);
    {
      std::lock_guard lock(lock_);
      refresh_displays_after_ = Clock::now() + std::chrono::seconds(2);
      settle_after_ = refresh_displays_after_;
      probe_.reset();
      if (current_display_ && stream_running_ && applied_configuration_) {
        const auto bounds = CGDisplayBounds(current_display_);
        const auto& info = slots_[current_monitor_index_].info;
        reconfigure = info.left != bounds.origin.x || info.top != bounds.origin.y ||
            info.width != bounds.size.width || info.height != bounds.size.height ||
            applied_filter_revision_ != GetMacPrivacyCaptureState().revision ||
            CGDisplayPixelsWide(current_display_) != pixel_width_ ||
            CGDisplayPixelsHigh(current_display_) != pixel_height_;
      } else {
        reconfigure = true;
      }
      // Removal cannot wait for the debounce timer. Only an explicit loss
      // or absence from a complete snapshot can revoke an existing binding.
      const auto privacy = GetMacPrivacyCaptureState();
      for (auto& slot : slots_) {
        const auto mapped = slot.id;
        if (!mapped || (privacy.IsolatedTarget() && mapped != retired)) continue;
        const bool gone = complete && std::find(online.begin(), online.end(), mapped) == online.end();
        if (!gone && (retired != mapped || CGDisplayIsOnline(mapped) == 1)) continue;
        // The guard disables the source before it can announce the new
        // capture target. Its temporary output borrows this stream binding.
        if (mapped != retired && MacDisplayLease::PreservesDisplay(mapped)) continue;
        if (current_display_ == mapped) {
          current_display_ = kCGNullDirectDisplay;
          reconfigure = true;
        }
        slot.Retire();
        topology_changed_ = true;
      }
      if (reconfigure) idle_image_ = nil;
    }
    if (reconfigure) StartOrReconfigureCapturer();
  }
  size_t pixel_width_ = 0, pixel_height_ = 0;
  void CaptureStopped(SCStream* source, NSError* error);
  void CaptureSuspended(SCStream* source);
  // Called by SckHelper to notify of a newly captured frame. May run on an arbitrary thread.
  void OnNewCVPixelBuffer(SCStream* source, CVPixelBufferRef pixelBuffer, uint64_t display_time);

 private:
  // Called when starting the capturer or the configuration has changed (either from a
  // SwitchTo() call, or the screen-resolution has changed). This tells SCK to fetch new
  // shareable content, and the completion-handler will either start a new stream, or reconfigure
  // the existing stream. Runs on the caller's thread.
  void StartOrReconfigureCapturer();
  void RecoverCapture(uint64_t generation, const std::string& reason,
                      CaptureInterruption cause = CaptureInterruption::failure,
                      SCStream* stopped_stream = nil);
  // Helper object to receive Objective-C callbacks from ScreenCaptureKit and call into this C++
  // object. The helper may outlive this C++ instance, if a completion-handler is passed to
  // ScreenCaptureKit APIs and the C++ object is deleted before the handler executes.
  SckHelper *__strong helper_ = nil;
  // Callback for returning captured frames to the caller. ScreenCaptureKit may
  // invoke it on its sample-handler queue.
  cb_desktop_data _on_data = nullptr;
  // Guards some variables that may be accessed on different threads.
  std::mutex lock_;
  // Provides captured desktop frames.
  SCStream *__strong stream_ = nil;
  // Currently selected display, or 0 if the full desktop is selected. This capturer does not
  // support full-desktop capture, and will fall back to the first display.
  CGDirectDisplayID current_display_ = 0;
  bool capturing_privacy_display_ = false;
  int initial_monitor_index_ = 0;
  int current_monitor_index_ = 0;
  std::string current_stream_id_;
};

static std::string NSStringToUtf8(NSString *value) {
  if (!value || value.length == 0) return "";
  const char *utf8 = value.UTF8String;
  return utf8 ? utf8 : "";
}

static std::string GetAppKitDisplayName(CGDirectDisplayID display_id) {
  if (@available(macOS 10.15, *)) {
    @autoreleasepool {
      for (NSScreen *screen in NSScreen.screens) {
        NSNumber *screen_number = screen.deviceDescription[@"NSScreenNumber"];
        if (screen_number && screen_number.unsignedIntValue == display_id) {
          return NSStringToUtf8(screen.localizedName);
        }
      }
    }
  }
  return "";
}

std::string GetDisplayName(CGDirectDisplayID display_id) {
  // WindowServer can publish the new ID before NSScreen updates its names.
  if (const char* name = MacHeadlessDisplay::NameFor(display_id)) return name;

  // IODisplayConnect is no longer exposed for some external displays on
  // modern Apple Silicon Macs. NSScreen is the system-owned source for the
  // user-visible name and maps directly to CGDirectDisplayID.
  std::string appkit_name = GetAppKitDisplayName(display_id);
  if (!appkit_name.empty()) return appkit_name;

  // Keep the IOKit path for older macOS versions and display drivers.
  io_iterator_t iter;
  io_service_t serv = 0, matched_serv = 0;

  CFMutableDictionaryRef matching = IOServiceMatching("IODisplayConnect");
  if (IOServiceGetMatchingServices(kIOMainPortDefault, matching, &iter) != KERN_SUCCESS) {
    return "";
  }

  while ((serv = IOIteratorNext(iter)) != 0) {
    CFDictionaryRef info = IODisplayCreateInfoDictionary(serv, kIODisplayOnlyPreferredName);
    if (info) {
      CFNumberRef vendorID = (CFNumberRef)CFDictionaryGetValue(info, CFSTR(kDisplayVendorID));
      CFNumberRef productID = (CFNumberRef)CFDictionaryGetValue(info, CFSTR(kDisplayProductID));
      uint32_t vID = 0, pID = 0;
      if (vendorID && productID && CFNumberGetValue(vendorID, kCFNumberIntType, &vID) &&
          CFNumberGetValue(productID, kCFNumberIntType, &pID) &&
          vID == CGDisplayVendorNumber(display_id) && pID == CGDisplayModelNumber(display_id)) {
        matched_serv = serv;
        CFRelease(info);
        break;
      }
      CFRelease(info);
    }
    IOObjectRelease(serv);
  }
  IOObjectRelease(iter);

  if (!matched_serv) return "";

  CFDictionaryRef display_info =
      IODisplayCreateInfoDictionary(matched_serv, kIODisplayOnlyPreferredName);
  IOObjectRelease(matched_serv);
  if (!display_info) return "";

  CFDictionaryRef product_name_dict =
      (CFDictionaryRef)CFDictionaryGetValue(display_info, CFSTR(kDisplayProductName));
  std::string result;
  if (product_name_dict) {
    CFIndex count = CFDictionaryGetCount(product_name_dict);
    if (count > 0) {
      std::vector<const void *> keys(count);
      std::vector<const void *> values(count);
      CFDictionaryGetKeysAndValues(product_name_dict, keys.data(), values.data());
      CFStringRef name_ref = (CFStringRef)values[0];
      if (name_ref) {
        CFIndex maxSize =
            CFStringGetMaximumSizeForEncoding(CFStringGetLength(name_ref), kCFStringEncodingUTF8) +
            1;
        std::vector<char> buffer(maxSize);
        if (CFStringGetCString(name_ref, buffer.data(), buffer.size(), kCFStringEncodingUTF8)) {
          result = buffer.data();
        }
      }
    }
  }
  CFRelease(display_info);
  return result;
}

ScreenCapturerSckImpl::ScreenCapturerSckImpl() {
  helper_ = [[SckHelper alloc] initWithCapturer:this];
}

ScreenCapturerSckImpl::~ScreenCapturerSckImpl() {
  Destroy();
}

static void RemoveExtensions(std::vector<CGDirectDisplayID>& ids) {
  ids.erase(std::remove_if(ids.begin(), ids.end(), MacHeadlessDisplay::IsExtension), ids.end());
}

static bool GetOnlineCaptureDisplays(std::vector<CGDirectDisplayID>& displays) {
  if (!GetMacOnlineDisplays(displays)) return false;
  displays.erase(std::remove_if(displays.begin(), displays.end(),
                                [](CGDirectDisplayID id) {
                                  return CGDisplayMirrorsDisplay(id) != kCGNullDirectDisplay;
                                }),
                 displays.end());
  return true;
}

int ScreenCapturerSckImpl::Init(const int fps, cb_desktop_data cb) {
  if (!cb) {
    LOG_ERROR("Screen capturer callback is null");
    return -1;
  }

  _on_data = cb;
  fps_ = fps > 0 ? fps : 60;
  native_output_logged_ = false;

  if (@available(macOS 10.15, *)) {
    bool has_permission = CGPreflightScreenCaptureAccess();
    if (!has_permission) {
      LOG_ERROR("Screen recording permission not granted");
      return -1;
    }
  }

  if (!privacy_) {
    // Independent windows select an exact, already approved CG display ID.
    // Start() verifies that target asynchronously with ScreenCaptureKit.
    std::vector<CGDirectDisplayID> online;
    if (!GetOnlineCaptureDisplays(online)) return -1;
    online.erase(std::remove_if(online.begin(), online.end(), MacHeadlessDisplay::IsPrivacyDisplay),
                 online.end());
    std::lock_guard lock(lock_);
    SetCaptureDisplays(online);
    return 0;
  }

  dispatch_semaphore_t sema = dispatch_semaphore_create(0);
  __block SCShareableContent *content = nil;
  __block NSError *capture_error = nil;

  [SCShareableContent
      getShareableContentWithCompletionHandler:^(SCShareableContent *result, NSError *error) {
        if (error) {
          capture_error = error;
          LOG_ERROR("Failed to get shareable content: {}", NSErrorToString(error));
        } else {
          content = result;
        }
        dispatch_semaphore_signal(sema);
      }];
  const bool completed = dispatch_semaphore_wait(
      sema, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC)) == 0;
  if (completed && [capture_error.domain isEqualToString:SCStreamErrorDomain] &&
      capture_error.code == SCStreamErrorUserDeclined) {
    return -1;
  }

  std::vector<CGDirectDisplayID> display_ids;
  if (completed && !capture_error) {
    for (SCDisplay *display in content.displays) {
      if (display.displayID && CGDisplayIsOnline(display.displayID) == 1)
        display_ids.push_back(display.displayID);
    }
  }

  if (display_ids.empty()) {
    // Sleeping displays can disappear from ScreenCaptureKit before a peer
    // negotiates its streams. CoreGraphics can still enumerate online outputs.
    GetOnlineCaptureDisplays(display_ids);
    LOG_WARN("ScreenCaptureKit display enumeration unavailable; found {} online displays",
             display_ids.size());
  } else {
    // During wake, ScreenCaptureKit may list only a secondary display.
    // Reserve the primary built-in display's slot before negotiating streams.
    const CGDirectDisplayID primary = CGMainDisplayID();
    if (CGDisplayIsBuiltin(primary) == 1 && CGDisplayIsOnline(primary) == 1 &&
        CGDisplayMirrorsDisplay(primary) == kCGNullDirectDisplay &&
        std::find(display_ids.begin(), display_ids.end(), primary) ==
            display_ids.end()) {
      display_ids.insert(display_ids.begin(), primary);
    }
  }
  // An extension has its own independent capture. Never negotiate it again
  // as a regular monitor while WindowServer is retiring a previous session.
  RemoveExtensions(display_ids);
  display_ids.erase(std::remove_if(display_ids.begin(), display_ids.end(), [](auto id) {
    return MacHeadlessDisplay::IsPrivacyDisplay(id) || CGDisplayMirrorsDisplay(id);
  }), display_ids.end());
  if (display_ids.size() > kMaxResolutionDisplays) display_ids.resize(kMaxResolutionDisplays);
  std::lock_guard lock(lock_);
  SetCaptureDisplays(display_ids);
  return 0;
}

static std::string DisplayIdentity(CGDirectDisplayID id) {
  CFUUIDRef uuid = CGDisplayCreateUUIDFromDisplayID(id);
  if (!uuid) return {};
  NSString* value = CFBridgingRelease(CFUUIDCreateString(nullptr, uuid));
  CFRelease(uuid);
  return value ? std::string(value.UTF8String) : std::string{};
}

void ScreenCapturerSckImpl::SetCaptureDisplays(const std::vector<CGDirectDisplayID>& display_ids) {
  slots_.clear();
  probe_.reset();
  managed_ = false;
  if (display_ids.empty()) {
    // Reserve Display1 until WindowServer provides a physical output.
    slots_.push_back({0, {}, {nullptr, MakeDisplayStreamId(0), true, 0, 0, 0, 0}});
    slots_.back().info.stream.binding = 1;
  }
  for (CGDirectDisplayID display_id : display_ids) {
    CGRect bounds = CGDisplayBounds(display_id);
    bool is_primary = CGDisplayIsMain(display_id) == 1;

    std::string name = GetDisplayName(display_id);
    if (name.empty()) {
      name = MakeDisplayStreamId(slots_.size());
    }

    LOG_INFO("macOS display discovered: index={}, display_id={}, name='{}'",
             slots_.size(), display_id, name);

    DisplayInfo info((void *)(uintptr_t)display_id, name, is_primary,
                     static_cast<int>(bounds.origin.x), static_cast<int>(bounds.origin.y),
                     static_cast<int>(bounds.origin.x + bounds.size.width),
                     static_cast<int>(bounds.origin.y + bounds.size.height));

    info.stream = {1, MakeDisplayStreamId(slots_.size())};
    slots_.push_back({display_id, DisplayIdentity(display_id), info});
  }
  initial_monitor_index_ = 0;
  current_monitor_index_ = initial_monitor_index_;
  current_display_ = slots_[current_monitor_index_].id;
  current_stream_id_ = MakeDisplayStreamId(current_monitor_index_);
}

bool ScreenCapturerSck::RefreshActiveDisplays(size_t baseline, bool connected, bool force) {
  auto* impl = static_cast<ScreenCapturerSckImpl*>(screen_capturer_sck_impl_.get());
  return impl && impl->RefreshActiveDisplays(baseline, connected, force);
}

bool ScreenCapturerSckImpl::RefreshActiveDisplays(size_t baseline, bool connected, bool force) {
  std::unique_lock lock(lock_);
  const auto now = Clock::now();
  if (!connected) {
    if (managed_) {
      managed_ = false;
      probe_.reset();
      refresh_displays_after_ = std::max(refresh_displays_after_, now);
    }
    return false;
  }
  if (!managed_ || force) {
    managed_ = true;
    topology_changed_ = true;
    if (!probe_ && settle_after_ == Clock::time_point{}) settle_after_ = now;
  }
  const bool changed = std::exchange(topology_changed_, false);
  if (settle_after_ == Clock::time_point{} || now < settle_after_) return changed;
  auto privacy = GetMacPrivacyCaptureState();
  if (privacy.IsolatedTarget() || privacy.revision != privacy.applied_revision) {
    probe_.reset();
    settle_after_ = now + std::chrono::seconds(1);
    return changed;
  }
  if (!probe_) {
    probe_started_ = now;
    auto probe = probe_ = std::make_shared<Probe>();
    probe->privacy = privacy.revision;
    lock.unlock();
    // The completion owns only this probe. A later notification or teardown
    // can discard it without waiting for WindowServer or accessing the owner.
    [SCShareableContent getShareableContentExcludingDesktopWindows:NO
        onScreenWindowsOnly:NO completionHandler:^(SCShareableContent* content, NSError* error) {
      if (content && !error) {
        for (SCDisplay* display in content.displays) probe->shareable.insert(display.displayID);
        probe->valid = true;
      }
      probe->done.store(true);
    }];
    return changed;
  }
  if (!probe_->done.load()) {
    if (now - probe_started_ > std::chrono::seconds(5)) {
      probe_.reset();
      settle_after_ = now + std::chrono::seconds(1);
    }
    return changed;
  }
  auto probe = std::move(probe_);
  settle_after_ = now + std::chrono::seconds(1);
  std::vector<CGDirectDisplayID> ids;
  if (!probe->valid || probe->privacy != privacy.revision || !GetOnlineCaptureDisplays(ids))
    return changed;
  RemoveExtensions(ids);
  ids.erase(std::remove_if(ids.begin(), ids.end(), MacHeadlessDisplay::IsPrivacyDisplay), ids.end());
  std::map<CGDirectDisplayID, std::string> identities;
  for (auto id : ids) identities[id] = DisplayIdentity(id);
  bool retry = false;
  for (auto& slot : slots_) {
    const auto id = slot.id;
    if (!id) continue;
    const auto found = identities.find(id);
    if (found != identities.end() && SameMacOutput(slot.identity, found->second)) continue;
    if (found == identities.end() && MacDisplayLease::PreservesDisplay(id)) {
      retry = true;
      continue;
    }
    if (current_display_ == id) {
      idle_image_ = nil;
      current_display_ = kCGNullDirectDisplay;
    }
    slot.Retire();
  }
  for (auto id : ids) {
    const CGRect bounds = CGDisplayBounds(id);
    const int slot = MacCaptureSlot(slots_, baseline, id);
    if (slot < 0) {
      LOG_WARN("No free display slot for macOS output {}", id);
      continue;
    }
    const bool existing = size_t(slot) < slots_.size() && slots_[slot].id == id;
    if (!probe->shareable.count(id) || CGRectIsEmpty(bounds)) {
      retry = true;
      // SCK may lag CoreGraphics. Suspend the view without retiring its ID.
      if (existing) MacCaptureOutput::Suspend(slots_[slot].info);
      continue;
    }
    if (slots_.size() <= size_t(slot)) slots_.resize(slot + 1);
    auto& output = slots_[slot];
    auto name = GetDisplayName(id);
    DisplayInfo info(reinterpret_cast<void*>(uintptr_t(id)),
        name.empty() ? MakeDisplayStreamId(slot) : name, CGDisplayIsMain(id) == 1,
        CGRectGetMinX(bounds), CGRectGetMinY(bounds), CGRectGetMaxX(bounds), CGRectGetMaxY(bounds));
    info.stream = output.info.stream;
    if (!existing) {
      output.id = id;
      info.stream.stream_id = MakeDisplayStreamId(slot) + "-g" + std::to_string(++info.stream.binding);
    }
    if (!identities[id].empty()) output.identity = identities[id];
    output.info = info;
  }
  if (!retry) settle_after_ = {};
  return true;
}

bool ScreenCapturerSckImpl::RefreshIdleDisplays(const std::function<bool(size_t)>& accept) {
  std::lock_guard lock(lock_);
  const auto now = Clock::now();
  if (managed_ || capture_requested_ || refresh_displays_after_ == Clock::time_point{} ||
      now < refresh_displays_after_) return false;

  // WindowServer can report several intermediate layouts during a mode switch.
  // Keep the previous snapshot on enumeration failure or concurrent admission.
  refresh_displays_after_ = now + std::chrono::seconds(1);
  std::vector<CGDirectDisplayID> ids;
  if (!GetOnlineCaptureDisplays(ids)) return false;
  if (privacy_) {
    RemoveExtensions(ids);
    ids.erase(std::remove_if(ids.begin(), ids.end(), MacHeadlessDisplay::IsPrivacyDisplay), ids.end());
    if (ids.size() > kMaxResolutionDisplays) ids.resize(kMaxResolutionDisplays);
  }
  if (!accept(std::max<size_t>(1, ids.size()))) return false;
  // Keep surviving displays in their previous slots when WindowServer changes
  // enumeration order. Fill a vacated slot with a replacement or a new screen.
  for (size_t slot = 0; slot < ids.size() && slot < slots_.size(); ++slot) {
    const auto previous = slots_[slot].id;
    const auto found = std::find(ids.begin(), ids.end(), previous);
    if (found != ids.end()) std::iter_swap(ids.begin() + slot, found);
  }
  SetCaptureDisplays(ids);
  refresh_displays_after_ = {};
  return true;
}

int ScreenCapturerSckImpl::Start(bool show_cursor) {
  SckHelper* helper;
  uint64_t session;
  bool constant_fps = false;
  int fps = 60;
  {
    std::lock_guard<std::mutex> lock(lock_);
    if (slots_.empty() || !helper_) {
      LOG_ERROR("Cannot start capturer: display info not initialized");
      return -1;
    }
    if (capture_requested_) return 0;
    show_cursor_ = show_cursor;
    capture_requested_ = true;
    stream_running_ = received_frame_ = recovery_pending_ = false;
    recovery_attempt_ = 0;
    suspended_since_ = {};
    capture_attempt_started_ = Clock::now();
    session = ++capture_session_;
    helper = helper_;
    constant_fps = constant_fps_;
    fps = fps_;
    invalid_stream_id_logged_ = false;
    native_output_logged_ = false;
  }
  [helper scheduleHealthCheck:session];
  [helper updateConstantFrameTimer:constant_fps fps:fps];
  StartOrReconfigureCapturer();
  return 0;
}

int ScreenCapturerSckImpl::SwitchTo(int monitor_index) {
  bool should_reconfigure = false;
  {
    std::lock_guard<std::mutex> lock(lock_);
    if (monitor_index < 0 || size_t(monitor_index) >= slots_.size()) {
      LOG_WARN("SwitchTo skipped, invalid monitor_index={}, displays={}",
               monitor_index, slots_.size());
      return -1;
    }
    const auto target_display = slots_[monitor_index].id;
    if (managed_ && !target_display) return -1;
    if (current_monitor_index_ != monitor_index || current_display_ != target_display) {
      // Samples queued by the old target must retain their old source identity.
      idle_image_ = nil;
      if (stream_) [stream_ stopCaptureWithCompletionHandler:nil];
      stream_ = nil;
      ++configuration_generation_;
      configuration_in_flight_ = reconfigure_pending_ = recovery_pending_ = false;
      stream_running_ = received_frame_ = false;
      applied_configuration_ = nil;
      capture_attempt_started_ = Clock::now();
    }
    current_monitor_index_ = monitor_index;
    current_display_ = target_display;
    current_stream_id_ = MakeDisplayStreamId(monitor_index);
    should_reconfigure = capture_requested_;
  }
  if (should_reconfigure) {
    StartOrReconfigureCapturer();
  }
  return 0;
}

int ScreenCapturerSckImpl::ResetToInitialMonitor() {
  const int target = initial_monitor_index_;
  bool should_reconfigure = false;
  {
    std::lock_guard<std::mutex> lock(lock_);
    if (target < 0 || size_t(target) >= slots_.size()) {
      LOG_WARN("ResetToInitialMonitor skipped, invalid monitor_index={}", target);
      return -1;
    }
    const auto target_display = slots_[target].id;
    if (current_display_ == target_display &&
        current_monitor_index_ == target) {
      return 0;
    }
    current_monitor_index_ = target;
    idle_image_ = nil;
    current_display_ = target_display;
    current_stream_id_ = MakeDisplayStreamId(target);
    should_reconfigure = capture_requested_ && stream_ != nil;
  }

  // Resetting session state must not create a capture stream. Preserve the
  // selected monitor for the next Start(), and only reconfigure an active one.
  if (should_reconfigure) {
    StartOrReconfigureCapturer();
  }
  return 0;
}

int ScreenCapturerSckImpl::Destroy() {
  Stop();
  SckHelper *helper_to_release = nil;
  {
    std::lock_guard<std::mutex> lock(lock_);
    current_display_ = 0;
    current_stream_id_.clear();
    _on_data = nullptr;
    helper_to_release = helper_;
    helper_ = nil;
  }

  [helper_to_release releaseCapturer];

  return 0;
}

void ScreenCapturerSckImpl::SetCaptureFrameRate(int fps) {
  SckHelper* helper = nil;
  bool constant_fps = false;
  bool running = false;
  {
    std::lock_guard lock(lock_);
    if (fps <= 0 || fps_ == fps) return;
    fps_ = fps;
    helper = helper_;
    constant_fps = constant_fps_;
    running = capture_requested_;
  }
  if (helper && running && constant_fps) {
    [helper updateConstantFrameTimer:YES fps:fps];
  }
  StartOrReconfigureCapturer();
}

void ScreenCapturerSckImpl::SetConstantFrameRate(bool enabled) {
  SckHelper* helper = nil;
  int fps = 60;
  bool running = false;
  {
    std::lock_guard lock(lock_);
    if (constant_fps_ == enabled) return;
    constant_fps_ = enabled;
    helper = helper_;
    fps = fps_;
    running = capture_requested_;
  }
  if (helper) {
    [helper updateConstantFrameTimer:(enabled && running) fps:fps];
  }
}

int ScreenCapturerSckImpl::Stop() {
  SckHelper* helper = nil;
  {
    std::lock_guard<std::mutex> lock(lock_);
    helper = helper_;
    capture_requested_ = false;
    awaiting_recovery_filter_ = false;
    stream_running_ = received_frame_ = recovery_pending_ = false;
    idle_image_ = nil;
    recovery_attempt_ = 0;
    suspended_since_ = {};
    ++capture_session_;
    configuration_in_flight_ = reconfigure_pending_ = false;
    applied_configuration_ = nil;
    ++configuration_generation_;
    if (stream_) {
      LOG_INFO("Stopping stream");
      [stream_ stopCaptureWithCompletionHandler:nil];
      stream_ = nil;
    }
    if (privacy_) privacy_->CaptureChanged(false);
  }
  if (helper) [helper updateConstantFrameTimer:NO fps:60];

  return 0;
}

void ScreenCapturerSckImpl::OnShareableContentCreated(SCShareableContent *content,
                                                     uint64_t generation, uint64_t revision,
                                                     NSError* error) {
  {
    std::lock_guard<std::mutex> lock(lock_);
    if (!capture_requested_ || generation != configuration_generation_) {
      LOG_INFO("Ignoring stale ScreenCaptureKit display refresh after stop");
      return;
    }
    configuration_in_flight_ = false;
  }

  // The window list belongs to the privacy revision present when the request
  // was issued. A newer cover must be enumerated by a new request.
  if (GetMacPrivacyCaptureState().revision != revision) {
    StartOrReconfigureCapturer();
    return;
  }

  if (error || !content) {
    RecoverCapture(generation, "getShareableContent failed: " + NSErrorToString(error),
                   ClassifyCaptureError(error));
    return;
  }

  if (!content.displays || content.displays.count == 0) {
    RecoverCapture(generation, "getShareableContent returned no displays",
                   CaptureInterruption::display_loss);
    return;
  }

  // SCK can still return a detached display alongside its replacement. Never
  // select an offline entry, even by index or as the first-display fallback.
  std::vector<CGDirectDisplayID> online;
  if (!GetMacOnlineDisplays(online)) {
    RecoverCapture(generation, "Could not verify online displays", CaptureInterruption::display_loss);
    return;
  }
  const auto is_online = [&](CGDirectDisplayID id) {
    return id && std::find(online.begin(), online.end(), id) != online.end();
  };
  SCDisplay *captured_display = nil;
  bool show_cursor = false;
  {
    std::lock_guard<std::mutex> lock(lock_);
    if (!capture_requested_ || generation != configuration_generation_) return;

    int logical_index = current_monitor_index_;
    if (logical_index < 0 ||
        logical_index >= static_cast<int>(slots_.size())) {
      logical_index = 0;
    }

    const auto privacy_display = GetMacPrivacyCaptureState().IsolatedTarget();
    if (capturing_privacy_display_ && !privacy_display)
      current_display_ = slots_[logical_index].id;
    capturing_privacy_display_ = privacy_display != 0;
    const bool current_online = is_online(current_display_);
    const CGDirectDisplayID mirror_source = current_online
        ? CGDisplayMirrorsDisplay(current_display_) : kCGNullDirectDisplay;
    SCDisplay* fallback = nil;
    int slot = 0;
    for (SCDisplay *display in content.displays) {
      if (!is_online(display.displayID)) continue;
      if (privacy_display) {
        if (privacy_ ? display.displayID == privacy_display :
            (current_display_ == display.displayID && MacHeadlessDisplay::IsExtension(current_display_) &&
             !CGDisplayIsInMirrorSet(current_display_))) {
          captured_display = display;
          break;
        }
        continue;
      }
      if (MacHeadlessDisplay::IsPrivacyDisplay(display.displayID) ||
          (privacy_ && MacHeadlessDisplay::IsExtension(display.displayID))) continue;
      if (mirror_source != kCGNullDirectDisplay && mirror_source == display.displayID) {
        captured_display = display;
        break;
      }
      if (current_display_ == display.displayID) {
        captured_display = display;
      }
      if (!fallback || slot == logical_index) fallback = display;
      ++slot;
    }
    if (!managed_ && privacy_ && !privacy_display && !captured_display && mirror_source == kCGNullDirectDisplay) {
      const bool waking_panel = current_online && CGDisplayIsBuiltin(current_display_) == 1;
      if (!waking_panel) captured_display = fallback;
    }

    CGRect bounds = CGRectZero;
    if (captured_display) {
      bounds = CGDisplayBounds(captured_display.displayID);
      if (CGRectIsEmpty(bounds)) captured_display = nil;
    }
    if (captured_display) {
      auto& info = slots_[logical_index].info;
      const auto old_display =
          static_cast<CGDirectDisplayID>(reinterpret_cast<uintptr_t>(info.handle));
      const CGDirectDisplayID new_display = captured_display.displayID;
      const std::string stable_stream_id = ResolveDisplayStreamId(
          current_stream_id_.c_str(), slots_.size(), logical_index);
      if (stable_stream_id.empty()) {
        LOG_ERROR("Cannot map macOS display {} to a registered video stream",
                  new_display);
        return;
      }

      current_monitor_index_ = logical_index;
      // Only a permanent replacement changes the target used by SwitchTo
      // and ResetToInitialMonitor. Mirrors and privacy screens are temporary.
      if (new_display != mirror_source) {
        current_display_ = new_display;
        auto& mapped = slots_[logical_index].id;
        if (!privacy_display && !is_online(mapped)) {
          // A fallback that already owns a slot is temporary. Keep the
          // original panel's identity in case it returns after wake.
          const bool assigned = std::any_of(slots_.begin(), slots_.end(),
              [&](const auto& entry) { return entry.id == new_display; });
          if (!assigned) mapped = new_display;
        }
      }
      current_stream_id_ = stable_stream_id;

      pixel_width_ = CGDisplayPixelsWide(new_display);
      pixel_height_ = CGDisplayPixelsHigh(new_display);
      info.handle = (void *)(uintptr_t)new_display;
      info.is_primary = CGDisplayIsMain(new_display) == 1;
      info.left = static_cast<int>(bounds.origin.x);
      info.top = static_cast<int>(bounds.origin.y);
      info.right = static_cast<int>(bounds.origin.x + bounds.size.width);
      info.bottom = static_cast<int>(bounds.origin.y + bounds.size.height);
      info.width = info.right - info.left;
      info.height = info.bottom - info.top;
      const std::string refreshed_name = GetDisplayName(new_display);
      if (!refreshed_name.empty()) {
        info.name = refreshed_name;
      } else if (old_display != new_display) {
        info.name = stable_stream_id;
      }

      if (old_display != new_display) {
        idle_image_ = nil;
        LOG_INFO("macOS display mapping refreshed: slot={}, old_id={}, "
                 "new_id={}, stream='{}'",
                 logical_index, old_display, new_display, stable_stream_id);
      }
    }
    show_cursor = show_cursor_;
  }

  if (!captured_display) {
    {
      std::lock_guard lock(lock_);
      if (managed_ && generation == configuration_generation_ && !capturing_privacy_display_) {
        topology_changed_ = true;
        if (!probe_ && settle_after_ == Clock::time_point{}) settle_after_ = Clock::now();
      }
    }
    RecoverCapture(generation, "Failed to find valid display", CaptureInterruption::display_loss);
    return;
  }

  const auto privacy_capture = GetMacPrivacyCaptureState();
  // The cursor sprite is included only when this stream embeds the cursor.
  // Other controllers receive the unchanged cursor metadata separately.
  auto missing_ids = privacy_capture.excluded_windows;
  if (!show_cursor && privacy_capture.cursor_window)
    missing_ids.push_back(privacy_capture.cursor_window);
  const auto requested = missing_ids.size();
  NSMutableArray<SCWindow*>* excluded = [NSMutableArray array];
  for (SCWindow* window in content.windows) {
    auto it = std::find(missing_ids.begin(), missing_ids.end(), window.windowID);
    if (it == missing_ids.end()) continue;
    [excluded addObject:window];
    missing_ids.erase(it);
    if (missing_ids.empty()) break;
  }
  // Newly registered transparent covers may need another enumeration. Never
  // acknowledge a partial exclusion or remove an active cover's filter.
  const bool privacy_filter_complete = missing_ids.empty();
  LOG_INFO("macOS privacy filter: generation={}, revision={}, requested={}, excluded={}",
           generation, privacy_capture.revision, requested,
           excluded.count);
  if (!privacy_filter_complete) {
    if (!privacy_) {
      // A detached window can open after the local covers are already opaque.
      // Start its stream only with a complete exclusion, even on its first frame.
      RetryPrivacyFilter();
      return;
    }
    RetryMacPrivacyCoverDiscovery(revision, missing_ids);
    bool wait_for_windows, layout_settling;
    {
      std::lock_guard lock(lock_);
      wait_for_windows = stream_ != nil || awaiting_recovery_filter_;
      layout_settling = Clock::now() < refresh_displays_after_;
    }
    // A departing display may take its window out of SCK's list before
    // AppKit publishes the replacement covers. Keep the last complete filter.
    if (privacy_capture.applied_revision == privacy_capture.revision && !layout_settling) {
      privacy_->Fail("ScreenCaptureKit could not enumerate every privacy cover");
      return; // Preserve the existing exclusion until recovery removes covers.
    }
    if (wait_for_windows) {
      RetryPrivacyFilter();
      return;
    }
    // Start ordinary capture even if a newly created, still-transparent cover
    // is not enumerable yet. Retry exclusion after start; never acknowledge it.
    [excluded removeAllObjects];
  }
  SCContentFilter *filter = [[SCContentFilter alloc] initWithDisplay:captured_display
                                                    excludingWindows:excluded];
  if (!filter) {
    RecoverCapture(generation, "Failed to create SCContentFilter");
    return;
  }

  SCStreamConfiguration *config = [[SCStreamConfiguration alloc] init];
  if (!config) {
    RecoverCapture(generation, "Failed to create SCStreamConfiguration");
    return;
  }

  config.pixelFormat = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
  config.colorMatrix = kCGDisplayStreamYCbCrMatrix_ITU_R_601_4;
  config.colorSpaceName = kCGColorSpaceSRGB;
  config.showsCursor = show_cursor;
  // Replaces SCContentFilter.contentRect / pointPixelScale (macOS 14+):
  // CGDisplayBounds is the full-display logical size in points, and the ratio
  // between the mode's pixel width and point width is the backing scale.
  const CGDirectDisplayID display_id = captured_display.displayID;
  const CGSize points = CGDisplayBounds(display_id).size;
  CGFloat scale = 1.0;
  if (CGDisplayModeRef mode = CGDisplayCopyDisplayMode(display_id)) {
    const size_t mode_width = CGDisplayModeGetWidth(mode);
    const size_t pixel_width = CGDisplayModeGetPixelWidth(mode);
    if (mode_width > 0 && pixel_width > 0) {
      scale = static_cast<CGFloat>(pixel_width) / static_cast<CGFloat>(mode_width);
    }
    CGDisplayModeRelease(mode);
  }
  const CGFloat physical_width = points.width * scale;
  const CGFloat physical_height = points.height * scale;
  constexpr int kMaxDimension = std::numeric_limits<int>::max();
  if (!(physical_width >= 2 && physical_width <= kMaxDimension &&
        physical_height >= 2 && physical_height <= kMaxDimension)) {
    RecoverCapture(generation, "Invalid ScreenCaptureKit display dimensions");
    return;
  }
  // Ask SCK for an even NV12 surface within the same pixel budget as the encoder.
  const auto [width, height] = minirtc::FitVideoResolution(
      static_cast<int>(physical_width), static_cast<int>(physical_height), 0, 0);
  config.width = width;
  config.height = height;
  if (@available(macOS 14.0, *)) {
    config.captureResolution = SCCaptureResolutionAutomatic;
  }
  std::unique_lock<std::mutex> lock(lock_);
  config.minimumFrameInterval = CMTimeMake(1, fps_);
  if (!capture_requested_ || generation != configuration_generation_) return;
  if (configuration_in_flight_) { reconfigure_pending_ = true; return; }
  if (GetMacPrivacyCaptureState().revision != revision) {
    lock.unlock();
    RetryPrivacyFilter();
    return;
  }
  configuration_in_flight_ = true;

  if ((width != physical_width || height != physical_height) &&
      (!applied_configuration_ || config.width != applied_configuration_.width ||
       config.height != applied_configuration_.height)) {
    LOG_INFO("Requesting macOS capture at {}x{} for a {}x{} display",
             width, height, physical_width, physical_height);
  }

  if (stream_) {
    SckHelper* helper = helper_;
    SCStream* source = stream_;
    auto finished = ^(NSError* error) {
      [helper configurationFinished:source generation:generation revision:revision
                            complete:privacy_filter_complete configuration:config error:error];
    };
    // Apply configuration before its filter and acknowledge the final update.
    // Privacy-only toggles do not need a configuration change.
    const bool same_image_config = applied_configuration_ &&
        applied_configuration_.width == config.width &&
        applied_configuration_.height == config.height &&
        applied_configuration_.showsCursor == config.showsCursor &&
        applied_configuration_.pixelFormat == config.pixelFormat;
    if (!same_image_config || applied_filter_revision_ != revision) idle_image_ = nil;
    const bool same_config = same_image_config &&
        CMTimeCompare(applied_configuration_.minimumFrameInterval, config.minimumFrameInterval) == 0;
    if (same_config) {
      [source updateContentFilter:filter completionHandler:finished];
    } else {
      [source updateConfiguration:config completionHandler:^(NSError* error) {
        if (error) finished(error);
        else [source updateContentFilter:filter completionHandler:finished];
      }];
    }
  } else {
    stream_ = [[SCStream alloc] initWithFilter:filter configuration:config delegate:helper_];

    // TODO: crbug.com/327458809 - Choose an appropriate sampleHandlerQueue for
    // best performance.
    NSError *add_stream_output_error = nil;
    dispatch_queue_t queue = dispatch_queue_create("ScreenCaptureKit.Queue", DISPATCH_QUEUE_SERIAL);
    bool add_stream_output_result = [stream_ addStreamOutput:helper_
                                                        type:SCStreamOutputTypeScreen
                                          sampleHandlerQueue:queue
                                                       error:&add_stream_output_error];

    if (!add_stream_output_result) {
      lock.unlock();
      RecoverCapture(generation, "addStreamOutput failed: " +
                                    NSErrorToString(add_stream_output_error));
      return;
    }

    SckHelper* helper = helper_;
    SCStream* source = stream_;
    auto handler = ^(NSError *error) {
      [helper configurationFinished:source generation:generation revision:revision
                            complete:privacy_filter_complete configuration:config error:error];
    };

    [stream_ startCaptureWithCompletionHandler:handler];
  }
}

void ScreenCapturerSckImpl::RetryPrivacyFilter() {
  SckHelper* helper;
  {
    std::lock_guard lock(lock_);
    if (!capture_requested_) return;
    helper = helper_;
  }
  // The retained helper safely ignores this callback after Destroy().
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 50 * NSEC_PER_MSEC),
                 dispatch_get_main_queue(), ^{ [helper privacyCoversChanged:nil]; });
}

void ScreenCapturerSckImpl::ConfigurationFinished(SCStream* source, uint64_t generation,
                                                  uint64_t revision, bool complete,
                                                  SCStreamConfiguration* configuration,
                                                  NSError* error) {
  bool refresh = false;
  {
    std::lock_guard lock(lock_);
    if (!capture_requested_ || source != stream_ ||
        generation != configuration_generation_) return;
    configuration_in_flight_ = false;
    const auto current = GetMacPrivacyCaptureState();
    refresh = reconfigure_pending_ || current.revision != revision;
    reconfigure_pending_ = false;
    if (!error) {
      stream_running_ = true;
      applied_configuration_ = configuration;
      applied_filter_revision_ = revision;
      if (privacy_) privacy_->CaptureChanged(true);
      if (complete && !refresh) {
        if (!privacy_ || AcknowledgeMacPrivacyCapture(revision))
          awaiting_recovery_filter_ = false;
        else
          refresh = true;
      }
      refresh = refresh || !complete;
      if (refresh) idle_image_ = nil;
    }
    LOG_INFO("macOS privacy filter completed: generation={}, revision={}, complete={}, refresh={}, error={}",
             generation, revision, complete, refresh, NSErrorToString(error));
  }
  if (error) {
    RecoverCapture(generation, "ScreenCaptureKit configuration failed: " +
                                  NSErrorToString(error), ClassifyCaptureError(error));
    return;
  }
  if (refresh) RetryPrivacyFilter();
}

void ScreenCapturerSckImpl::RecoverCapture(uint64_t generation,
                                          const std::string& reason,
                                          CaptureInterruption cause, SCStream* stopped_stream) {
  SCStream* old_stream;
  {
    std::lock_guard lock(lock_);
    // A stop invalidates the whole stream, including any newer configuration
    // request. Enumeration/operation failures only invalidate their generation.
    if (!capture_requested_ ||
        (stopped_stream ? stopped_stream != stream_
                        : generation != configuration_generation_)) return;
    old_stream = stream_;
    stream_ = nil;
    stream_running_ = received_frame_ = false;
    idle_image_ = nil;
    configuration_in_flight_ = reconfigure_pending_ = false;
    applied_configuration_ = nil;
    suspended_since_ = {};
    ++configuration_generation_; // Revoke pending completions and frames.
    recovery_pending_ = cause != CaptureInterruption::user_stop;
    if (recovery_pending_) {
      const auto delay = std::chrono::seconds(
          std::min(1u << std::min(recovery_attempt_, 3u), 5u));
      recovery_attempt_ = std::min(recovery_attempt_ + 1, 4u);
      next_recovery_ = Clock::now() + delay;
      LOG_WARN("ScreenCaptureKit recovery: {}; retry in {} s", reason, delay.count());
    } else {
      capture_requested_ = false;
      ++capture_session_;
      LOG_INFO("ScreenCaptureKit capture ended: {}", reason);
    }
    if (privacy_) {
      // The enumeration or reconfiguration failure can beat didStopWithError.
      // Check the old target as well as SCK's specific no-source error.
      const bool lost_target = cause == CaptureInterruption::failure && current_display_ &&
          (CGDisplayIsOnline(current_display_) != 1 ||
           CGRectIsEmpty(CGDisplayBounds(current_display_))) &&
          CGPreflightScreenCaptureAccess();
      if (privacy_->Engaged() && (cause == CaptureInterruption::display_loss || lost_target)) {
        // SCK destroyed the filtered stream. Keep the local covers and require
        // the replacement stream to acknowledge its own complete filter.
        if (!awaiting_recovery_filter_) {
          InvalidateMacPrivacyCaptureFilter();
          awaiting_recovery_filter_ = true;
        }
        privacy_->CaptureDisplayLost();
      } else {
        privacy_->Fail(reason);
        privacy_->CaptureChanged(false);
      }
    }
  }
  [old_stream stopCaptureWithCompletionHandler:nil];
}

static void DeliverPixelBuffer(const ScreenCapturer::cb_desktop_data& callback,
                               const std::string& stream_id, CVPixelBufferRef image) {
  MiniRtcNativeVideoFrame frame{};
  frame.struct_size = sizeof(frame);
  frame.type = MiniRtcNativeVideoFrameCVPixelBuffer;
  frame.width = static_cast<uint32_t>(CVPixelBufferGetWidth(image));
  frame.height = static_cast<uint32_t>(CVPixelBufferGetHeight(image));
  frame.payload.cv_pixel_buffer = image;
  frame.owner = image;
  frame.retain = &RetainCapturedPixelBuffer;
  frame.release = &ReleaseCapturedPixelBuffer;
  frame.copy_to_nv12 = &CopyCapturedPixelBufferToNv12;
  const size_t size = static_cast<size_t>(frame.width) * frame.height * 3U / 2U;
  callback(nullptr, static_cast<int>(size), frame.width, frame.height, stream_id.c_str(), &frame);
}

bool ScreenCapturerSckImpl::CheckCaptureHealth(uint64_t session) {
  uint64_t generation;
  bool retry = false;
  const char* failure = nullptr;
  __attribute__((objc_precise_lifetime)) id image = nil;
  cb_desktop_data callback;
  std::string stream_id;
  {
    std::lock_guard lock(lock_);
    if (!capture_requested_ || session != capture_session_) return false;
    generation = configuration_generation_;
    const auto now = Clock::now();
    if (recovery_pending_) {
      if (now >= next_recovery_) {
        recovery_pending_ = false;
        capture_attempt_started_ = now;
        retry = true;
      }
    } else if (configuration_in_flight_ &&
               now - configuration_started_ >= kCaptureStartTimeout) {
      failure = "ScreenCaptureKit configuration timed out";
    } else if ((!stream_running_ || !received_frame_) &&
               now - capture_attempt_started_ >= kCaptureStartTimeout) {
      failure = "ScreenCaptureKit did not deliver its first frame";
    } else if (suspended_since_ != Clock::time_point{} &&
               now - suspended_since_ >= kCaptureStartTimeout) {
      failure = "ScreenCaptureKit frame updates remained suspended";
    } else if (stream_running_ && !configuration_in_flight_ && !awaiting_recovery_filter_ &&
               idle_image_ && now - last_delivery_ >= kIdleRefreshInterval &&
               applied_filter_revision_ == GetMacPrivacyCaptureState().revision) {
      image = idle_image_;
      callback = _on_data;
      stream_id = FrameStream();
      if (stream_id.empty()) image = nil;
      last_delivery_ = now;
    }
  }
  if (failure) RecoverCapture(generation, failure);
  if (retry) StartOrReconfigureCapturer();
  if (image) DeliverPixelBuffer(callback, stream_id, (__bridge CVPixelBufferRef)image);
  return true;
}

void ScreenCapturerSckImpl::RepeatConstantFrame() {
  __attribute__((objc_precise_lifetime)) id image = nil;
  cb_desktop_data callback;
  std::string stream_id;
  {
    std::lock_guard lock(lock_);
    if (!constant_fps_ || !capture_requested_ || !stream_running_ ||
        configuration_in_flight_ || awaiting_recovery_filter_ || !idle_image_ ||
        applied_filter_revision_ != GetMacPrivacyCaptureState().revision) {
      return;
    }
    const auto now = Clock::now();
    const int fps = std::clamp(fps_, 1, 240);
    const auto interval = std::chrono::nanoseconds(1000000000LL / fps);
    if (last_delivery_ != Clock::time_point{} &&
        now - last_delivery_ < interval * 9 / 10) {
      return;
    }
    stream_id = FrameStream();
    if (stream_id.empty() || !_on_data) return;
    image = idle_image_;
    callback = _on_data;
    last_delivery_ = now;
  }
  if (image) DeliverPixelBuffer(callback, stream_id, (__bridge CVPixelBufferRef)image);
}

void ScreenCapturerSckImpl::CaptureStopped(SCStream* source, NSError* error) {
  if (!source) return;
  // The system's explicit Stop Sharing action cancels capture until the next
  // connection. Only unexpected/system interruptions should restart it.
  RecoverCapture(0, "ScreenCaptureKit stream stopped: " + NSErrorToString(error),
                 ClassifyCaptureError(error), source);
}

void ScreenCapturerSckImpl::CaptureSuspended(SCStream* source) {
  std::lock_guard lock(lock_);
  if (capture_requested_ && source == stream_ &&
      suspended_since_ == Clock::time_point{}) {
    idle_image_ = nil;
    suspended_since_ = Clock::now();
  }
}

void ScreenCapturerSckImpl::OnNewCVPixelBuffer(SCStream* source,
                                              CVPixelBufferRef pixelBuffer, uint64_t display_time) {
  if (!pixelBuffer) {
    return;
  }

  const size_t width = CVPixelBufferGetWidth(pixelBuffer);
  const size_t height = CVPixelBufferGetHeight(pixelBuffer);
  const OSType pixel_format = CVPixelBufferGetPixelFormatType(pixelBuffer);
  if (width == 0 || height == 0 || (width & 1U) != 0 ||
      (height & 1U) != 0 || !CVPixelBufferIsPlanar(pixelBuffer) ||
      CVPixelBufferGetPlaneCount(pixelBuffer) < 2 ||
      (pixel_format != kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange &&
       pixel_format != kCVPixelFormatType_420YpCbCr8BiPlanarFullRange)) {
    LOG_ERROR("Invalid CVPixelBuffer: width={}, height={}, format={}, planes={}",
              width, height, pixel_format,
              CVPixelBufferGetPlaneCount(pixelBuffer));
    return;
  }

  const size_t required_size = width * height * 3U / 2U;
  if (required_size > static_cast<size_t>((std::numeric_limits<int>::max)())) {
    LOG_ERROR("Captured frame is too large: {} bytes", required_size);
    return;
  }

  cb_desktop_data callback;
  std::string stream_id;
  bool log_native_output = false;
  bool restarted = false;
  {
    std::lock_guard<std::mutex> lock(lock_);
    if (!_on_data || !capture_requested_ || source != stream_ || awaiting_recovery_filter_) {
      return;
    }
    stream_id = FrameStream();
    if (stream_id.empty()) {
      if (!invalid_stream_id_logged_) {
        LOG_ERROR("Dropping macOS frames without a registered stream id, "
                  "display_id={}",
                  current_display_);
        invalid_stream_id_logged_ = true;
      }
      return;
    }
    invalid_stream_id_logged_ = false;
    restarted = !received_frame_ || suspended_since_ != Clock::time_point{};
    received_frame_ = true;
    if (privacy_ && !configuration_in_flight_ && applied_configuration_ &&
        width == applied_configuration_.width && height == applied_configuration_.height) {
      NoteMacViewportFrame(applied_filter_revision_, current_display_, display_time);
    }
    if (capturing_privacy_display_ && privacy_) {
      const auto state = GetMacPrivacyCaptureState();
      if (state.display_off_target == current_display_ && current_display_ &&
          applied_filter_revision_ == state.revision) privacy_->NoteDisplayOffFrame();
    }
    suspended_since_ = {};
    recovery_attempt_ = 0;
    callback = _on_data;
    // Keep the latest image through a rate-only update. After a display or
    // filter change, start caching again once SCK acknowledges the update.
    if (!configuration_in_flight_ || !applied_configuration_ || idle_image_)
      idle_image_ = (__bridge id)pixelBuffer;
    last_delivery_ = Clock::now();
    if (!native_output_logged_) {
      native_output_logged_ = true;
      log_native_output = true;
    }
  }

  if (log_native_output) {
    LOG_INFO("macOS ScreenCaptureKit native CVPixelBuffer output enabled");
  }
  if (restarted) callback(nullptr, kBackendReset, 0, 0, "", nullptr);
  DeliverPixelBuffer(callback, stream_id, pixelBuffer);
}

void ScreenCapturerSckImpl::StartOrReconfigureCapturer() {
  SckHelper *local_helper;
  uint64_t generation;
  uint64_t revision;
  {
    std::lock_guard lock(lock_);
    if (!capture_requested_ || recovery_pending_) return;
    if (configuration_in_flight_) { reconfigure_pending_ = true; return; }
    // Include content enumeration in the in-flight operation so screen-change
    // notifications cannot keep superseding a slow request while locked.
    configuration_in_flight_ = true;
    configuration_started_ = Clock::now();
    reconfigure_pending_ = false;
    local_helper = helper_;
    generation = ++configuration_generation_;
    revision = GetMacPrivacyCaptureState().revision;
  }
  if (!local_helper) {
    LOG_ERROR("Cannot reconfigure capturer: helper is null");
    return;
  }

  if (!CGPreflightScreenCaptureAccess()) {
    RecoverCapture(generation, "Screen recording permission not granted");
    return;
  }

  auto handler = ^(SCShareableContent *content, NSError *error) {
    [local_helper onShareableContentCreated:content generation:generation
                                    revision:revision error:error];
  };
  [SCShareableContent getShareableContentExcludingDesktopWindows:NO
                                           onScreenWindowsOnly:NO
                                             completionHandler:handler];
}

@implementation SckHelper {
  // This lock is to prevent the capturer being destroyed while an instance
  // method is still running on another thread.
  std::mutex _capturer_lock;
  ScreenCapturerSckImpl *_capturer;
  dispatch_queue_t _completion_queue;
  dispatch_queue_t _repeat_queue;
  std::mutex _timer_lock;
  dispatch_source_t _repeat_timer;
}

- (instancetype)initWithCapturer:(ScreenCapturerSckImpl *)capturer {
  self = [super init];
  if (self) {
    _capturer = capturer;
    _completion_queue = dispatch_queue_create("CrossDesk.ScreenCaptureKit.Completions",
                                              DISPATCH_QUEUE_SERIAL);
    _repeat_queue = dispatch_queue_create("CrossDesk.ScreenCaptureKit.ConstantFps",
                                          DISPATCH_QUEUE_SERIAL);
    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(privacyCoversChanged:)
        name:@"CrossDeskPrivacyCoversChanged" object:nil];
    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(screenParametersChanged:)
        name:NSApplicationDidChangeScreenParametersNotification object:nil];
    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(screenParametersChanged:)
        name:@"CrossDeskHeadlessDisplayLost" object:nil];
  }
  return self;
}

- (void)updateConstantFrameTimer:(BOOL)enabled fps:(int)fps {
  std::lock_guard<std::mutex> lock(_timer_lock);
  if (_repeat_timer) {
    dispatch_source_cancel(_repeat_timer);
    _repeat_timer = nil;
  }
  if (!enabled) return;
  const int clamped = std::clamp(fps, 1, 240);
  const uint64_t interval_ns = NSEC_PER_SEC / static_cast<uint64_t>(clamped);
  dispatch_source_t timer = dispatch_source_create(
      DISPATCH_SOURCE_TYPE_TIMER, 0, 0, _repeat_queue);
  dispatch_source_set_timer(
      timer, dispatch_time(DISPATCH_TIME_NOW, interval_ns), interval_ns,
      std::min<uint64_t>(interval_ns / 4, NSEC_PER_MSEC));
  __weak SckHelper* weak_self = self;
  dispatch_source_set_event_handler(timer, ^{
    SckHelper* strong_self = weak_self;
    if (!strong_self) return;
    std::lock_guard<std::mutex> guard(strong_self->_capturer_lock);
    if (strong_self->_capturer) strong_self->_capturer->RepeatConstantFrame();
  });
  _repeat_timer = timer;
  dispatch_resume(timer);
}

- (void)privacyCoversChanged:(NSNotification*)notification {
  std::lock_guard<std::mutex> lock(_capturer_lock);
  if (_capturer) _capturer->CaptureConfigurationChanged();
}
- (void)scheduleHealthCheck:(uint64_t)session {
  // Use the completion queue rather than the UI queue: capture recovery must
  // also progress while the app is in the background or the screen is locked.
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC),
                 _completion_queue, ^{
    std::lock_guard<std::mutex> lock(self->_capturer_lock);
    if (self->_capturer && self->_capturer->CheckCaptureHealth(session))
      [self scheduleHealthCheck:session];
  });
}
- (void)screenParametersChanged:(NSNotification*)notification {
  // Defer until the mode switch has completed, then fetch fresh SCDisplay
  // geometry and update the stream's pixel dimensions and input bounds.
  const CGDirectDisplayID retired = [notification.userInfo[@"retiredDisplayID"] unsignedIntValue];
  dispatch_async(_completion_queue, ^{
    std::lock_guard<std::mutex> lock(self->_capturer_lock);
    if (self->_capturer) self->_capturer->ScreenParametersChanged(retired);
  });
}
- (void)configurationFinished:(SCStream*)stream generation:(uint64_t)generation
                     revision:(uint64_t)revision complete:(BOOL)complete
                configuration:(SCStreamConfiguration*)configuration error:(NSError*)error {
  // SCK may call a completion inline (notably updateContentFilter when nothing
  // changed). The caller can still hold both _capturer_lock and the capturer's
  // state lock. Always defer before acquiring either lock, including errors.
  // The block retains this helper; releaseCapturer revokes queued callbacks
  // before the C++ capturer is destroyed.
  dispatch_async(_completion_queue, ^{
    std::lock_guard<std::mutex> lock(self->_capturer_lock);
    if (self->_capturer)
      self->_capturer->ConfigurationFinished(stream, generation, revision, complete,
                                             configuration, error);
  });
}
- (void)onShareableContentCreated:(SCShareableContent *)content generation:(uint64_t)generation
                       revision:(uint64_t)revision error:(NSError*)error {
  dispatch_async(_completion_queue, ^{
    std::lock_guard<std::mutex> lock(self->_capturer_lock);
    if (self->_capturer)
      self->_capturer->OnShareableContentCreated(content, generation, revision, error);
  });
}

- (void)stream:(SCStream *)stream
    didOutputSampleBuffer:(CMSampleBufferRef)sampleBuffer
                   ofType:(SCStreamOutputType)type {
  if (type != SCStreamOutputTypeScreen || !CMSampleBufferIsValid(sampleBuffer)) return;
  CFArrayRef attachmentsArray = CMSampleBufferGetSampleAttachmentsArray(sampleBuffer, false);
  if (!attachmentsArray || CFArrayGetCount(attachmentsArray) == 0) {
    return;
  }

  CFDictionaryRef attachment =
      static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(attachmentsArray, 0));
  NSNumber* status = (__bridge NSNumber*)CFDictionaryGetValue(
      attachment, (__bridge CFStringRef)SCStreamFrameInfoStatus);
  if (!status) return;

  std::lock_guard<std::mutex> lock(_capturer_lock);
  if (!_capturer) return;
  // Status-only buffers may have no image. Observe suspension before asking
  // for a pixel buffer; ordinary idle frames must not trigger recovery.
  switch (status.integerValue) {
    case SCFrameStatusBlank:
    case SCFrameStatusSuspended:
    case SCFrameStatusStopped:
      _capturer->CaptureSuspended(stream);
      return;
    case SCFrameStatusComplete:
      break;
    default:
      return;
  }
  // The sample buffer owns its image for the duration of this callback.
  NSNumber* display_time = (__bridge NSNumber*)CFDictionaryGetValue(
      attachment, (__bridge CFStringRef)SCStreamFrameInfoDisplayTime);
  _capturer->OnNewCVPixelBuffer(stream, CMSampleBufferGetImageBuffer(sampleBuffer),
                                display_time.unsignedLongLongValue);
}

- (void)releaseCapturer {
  [self updateConstantFrameTimer:NO fps:60];
  [NSNotificationCenter.defaultCenter removeObserver:self];
  std::lock_guard<std::mutex> lock(_capturer_lock);
  _capturer = nullptr;
}

- (void)stream:(SCStream*)stream didStopWithError:(NSError*)error {
  dispatch_async(_completion_queue, ^{
    std::lock_guard<std::mutex> lock(self->_capturer_lock);
    if (self->_capturer) self->_capturer->CaptureStopped(stream, error);
  });
}

@end

std::unique_ptr<ScreenCapturer> ScreenCapturerSck::CreateScreenCapturerSck() {
  return std::make_unique<ScreenCapturerSckImpl>();
}
