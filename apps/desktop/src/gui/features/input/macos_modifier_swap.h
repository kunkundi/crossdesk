/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-01
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _MACOS_MODIFIER_SWAP_H_
#define _MACOS_MODIFIER_SWAP_H_

#include <remote_action.h>

namespace crossdesk {

class MacosModifierSwap {
 public:
#if defined(_WIN32) || defined(__APPLE__) || \
    (defined(__linux__) && !defined(__OHOS__))
  static constexpr bool kSupported = true;
#else
  static constexpr bool kSupported = false;
#endif

  // Windows and Linux controllers swap for macOS hosts. A macOS controller
  // swaps for Windows and Linux hosts.
  static constexpr bool AppliesTo(HostPlatform remote) {
#if defined(__APPLE__)
    return kSupported && (remote == HostPlatform::Windows ||
                          remote == HostPlatform::Linux);
#else
    return kSupported && remote == HostPlatform::MacOS;
#endif
  }
};

}  // namespace crossdesk

#endif
