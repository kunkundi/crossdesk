/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-24
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _EVDI_LAYOUT_H_
#define _EVDI_LAYOUT_H_

#include "../screen_capturer/randr_session.h"
#include "evdi_mode.h"

namespace crossdesk::evdi {

enum class UiScale { unavailable, normal, applied, unconfirmed };

// Only a simple single-panel desktop is eligible. Never operate on a
// foreign output, even if Xorg reuses a connector ID after a hotplug.
class Layout {
 public:
  bool Save(RROutput source, const std::string& key, bool extend = false);
  bool Discover(const Edid& edid);
  bool Apply(Timing timing);
  bool Verify(DisplayResolution size);
  UiScale NormalizeScale(DisplayResolution size);
  bool Restore();
  bool Restored() const;
  const char* Failure() const { return failure_; }
  RROutput Output() const { return output_; }

 private:
  bool PanelUnchanged(const randr::RandrSession& session) const;
  bool Owned(const randr::RandrSession& session) const;
  bool ApplyOnce(Timing timing);
  bool extend_ = false;
  RRMode FindOrCreate(randr::RandrSession& session, Timing timing);
  void Prune(randr::RandrSession& session, RRMode keep);

  const char* failure_ = "invalid virtual timing";
  RRProvider bound_ = None;
  RROutput source_ = None, primary_ = None, output_ = None;
  RRCrtc virtual_crtc_ = None;
  randr::ModeState original_;
  randr::ScreenSize screen_{};
  std::string source_key_, output_name_;
  Edid edid_{};
  std::vector<RRMode> created_;
};

}  // namespace crossdesk::evdi

#endif
