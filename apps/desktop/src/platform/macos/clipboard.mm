/*
 * @Author: DI JUNKUN
 * @Date: 2025-12-18
 * Copyright (c) 2025 by DI JUNKUN, All Rights Reserved.
 */

#include "clipboard.h"

#include <AppKit/AppKit.h>
#include <CoreFoundation/CoreFoundation.h>
#include <ImageIO/ImageIO.h>
#include <memory>
#include <string>
#include <vector>

#include "clipboard_image_utils.h"
#include "platform/clipboard_backend.h"
#include "rd_log.h"

namespace crossdesk {

static CFRunLoopRef g_monitor_runloop = nullptr;

std::string Clipboard::GetText() {
  @autoreleasepool {
    NSPasteboard* pasteboard = [NSPasteboard generalPasteboard];
    NSString* string = [pasteboard stringForType:NSPasteboardTypeString];
    if (string == nil) {
      return "";
    }
    return std::string([string UTF8String]);
  }
}

bool Clipboard::SetText(const std::string& text) {
  @autoreleasepool {
    NSPasteboard* pasteboard = [NSPasteboard generalPasteboard];
    [pasteboard clearContents];
    NSString* string = [NSString stringWithUTF8String:text.c_str()];
    if (string == nil) {
      LOG_ERROR("Clipboard::SetText: failed to create NSString");
      return false;
    }
    BOOL success = [pasteboard setString:string forType:NSPasteboardTypeString];
    return success == YES;
  }
}

bool Clipboard::HasText() {
  @autoreleasepool {
    NSPasteboard* pasteboard = [NSPasteboard generalPasteboard];
    NSArray* types = [pasteboard types];
    return [types containsObject:NSPasteboardTypeString];
  }
}

std::optional<std::vector<std::string>> Clipboard::GetFiles() {
  @autoreleasepool {
    NSArray* urls = [[NSPasteboard generalPasteboard]
        readObjectsForClasses:@[[NSURL class]]
        options:@{NSPasteboardURLReadingFileURLsOnlyKey: @YES}];
    std::vector<std::string> paths;
    if (urls.count > 128) return std::nullopt;
    for (NSURL* url in urls) {
      if (url.fileURL && url.path.UTF8String) paths.emplace_back(url.path.UTF8String);
    }
    return paths;
  }
}

uint64_t Clipboard::ChangeCount() {
  @autoreleasepool { return [[NSPasteboard generalPasteboard] changeCount]; }
}

std::optional<ClipboardFilePromise::ScreenshotSnapshot> Clipboard::GetScreenshot() {
  using Snapshot = ClipboardFilePromise::ScreenshotSnapshot;
  constexpr uint64_t kImageLimit = ClipboardFilePromise::kMaxScreenshotBytes;
  @autoreleasepool {
    NSPasteboard* pasteboard = [NSPasteboard generalPasteboard];
    if ([pasteboard.types containsObject:NSPasteboardTypeString]) {
      return Snapshot{};
    }
    NSString* type = [pasteboard
        availableTypeFromArray:@[NSPasteboardTypePNG, NSPasteboardTypeTIFF]];
    if (!type) return Snapshot{};
    NSData* data = [pasteboard dataForType:type];
    if (!data || data.length == 0 || static_cast<uint64_t>(data.length) > kImageLimit) {
      return Snapshot{};
    }
    const bool is_tiff = [type isEqualToString:NSPasteboardTypeTIFF];
    if (!is_tiff && !clipboard_image::IsPngBytes(data.bytes, data.length)) {
      return Snapshot{};
    }
    const auto* raw = static_cast<const uint8_t*>(data.bytes);
    auto buffer = std::make_shared<std::vector<uint8_t>>(raw, raw + data.length);
    const auto fp = clipboard_image::ComputeFingerprint(buffer->data(), buffer->size());
    return Snapshot{
        [buffer, is_tiff](const std::filesystem::path& path) -> bool {
          if (!is_tiff) {
            return clipboard_image::WritePngFile(path, buffer->data(), buffer->size(), kImageLimit);
          }
          CFDataRef source_data = CFDataCreateWithBytesNoCopy(
              kCFAllocatorDefault, buffer->data(), static_cast<CFIndex>(buffer->size()),
              kCFAllocatorNull);
          if (!source_data) return false;
          CGImageSourceRef source = CGImageSourceCreateWithData(source_data, nullptr);
          CFRelease(source_data);
          if (!source) return false;
          CGImageRef image = CGImageSourceCreateImageAtIndex(source, 0, nullptr);
          CFRelease(source);
          if (!image) return false;
          const size_t width = CGImageGetWidth(image);
          const size_t height = CGImageGetHeight(image);
          if (width > UINT32_MAX || height > UINT32_MAX ||
              !clipboard_image::IsValidDimensions(static_cast<uint32_t>(width),
                                                  static_cast<uint32_t>(height),
                                                  kImageLimit)) {
            CGImageRelease(image);
            return false;
          }
          CFMutableDataRef encoded = CFDataCreateMutable(kCFAllocatorDefault, 0);
          if (!encoded) {
            CGImageRelease(image);
            return false;
          }
          CGImageDestinationRef dest =
              CGImageDestinationCreateWithData(encoded, CFSTR("public.png"), 1, nullptr);
          if (!dest) {
            CFRelease(encoded);
            CGImageRelease(image);
            return false;
          }
          CGImageDestinationAddImage(dest, image, nullptr);
          const bool finalized = CGImageDestinationFinalize(dest);
          CFRelease(dest);
          CGImageRelease(image);
          const bool ok = finalized &&
                          clipboard_image::WritePngFile(
                              path, CFDataGetBytePtr(encoded),
                              static_cast<size_t>(CFDataGetLength(encoded)), kImageLimit);
          CFRelease(encoded);
          return ok;
        },
        fp.hash,
        fp.size,
    };
  }
}

bool Clipboard::SetFiles(const std::vector<std::string>& paths) {
  @autoreleasepool {
    if (paths.empty()) return false;
    NSMutableArray* urls = [NSMutableArray arrayWithCapacity:paths.size()];
    for (const auto& path : paths) {
      NSString* value = [NSString stringWithUTF8String:path.c_str()];
      if (!value || !value.isAbsolutePath) return false;
      [urls addObject:[NSURL fileURLWithPath:value]];
    }
    NSPasteboard* pasteboard = [NSPasteboard generalPasteboard];
    [pasteboard clearContents];
    return [pasteboard writeObjects:urls] == YES;
  }
}

namespace platform {

void RunClipboardMonitor(int) {
  @autoreleasepool {
    NSPasteboard* pasteboard = [NSPasteboard generalPasteboard];

    // Store RunLoop reference for waking up
    NSRunLoop* runLoop = [NSRunLoop currentRunLoop];
    g_monitor_runloop = [runLoop getCFRunLoop];
    if (g_monitor_runloop) {
      CFRetain(g_monitor_runloop);
    }

    // Track changeCount to detect clipboard changes
    // Use __block to allow modification inside the block
    __block NSInteger lastChangeCount = [pasteboard changeCount];

    LOG_INFO("Clipboard event monitoring started (macOS)");

    // Use a timer to periodically check changeCount
    // This is more reliable than NSPasteboardDidChangeNotification which may not be available
    NSTimer* timer =
        [NSTimer scheduledTimerWithTimeInterval:0.1
                                        repeats:YES
                                          block:^(NSTimer* timer) {
                                            if (!ClipboardMonitoring()) {
                                              [timer invalidate];
                                              return;
                                            }
                                            NSInteger currentChangeCount = [pasteboard changeCount];
                                            if (currentChangeCount != lastChangeCount) {
                                              lastChangeCount = currentChangeCount;
                                              HandleClipboardChange();
                                            }
                                          }];

    while (ClipboardMonitoring()) {
      @autoreleasepool {
        NSDate* date = [NSDate dateWithTimeIntervalSinceNow:0.1];
        [runLoop runMode:NSDefaultRunLoopMode beforeDate:date];
      }
    }

    // Cleanup
    [timer invalidate];
    if (g_monitor_runloop) {
      CFRelease(g_monitor_runloop);
      g_monitor_runloop = nullptr;
    }
  }
}

void WakeClipboardMonitor() {
  // Wake up the RunLoop immediately so it can observe monitoring shutdown.
  // This ensures the RunLoop exits promptly instead of waiting up to 0.1 seconds
  if (g_monitor_runloop) {
    CFRunLoopWakeUp(g_monitor_runloop);
  }
}

}  // namespace platform
}  // namespace crossdesk
