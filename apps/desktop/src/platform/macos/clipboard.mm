/*
 * @Author: DI JUNKUN
 * @Date: 2025-12-18
 * Copyright (c) 2025 by DI JUNKUN, All Rights Reserved.
 */

#include "clipboard.h"

#include <AppKit/AppKit.h>
#include <CoreFoundation/CoreFoundation.h>
#include <ImageIO/ImageIO.h>
#include <string>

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

ClipboardImage::Bytes ClipboardImage::Convert(const Bytes& input, bool to_png) {
  CFDataRef data = CFDataCreateWithBytesNoCopy(nullptr, input.data(), input.size(), kCFAllocatorNull);
  if (!data) return {};
  CGImageSourceRef source = CGImageSourceCreateWithData(data, nullptr);
  CFRelease(data);
  if (!source) return {};
  CGImageRef image = nullptr;
  if (auto properties = CGImageSourceCopyPropertiesAtIndex(source, 0, nullptr)) {
    const auto dimension = [properties](CFStringRef key) {
      int value = 0;
      const auto number = static_cast<CFNumberRef>(CFDictionaryGetValue(properties, key));
      return number && CFNumberGetValue(number, kCFNumberIntType, &value) ? value : 0;
    };
    if (ValidSize(dimension(kCGImagePropertyPixelWidth), dimension(kCGImagePropertyPixelHeight)))
      image = CGImageSourceCreateImageAtIndex(source, 0, nullptr);
    CFRelease(properties);
  }
  CFRelease(source);
  if (!image) return {};
  Bytes result;
  if (auto output = CFDataCreateMutable(nullptr, 0)) {
    const auto type = to_png ? CFSTR("public.png") : CFSTR("public.tiff");
    if (auto dest = CGImageDestinationCreateWithData(output, type, 1, nullptr)) {
      CGImageDestinationAddImage(dest, image, nullptr);
      if (CGImageDestinationFinalize(dest) && uint64_t(CFDataGetLength(output)) <= kMaxBytes) {
        const auto* bytes = CFDataGetBytePtr(output);
        result.assign(bytes, bytes + CFDataGetLength(output));
      }
      CFRelease(dest);
    }
    CFRelease(output);
  }
  CGImageRelease(image);
  return result;
}

std::optional<ClipboardImage> Clipboard::GetImage(uint64_t& sequence,
                                                  const std::vector<std::string>& files) {
  if (!ClipboardImage::CanPreferImage(files)) return ClipboardImage{};
  @autoreleasepool {
    NSPasteboard* board = NSPasteboard.generalPasteboard;
    if (sequence != uint64_t(board.changeCount)) return std::nullopt;
    // Finder can attach an icon-sized TIFF to a file copy. Keep the original
    // file, but still prefer pixels for screenshot tools that attach a file URL.
    if (!files.empty() && [board.types containsObject:@"com.apple.finder.noderef"]) {
      if (sequence != uint64_t(board.changeCount)) return std::nullopt;
      return ClipboardImage{};
    }
    NSString* type = [board availableTypeFromArray:@[NSPasteboardTypePNG, NSPasteboardTypeTIFF]];
    if (!type) return ClipboardImage{};
    // A document may include a bitmap preview. File copies already take
    // precedence over their accompanying text, which can be a file URL.
    if (files.empty() && [board.types containsObject:NSPasteboardTypeString]) {
      NSString* text = [board stringForType:NSPasteboardTypeString];
      if (!text || sequence != uint64_t(board.changeCount)) return std::nullopt;
      if (text.length) return ClipboardImage{};
    }
    NSData* data = [board dataForType:type];
    if (!data || sequence != uint64_t(board.changeCount)) return std::nullopt;
    if (!data.length || data.length > ClipboardImage::kMaxBytes) return ClipboardImage{};
    if ([type isEqualToString:NSPasteboardTypePNG])
      return ClipboardImage::FromPng(data.bytes, data.length);
    const auto* start = static_cast<const uint8_t*>(data.bytes);
    auto tiff = std::make_shared<ClipboardImage::Bytes>(start, start + data.length);
    return ClipboardImage{{}, [tiff](const std::filesystem::path& path) {
      @autoreleasepool {
        auto png = ClipboardImage::Convert(*tiff, true);
        return !png.empty() && ClipboardImage::WritePng(path, png);
      }
    }};
  }
}

bool Clipboard::SetFiles(const std::vector<std::string>& paths, uint64_t expected_change,
                         uint64_t& written_change) {
  @autoreleasepool {
    if (paths.empty()) return false;
    NSMutableArray* urls = [NSMutableArray arrayWithCapacity:paths.size()];
    for (const auto& path : paths) {
      NSString* value = [NSString stringWithUTF8String:path.c_str()];
      if (!value || !value.isAbsolutePath) return false;
      [urls addObject:[NSURL fileURLWithPath:value]];
    }
    NSPasteboard* pasteboard = [NSPasteboard generalPasteboard];
    if (pasteboard.changeCount != expected_change) return false;
    [pasteboard clearContents];
    if (![pasteboard writeObjects:urls]) return false;
    written_change = pasteboard.changeCount;
    return true;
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
