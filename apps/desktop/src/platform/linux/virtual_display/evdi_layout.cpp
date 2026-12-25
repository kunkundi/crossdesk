#include "evdi_layout.h"

#include <unistd.h>

namespace crossdesk::evdi {
namespace {
using namespace randr;

bool MatchesEdid(const RandrSession& s, RROutput id, const Edid& edid) {
  const Atom atom = XInternAtom(s.display, "EDID", True);
  if (!atom) return false;
  Atom type = None;
  int format = 0;
  unsigned long count = 0, remaining = 0;
  unsigned char* data = nullptr;
  const bool match = XRRGetOutputProperty(s.display, id, atom, 0, 32, False, False,
      XA_INTEGER, &type, &format, &count, &remaining, &data) == Success &&
      format == 8 && count == edid.size() && !remaining && data &&
      std::equal(edid.begin(), edid.end(), data);
  if (data) XFree(data);
  return match;
}

bool HasOutput(const RandrSession& s, RROutput id) {
  return std::find(s.resources->outputs, s.resources->outputs + s.resources->noutput, id) !=
         s.resources->outputs + s.resources->noutput;
}

bool SingleLayout(const RandrSession& s, RROutput first, RROutput second = None) {
  for (int i = 0; i < s.resources->ncrtc; ++i) {
    auto crtc = s.GetCrtc(s.resources->crtcs[i]);
    if (!crtc) return false;
    if (!crtc->mode) continue;
    if (crtc->noutput != 1 || (crtc->outputs[0] != first && crtc->outputs[0] != second))
      return false;
  }
  return true;
}

bool Disable(RandrSession& s, RROutput id) {
  auto output = s.GetOutput(id);
  if (!output) return false;
  if (!output->crtc) return true;
  auto crtc = s.GetCrtc(output->crtc);
  if (!crtc || crtc->noutput != 1 || crtc->outputs[0] != id) return false;
  ModeState off;
  off.crtc = output->crtc;
  return SetCrtc(s, off);
}

// Mutter can install a transform when the sink appears, even on a panel
// saved at 1:1. Set the pending transform before applying the CRTC mode.
bool SetUnscaled(RandrSession& s, const ModeState& state) {
  if (!s.IdentityTransform(state.crtc)) {
    XTransform identity{};
    for (int i = 0; i < 3; ++i) identity.matrix[i][i] = 65536;
    XRRSetCrtcTransform(s.display, state.crtc, &identity, "", nullptr, 0);
    if (s.trap->SyncAndGetError()) return false;
  }
  return SetCrtc(s, state) && s.SimpleGeometry(state.crtc) && !s.trap->SyncAndGetError();
}

ScreenSize Scaled(const ScreenSize& original, int w, int h) {
  return {w, h, std::max(1, original.mm_width * w / original.width),
                std::max(1, original.mm_height * h / original.height)};
}

bool Grow(RandrSession& s, const ScreenSize& wanted) {
  const auto current = CurrentScreen(s);
  if (current.width >= wanted.width && current.height >= wanted.height) return true;
  return SetScreen(s, Scaled(wanted, std::max(current.width, wanted.width),
                              std::max(current.height, wanted.height)));
}
}  // namespace

bool Layout::Save(RROutput source, const std::string& key, bool extend) {
  RandrSession s(RandrAccess::Read);
  if (!s.resources || ScreenCount(s.display) != 1 || !HasOutput(s, source) ||
      !SingleLayout(s, source)) return false;
  auto info = s.GetOutput(source);
  if (!info || !s.Resolve(source, std::string(info->name, info->nameLen), original_, source_key_) ||
      source_key_ != key || original_.x || original_.y || original_.rotation != RR_Rotate_0 ||
      original_.outputs.size() != 1) return false;
  const auto* mode = s.FindMode(original_.mode);
  primary_ = XRRGetOutputPrimary(s.display, s.root);
  screen_ = CurrentScreen(s);
  if (!mode || int(mode->width) != screen_.width || int(mode->height) != screen_.height ||
      (primary_ && primary_ != source) || s.trap->SyncAndGetError()) return false;
  source_ = source;
  extend_ = extend;
  return true;
}

bool Layout::Discover(const Edid& edid) {
  RandrSession s(RandrAccess::Probe);
  if (!s.resources) return false;
  for (int i = 0; i < s.resources->noutput; ++i) {
    const auto id = s.resources->outputs[i];
    if (id == source_ || !MatchesEdid(s, id, edid)) continue;
    auto out = s.GetOutput(id);
    if (!out || out->connection != RR_Connected || !out->ncrtc || s.trap->SyncAndGetError())
      return false;
    output_ = id;
    output_name_.assign(out->name, out->nameLen);
    virtual_crtc_ = out->crtc;
    edid_ = edid;
    return true;
  }
  // Some X servers do not auto-bind secondary GPUs. Only bind a sink
  // that exposes our exact EDID and has no existing association. The first
  // RandR provider owns the screen, even on a muxless laptop.
  using Providers = XOwner<XRRProviderResources, XRRFreeProviderResources>;
  using Provider = XOwner<XRRProviderInfo, XRRFreeProviderInfo>;
  int major = 1, minor = 4;
  if (bound_ || !XRRQueryVersion(s.display, &major, &minor) ||
      (major == 1 && minor < 4)) return false;
  Providers list(XRRGetProviderResources(s.display, s.root), XRRFreeProviderResources);
  if (!list || list->nproviders < 2) return false;
  const auto master = list->providers[0];
  Provider primary(XRRGetProviderInfo(s.display, s.resources.get(), master), XRRFreeProviderInfo);
  if (!primary || !(primary->capabilities & RR_Capability_SourceOutput)) return false;
  for (int i = 1; i < list->nproviders; ++i) {
    const auto id = list->providers[i];
    Provider sink(XRRGetProviderInfo(s.display, s.resources.get(), id), XRRFreeProviderInfo);
    if (!sink || !(sink->capabilities & RR_Capability_SinkOutput) ||
        sink->nassociatedproviders || sink->noutputs != 1 ||
        !MatchesEdid(s, sink->outputs[0], edid)) continue;
    XRRSetProviderOutputSource(s.display, id, master);
    if (!s.trap->SyncAndGetError()) bound_ = id;
    break; // Rediscover the connector in a fresh screen resources snapshot.
  }
  return false;
}

bool Layout::Owned(const RandrSession& s) const {
  return output_ && HasOutput(s, output_) && MatchesEdid(s, output_, edid_);
}

RRMode Layout::FindOrCreate(RandrSession& s, Timing timing) {
  auto out = s.GetOutput(output_);
  if (!out) return None;
  const auto [w, h] = timing.size;
  for (int i = 0; i < out->nmode; ++i) {
    const auto* m = s.FindMode(out->modes[i]);
    if (m && int(m->width) == w && int(m->height) == h &&
        !(m->modeFlags & (RR_Interlace | RR_DoubleScan))) return m->id;
  }
  auto name = "CrossDesk-EVDI-" + std::to_string(getpid()) + "-" +
              std::to_string(w) + "x" + std::to_string(h);
  XRRModeInfo m{};
  m.name = name.data();
  m.nameLength = name.size();
  m.width = w;
  m.height = h;
  m.dotClock = timing.Clock() * 10000;
  m.hSyncStart = w + Timing::h_front;
  m.hSyncEnd = m.hSyncStart + Timing::h_sync;
  m.hTotal = w + Timing::h_blank;
  m.vSyncStart = h + Timing::v_front;
  m.vSyncEnd = m.vSyncStart + Timing::v_sync;
  m.vTotal = h + Timing::v_blank;
  m.modeFlags = RR_HSyncPositive | RR_VSyncNegative;
  const auto id = XRRCreateMode(s.display, s.root, &m);
  if (!id || s.trap->SyncAndGetError()) return None;
  XRRAddOutputMode(s.display, output_, id);
  if (s.trap->SyncAndGetError()) {
    XRRDestroyMode(s.display, id);
    return None;
  }
  created_.push_back(id);
  return id;
}

void Layout::Prune(RandrSession& s, RRMode keep) {
  created_.erase(std::remove_if(created_.begin(), created_.end(), [&](RRMode mode) {
    if (mode == keep) return false;
    XRRDeleteOutputMode(s.display, output_, mode);
    XRRDestroyMode(s.display, mode);
    return true;
  }), created_.end());
}

bool Layout::PanelUnchanged(const RandrSession& s) const {
  if (!HasOutput(s, source_)) return false;
  const auto panel = s.GetOutput(source_);
  if (!panel || panel->crtc != original_.crtc || panel->connection != RR_Connected ||
      source_key_ != std::string(DisplayString(s.display)) + "|" + s.OutputKey(source_, *panel))
    return false;
  const auto crtc = s.GetCrtc(panel->crtc);
  return crtc && crtc->mode == original_.mode && !crtc->x && !crtc->y &&
         crtc->rotation == original_.rotation && s.SimpleGeometry(panel->crtc);
}

bool Layout::ApplyOnce(Timing timing) {
  failure_ = "virtual output, source identity or layout changed";
  RandrSession s(RandrAccess::Change);
  if (!s.resources || !Owned(s) || !HasOutput(s, source_) ||
      !SingleLayout(s, source_, output_)) return false;
  auto physical = s.GetOutput(source_);
  auto out = s.GetOutput(output_);
  if (!physical || !out || source_key_ != std::string(DisplayString(s.display)) + "|" +
      s.OutputKey(source_, *physical) || out->connection != RR_Connected) return false;
  failure_ = "no independent virtual CRTC";
  ModeState next;
  next.crtc = out->crtc;
  for (int i = 0; !next.crtc && i < out->ncrtc; ++i) {
    auto crtc = s.GetCrtc(out->crtcs[i]);
    if (crtc && !crtc->mode) next.crtc = out->crtcs[i];
  }
  if (!next.crtc || next.crtc == original_.crtc) return false;
  virtual_crtc_ = next.crtc;
  next.outputs = {output_};
  next.mode = FindOrCreate(s, timing);
  if (extend_) {
    // An extra tab must never take over or disable the physical output.
    if (!PanelUnchanged(s)) return false;
    next.x = screen_.width;
  }
  const auto wanted = Scaled(screen_, next.x + timing.size.width,
      extend_ ? std::max(screen_.height, timing.size.height) : timing.size.height);
  // Bring up the replacement first. Never turn off the panel when creation,
  // PRIME sharing, or programming the virtual CRTC failed.
  failure_ = "cannot add virtual mode or grow framebuffer";
  if (!next.mode || !Grow(s, wanted)) return false;
  failure_ = "virtual CRTC mode or transform rejected";
  if (!SetUnscaled(s, next)) return false;
  failure_ = "cannot disable physical CRTC";
  if (!extend_ && !Disable(s, source_)) return false;
  failure_ = "cannot resize virtual framebuffer";
  if (!SetScreen(s, wanted)) return false;
  failure_ = "desktop manager replaced virtual layout";
  XRRSetOutputPrimary(s.display, s.root, extend_ ? primary_ : output_);
  Prune(s, next.mode);
  return !s.trap->SyncAndGetError();
}

bool Layout::Verify(DisplayResolution size) {
  RandrSession s(RandrAccess::Read);
  if (!s.resources || !Owned(s) || !SingleLayout(s, output_, extend_ ? source_ : None) ||
      XRRGetOutputPrimary(s.display, s.root) != (extend_ ? primary_ : output_) ||
      (extend_ && !PanelUnchanged(s))) return false;
  auto info = s.GetOutput(output_);
  if (!info || !info->crtc) return false;
  auto crtc = s.GetCrtc(info->crtc);
  const auto screen = CurrentScreen(s);
  const int x = extend_ ? screen_.width : 0;
  return crtc && crtc->mode && crtc->x == x && !crtc->y && s.SimpleGeometry(info->crtc) &&
      int(crtc->width) == size.width && int(crtc->height) == size.height &&
      screen.width == x + size.width &&
      screen.height == (extend_ ? std::max(screen_.height, size.height) : size.height) &&
      !s.trap->SyncAndGetError();
}

bool Layout::Apply(Timing timing) {
  return timing.Valid() && ApplyOnce(timing) && Verify(timing.size);
}

bool Layout::Restore() {
  RandrSession s(RandrAccess::Change);
  if (!s.resources || !source_ || !HasOutput(s, source_)) return false;
  auto source = s.GetOutput(source_);
  if (!source || source->connection != RR_Connected ||
      source_key_ != std::string(DisplayString(s.display)) + "|" + s.OutputKey(source_, *source))
    return false;
  bool owned = Owned(s);
  // On disconnect Xorg can remove the EDID before Mutter finishes a
  // queued modeset. Only release the exact disconnected sink we used.
  if (!owned && virtual_crtc_ && HasOutput(s, output_)) {
    auto out = s.GetOutput(output_);
    owned = out && out->connection == RR_Disconnected && out->crtc == virtual_crtc_ &&
            std::string(out->name, out->nameLen) == output_name_;
  }
  const bool alone = SingleLayout(s, source_, owned ? output_ : None);
  // A newly attached monitor must keep its CRTC and its part of the root.
  auto previous = s.GetCrtc(original_.crtc);
  if (!previous || (previous->mode &&
      (previous->noutput != 1 || previous->outputs[0] != source_))) return false;
  if ((!extend_ || !PanelUnchanged(s)) &&
      (!Grow(s, screen_) || !SetUnscaled(s, original_))) return false;
  if (owned) {
    if (!Disable(s, output_)) return false;
    Prune(s, None);
  }
  if (alone) {
    if (!SetScreen(s, screen_)) return false;
    XRRSetOutputPrimary(s.display, s.root, primary_);
  }
  if (bound_) {
    XRRSetProviderOutputSource(s.display, bound_, None);
    if (!s.trap->SyncAndGetError()) bound_ = None;
  }
  return !s.trap->SyncAndGetError();
}

bool Layout::Restored() const {
  RandrSession s(RandrAccess::Read);
  if (!s.resources || !source_ || !HasOutput(s, source_) || !SingleLayout(s, source_) ||
      XRRGetOutputPrimary(s.display, s.root) != primary_) return false;
  const auto out = s.GetOutput(source_);
  ModeState active;
  std::string key;
  if (!out || !s.Resolve(source_, std::string(out->name, out->nameLen), active, key) ||
      key != source_key_ || active.mode != original_.mode || active.x || active.y ||
      active.rotation != original_.rotation) return false;
  const auto root = CurrentScreen(s);
  return root.width == screen_.width && root.height == screen_.height &&
         !s.trap->SyncAndGetError();
}

}  // namespace crossdesk::evdi
