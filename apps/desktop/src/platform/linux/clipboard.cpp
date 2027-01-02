#include "clipboard.h"

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/extensions/Xfixes.h>
#include <SDL3/SDL_clipboard.h>
#include <SDL3/SDL_video.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <climits>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <memory>
#include <mutex>
#include <poll.h>
#include <string>
#include <string_view>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

#include "platform/clipboard_backend.h"
#include "rd_log.h"
#include "clipboard_file_uri.h"

namespace crossdesk {

std::string Clipboard::GetText() {
  Display* display = XOpenDisplay(nullptr);
  if (!display) {
    LOG_ERROR("Clipboard::GetText: failed to open X display");
    return {};
  }

  Window owner = XGetSelectionOwner(display, XA_PRIMARY);
  if (owner == None) {
    owner =
        XGetSelectionOwner(display, XInternAtom(display, "CLIPBOARD", False));
    if (owner == None) {
      XCloseDisplay(display);
      return {};
    }
  }

  Atom selection = XA_PRIMARY;
  Atom target = XInternAtom(display, "UTF8_STRING", False);
  if (target == None) target = XA_STRING;
  const Window window = XCreateSimpleWindow(
      display, DefaultRootWindow(display), 0, 0, 1, 1, 0, 0, 0);
  XSelectInput(display, window, PropertyChangeMask);
  XConvertSelection(display, selection, target, XA_PRIMARY, window,
                    CurrentTime);

  std::string result;
  bool done = false;
  while (!done) {
    XEvent event = {};
    XNextEvent(display, &event);
    if (event.type != SelectionNotify) continue;
    if (event.xselection.property == None) {
      if (selection == XA_PRIMARY) {
        selection = XInternAtom(display, "CLIPBOARD", False);
        XConvertSelection(display, selection, target, XA_PRIMARY, window,
                          CurrentTime);
        continue;
      }
      break;
    }

    Atom actual_type = None;
    int actual_format = 0;
    unsigned long item_count = 0;
    unsigned long bytes_after = 0;
    unsigned char* data = nullptr;
    if (XGetWindowProperty(display, window, XA_PRIMARY, 0, LONG_MAX / 4,
                           False, AnyPropertyType, &actual_type,
                           &actual_format, &item_count, &bytes_after,
                           &data) == Success) {
      if (data) {
        result.assign(reinterpret_cast<char*>(data), item_count);
        XFree(data);
      }
      done = true;
    }
  }

  XDestroyWindow(display, window);
  XCloseDisplay(display);
  return result;
}

bool Clipboard::SetText(const std::string& text) {
  Display* display = XOpenDisplay(nullptr);
  if (!display) {
    LOG_ERROR("Clipboard::SetText: failed to open X display");
    return false;
  }

  const Window window = XCreateSimpleWindow(
      display, DefaultRootWindow(display), 0, 0, 1, 1, 0, 0, 0);
  const Atom clipboard = XInternAtom(display, "CLIPBOARD", False);
  const Atom utf8 = XInternAtom(display, "UTF8_STRING", False);
  const Atom targets = XInternAtom(display, "TARGETS", False);
  XSetSelectionOwner(display, clipboard, window, CurrentTime);
  if (XGetSelectionOwner(display, clipboard) != window) {
    XDestroyWindow(display, window);
    XCloseDisplay(display);
    return false;
  }

  XChangeProperty(display, window, XA_PRIMARY, utf8, 8, PropModeReplace,
                  reinterpret_cast<const unsigned char*>(text.data()),
                  static_cast<int>(text.size()));
  while (true) {
    XEvent event = {};
    XNextEvent(display, &event);
    if (event.type == SelectionClear) break;
    if (event.type != SelectionRequest) continue;

    const XSelectionRequestEvent& request = event.xselectionrequest;
    XSelectionEvent response = {};
    response.type = SelectionNotify;
    response.display = request.display;
    response.requestor = request.requestor;
    response.selection = request.selection;
    response.time = request.time;
    response.target = request.target;
    response.property = request.property;
    if (request.target == targets) {
      Atom supported[] = {utf8, XA_STRING, targets};
      XChangeProperty(display, request.requestor, request.property, XA_ATOM,
                      32, PropModeReplace,
                      reinterpret_cast<unsigned char*>(supported), 3);
    } else if (request.target == utf8 || request.target == XA_STRING) {
      XChangeProperty(display, request.requestor, request.property,
                      request.target, 8, PropModeReplace,
                      reinterpret_cast<const unsigned char*>(text.data()),
                      static_cast<int>(text.size()));
    } else {
      response.property = None;
    }
    XSendEvent(display, request.requestor, False, 0,
               reinterpret_cast<XEvent*>(&response));
    XSync(display, False);
  }

  XDestroyWindow(display, window);
  XCloseDisplay(display);
  return true;
}

bool Clipboard::HasText() {
  Display* display = XOpenDisplay(nullptr);
  if (!display) return false;
  const Atom clipboard = XInternAtom(display, "CLIPBOARD", False);
  Window owner = XGetSelectionOwner(display, clipboard);
  if (owner == None) owner = XGetSelectionOwner(display, XA_PRIMARY);
  XCloseDisplay(display);
  return owner != None;
}



namespace {

constexpr size_t kMaxWaylandClipboardBytes = 4 * 1024 * 1024;

bool CommandInPath(const char* name) {
  const char* path_env = std::getenv("PATH");
  if (!path_env || !*path_env) return false;
  std::string_view paths(path_env);
  size_t pos = 0;
  while (pos <= paths.size()) {
    const size_t next = paths.find(':', pos);
    const std::string_view dir =
        next == std::string_view::npos ? paths.substr(pos)
                                       : paths.substr(pos, next - pos);
    if (!dir.empty()) {
      std::string full(dir);
      if (full.back() != '/') full.push_back('/');
      full += name;
      if (::access(full.c_str(), X_OK) == 0) return true;
    }
    if (next == std::string_view::npos) break;
    pos = next + 1;
  }
  return false;
}

bool DetectWaylandClipboard() {
  const char* wayland_display = std::getenv("WAYLAND_DISPLAY");
  if (!wayland_display || !*wayland_display) return false;
  return CommandInPath("wl-paste") && CommandInPath("wl-copy");
}

bool RunWlPasteArgs(char* const argv[], std::string* out, int timeout_ms = 500) {
  if (!out) return false;
  out->clear();
  int pipefd[2];
  if (::pipe2(pipefd, O_CLOEXEC) != 0) return false;

  const pid_t pid = ::fork();
  if (pid < 0) {
    ::close(pipefd[0]);
    ::close(pipefd[1]);
    return false;
  }
  if (pid == 0) {
    const int devnull = ::open("/dev/null", O_RDWR);
    if (devnull >= 0) {
      ::dup2(devnull, STDIN_FILENO);
      ::dup2(devnull, STDERR_FILENO);
      ::close(devnull);
    }
    ::dup2(pipefd[1], STDOUT_FILENO);
    ::close(pipefd[0]);
    ::close(pipefd[1]);
    ::execvp("wl-paste", argv);
    ::_exit(127);
  }

  ::close(pipefd[1]);
  const int flags = ::fcntl(pipefd[0], F_GETFL, 0);
  if (flags >= 0) ::fcntl(pipefd[0], F_SETFL, flags | O_NONBLOCK);

  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  char buf[8192];
  bool timed_out = false;
  while (true) {
    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline) {
      timed_out = true;
      break;
    }
    const int remaining = static_cast<int>(
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now)
            .count());
    struct pollfd pfd {
      pipefd[0], POLLIN, 0
    };
    const int rc = ::poll(&pfd, 1, remaining > 0 ? remaining : 1);
    if (rc < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if (rc == 0) {
      timed_out = true;
      break;
    }
    const ssize_t n = ::read(pipefd[0], buf, sizeof(buf));
    if (n > 0) {
      if (out->size() + static_cast<size_t>(n) <= kMaxWaylandClipboardBytes) {
        out->append(buf, static_cast<size_t>(n));
      } else {
        out->append(buf, kMaxWaylandClipboardBytes - out->size());
        break;
      }
    } else if (n == 0) {
      break;
    } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
      break;
    }
  }
  ::close(pipefd[0]);

