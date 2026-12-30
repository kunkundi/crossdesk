/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-15
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _WINDOW_STATE_H_
#define _WINDOW_STATE_H_

#include <functional>
#include <optional>
#include <string>

namespace slint { class Window; }
namespace crossdesk {
// GUI-thread query of the native window focus delivered by Harmony ArkUI.
bool IsHarmonyWindowActive(const slint::Window& window);

// The system owns the caption buttons and native move loop. Slint owns the
// tab strip and theme. All coordinates are logical pixels (ArkUI vp).
struct HarmonyTitlebarOverlay {
  struct Layout {
    float tabs_width;
    float height;
    bool dark;
  };
  std::function<Layout()> layout;
  std::function<void(float height, float buttons_width)> resize;
};
void SetHarmonyTitlebarOverlay(const slint::Window& window, HarmonyTitlebarOverlay overlay);

// Runs on the GUI thread. An empty path means cancel, nullopt means picker failure.
using HarmonyFolderCallback = std::function<void(std::optional<std::string>)>;
void PickHarmonyFolder(const slint::Window& window, HarmonyFolderCallback done);
}

#endif
