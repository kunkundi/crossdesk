/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-24
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _RANDR_SESSION_H_
#define _RANDR_SESSION_H_

#include <X11/Xatom.h>
#include <X11/extensions/Xrandr.h>
#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "platform.h"
#include "x11_error_trap.h"

namespace crossdesk::randr {

template <typename T, auto Free>
using XOwner = std::unique_ptr<T, decltype(Free)>;
using Resources = XOwner<XRRScreenResources, XRRFreeScreenResources>;
using Output = XOwner<XRROutputInfo, XRRFreeOutputInfo>;
using Crtc = XOwner<XRRCrtcInfo, XRRFreeCrtcInfo>;

struct ModeState {
  RRCrtc crtc = None;
  RRMode mode = None;
  int x = 0, y = 0;
  Rotation rotation = RR_Rotate_0;
  std::vector<RROutput> outputs;
};

// Grab the server only for mode changes that must validate and modify the same
// outputs atomically. Enumeration can use RandR's cached configuration.
enum class RandrAccess { Read, Probe, Change };
class RandrSession {
 public:
  explicit RandrSession(RandrAccess access, const char* address = nullptr)
      : display(IsWaylandSession() ? nullptr : XOpenDisplay(address)) {
    if (!display) return;
    trap = std::make_unique<ScopedX11ErrorTrap>(display);
    int opcode = 0, event = 0, error = 0;
    int major = 1, minor = 3;
    if (XQueryExtension(display, "XWAYLAND", &opcode, &event, &error) ||
        !XRRQueryVersion(display, &major, &minor) ||
        major < 1 || (major == 1 && minor < 3)) return;
    root = DefaultRootWindow(display);
    if (access == RandrAccess::Change) {
      XGrabServer(display);
      grabbed = true;
      XRRSelectInput(display, root, RRScreenChangeNotifyMask);
    }
    resources.reset(access == RandrAccess::Probe ? XRRGetScreenResources(display, root)
                                                : XRRGetScreenResourcesCurrent(display, root));
  }
  ~RandrSession() {
    resources.reset();
    if (grabbed) XUngrabServer(display);
    trap.reset();
    if (display) XCloseDisplay(display);
  }
  RandrSession(const RandrSession&) = delete;
  RandrSession& operator=(const RandrSession&) = delete;

  Output GetOutput(RROutput id) const {
    return Output(XRRGetOutputInfo(display, resources.get(), id),
                  XRRFreeOutputInfo);
  }
  Crtc GetCrtc(RRCrtc id) const {
    return Crtc(XRRGetCrtcInfo(display, resources.get(), id), XRRFreeCrtcInfo);
  }
  const XRRModeInfo* FindMode(RRMode id) const {
    for (int i = 0; i < resources->nmode; ++i)
      if (resources->modes[i].id == id) return &resources->modes[i];
    return nullptr;
  }
  std::string OutputKey(RROutput id, const XRROutputInfo& output) const {
    // EDID distinguishes a replacement monitor on the same connector. Virtual
    // outputs without EDID still have a server-local output ID and name.
    uint64_t hash = 14695981039346656037ull;
    Atom type = None;
    int format = 0;
    unsigned long count = 0, remaining = 0;
    unsigned char* data = nullptr;
    const Atom edid = XInternAtom(display, "EDID", True);
    if (edid != None &&
        XRRGetOutputProperty(display, id, edid, 0, 1024, False, False,
                             AnyPropertyType, &type, &format, &count,
                             &remaining, &data) == Success &&
        type == XA_INTEGER && format == 8 && data) {
      for (unsigned long i = 0; i < count; ++i)
        hash = (hash ^ data[i]) * 1099511628211ull;
    }
    if (data) XFree(data);
    return std::to_string(id) + ":" +
           std::string(output.name, output.nameLen) + ":" + std::to_string(hash);
  }

  bool IdentityTransform(RRCrtc id) const {
    XRRCrtcTransformAttributes* transform = nullptr;
    if (!XRRGetCrtcTransform(display, id, &transform) || !transform) return false;
    bool identity = true;
    for (int row = 0; row < 3; ++row) {
      for (int col = 0; col < 3; ++col) {
        const XFixed expected = row == col ? 65536 : 0;
        identity &= transform->currentTransform.matrix[row][col] == expected &&
                    transform->pendingTransform.matrix[row][col] == expected;
      }
    }
    XFree(transform);
    return identity;
  }