  if (timed_out) {
    ::kill(pid, SIGKILL);
  }
  int status = 0;
  while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  if (timed_out) {
    out->clear();
    return false;
  }
  return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

bool RunWlPaste(const char* mime_type, std::string* out, int timeout_ms = 500) {
  if (mime_type && *mime_type) {
    char* const argv[] = {
        const_cast<char*>("wl-paste"), const_cast<char*>("--no-newline"),
        const_cast<char*>("--type"), const_cast<char*>(mime_type), nullptr};
    return RunWlPasteArgs(argv, out, timeout_ms);
  }
  char* const argv[] = {const_cast<char*>("wl-paste"),
                        const_cast<char*>("--no-newline"), nullptr};
  return RunWlPasteArgs(argv, out, timeout_ms);
}

bool ListWaylandMimeTypes(std::string* out, int timeout_ms = 300) {
  char* const argv[] = {const_cast<char*>("wl-paste"),
                        const_cast<char*>("--list-types"), nullptr};
  return RunWlPasteArgs(argv, out, timeout_ms);
}

bool HasWaylandMimeType(std::string_view types, std::string_view target) {
  size_t pos = 0;
  while (pos < types.size()) {
    size_t end = types.find('\n', pos);
    if (end == std::string_view::npos) end = types.size();
    std::string_view line = types.substr(pos, end - pos);
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    if (line == target) return true;
    pos = end + 1;
  }
  return false;
}

class WaylandClipboardState {
 public:
  WaylandClipboardState() {
    if (!DetectWaylandClipboard()) return;
    enabled_ = true;
    StartWatcher();
    LOG_INFO("Wayland clipboard backend enabled (wl-clipboard data-control)");
  }

