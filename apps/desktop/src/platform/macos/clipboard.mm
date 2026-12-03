/*
 * @Author: DI JUNKUN
 * @Date: 2025-12-18
 * Copyright (c) 2025 by DI JUNKUN, All Rights Reserved.
 */

#include "clipboard.h"

#include <AppKit/AppKit.h>
#include <CoreFoundation/CoreFoundation.h>
#include <unistd.h>

#include <string>

#include "platform/clipboard_backend.h"
#include "rd_log.h"

namespace crossdesk {

static CFRunLoopRef g_monitor_runloop = nullptr;

namespace {

// Bound the bytes a copied image adds to a temporary file and a transfer.
constexpr NSUInteger kMaxClipboardImageBytes = 64u * 1024u * 1024u;
NSInteger g_image_change = -1;
NSString* g_image_path = nil;  // Retained; main/UI thread only.

void RemoveImageFile() {
  if (!g_image_path) return;
  [[NSFileManager defaultManager]
      removeItemAtPath:[g_image_path stringByDeletingLastPathComponent]
                 error:nil];
  [g_image_path release];
  g_image_path = nil;
}

// Screenshots and images copied from apps have no file URL. Offer a copied
// image, when it has no text, as one PNG file so it uses the lazy file
// transfer and the receiver can paste it as an image or a file.
std::vector<std::string> ImageAsFile(NSPasteboard* pasteboard) {
  if ([pasteboard.types containsObject:NSPasteboardTypeString]) return {};
  NSString* type = [pasteboard
      availableTypeFromArray:@[NSPasteboardTypePNG, NSPasteboardTypeTIFF]];
  if (!type) return {};
  const NSInteger change = pasteboard.changeCount;
  if (change == g_image_change) {
    if (g_image_path.UTF8String) return {g_image_path.UTF8String};
    return {};
  }
  RemoveImageFile();
  g_image_change = change;

  NSData* data = [pasteboard dataForType:type];
  if (data && [type isEqualToString:NSPasteboardTypeTIFF]) {
    NSBitmapImageRep* image = [NSBitmapImageRep imageRepWithData:data];
    data = image ? [image representationUsingType:NSBitmapImageFileTypePNG
                                       properties:@{}]
                 : nil;
  }
  if (data.length == 0 || data.length > kMaxClipboardImageBytes) {
    if (data.length) LOG_WARN("Ignore oversized clipboard image: {} bytes", data.length);
    return {};
  }

  NSDateFormatter* formatter = [[[NSDateFormatter alloc] init] autorelease];
  formatter.locale = [NSLocale localeWithLocaleIdentifier:@"en_US_POSIX"];
  formatter.dateFormat = @"yyyyMMdd-HHmmss";
  NSString* name = [NSString stringWithFormat:@"Image-%@.png",
                                              [formatter stringFromDate:[NSDate date]]];
  NSString* directory = [NSTemporaryDirectory()
      stringByAppendingPathComponent:
          [NSString stringWithFormat:@"crossdesk-clipboard-image-%d-%ld",
                                     getpid(), static_cast<long>(change)]];
  NSString* path = [directory stringByAppendingPathComponent:name];
  if (![[NSFileManager defaultManager] createDirectoryAtPath:directory
                                 withIntermediateDirectories:YES
                                                  attributes:nil
                                                       error:nil] ||
      ![data writeToFile:path atomically:YES] || !path.UTF8String) {
    LOG_WARN("Failed to save clipboard image for transfer");
    [[NSFileManager defaultManager] removeItemAtPath:directory error:nil];
    return {};
  }
  g_image_path = [path retain];
  return {path.UTF8String};
}

}  // namespace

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
    if (paths.empty()) return ImageAsFile([NSPasteboard generalPasteboard]);
    return paths;
  }
}

uint64_t Clipboard::ChangeCount() {
  @autoreleasepool { return [[NSPasteboard generalPasteboard] changeCount]; }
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
