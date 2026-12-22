#include "clipboard.h"

#include <AppKit/AppKit.h>
#include <ApplicationServices/ApplicationServices.h>
#include <CoreServices/CoreServices.h>
#include <copyfile.h>
#include <fcntl.h>
#include <removefile.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <fstream>
#include <thread>

#include "filesystem_utf8.h"
#include "rd_log.h"

@interface CrossDeskImageProvider : NSObject <NSPasteboardItemDataProvider> {
 @public
  std::shared_ptr<crossdesk::ClipboardFilePromise> offer;
}
@end

@implementation CrossDeskImageProvider
- (void)pasteboard:(NSPasteboard*)board item:(NSPasteboardItem*)item
    provideDataForType:(NSPasteboardType)type {
  // Native reads are synchronous. A slow transfer can finish in the
  // background and be retried without making the UI wait indefinitely.
  const auto files = offer->WaitFor(std::chrono::seconds(5));
  if (!files) return;
  if ([type isEqualToString:NSPasteboardTypePNG]) {
    [item setData:[NSData dataWithBytes:files->png.data() length:files->png.size()] forType:type];
  } else if ([type isEqualToString:NSPasteboardTypeTIFF]) {
    const auto tiff = crossdesk::ClipboardImage::Convert(files->png, false);
    if (!tiff.empty()) [item setData:[NSData dataWithBytes:tiff.data() length:tiff.size()] forType:type];
  }
}
@end