  ~WaylandClipboardState() { StopWatcher(); }

  bool Enabled() const { return enabled_; }

  uint64_t Count() const { return sequence_.load(std::memory_order_acquire); }

  void SetChangeCallback(std::function<void()> callback) {
    std::lock_guard lock(callback_mutex_);
    change_callback_ = std::move(callback);
  }

  std::optional<std::string> GetText() {
    if (!enabled_) return std::nullopt;
    std::string text;
    if (RunWlPaste("text/plain;charset=utf-8", &text)) return text;
    if (RunWlPaste("text/plain", &text)) return text;
    // Empty clipboard or non-text payload (e.g., image/files).
    return std::string{};
  }

  bool SetText(const std::string& text) {
    if (!enabled_) return false;
    {
      std::lock_guard lock(self_write_mutex_);
      last_self_written_text_ = text;
      self_write_deadline_ =
          std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
    }

    int pipefd[2];
    if (::pipe2(pipefd, O_CLOEXEC) != 0) return false;

    const pid_t pid = ::fork();
    if (pid < 0) {
      ::close(pipefd[0]);
      ::close(pipefd[1]);
      return false;
    }
    if (pid == 0) {
      ::dup2(pipefd[0], STDIN_FILENO);
      ::close(pipefd[0]);
      ::close(pipefd[1]);
      const int devnull = ::open("/dev/null", O_RDWR);
      if (devnull >= 0) {
        ::dup2(devnull, STDOUT_FILENO);
        ::dup2(devnull, STDERR_FILENO);
        ::close(devnull);
      }
      char* const argv[] = {const_cast<char*>("wl-copy"),
                            const_cast<char*>("--type"),
                            const_cast<char*>("text/plain;charset=utf-8"),
                            nullptr};
      ::execvp("wl-copy", argv);
      ::_exit(127);
    }

    ::close(pipefd[0]);
    size_t written = 0;
    while (written < text.size()) {
      const ssize_t n =
          ::write(pipefd[1], text.data() + written, text.size() - written);
      if (n > 0) {
        written += static_cast<size_t>(n);
      } else if (n < 0 && errno == EINTR) {
        continue;
      } else {
        break;
      }
    }
    ::close(pipefd[1]);

    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    const bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    LOG_DEBUG("Wayland clipboard write: bytes={} ok={}", text.size(), ok);
    return ok;
  }

