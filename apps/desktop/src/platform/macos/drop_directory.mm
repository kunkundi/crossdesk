#include "drop_directory.h"

#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <Carbon/Carbon.h>

#include <algorithm>
#include <cmath>

namespace crossdesk {
namespace {
id Attribute(AXUIElementRef element, CFStringRef name) {
  CFTypeRef result = nullptr;
  AXUIElementCopyAttributeValue(element, name, &result);
  return CFBridgingRelease(result);
}

NSURL* FileURL(id value) {
  NSURL* url = nil;
  if ([value isKindOfClass:NSURL.class]) url = value;
  if ([value isKindOfClass:NSString.class])
    url = [value isAbsolutePath] ? [NSURL fileURLWithPath:value] : [NSURL URLWithString:value];
  return url.isFileURL ? url : nil;
}

NSURL* ItemURL(AXUIElementRef element) {
  return FileURL(Attribute(element, kAXURLAttribute)) ?: FileURL(Attribute(element, CFSTR("AXFilename")));
}

// In Finder list view the filename cell owns the URL even when the drop
// lands in another column of the same row.
NSURL* RowURL(AXUIElementRef row) {
  for (id cell in Attribute(row, kAXChildrenAttribute)) {
    AXUIElementRef element = (__bridge AXUIElementRef)cell;
    if (NSURL* url = ItemURL(element)) return url;
    for (id child in Attribute(element, kAXChildrenAttribute))
      if (NSURL* url = ItemURL((__bridge AXUIElementRef)child)) return url;
  }
  return nil;
}

// Finder does not always publish AXDocument. Query the target of the exact
// Finder window under the drop, including its active tab.
NSURL* FinderWindowURL(AXUIElementRef window, pid_t pid, CGPoint point) {
  id position = Attribute(window, kAXPositionAttribute), size = Attribute(window, kAXSizeAttribute);
  CGRect frame{};
  if (!position || !size ||
      !AXValueGetValue((__bridge AXValueRef)position, kAXValueTypeCGPoint, &frame.origin) ||
      !AXValueGetValue((__bridge AXValueRef)size, kAXValueTypeCGSize, &frame.size)) return nil;
  NSArray* windows = CFBridgingRelease(CGWindowListCopyWindowInfo(
      kCGWindowListOptionOnScreenOnly, kCGNullWindowID));
  for (NSDictionary* info in windows) {
    if ([info[(__bridge NSString*)kCGWindowOwnerPID] intValue] != pid ||
        [info[(__bridge NSString*)kCGWindowLayer] intValue] != kCGNormalWindowLevel) continue;
    CGRect bounds{};
    if (!CGRectMakeWithDictionaryRepresentation(
            (__bridge CFDictionaryRef)info[(__bridge NSString*)kCGWindowBounds], &bounds) ||
        !CGRectContainsPoint(bounds, point)) continue;
    // The list is front to back. Check only the Finder window at the drop
    // point. WindowServer and AX can differ by a point at the frame edges.
    constexpr CGFloat tolerance = 2;
    if (std::abs(CGRectGetMinX(bounds) - CGRectGetMinX(frame)) > tolerance ||
        std::abs(CGRectGetMaxX(bounds) - CGRectGetMaxX(frame)) > tolerance ||
        std::abs(CGRectGetMinY(bounds) - CGRectGetMinY(frame)) > tolerance ||
        std::abs(CGRectGetMaxY(bounds) - CGRectGetMaxY(frame)) > tolerance) return nil;
    const auto specifier = [](DescType type, DescType form, NSAppleEventDescriptor* key,
                              NSAppleEventDescriptor* container) {
      auto* record = [NSAppleEventDescriptor recordDescriptor];
      [record setDescriptor:[NSAppleEventDescriptor descriptorWithTypeCode:type] forKeyword:keyAEDesiredClass];
      [record setDescriptor:[NSAppleEventDescriptor descriptorWithEnumCode:form] forKeyword:keyAEKeyForm];
      [record setDescriptor:key forKeyword:keyAEKeyData];
      [record setDescriptor:container forKeyword:keyAEContainer];
      return [record coerceToDescriptorType:typeObjectSpecifier];
    };
    NSNumber* number = info[(__bridge NSString*)kCGWindowNumber];
    auto* viewer = specifier('brow', formUniqueID,
        [NSAppleEventDescriptor descriptorWithInt32:[number intValue]], [NSAppleEventDescriptor nullDescriptor]);
    auto* folder = specifier(cProperty, formPropertyID, [NSAppleEventDescriptor descriptorWithTypeCode:'fvtg'], viewer);
    auto* url = specifier(cProperty, formPropertyID, [NSAppleEventDescriptor descriptorWithTypeCode:'pURL'], folder);
    auto* query = [NSAppleEventDescriptor appleEventWithEventClass:kAECoreSuite eventID:kAEGetData
        targetDescriptor:[NSAppleEventDescriptor descriptorWithProcessIdentifier:pid]
        returnID:kAutoGenerateReturnID transactionID:kAnyTransactionID];
    [query setParamDescriptor:url forKeyword:keyDirectObject];
    auto* reply = [query sendEventWithOptions:NSAppleEventSendDefaultOptions timeout:3 error:nil];
    return FileURL([reply paramDescriptorForKeyword:keyDirectObject].stringValue);
  }
  return nil;
}

std::filesystem::path Directory(NSURL* url) {
  if (!url.fileSystemRepresentation) return {};
  std::filesystem::path path(url.fileSystemRepresentation);
  std::error_code ec;
  if (std::filesystem::is_directory(path, ec)) return path;
  if (std::filesystem::is_regular_file(path, ec)) return path.parent_path();
  return {};
}
// Finder's desktop scroll area is attached directly to the application on
// recent macOS releases. Ordinary Finder scroll areas belong to a window.
NSURL* DesktopURL() {
  return [NSFileManager.defaultManager URLsForDirectory:NSDesktopDirectory inDomains:NSUserDomainMask].firstObject;
}

id FinderHit(int x, int y, pid_t& pid) {
  if (!AXIsProcessTrusted()) return nil;
  AXUIElementRef system = AXUIElementCreateSystemWide(), hit = nullptr;
  AXUIElementCopyElementAtPosition(system, x, y, &hit);
  CFRelease(system);
  if (!hit) return nil;
  id result = CFBridgingRelease(hit);
  AXUIElementGetPid(hit, &pid);
  return [[NSRunningApplication runningApplicationWithProcessIdentifier:pid].bundleIdentifier
          isEqualToString:@"com.apple.finder"] ? result : nil;
}
}  // namespace

std::filesystem::path DropDirectoryAtPoint(int x, int y) {
  @autoreleasepool {
    pid_t pid = 0;
    id current = FinderHit(x, y, pid);
    bool content = false;
    for (int depth = 0; current && depth < 32; ++depth) {
      const auto element = (__bridge AXUIElementRef)current;
      NSString* role = Attribute(element, kAXRoleAttribute);
      if ([role isEqualToString:@"AXToolbar"]) return {};
      if (NSURL* url = ItemURL(element)) return Directory(url);
      if ([role isEqualToString:@"AXRow"]) {
        if (NSURL* url = RowURL(element)) return Directory(url);
        // A row without an identifiable URL could represent a virtual folder.
        return {};
      }
      if ([role isEqualToString:@"AXScrollArea"] || [role isEqualToString:@"AXList"] ||
          [role isEqualToString:@"AXBrowser"]) content = true;
      if ([Attribute(element, kAXSubroleAttribute) isEqual:@"AXDesktop"] ||
          [role isEqualToString:@"AXDesktop"])
        return Directory(DesktopURL());
      if ([role isEqualToString:@"AXWindow"]) {
        if (!content) return {};
        if (NSURL* url = FileURL(Attribute(element, kAXDocumentAttribute))) return Directory(url);
        id proxy = Attribute(element, kAXProxyAttribute);
        if (proxy) {
          if (NSURL* url = ItemURL((__bridge AXUIElementRef)proxy)) return Directory(url);
        }
        return Directory(FinderWindowURL(element, pid, CGPointMake(x, y)));
      }
      current = Attribute(element, kAXParentAttribute);
      if ([role isEqualToString:@"AXScrollArea"] && current &&
          [Attribute((__bridge AXUIElementRef)current, kAXRoleAttribute) isEqual:@"AXApplication"])
        return Directory(DesktopURL());
    }
    return {};
  }
}

std::vector<std::filesystem::path> DragFilesAtPoint(int x, int y) {
  @autoreleasepool {
    pid_t pid = 0;
    id current = FinderHit(x, y, pid);
    std::filesystem::path pressed;
    for (int depth = 0; current && depth < 32; ++depth) {
      auto element = (__bridge AXUIElementRef)current;
      NSString* role = Attribute(element, kAXRoleAttribute);
      if ([role isEqual:@"AXToolbar"]) return {};
      if ([role isEqual:@"AXWindow"] || [role isEqual:@"AXApplication"]) break;
      if (pressed.empty()) {
        NSURL* url = ItemURL(element);
        if (!url && [role isEqual:@"AXRow"]) url = RowURL(element);
        if (url.fileSystemRepresentation) pressed = url.fileSystemRepresentation;
      } else {
        NSArray* selected = Attribute(element, kAXSelectedChildrenAttribute);
        if (!selected.count) selected = Attribute(element, kAXSelectedRowsAttribute);
        if (selected.count > 256) return {};
        if (selected.count > 1) {
          std::vector<std::filesystem::path> paths;
          for (id child in selected) {
            auto item = (__bridge AXUIElementRef)child;
            NSURL* url = ItemURL(item) ?: RowURL(item);
            if (!url.fileSystemRepresentation) return {};
            paths.emplace_back(url.fileSystemRepresentation);
          }
          if (std::find(paths.begin(), paths.end(), pressed) != paths.end()) return paths;
        }
      }
      current = Attribute(element, kAXParentAttribute);
    }
    return pressed.empty() ? std::vector<std::filesystem::path>{}
                           : std::vector<std::filesystem::path>{pressed};
  }
}
bool SupportsFolderHitTesting() { return AXIsProcessTrusted(); }
}  // namespace crossdesk
