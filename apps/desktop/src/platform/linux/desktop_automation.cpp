#include "desktop_automation.h"
#include <remote_action.h>
#include "drop_directory.h"

#include <xcb/xcb.h>
#include <cstring>
#include <algorithm>
#include <cstdlib>
#include <cerrno>
#include <deque>
#include <condition_variable>
#include <mutex>
#include <memory>
#include <spawn.h>
#include <stdexcept>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#ifdef CROSSDESK_HAS_ATSPI
#include <atspi/atspi.h>
#include <dbus/dbus.h>
#include <dlfcn.h>
#endif
extern char** environ;

namespace crossdesk {
namespace {
using nlohmann::json;
class LaunchedProcesses {
 public:
  LaunchedProcesses() {
    children_.reserve(128);
    worker_ = std::thread([this] {
      std::unique_lock lock(mutex_);
      while (!stopping_) {
        wake_.wait_for(lock, std::chrono::milliseconds(500));
        children_.erase(std::remove_if(children_.begin(), children_.end(), [](pid_t child) {
          const auto result = waitpid(child, nullptr, WNOHANG);
          return result > 0 || (result < 0 && errno == ECHILD);
        }), children_.end());
      }
    });
  }
  ~LaunchedProcesses() {
    { std::lock_guard lock(mutex_); stopping_ = true; }
    wake_.notify_all();
    worker_.join();
  }
  pid_t Spawn(const std::string& executable, const std::string& argument) {
    std::lock_guard lock(mutex_);
    if (children_.size() >= 128) throw std::runtime_error("BUSY");
    char* args[] = {const_cast<char*>(executable.c_str()), argument.empty() ? nullptr : const_cast<char*>(argument.c_str()), nullptr};
    pid_t pid = 0;
    if (posix_spawn(&pid, executable.c_str(), nullptr, nullptr, args, environ) != 0)
      throw std::runtime_error("APPLICATION_UNAVAILABLE");
    children_.push_back(pid);
    return pid;
  }
 private:
  std::mutex mutex_;
  std::condition_variable wake_;
  bool stopping_ = false;
  std::vector<pid_t> children_;
  std::thread worker_;
};
json Spawn(const std::string& executable, const std::string& argument = {}) {
  static LaunchedProcesses processes;
  return {{"accepted", true}, {"pid", processes.Spawn(executable, argument)}};
}
struct XConnection {
  std::shared_ptr<xcb_connection_t> connection;
  xcb_window_t root = 0;
  XConnection() {
    int screen_index = 0;
    connection = {xcb_connect(nullptr, &screen_index), xcb_disconnect};
    if (!connection || xcb_connection_has_error(connection.get())) throw std::runtime_error("X11_UNAVAILABLE");
    auto screen = xcb_setup_roots_iterator(xcb_get_setup(connection.get()));
    for (int index = 0; index < screen_index && screen.rem; ++index) xcb_screen_next(&screen);
    if (!screen.rem) throw std::runtime_error("X11_UNAVAILABLE");
    root = screen.data->root;
  }
  xcb_atom_t Atom(const char* name) const {
    auto reply = xcb_intern_atom_reply(connection.get(), xcb_intern_atom(connection.get(), 0, uint16_t(std::strlen(name)), name), nullptr);
    const auto atom = reply ? reply->atom : XCB_ATOM_NONE;
    std::free(reply);
    return atom;
  }
  std::vector<uint32_t> Property(xcb_window_t window, const char* name, xcb_atom_t type) const {
    auto reply = xcb_get_property_reply(connection.get(),
        xcb_get_property(connection.get(), 0, window, Atom(name), type, 0, 256), nullptr);
    std::vector<uint32_t> result;
    if (reply && reply->type == type && reply->format == 32) {
      const auto data = static_cast<const uint32_t*>(xcb_get_property_value(reply));
      result.assign(data, data + xcb_get_property_value_length(reply) / 4);
    }
    std::free(reply);
    return result;
  }
  std::string StringProperty(xcb_window_t window, const char* key) const {
    auto reply = xcb_get_property_reply(connection.get(),
        xcb_get_property(connection.get(), 0, window, Atom(key), Atom("UTF8_STRING"), 0, 256), nullptr);
    std::string text;
    if (reply && reply->format == 8) text.assign(static_cast<const char*>(xcb_get_property_value(reply)), xcb_get_property_value_length(reply));
    std::free(reply);
    return text;
  }
  std::string Title(xcb_window_t window) const { return DesktopText(StringProperty(window, "_NET_WM_NAME")); }
};
#ifdef CROSSDESK_HAS_ATSPI
std::recursive_mutex accessibility_mutex;
// AT-SPI objects and its event loop belong to the system GLib, not MiniRTC's
// private static copy. Keep the handle for the lifetime of these objects.
struct AtspiGlib {
  decltype(&g_object_unref) object_unref;
  decltype(&g_free) free;
  decltype(&g_get_user_special_dir) user_special_dir;
  decltype(&g_main_context_pending) context_pending;
  decltype(&g_main_context_iteration) context_iteration;