 private:
  void StartWatcher() {
    int pipefd[2];
    if (::pipe2(pipefd, O_CLOEXEC) != 0) return;

    const pid_t pid = ::fork();
    if (pid < 0) {
      ::close(pipefd[0]);
      ::close(pipefd[1]);
      return;
    }
    if (pid == 0) {
      const int devnull = ::open("/dev/null", O_RDWR);
      if (devnull >= 0) {
        ::dup2(devnull, STDIN_FILENO);
        ::dup2(devnull, STDERR_FILENO);
        ::close(devnull);
      }
      ::dup2(pipefd[1], STDOUT_FILENO);
      ::close(pipefd[0]);
      ::close(pipefd[1]);
      char* const argv[] = {const_cast<char*>("wl-paste"),
                            const_cast<char*>("--watch"),
                            const_cast<char*>("printf"),
                            const_cast<char*>("x\n"), nullptr};
      ::execvp("wl-paste", argv);
      ::_exit(127);
    }

    ::close(pipefd[1]);
    watcher_pid_ = pid;
    watcher_fd_ = pipefd[0];
    watching_.store(true, std::memory_order_release);
    watcher_thread_ = std::thread([this] {
      char buf[64];
      while (watching_.load(std::memory_order_acquire)) {
        struct pollfd pfd {
          watcher_fd_, POLLIN, 0
        };
        const int rc = ::poll(&pfd, 1, 200);
        if (rc <= 0) continue;
        const ssize_t n = ::read(watcher_fd_, buf, sizeof(buf));
        if (n <= 0) break;

        bool is_self_echo = false;
        {
          std::lock_guard lock(self_write_mutex_);
          if (std::chrono::steady_clock::now() < self_write_deadline_) {
            std::string current;
            if ((RunWlPaste("text/plain;charset=utf-8", &current, 200) ||
                 RunWlPaste("text/plain", &current, 200)) &&
                current == last_self_written_text_) {
              is_self_echo = true;
              self_write_deadline_ = {};
            }
          }
        }
        if (is_self_echo) continue;

        const uint64_t seq =
            sequence_.fetch_add(1, std::memory_order_acq_rel) + 1;
        LOG_DEBUG("Wayland clipboard change detected: seq={}", seq);
        {
          std::lock_guard lock(callback_mutex_);
          if (change_callback_) change_callback_();
        }
        if (platform::ClipboardMonitoring()) {
          platform::HandleClipboardChange();
        }
      }
    });
  }

  void StopWatcher() {
    watching_.store(false, std::memory_order_release);
    if (watcher_pid_ > 0) {
      ::kill(watcher_pid_, SIGTERM);
    }
    if (watcher_fd_ >= 0) {
      ::close(watcher_fd_);
      watcher_fd_ = -1;
    }
    if (watcher_thread_.joinable()) watcher_thread_.join();
    if (watcher_pid_ > 0) {
      int status = 0;
      ::waitpid(watcher_pid_, &status, 0);
      watcher_pid_ = -1;
    }
  }

