/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-13
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _WINDOW_COLORS_H_
#define _WINDOW_COLORS_H_

#import <AppKit/AppKit.h>

namespace crossdesk {

// Match the Slint surface and selected tab when AppKit draws the titlebar.
inline NSColor* TitlebarColor(NSAppearance* appearance, bool selected = false) {
  auto match = [appearance bestMatchFromAppearancesWithNames:@[
      NSAppearanceNameAqua, NSAppearanceNameDarkAqua
  ]];
  if (![match isEqualToString:NSAppearanceNameDarkAqua])
    return selected ? [NSColor colorWithWhite:0.92 alpha:1] : NSColor.whiteColor;
  return selected
      ? [NSColor colorWithSRGBRed:57 / 255.0 green:59 / 255.0 blue:64 / 255.0 alpha:1]
      : [NSColor colorWithSRGBRed:35 / 255.0 green:36 / 255.0 blue:39 / 255.0 alpha:1];
}

}  // namespace crossdesk

#endif