  AtspiGlib() {
    void* library = dlopen("libatspi.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!library) throw std::runtime_error("ACCESSIBILITY_UNAVAILABLE");
    object_unref = reinterpret_cast<decltype(object_unref)>(dlsym(library, "g_object_unref"));
    free = reinterpret_cast<decltype(free)>(dlsym(library, "g_free"));
    user_special_dir = reinterpret_cast<decltype(user_special_dir)>(dlsym(library, "g_get_user_special_dir"));
    context_pending = reinterpret_cast<decltype(context_pending)>(dlsym(library, "g_main_context_pending"));
    context_iteration = reinterpret_cast<decltype(context_iteration)>(dlsym(library, "g_main_context_iteration"));
    if (!object_unref || !free || !context_pending || !context_iteration) {
      dlclose(library);
      throw std::runtime_error("ACCESSIBILITY_UNAVAILABLE");
    }
  }
};
AtspiGlib& SystemGlib() {
  static AtspiGlib api;
  return api;
}
template <class T> std::shared_ptr<T> Own(T* object) { return {object, [](T* value) { if (value) SystemGlib().object_unref(value); }}; }
using Accessible = std::shared_ptr<AtspiAccessible>;
std::string Text(char* value) {
  auto text = DesktopText(value ? value : "");
  SystemGlib().free(value);
  return text;
}
Accessible Desktop() {
  auto& glib = SystemGlib();
  static const int initialized = atspi_init();
  if (initialized > 1) throw std::runtime_error("ACCESSIBILITY_UNAVAILABLE");
  atspi_set_timeout(120, 120);
  for (int count = 0; count < 32 && glib.context_pending(nullptr); ++count) glib.context_iteration(nullptr, false);
  auto desktop = Own(atspi_get_desktop(0));
  if (!desktop) throw std::runtime_error("ACCESSIBILITY_UNAVAILABLE");
  return desktop;
}
json Perform(Accessible element, const std::string& operation, const std::string& value) {
  std::lock_guard lock(accessibility_mutex);
  atspi_accessible_clear_cache(element.get());
  auto state = Own(atspi_accessible_get_state_set(element.get()));
  if (!state || atspi_state_set_contains(state.get(), ATSPI_STATE_DEFUNCT)) throw std::runtime_error("STALE_ELEMENT");
  const auto role = atspi_accessible_get_role(element.get(), nullptr);
  if (role == ATSPI_ROLE_INVALID) throw std::runtime_error("STALE_ELEMENT");
  if (role == ATSPI_ROLE_PASSWORD_TEXT) throw std::runtime_error("SECURE_ELEMENT");
  bool accepted = false;
  if (operation == "focus" || operation == "activate") {
    auto component = Own(atspi_accessible_get_component_iface(element.get()));
    if (component) accepted = atspi_component_grab_focus(component.get(), nullptr);
  } else if (operation == "set_value") {
    auto editable = Own(atspi_accessible_get_editable_text_iface(element.get()));
    if (editable) accepted = atspi_editable_text_set_text_contents(editable.get(), value.c_str(), nullptr);
  } else if (operation == "press") {
    auto action = Own(atspi_accessible_get_action_iface(element.get()));
    if (action) {
      const int count = std::min(16, atspi_action_get_n_actions(action.get(), nullptr));
      for (int index = 0; index < count; ++index) {
        const auto name = Text(atspi_action_get_action_name(action.get(), index, nullptr));
        if (name == "click" || name == "press" || name == "activate" || name == "toggle") {
          accepted = atspi_action_do_action(action.get(), index, nullptr);
          break;
        }
      }
    }
  }
  if (!accepted) throw std::runtime_error("UI_ACTION_FAILED");
  return {{"accepted", true}};
}
DesktopSnapshot Tree(Accessible root, int limit, int depth) {
  std::lock_guard lock(accessibility_mutex);
  struct Entry { Accessible element; int depth, parent; };
  std::deque<Entry> queue{{root, 0, -1}};
  DesktopSnapshot result;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1200);
  while (!queue.empty() && int(result.items.size()) < limit && std::chrono::steady_clock::now() < deadline) {
    auto entry = std::move(queue.front()); queue.pop_front();
    auto element = entry.element;
    atspi_accessible_clear_cache(element.get());
    const auto role = atspi_accessible_get_role(element.get(), nullptr);
    if (role == ATSPI_ROLE_INVALID) continue;
    const bool secure = role == ATSPI_ROLE_PASSWORD_TEXT;
    json data{{"role", Text(atspi_accessible_get_role_name(element.get(), nullptr))},
      {"name", secure ? std::string{} : Text(atspi_accessible_get_name(element.get(), nullptr))},
      {"pid", atspi_accessible_get_process_id(element.get(), nullptr)}, {"parent", entry.parent}, {"secure", secure}};
    auto state = Own(atspi_accessible_get_state_set(element.get()));
    if (state) {
      data["foreground"] = bool(atspi_state_set_contains(state.get(), ATSPI_STATE_ACTIVE));
      data["focused"] = bool(atspi_state_set_contains(state.get(), ATSPI_STATE_FOCUSED));
    }
    auto component = Own(atspi_accessible_get_component_iface(element.get()));
    if (component && state && atspi_state_set_contains(state.get(), ATSPI_STATE_SHOWING)) {
      const auto rect = atspi_component_get_extents(component.get(), ATSPI_COORD_TYPE_SCREEN, nullptr);
      if (rect) {
        data["bounds"] = {{"x", rect->x}, {"y", rect->y}, {"width", rect->width}, {"height", rect->height}};
        SystemGlib().free(rect);
      }
    }
    if (!secure) {
      auto text = Own(atspi_accessible_get_text_iface(element.get()));
      if (text) {
        const int count = std::clamp(atspi_text_get_character_count(text.get(), nullptr), 0, 256);
        if (count) data["value"] = Text(atspi_text_get_text(text.get(), 0, count, nullptr));
      }
    }
    const int parent = int(result.items.size());
    result.items.push_back({data,
      [element](const auto& operation, const auto& value) { return Perform(element, operation, value); },
      [element](int max, int levels) { return Tree(element, max, levels); }});
    const int count = std::max(0, atspi_accessible_get_child_count(element.get(), nullptr));
    if (entry.depth >= depth) { result.truncated |= count > 0; continue; }
    const int available = std::max(0, limit - int(result.items.size() + queue.size()));
    result.truncated |= count > available;
    for (int index = 0; index < std::min(count, available) && std::chrono::steady_clock::now() < deadline; ++index) {
      auto child = Own(atspi_accessible_get_child_at_index(element.get(), index, nullptr));
      if (child) queue.push_back({child, entry.depth + 1, parent});
    }
  }
  result.truncated |= !queue.empty();
  return result;
}
// GTK publishes its D-Bus window identity on the X11 client window. Use
// FileManager1's URI for that window, never a path inferred from its title.
std::filesystem::path WindowDirectory(const std::string& bus, const std::string& window) {
  using Message = std::unique_ptr<DBusMessage, decltype(&dbus_message_unref)>;
  std::unique_ptr<DBusConnection, decltype(&dbus_connection_unref)> connection(
      dbus_bus_get(DBUS_BUS_SESSION, nullptr), dbus_connection_unref);
  if (!connection) return {};
  Message query(dbus_message_new_method_call(bus.c_str(), "/org/freedesktop/FileManager1",
      DBUS_INTERFACE_PROPERTIES, "Get"), dbus_message_unref);
  const char* interface = "org.freedesktop.FileManager1";
  const char* key = "OpenWindowsWithLocations";
  if (!query || !dbus_message_append_args(query.get(), DBUS_TYPE_STRING, &interface,
                                          DBUS_TYPE_STRING, &key, DBUS_TYPE_INVALID)) return {};
  Message reply(dbus_connection_send_with_reply_and_block(connection.get(), query.get(), 500, nullptr),
                dbus_message_unref);
  if (!reply || !dbus_message_has_signature(reply.get(), "v")) return {};
  DBusMessageIter outer, variant, entries;
  dbus_message_iter_init(reply.get(), &outer);
  dbus_message_iter_recurse(&outer, &variant);
  if (dbus_message_iter_get_arg_type(&variant) != DBUS_TYPE_ARRAY ||
      dbus_message_iter_get_element_type(&variant) != DBUS_TYPE_DICT_ENTRY) return {};
  dbus_message_iter_recurse(&variant, &entries);
  for (; dbus_message_iter_get_arg_type(&entries) == DBUS_TYPE_DICT_ENTRY; dbus_message_iter_next(&entries)) {
    DBusMessageIter entry, urls;
    dbus_message_iter_recurse(&entries, &entry);
    if (dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_STRING) continue;
    const char* path = nullptr;
    dbus_message_iter_get_basic(&entry, &path);
    if (window != path || !dbus_message_iter_next(&entry) ||
        dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_ARRAY) continue;
    dbus_message_iter_recurse(&entry, &urls);
    if (dbus_message_iter_get_arg_type(&urls) != DBUS_TYPE_STRING) return {};
    const char* uri = nullptr;
    dbus_message_iter_get_basic(&urls, &uri);
    // The API lists every tab. Ambiguous windows cannot identify a drop target.
    if (dbus_message_iter_next(&urls) || std::strncmp(uri, "file:///", 8) != 0) return {};
    char* decoded = dbus_address_unescape_value(uri + 7, nullptr);
    if (!decoded) return {};
    std::filesystem::path result(decoded);
    dbus_free(decoded);
    return result;
  }
  return {};
}

bool Contains(AtspiAccessible* object, int x, int y, AtspiCoordType coords = ATSPI_COORD_TYPE_WINDOW) {
  auto component = Own(atspi_accessible_get_component_iface(object));
  if (!component) return false;
  auto* rect = atspi_component_get_extents(component.get(), coords, nullptr);
  const bool inside = rect && x >= rect->x && x - rect->x < rect->width &&
                      y >= rect->y && y - rect->y < rect->height;
  SystemGlib().free(rect);
  return inside;
}

TextFocusState ClassifyTextControl(AtspiAccessible* element, AtspiStateSet* state, int x, int y, bool wayland) {
  const auto role = atspi_accessible_get_role(element, nullptr);
  if (role == ATSPI_ROLE_PASSWORD_TEXT) return TextFocusState::secure;
  if (role == ATSPI_ROLE_INVALID) return TextFocusState::unknown;
  if (atspi_state_set_contains(state, ATSPI_STATE_READ_ONLY) ||
      (!wayland && !Contains(element, x, y, ATSPI_COORD_TYPE_SCREEN))) return TextFocusState::not_editable;
  if (atspi_state_set_contains(state, ATSPI_STATE_EDITABLE)) return TextFocusState::editable;
  if (role == ATSPI_ROLE_CANVAS || role == ATSPI_ROLE_IMAGE || role == ATSPI_ROLE_PANEL ||
      role == ATSPI_ROLE_TERMINAL || role == ATSPI_ROLE_DRAWING_AREA) return TextFocusState::unknown;
  return TextFocusState::not_editable;
}

// A large list can exhaust the traversal budget before reaching the editor.
// Follow the X11 hit path first, still requiring actual focus before opening.
TextFocusState TextFocusAtPoint(Accessible hit, int x, int y, std::chrono::steady_clock::time_point deadline) {
  auto result = TextFocusState::unknown;
  for (int step = 0; step < 24 && std::chrono::steady_clock::now() < deadline; ++step) {
    auto component = Own(atspi_accessible_get_component_iface(hit.get()));
    if (!component) break;
    auto child = Own(atspi_component_get_accessible_at_point(
        component.get(), x, y, ATSPI_COORD_TYPE_SCREEN, nullptr));
    if (!child || child == hit) break;
    hit = std::move(child);
    atspi_accessible_clear_cache(hit.get());
    const auto state = Own(atspi_accessible_get_state_set(hit.get()));
    if (!state || atspi_state_set_contains(state.get(), ATSPI_STATE_DEFUNCT)) break;
    if (atspi_state_set_contains(state.get(), ATSPI_STATE_FOCUSED))
      return ClassifyTextControl(hit.get(), state.get(), x, y, false);
    // A read-only control can leave focus in the previous editor.
    result = TextFocusState::unknown;
    if (atspi_state_set_contains(state.get(), ATSPI_STATE_FOCUSABLE) &&
        ClassifyTextControl(hit.get(), state.get(), x, y, false) == TextFocusState::not_editable)
      result = TextFocusState::not_editable;
  }
  return result;
}

using Paths = std::vector<std::filesystem::path>;

std::filesystem::path FileItem(AtspiAccessible* item, const std::filesystem::path& directory) {
  auto* name = atspi_accessible_get_name(item, nullptr);
  std::filesystem::path filename(name ? name : "");
  SystemGlib().free(name);
  if (filename.empty() || filename != filename.filename() || filename == "." || filename == "..") return {};
  return directory / filename;
}

Paths NautilusTarget(Accessible window, int x, int y, const std::filesystem::path& directory, bool source) {
  std::deque<Accessible> search{window};
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!search.empty() && std::chrono::steady_clock::now() < deadline) {
    auto element = std::move(search.front());
    search.pop_front();
    if (!Contains(element.get(), x, y)) continue;
    const auto role = atspi_accessible_get_role(element.get(), nullptr);
    const int count = atspi_accessible_get_child_count(element.get(), nullptr);
    if (count < 0) return {};
    if (role == ATSPI_ROLE_TABLE) {
      for (int i = 0; i < count; ++i) {
        if (std::chrono::steady_clock::now() >= deadline) return {};
        auto item = Own(atspi_accessible_get_child_at_index(element.get(), i, nullptr));
        if (!item || !Contains(item.get(), x, y)) continue;
        if (atspi_accessible_get_role(item.get(), nullptr) != ATSPI_ROLE_TABLE_CELL) return {};
        const auto path = FileItem(item.get(), directory);
        std::error_code ec;
        if (path.empty() || (!std::filesystem::is_directory(path, ec) && !std::filesystem::is_regular_file(path, ec)))
          return {};
        if (!source) return {std::filesystem::is_directory(path, ec) ? path : directory};
        auto selection = Own(atspi_accessible_get_selection_iface(element.get()));
        const int selected = selection ? atspi_selection_get_n_selected_children(selection.get(), nullptr) : 0;
        if (selected > 256) return {};
        Paths paths;
        for (int index = 0; index < selected; ++index) {
          auto child = Own(atspi_selection_get_selected_child(selection.get(), index, nullptr));
          if (!child) return {};
          auto entry = FileItem(child.get(), directory);
          if (entry.empty()) return {};
          paths.push_back(std::move(entry));
        }
        if (std::find(paths.begin(), paths.end(), path) != paths.end()) return paths;
        return {path};
      }
      return source ? Paths{} : Paths{directory};
    }
    for (int i = 0; i < count && search.size() < 512; ++i) {
      auto child = Own(atspi_accessible_get_child_at_index(element.get(), i, nullptr));
      if (child) search.push_back(std::move(child));
    }
  }
  return {};
}
#endif
std::vector<std::filesystem::path> FilePathsAtPoint(int x, int y, bool source) {
#ifdef CROSSDESK_HAS_ATSPI
  if (x < INT16_MIN || x > INT16_MAX || y < INT16_MIN || y > INT16_MAX) return {};
  XConnection display;
  auto window = display.root;
  for (int depth = 0; depth < 16; ++depth) {
    auto* coords = xcb_translate_coordinates_reply(display.connection.get(),
        xcb_translate_coordinates(display.connection.get(), display.root, window, x, y), nullptr);
    if (!coords) return {};
    const int local_x = coords->dst_x, local_y = coords->dst_y;
    const auto child = coords->child;
    std::free(coords);
    if (display.StringProperty(window, "_GTK_APPLICATION_ID") == "org.gnome.Nautilus") {
      const auto bus = display.StringProperty(window, "_GTK_UNIQUE_BUS_NAME");
      if (bus.empty() || !dbus_validate_bus_name(bus.c_str(), nullptr)) return {};
      const auto directory = WindowDirectory(bus, display.StringProperty(window, "_GTK_WINDOW_OBJECT_PATH"));
      if (directory.empty()) return {};
      const auto pid = display.Property(window, "_NET_WM_PID", XCB_ATOM_CARDINAL);
      if (pid.empty()) return {};
      std::lock_guard lock(accessibility_mutex);
      auto desktop = Desktop();
      const auto title = display.Title(window);
      for (int i = 0; i < atspi_accessible_get_child_count(desktop.get(), nullptr); ++i) {
        auto app = Own(atspi_accessible_get_child_at_index(desktop.get(), i, nullptr));
        if (!app || atspi_accessible_get_process_id(app.get(), nullptr) != pid.front()) continue;
        Accessible match;
        for (int j = 0; j < atspi_accessible_get_child_count(app.get(), nullptr); ++j) {
          auto frame = Own(atspi_accessible_get_child_at_index(app.get(), j, nullptr));
          if (!frame || Text(atspi_accessible_get_name(frame.get(), nullptr)) != title) continue;
          if (match) return {};
          match = frame;
        }
        if (match) {
          auto* geometry = xcb_get_geometry_reply(display.connection.get(),
              xcb_get_geometry(display.connection.get(), window), nullptr);
          if (!geometry) return {};
          const auto width = geometry->width, height = geometry->height;
          std::free(geometry);
          auto component = Own(atspi_accessible_get_component_iface(match.get()));
          if (!width || !height || !component) return {};
          auto* frame = atspi_component_get_extents(component.get(), ATSPI_COORD_TYPE_WINDOW, nullptr);
          if (!frame) return {};
          const int ax = frame->x + int64_t(local_x) * frame->width / width;
          const int ay = frame->y + int64_t(local_y) * frame->height / height;
          SystemGlib().free(frame);
          return NautilusTarget(match, ax, ay, directory, source);
        }
      }
      return {};
    }
    if (!child) {
      // Only a bare X11 root is unambiguously the desktop background.
      // XWayland's root can also represent an unrelated native Wayland window.
      if (!source && window == display.root && !std::getenv("WAYLAND_DISPLAY")) {
        const auto desktop_dir = SystemGlib().user_special_dir;
        if (desktop_dir) {
          const char* path = desktop_dir(G_USER_DIRECTORY_DESKTOP);
          if (path && *path) return {std::filesystem::path(path)};
        }
      }
      break;
    }
    window = child;
  }
#endif
  return {};
}
}  // namespace