  bool enabled_ = false;
  std::atomic<uint64_t> sequence_{1};
  std::atomic<bool> watching_{false};
  pid_t watcher_pid_ = -1;
  int watcher_fd_ = -1;
  std::thread watcher_thread_;
  std::mutex self_write_mutex_;
  std::string last_self_written_text_;
  std::chrono::steady_clock::time_point self_write_deadline_{};
  std::mutex callback_mutex_;
  std::function<void()> change_callback_;
};

WaylandClipboardState& WaylandClipboard() {
  static WaylandClipboardState state;
  return state;
}

// SDL can pump the selection event after a newer network packet or miss it
// altogether. Keep an independent X11 connection for metadata only. Unlike
// comparing owner window IDs, XFixes also sees a second copy by the same app.
class SelectionChanges {
 public:
  SelectionChanges() {
    const auto* driver = SDL_GetCurrentVideoDriver();
    if (!driver || std::string_view(driver) != "x11") return;
    display_.reset(XOpenDisplay(nullptr));
    auto* display = display_.get();
    int error_base, major = 1, minor = 0;
    if (!display || !XFixesQueryExtension(display, &event_base_, &error_base) ||
        !XFixesQueryVersion(display, &major, &minor) || major < 1) {
      display_.reset();
      return;
    }
    XFixesSelectSelectionInput(display, DefaultRootWindow(display),
        XInternAtom(display, "CLIPBOARD", False), XFixesSetSelectionOwnerNotifyMask |
        XFixesSelectionWindowDestroyNotifyMask | XFixesSelectionClientCloseNotifyMask);
  }

  uint64_t Count() {
    auto* display = display_.get();
    if (!display) return 0;
    std::lock_guard lock(mutex_);
    // Include all ownership changes the server processed before this sample.
    XSync(display, False);
    while (XEventsQueued(display, QueuedAlready)) {
      XEvent event;
      XNextEvent(display, &event);
      if (event.type == event_base_ + XFixesSelectionNotify) ++sequence_;
    }
    return sequence_;
  }

 private:
  std::unique_ptr<Display, decltype(&XCloseDisplay)> display_{nullptr, XCloseDisplay};
  std::mutex mutex_;
  int event_base_ = 0;
  uint64_t sequence_ = 1;  // Zero means no native counter.
};

}  // namespace

bool Clipboard::UseWaylandClipboard() {
  return WaylandClipboard().Enabled();
}

std::optional<std::string> Clipboard::TryGetWaylandText() {
  return WaylandClipboard().GetText();
}

bool Clipboard::TrySetWaylandText(const std::string& text) {
  return WaylandClipboard().SetText(text);
}

void Clipboard::SetWaylandChangeCallback(std::function<void()> callback) {
  WaylandClipboard().SetChangeCallback(std::move(callback));
}

uint64_t Clipboard::ChangeCount() {
  if (WaylandClipboard().Enabled()) {
    return WaylandClipboard().Count();
  }
  // The controller initializes this on the UI thread before enabling callbacks.
  static SelectionChanges changes;
  return changes.Count();
}

std::optional<std::vector<std::string>> Clipboard::GetFiles() {
  if (WaylandClipboard().Enabled()) {
    std::string types;
    if (!ListWaylandMimeTypes(&types)) return std::vector<std::string>{};
    for (const char* type : {"x-special/gnome-copied-files", "text/uri-list"}) {
      if (!HasWaylandMimeType(types, type)) continue;
      std::string data;
      if (!RunWlPaste(type, &data) || data.size() > 1024 * 1024) {
        return std::vector<std::string>{};
      }
      auto paths = clipboard_uri::Decode(data);
      if (paths.empty()) return std::nullopt;
      return paths;
    }
    return std::vector<std::string>{};
  }
  for (const char* type : {"x-special/gnome-copied-files", "text/uri-list"}) {
    if (!SDL_HasClipboardData(type)) continue;
    size_t size = 0;
    void* data = SDL_GetClipboardData(type, &size);
    std::vector<std::string> paths;
    if (data && size <= 1024 * 1024)
      paths = clipboard_uri::Decode(std::string_view(static_cast<const char*>(data), size));
    SDL_free(data);
    if (paths.empty()) return std::nullopt;
    return paths;
  }
  return std::vector<std::string>{};
}