namespace crossdesk {
namespace {

// Finder asks for file URLs when validating menus, too. A small, private marker
// lets the filesystem confirm an actual paste before any network IO starts.
// Only copies containing this offer's unguessable token are ever consumed.
struct PasteState {
  std::shared_ptr<ClipboardFilePromise> offer;
  std::string directory, marker, token;
  dev_t device = 0;
  ino_t inode = 0;
  std::atomic<unsigned> tasks{0};
  ~PasteState() {
    std::error_code ec;
    std::filesystem::remove_all(directory, ec);
  }
};

struct EventContext {
  std::atomic<unsigned> refs{1};
  std::shared_ptr<PasteState> state;
  void Release() {
    if (--refs == 0) delete this;
  }
};

struct NativeOffer {
  std::shared_ptr<ClipboardFilePromise> offer;
  bool cached = false;
  CrossDeskImageProvider* provider = nil;
  std::shared_ptr<PasteState> state;
  FSEventStreamRef stream = nullptr;
  NSInteger change = 0;
  ~NativeOffer() {
    // AppKit can call pasteboardFinishedWithDataProvider: as soon as both
    // image formats are read. Keep the offer valid until we release it here.
    offer->Cancel();
#if !__has_feature(objc_arc)
    [provider release];
#endif
    if (stream) {
      FSEventStreamStop(stream);
      FSEventStreamInvalidate(stream);
      FSEventStreamRelease(stream);
    }
  }
};
std::unique_ptr<NativeOffer> current;

// Build each root privately and publish it with a single exclusive rename.
// All names are validated single components. Never descend into an existing
// directory on the user's volume.
bool WriteEntry(int directory, const std::vector<ClipboardFilePromise::Entry>& entries,
                const ClipboardFilePromise::Files& files, const std::string& token, size_t index) {
  const auto& entry = entries[index];
  const auto& name = entry.name;
  const auto path = PathFromUtf8(name);
  const std::string staging = ".crossdesk-receiving-" + token + "-" + std::to_string(index);
  bool copied = false;
  if (entry.directory) {
    if (mkdirat(directory, staging.c_str(), 0700) != 0) return false;
    const int child = openat(directory, staging.c_str(), O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (child >= 0) {
      copied = true;
      for (size_t i = index + 1; i < entries.size(); ++i) {
        if (entries[i].parent == entry.id && !WriteEntry(child, entries, files, token, i)) {
          copied = false;
          break;
        }
      }
      close(child);
    }
  } else {
    const int input = open(files.paths[index].c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (input < 0) return false;
    const int output = openat(directory, staging.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (output < 0) {
      close(input);
      return false;
    }
    copied = fcopyfile(input, output, nullptr, COPYFILE_DATA) == 0;
    close(input);
    if (close(output) != 0) copied = false;
  }
  bool placed = false;
  if (copied) {
    // Never overwrite an existing destination. Reserve a distinct name with an
    // atomic rename, including when several pastes finish at the same time.
    for (unsigned attempt = 0; attempt < 10000; ++attempt) {
      std::string candidate = name;
      if (attempt) {
        const auto stem = path.stem().u8string(), extension = path.extension().u8string();
        candidate = std::string(stem.begin(), stem.end()) + " (" + std::to_string(attempt) + ")" +
                    std::string(extension.begin(), extension.end());
      }
      if (renameatx_np(directory, staging.c_str(), directory, candidate.c_str(), RENAME_EXCL) ==
          0) {
        placed = true;
        break;
      }
      if (errno != EEXIST) break;
    }
  }
  if (!placed) removefileat(directory, staging.c_str(), nullptr, REMOVEFILE_RECURSIVE);
  return placed;
}

void ObservePaste(const std::shared_ptr<PasteState>& state, const char* value) {
  const std::filesystem::path path(value);
  const auto name = path.filename().string();
  if (name.compare(0, state->marker.size(), state->marker) != 0 || !state->offer->valid()) return;
  const int directory = open(path.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (directory < 0) return;
  const int file = openat(directory, name.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  struct stat info{};
  char token[128]{};
  const bool pasted =
      file >= 0 && fstat(file, &info) == 0 && S_ISREG(info.st_mode) && info.st_uid == geteuid() &&
      !(info.st_dev == state->device && info.st_ino == state->inode) &&
      info.st_size == static_cast<off_t>(state->token.size()) &&
      read(file, token, sizeof(token)) == static_cast<ssize_t>(state->token.size()) &&
      std::string_view(token, state->token.size()) == state->token;
  if (file >= 0) close(file);
  if (!pasted) {
    close(directory);
    return;
  }
  // The copied marker belongs to us. Remove it before downloading so duplicate
  // filesystem events cannot start the same paste twice.
  if (unlinkat(directory, name.c_str(), 0) != 0) {
    close(directory);
    return;
  }
  if (state->tasks.fetch_add(1) >= 16) {
    --state->tasks;
    close(directory);
    return;
  }
  const std::string task = NSUUID.UUID.UUIDString.UTF8String;
  std::thread([state, directory, task] {
    const auto files = state->offer->Wait();
    if (files) {
      const auto& entries = state->offer->entries();
      for (size_t i = 0; i < entries.size(); ++i) {
        if (!entries[i].parent && !WriteEntry(directory, entries, *files, task, i)) {
          state->offer->Fail();
          LOG_WARN("Could not finish Finder clipboard file paste");
          break;
        }
      }
    }
    close(directory);
    --state->tasks;
  }).detach();
}

// Compare the actual focused window and control, even for two chats in one
// process. Some applications expose only the window through accessibility.
std::shared_ptr<const void> FocusedElement(pid_t pid, CFStringRef attribute) {
  auto app = AXUIElementCreateApplication(pid);
  if (!app) return {};
  AXUIElementSetMessagingTimeout(app, 0.05f);
  CFTypeRef value = nullptr;
  AXUIElementCopyAttributeValue(app, attribute, &value);
  CFRelease(app);
  return value ? std::shared_ptr<const void>(value, CFRelease) : nullptr;
}

// Some custom chat UIs do not expose an AX window. Use the frontmost normal
// window of the application, never just the PID shared by all of its windows.
CGWindowID FrontWindow(pid_t pid) {
  CFArrayRef list = CGWindowListCopyWindowInfo(
      kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID);
  if (!list) return kCGNullWindowID;
  CGWindowID result = kCGNullWindowID;
  for (NSDictionary* item in (__bridge NSArray*)list) {
    if ([item[(__bridge NSString*)kCGWindowOwnerPID] intValue] != pid ||
        [item[(__bridge NSString*)kCGWindowLayer] intValue] != 0) continue;
    result = [item[(__bridge NSString*)kCGWindowNumber] unsignedIntValue];
    break;
  }
  CFRelease(list);
  return result;
}

}  // namespace

Clipboard::FilePasteTarget Clipboard::CaptureFilePasteTarget() {
  @autoreleasepool {
    auto* app = NSWorkspace.sharedWorkspace.frontmostApplication;
    if ([app.bundleIdentifier isEqualToString:@"com.apple.finder"]) return {true, {}};
    const pid_t pid = app.processIdentifier;
    if (pid <= 0 || pid == getpid()) return {};
    auto window = FocusedElement(pid, kAXFocusedWindowAttribute);
    if (!window) {
      const auto id = FrontWindow(pid);
      if (!id) return {};
      return {false, [pid, id] {
        @autoreleasepool {
          return NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier == pid &&
                 FrontWindow(pid) == id;
        }
      }};
    }
    auto focus = FocusedElement(pid, kAXFocusedUIElementAttribute);
    return {false, [pid, window, focus] {
      @autoreleasepool {
        if (NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier != pid) return false;
        auto current = FocusedElement(pid, kAXFocusedWindowAttribute);
        if (!current || !CFEqual(window.get(), current.get())) return false;
        if (!focus) return true;
        current = FocusedElement(pid, kAXFocusedUIElementAttribute);
        return current && CFEqual(focus.get(), current.get());
      }
    }};
  }
}

bool Clipboard::PublishCachedFiles(const std::shared_ptr<ClipboardFilePromise>& offer,
                                   const std::vector<std::string>& paths) {
  if (!OwnsFileOffer(offer)) return false;
  if (current->cached) return true;
  uint64_t written = 0;
  if (!SetFiles(paths, current->change, written)) return false;
  current->change = written;
  current->cached = true;
  return true;
}

bool Clipboard::SetFileOffer(std::shared_ptr<ClipboardFilePromise> offer, FileOfferError* error) {
  if (error) *error = FileOfferError::PublishFailed;
  @autoreleasepool {
    if (!offer || offer->entries().empty()) return false;
    ClearFileOffer();
    auto native = std::make_unique<NativeOffer>();
    native->offer = offer;
    if (offer->IsImage()) {
      native->provider = [[CrossDeskImageProvider alloc] init];
      native->provider->offer = offer;
      NSPasteboardItem* item = [[NSPasteboardItem alloc] init];
      NSPasteboard* board = NSPasteboard.generalPasteboard;
      const BOOL provided = [item setDataProvider:native->provider
                                        forTypes:@[NSPasteboardTypePNG, NSPasteboardTypeTIFF]];
      if (provided) [board clearContents];
      const BOOL written = provided && [board writeObjects:@[item]];
#if !__has_feature(objc_arc)
      [item release];
#endif
      if (!written) return false;
      native->change = board.changeCount;
      current = std::move(native);
      if (error) *error = FileOfferError::NoError;
      return true;
    }
    auto state = std::make_shared<PasteState>();
    state->offer = std::move(offer);
    state->token = NSUUID.UUID.UUIDString.UTF8String;
    state->marker = ".crossdesk-paste-" + state->token;
    std::string pattern = std::string(NSTemporaryDirectory().UTF8String) + "crossdesk-paste-XXXXXX";
    if (!mkdtemp(pattern.data())) return false;
    state->directory = pattern;
    const auto source = pattern + "/" + state->marker;
    {
      std::ofstream file(source, std::ios::binary);
      file << state->token;
      if (!file) return false;
    }
    struct stat info{};
    if (stat(source.c_str(), &info) != 0) return false;
    state->device = info.st_dev;
    state->inode = info.st_ino;
    native->state = state;
    FSEventStreamContext context{};
    auto* event_context = new EventContext;
    event_context->state = state;
    context.info = event_context;
    context.retain = [](const void* value) -> const void* {
      auto* context = const_cast<EventContext*>(static_cast<const EventContext*>(value));
      ++context->refs;
      return value;
    };
    context.release = [](const void* value) {
      const_cast<EventContext*>(static_cast<const EventContext*>(value))->Release();
    };
    native->stream = FSEventStreamCreate(
        kCFAllocatorDefault,
        [](ConstFSEventStreamRef, void* info, size_t count, void* paths,
           const FSEventStreamEventFlags flags[], const FSEventStreamEventId[]) {
          const auto state = static_cast<EventContext*>(info)->state;
          const auto names = static_cast<char**>(paths);
          for (size_t i = 0; i < count; ++i)
            if (flags[i] & kFSEventStreamEventFlagItemIsFile) ObservePaste(state, names[i]);
        },
        &context, (__bridge CFArrayRef) @[ @"/" ], kFSEventStreamEventIdSinceNow, 0.05,
        kFSEventStreamCreateFlagFileEvents | kFSEventStreamCreateFlagNoDefer);
    event_context->Release();
    if (!native->stream) return false;
    FSEventStreamSetDispatchQueue(native->stream, dispatch_get_main_queue());
    if (!FSEventStreamStart(native->stream)) return false;
    NSPasteboard* pasteboard = NSPasteboard.generalPasteboard;
    [pasteboard clearContents];
    if (![pasteboard
            writeObjects:@[ [NSURL
                             fileURLWithPath:[NSString stringWithUTF8String:source.c_str()]] ]])
      return false;
    native->change = pasteboard.changeCount;
    current = std::move(native);
    if (error) *error = FileOfferError::NoError;
    return true;
  }
}

bool Clipboard::OwnsFileOffer(const std::shared_ptr<ClipboardFilePromise>& offer) {
  @autoreleasepool {
    return current && current->offer == offer &&
           NSPasteboard.generalPasteboard.changeCount == current->change;
  }
}

void Clipboard::ClearFileOffer() {
  @autoreleasepool {
    if (current && NSPasteboard.generalPasteboard.changeCount == current->change)
      [NSPasteboard.generalPasteboard clearContents];
    current.reset();
  }
}

}  // namespace crossdesk