std::filesystem::path DropDirectoryAtPoint(int x, int y) {
  auto paths = FilePathsAtPoint(x, y, false);
  return paths.empty() ? std::filesystem::path{} : paths.front();
}

std::vector<std::filesystem::path> DragFilesAtPoint(int x, int y) {
  return FilePathsAtPoint(x, y, true);
}

bool SupportsFolderHitTesting() {
#ifdef CROSSDESK_HAS_ATSPI
  return std::getenv("DISPLAY") != nullptr;
#else
  return false;
#endif
}

bool SupportsTextFocus() {
#ifdef CROSSDESK_HAS_ATSPI
  return true;
#else
  return false;
#endif
}

float TextFocusDisplayScale(int, int) {
  // X11 desktop coordinates are pixels. Xft.dpi describes UI scaling, unlike
  // the monitor's physical millimetres (often synthetic on remote displays).
  try {
    XConnection display;
    auto* connection = display.connection.get();
    const auto cookie = xcb_get_property(connection, 0, display.root, XCB_ATOM_RESOURCE_MANAGER,
                                         XCB_ATOM_STRING, 0, 16384);
    std::unique_ptr<xcb_get_property_reply_t, decltype(&std::free)> reply(
        xcb_get_property_reply(connection, cookie, nullptr), &std::free);
    if (reply && reply->format == 8) {
      const std::string resources(static_cast<const char*>(xcb_get_property_value(reply.get())),
                                  xcb_get_property_value_length(reply.get()));
      for (size_t pos = 0; pos < resources.size();) {
        if (resources.compare(pos, 8, "Xft.dpi:") == 0) {
          const float dpi = std::strtof(resources.c_str() + pos + 8, nullptr);
          if (dpi >= 48 && dpi <= 768) return dpi / 96;
        }
        const auto end = resources.find('\n', pos);
        if (end == std::string::npos) break;
        pos = end + 1;
      }
    }
  } catch (const std::runtime_error&) { /* The X server may no longer be available. */ }
  if (const char* value = std::getenv("GDK_SCALE")) {
    const float scale = std::strtof(value, nullptr);
    if (scale >= 1 && scale <= 8) return scale;
  }
  return 1.0f;
}

