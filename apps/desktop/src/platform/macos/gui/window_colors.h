/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-13
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _WINDOW_COLORS_H_
#define _WINDOW_COLORS_H_

#import <AppKit/AppKit.h>

namespace crossdesk {

inline bool IsDarkTitlebar(NSAppearance* appearance) {
  auto match = [appearance bestMatchFromAppearancesWithNames:@[
      NSAppearanceNameAqua, NSAppearanceNameDarkAqua
  ]];
  return [match isEqualToString:NSAppearanceNameDarkAqua];
}

inline NSColor* TitlebarRGB(unsigned rgb) {
  return [NSColor colorWithSRGBRed:((rgb >> 16) & 255) / 255.0
                             green:((rgb >> 8) & 255) / 255.0
                              blue:(rgb & 255) / 255.0 alpha:1];
}

// Keep ordinary windows and single-display sessions on the standard surface.
inline NSColor* TitlebarColor(NSAppearance* appearance, bool selected = false) {
  if (!IsDarkTitlebar(appearance))
    return selected ? [NSColor colorWithWhite:0.92 alpha:1] : NSColor.whiteColor;
  return TitlebarRGB(selected ? 0x393b40 : 0x232427);
}

}  // namespace crossdesk

#endif
