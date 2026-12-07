#include "keyboard_capturer.h"

#if defined(CROSSDESK_HAS_WAYLAND_CAPTURER) && CROSSDESK_HAS_WAYLAND_CAPTURER
#include <wayland-client.h>

#include <sys/mman.h>
#include <unistd.h>

#include <cstring>
#include <sstream>

namespace crossdesk {
namespace {

// virtual-keyboard-unstable-v1, version 1. Use the pre-1.20 client ABI for
// distributions supported by the Linux build.
const wl_message key_methods[] = {{"keymap", "uhu", nullptr}, {"key", "uuu", nullptr},
                                  {"modifiers", "uuuu", nullptr}, {"destroy", "", nullptr}};
const wl_interface keyboard_interface{"zwp_virtual_keyboard_v1", 1, 4, key_methods, 0, nullptr};
const wl_interface* create_types[] = {&wl_seat_interface, &keyboard_interface};
const wl_message manager_methods[] = {{"create_virtual_keyboard", "on", create_types}};
const wl_interface manager_interface{"zwp_virtual_keyboard_manager_v1", 1, 1, manager_methods, 0, nullptr};

}  // namespace

struct PlatformKeyboardCapturer::WaylandTextKeyboard {
  wl_display* display = wl_display_connect(nullptr);
  wl_proxy* keyboard = nullptr;
  wl_proxy* manager = nullptr;
  wl_seat* seat = nullptr;
  unsigned long active_block = ~0ul;
  bool multiple_seats = false;

  WaylandTextKeyboard() {
    if (!display) return;
    auto* registry = wl_display_get_registry(display);
    if (!registry) return;
    static const wl_registry_listener listener = {
        [](void* data, wl_registry* reg, uint32_t id, const char* interface, uint32_t) {
          auto& self = *static_cast<WaylandTextKeyboard*>(data);
          if (!self.manager && !std::strcmp(interface, manager_interface.name))
            self.manager = static_cast<wl_proxy*>(wl_registry_bind(reg, id, &manager_interface, 1));
          if (!std::strcmp(interface, wl_seat_interface.name)) {
            if (self.seat) self.multiple_seats = true;
            else self.seat = static_cast<wl_seat*>(wl_registry_bind(reg, id, &wl_seat_interface, 1));
          }
        }, [](void*, wl_registry*, uint32_t) {}};
    wl_registry_add_listener(registry, &listener, this);
    if (wl_display_roundtrip(display) < 0) multiple_seats = true;
    wl_registry_destroy(registry);
  }

  ~WaylandTextKeyboard() {
    if (keyboard) {
      wl_proxy_marshal(keyboard, 3);
      wl_proxy_destroy(keyboard);
    }
    if (manager) wl_proxy_destroy(manager);
    if (seat) wl_seat_destroy(seat);
    if (display) {
      wl_display_flush(display);
      wl_display_disconnect(display);
    }
  }

  bool Available() const { return manager && seat && !multiple_seats; }

  // Use deterministic ranges so that maps do not record what was typed.
  // Block zero contains printable Latin-1, Return and Tab. Other blocks
  // contain 128 consecutive keysyms, including supplementary Unicode.
  bool UpdateMap(unsigned long block) {
    std::ostringstream codes, symbols;
    const size_t count = block ? 128 : 193;
    for (size_t i = 0; i < count; ++i) {
      unsigned long sym = block + i;
      if (!block) {
        if (i < 95) sym = i + 0x20;
        else if (i < 191) sym = i - 95 + 0xa0;
        else sym = i == 191 ? 0xff0d : 0xff09;
      }
      codes << "<K" << i << ">=" << i + 9 << ";";
      symbols << "key <K" << std::dec << i << "> { type=\"ONE_LEVEL\", [ 0x"
              << std::hex << sym << " ] };";
    }
    auto map = "xkb_keymap { xkb_keycodes \"text\" {minimum=8;maximum=255;" + codes.str() +
        "}; xkb_types \"text\" {include \"complete\"}; xkb_compatibility \"text\" {};"
        "xkb_symbols \"text\" {" + symbols.str() + "}; };";
    const int fd = memfd_create("crossdesk-keymap", MFD_CLOEXEC);
    if (fd < 0) return false;
    const size_t size = map.size() + 1;
    const bool written = write(fd, map.c_str(), size) == static_cast<ssize_t>(size);
    if (written) {
      wl_proxy_marshal(keyboard, 0, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, uint32_t(size));
      wl_proxy_marshal(keyboard, 2, 0u, 0u, 0u, 0u);
    }
    close(fd);
    return written;
  }

  int Send(const std::vector<unsigned long>& input) {
    if (!Available()) return -1;
    if (!keyboard) {
      keyboard = wl_proxy_marshal_constructor(manager, 0, &keyboard_interface, seat, nullptr);
      if (!keyboard) return -1;
    }
    for (auto sym : input) {
      unsigned long block = 0;
      uint32_t index;
      if (sym == 0xff0d || sym == 0xff09) index = sym == 0xff0d ? 191 : 192;
      else if (sym <= 0x7e) index = sym - 0x20;
      else if (sym <= 0xff) index = sym - 0xa0 + 95;
      else {
        block = sym & ~127ul;
        index = sym - block;
      }
      if (block != active_block) {
        if (!UpdateMap(block)) return -1;
        active_block = block;
      }
      const uint32_t code = index + 1;
      wl_proxy_marshal(keyboard, 1, 0u, code, WL_KEYBOARD_KEY_STATE_PRESSED);
      wl_proxy_marshal(keyboard, 1, 0u, code, WL_KEYBOARD_KEY_STATE_RELEASED);
    }
    return wl_display_roundtrip(display) < 0 ? -1 : 0;
  }
};

bool PlatformKeyboardCapturer::HasVirtualKeyboardProtocol() const {
  WaylandTextKeyboard probe;
  return probe.Available();
}

int PlatformKeyboardCapturer::SendVirtualKeyboardText(
    const std::vector<unsigned long>& symbols) {
  if (!text_keyboard_) text_keyboard_ = std::make_shared<WaylandTextKeyboard>();
  return text_keyboard_->Send(symbols);
}

}  // namespace crossdesk
#endif