TextFocusState QueryTextFocus(int x, int y) {
#ifdef CROSSDESK_HAS_ATSPI
  std::unique_lock lock(accessibility_mutex, std::try_to_lock);
  if (!lock) return TextFocusState::unknown;
  // Look for input focus only under the active window. Wayland does not
  // guarantee usable global coordinates for accessibility clients.
  const bool wayland = std::getenv("WAYLAND_DISPLAY") != nullptr;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
  struct Entry { Accessible element; int depth; };
  std::deque<Entry> pending{{Desktop(), 0}};
  for (int budget = 256; !pending.empty() && std::chrono::steady_clock::now() < deadline;) {
    auto [element, depth] = std::move(pending.front());
    pending.pop_front();
    if (depth >= 2) {
      atspi_accessible_clear_cache(element.get());
      const auto state = Own(atspi_accessible_get_state_set(element.get()));
      if (!state || atspi_state_set_contains(state.get(), ATSPI_STATE_DEFUNCT)) continue;
      if (depth == 2 && !atspi_state_set_contains(state.get(), ATSPI_STATE_ACTIVE)) continue;
      if (atspi_state_set_contains(state.get(), ATSPI_STATE_FOCUSED))
        return ClassifyTextControl(element.get(), state.get(), x, y, wayland);
      if (depth == 2 && !wayland) {
        const auto hit = TextFocusAtPoint(element, x, y, deadline);
        if (hit != TextFocusState::unknown) return hit;
      }
    }
    const int count = std::min(budget, atspi_accessible_get_child_count(element.get(), nullptr));
    for (int j = 0; j < count && std::chrono::steady_clock::now() < deadline; ++j) {
      --budget;
      if (auto child = Own(atspi_accessible_get_child_at_index(element.get(), j, nullptr)))
        pending.push_back({std::move(child), depth + 1});
    }
  }
#else
  (void)x;
  (void)y;
#endif
  return TextFocusState::unknown;
}