std::optional<ClipboardImage> Clipboard::GetImage(uint64_t&, const std::vector<std::string>& files) {
  if (WaylandClipboard().Enabled()) {
    if (!files.empty()) return ClipboardImage{};
    std::string types;
    if (!ListWaylandMimeTypes(&types)) return ClipboardImage{};
    if (!HasWaylandMimeType(types, "image/png") ||
        HasWaylandMimeType(types, "text/plain;charset=utf-8") ||
        HasWaylandMimeType(types, "text/plain")) {
      return ClipboardImage{};
    }
    std::string png;
    if (!RunWlPaste("image/png", &png) || png.empty()) return std::nullopt;
    return ClipboardImage::FromPng(png.data(), png.size());
  }
  if (!files.empty() || !SDL_HasClipboardData("image/png") || SDL_HasClipboardText())
    return ClipboardImage{};
  size_t size = 0;
  std::unique_ptr<void, decltype(&SDL_free)> data(SDL_GetClipboardData("image/png", &size), SDL_free);
  if (!data) return std::nullopt;
  return ClipboardImage::FromPng(data.get(), size);
}

bool Clipboard::SetFiles(const std::vector<std::string>& paths) {
  if (paths.empty()) return false;
  struct Payload { std::string uri, gnome; };
  // SDL can retain userdata even when its backend reports a failed set. Keep
  // ownership here and clear SDL's reference before destroying failed offers.
  static std::unique_ptr<Payload> offered;
  auto payload = std::make_unique<Payload>();
  for (const auto& path : paths) {
    if (path.empty() || path.front() != '/') return false;
    payload->uri += clipboard_uri::Encode(path) + "\r\n";
    payload->gnome += "\n" + clipboard_uri::Encode(path);
  }
  payload->gnome = "copy" + payload->gnome;
  const char* types[] = {"text/uri-list", "x-special/gnome-copied-files"};
  const bool ok = SDL_SetClipboardData(
      [](void* user, const char* type, size_t* size) -> const void* {
        if (!type) return nullptr;
        auto* payload = static_cast<Payload*>(user);
        const auto& value = std::string_view(type) == "text/uri-list" ? payload->uri : payload->gnome;
        *size = value.size(); return value.data();
      }, nullptr, payload.get(), types, 2);
  if (ok) offered = std::move(payload);
  else SDL_ClearClipboardData();
  return ok;
}

namespace platform {

void RunClipboardMonitor(int check_interval_ms) {
  Display* display = XOpenDisplay(nullptr);
  if (!display) {
    LOG_ERROR("Failed to open X display for clipboard monitoring");
    return;
  }

  int event_base = 0;
  int error_base = 0;
  if (!XFixesQueryExtension(display, &event_base, &error_base)) {
    LOG_WARN("XFixes extension not available, falling back to polling");
    XCloseDisplay(display);
    while (ClipboardMonitoring()) {
      std::this_thread::sleep_for(
          std::chrono::milliseconds(check_interval_ms > 0 ? check_interval_ms
                                                           : 100));
      if (ClipboardMonitoring()) HandleClipboardChange();
    }
    return;
  }

  const Atom clipboard = XInternAtom(display, "CLIPBOARD", False);
  const Window event_window = XCreateSimpleWindow(
      display, DefaultRootWindow(display), 0, 0, 1, 1, 0, 0, 0);
  XFixesSelectSelectionInput(display, event_window, clipboard,
                             XFixesSetSelectionOwnerNotifyMask |
                                 XFixesSelectionWindowDestroyNotifyMask |
                                 XFixesSelectionClientCloseNotifyMask);
  LOG_INFO("Clipboard event monitoring started (Linux XFixes)");

  while (ClipboardMonitoring()) {
    while (ClipboardMonitoring() && XPending(display) > 0) {
      XEvent event = {};
      XNextEvent(display, &event);
      if (event.type == event_base + XFixesSelectionNotify) {
        HandleClipboardChange();
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }

  XFixesSelectSelectionInput(display, event_window, clipboard, 0);
  XDestroyWindow(display, event_window);
  XCloseDisplay(display);
}

void WakeClipboardMonitor() {}

}  // namespace platform
}  // namespace crossdesk