  bool SimpleGeometry(RRCrtc id) const {
    // Never adopt an initially scaled or panning physical desktop.
    if (!IdentityTransform(id)) return false;
    XOwner<XRRPanning, XRRFreePanning> panning(
        XRRGetPanning(display, resources.get(), id), XRRFreePanning);
    return !panning || (!panning->width && !panning->height);
  }

  bool Resolve(RROutput id, const std::string& name, ModeState& state,
               std::string& key) const {
    if (!resources ||
        std::find(resources->outputs, resources->outputs + resources->noutput,
                  id) == resources->outputs + resources->noutput) return false;
    auto output = GetOutput(id);
    if (!output || output->connection != RR_Connected || !output->crtc ||
        name != std::string(output->name, output->nameLen)) return false;
    auto crtc = GetCrtc(output->crtc);
    if (!crtc || !crtc->mode || crtc->noutput <= 0 ||
        !SimpleGeometry(output->crtc)) return false;
    state = {output->crtc, crtc->mode, crtc->x, crtc->y, crtc->rotation,
             {crtc->outputs, crtc->outputs + crtc->noutput}};
    key = DisplayString(display);
    // A mirrored CRTC changes all its outputs together. Validate every member
    // on apply and restore, including replacements on a cloned connector. Use
    // the same key for every member so requests through another mirrored slot
    // share the original restoration baseline instead of saving an interim mode.
    auto sorted = state.outputs;
    std::sort(sorted.begin(), sorted.end());
    for (auto member : sorted) {
      auto clone = GetOutput(member);
      if (!clone || clone->connection != RR_Connected) return false;
      key += "|" + OutputKey(member, *clone);
    }
    return key.size() <= 1024;
  }

  Display* display = nullptr;
  Window root = None;
  Resources resources{nullptr, XRRFreeScreenResources};
  std::unique_ptr<ScopedX11ErrorTrap> trap;
  bool grabbed = false;
};

struct ScreenSize {
  int width, height, mm_width, mm_height;
};

inline ScreenSize CurrentScreen(const RandrSession& session) {
  XWindowAttributes attr{};
  XGetWindowAttributes(session.display, session.root, &attr);
  // Refresh Xlib's cached physical dimensions after our own resize as well.
  // A stale DPI value can otherwise make rollback skip restoring millimeters.
  while (XPending(session.display)) {
    XEvent event{};
    XNextEvent(session.display, &event);
    XRRUpdateConfiguration(&event);
  }
  const int screen = DefaultScreen(session.display);
  return {attr.width, attr.height, DisplayWidthMM(session.display, screen),
          DisplayHeightMM(session.display, screen)};
}

inline bool SetScreen(RandrSession& session, ScreenSize size) {
  const auto current = CurrentScreen(session);
  if (current.width != size.width || current.height != size.height ||
      current.mm_width != size.mm_width || current.mm_height != size.mm_height) {
    XRRSetScreenSize(session.display, session.root, size.width, size.height,
                     std::max(1, size.mm_width), std::max(1, size.mm_height));
  }
  const auto applied = CurrentScreen(session);
  return session.trap->SyncAndGetError() == 0 &&
         applied.width == size.width && applied.height == size.height;
}

inline bool SetCrtc(RandrSession& session, const ModeState& state) {
  // SetScreenSize can advance the resource timestamp.
  Resources fresh(XRRGetScreenResourcesCurrent(session.display, session.root),
                  XRRFreeScreenResources);
  if (!fresh) return false;
  auto outputs = state.outputs;
  if (XRRSetCrtcConfig(session.display, fresh.get(), state.crtc, CurrentTime,
                       state.x, state.y, state.mode, state.rotation,
                       outputs.data(), int(outputs.size())) != RRSetConfigSuccess)
    return false;
  auto applied = session.GetCrtc(state.crtc);
  return applied && applied->mode == state.mode && applied->x == state.x &&
         applied->y == state.y && applied->rotation == state.rotation;
}

}  // namespace crossdesk::randr

#endif