nlohmann::json DesktopCapabilities() {
  bool accessibility = false;
#ifdef CROSSDESK_HAS_ATSPI
  std::lock_guard lock(accessibility_mutex);
  try { accessibility = bool(Desktop()); } catch (...) {}
#endif
  return {{"available", true}, {"backend", accessibility ? "linux-atspi" : "linux-x11"},
    {"tree", accessibility}, {"windows", accessibility || std::getenv("DISPLAY") != nullptr},
    {"launch", true}, {"open_url", access("/usr/bin/xdg-open", X_OK) == 0}};
}
DesktopSnapshot DesktopWindows() {
#ifdef CROSSDESK_HAS_ATSPI
  std::lock_guard lock(accessibility_mutex);
  try { return Tree(Desktop(), 128, 2); }
  catch (const std::runtime_error&) { /* X11 remains usable when the accessibility bus is unavailable. */ }
#endif
  XConnection display;
  const auto windows = display.Property(display.root, "_NET_CLIENT_LIST_STACKING", XCB_ATOM_WINDOW);
  const auto active = display.Property(display.root, "_NET_ACTIVE_WINDOW", XCB_ATOM_WINDOW);
  DesktopSnapshot result;
  for (const auto window : windows) {
    const auto pid = display.Property(window, "_NET_WM_PID", XCB_ATOM_CARDINAL);
    json data{{"role", "window"}, {"name", display.Title(window)},
      {"pid", pid.empty() ? 0 : pid.front()}, {"foreground", !active.empty() && active.front() == window}};
    result.items.push_back({data, [window, pid](const std::string& operation, const std::string&) -> json {
      if (operation != "activate" && operation != "focus") throw std::runtime_error("UNSUPPORTED_OPERATION");
      XConnection display;
      const auto windows = display.Property(display.root, "_NET_CLIENT_LIST_STACKING", XCB_ATOM_WINDOW);
      if (std::find(windows.begin(), windows.end(), window) == windows.end() ||
          display.Property(window, "_NET_WM_PID", XCB_ATOM_CARDINAL) != pid) throw std::runtime_error("STALE_ELEMENT");
      xcb_client_message_event_t event{};
      event.response_type = XCB_CLIENT_MESSAGE;
      event.window = window;
      event.type = display.Atom("_NET_ACTIVE_WINDOW");
      event.format = 32;
      event.data.data32[0] = 2;
      event.data.data32[1] = XCB_CURRENT_TIME;
      const auto cookie = xcb_send_event_checked(display.connection.get(), 0, display.root,
          XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY, reinterpret_cast<const char*>(&event));
      const auto error = xcb_request_check(display.connection.get(), cookie);
      const bool accepted = !error;
      std::free(error);
      return {{"accepted", accepted}, {"state", "requested"}};
    }, {}});
    if (result.items.size() >= 128) { result.truncated = true; break; }
  }
  return result;
}
DesktopSnapshot DesktopTree(int pid, int limit, int depth) {
#ifdef CROSSDESK_HAS_ATSPI
  std::lock_guard lock(accessibility_mutex);
  auto desktop = Desktop();
  if (!pid) return Tree(desktop, limit, depth);
  const int count = std::min(256, atspi_accessible_get_child_count(desktop.get(), nullptr));
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1200);
  for (int index = 0; index < count; ++index) {
    if (std::chrono::steady_clock::now() >= deadline) throw std::runtime_error("UI_QUERY_TIMEOUT");
    auto app = Own(atspi_accessible_get_child_at_index(desktop.get(), index, nullptr));
    if (app && atspi_accessible_get_process_id(app.get(), nullptr) == unsigned(pid)) return Tree(app, limit, depth);
  }
  throw std::runtime_error("APPLICATION_UNAVAILABLE");
#else
  (void)pid; (void)limit; (void)depth;
  throw std::runtime_error("ATSPI_NOT_BUILT");
#endif
}
nlohmann::json DesktopLaunch(const std::string& application) {
  if (application.empty() || application.front() != '/' || access(application.c_str(), X_OK) != 0)
    throw std::invalid_argument("APPLICATION_UNAVAILABLE");
  return Spawn(application);
}
nlohmann::json DesktopOpenUrl(const std::string& url) { return Spawn("/usr/bin/xdg-open", url); }
} // namespace crossdesk
