/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-06
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SYSTEM_SHORTCUTS_MAC_H_
#define _SYSTEM_SHORTCUTS_MAC_H_

#include <vector>

namespace crossdesk {

// The window server acts on Command-Tab, Command-Space, Mission Control, the
// Spaces arrows and the other system shortcuts before an app or an event tap
// sees them. While passed through, they reach the focused window as keys, so
// keyboard capture can send them to the remote host. Accessibility shortcuts
// stay with the system.
class MacSystemShortcuts {
 public:
  MacSystemShortcuts() = default;
  MacSystemShortcuts(const MacSystemShortcuts&) = delete;
  MacSystemShortcuts& operator=(const MacSystemShortcuts&) = delete;
  ~MacSystemShortcuts() { SetPassedThrough(false); }

  void SetPassedThrough(bool passed_through);
  bool passed_through() const { return passed_through_; }

  // The app switcher shortcuts are turned off for the whole login session,
  // not just this process. Turns back on any that a previous process left off
  // when it exited without restoring them.
  static void RestoreAfterExit();

 private:
  bool passed_through_ = false;
  int saved_hot_key_mode_ = -1;
  std::vector<int> disabled_switcher_keys_;
};

}  // namespace crossdesk

#endif
