/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-24
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _EVDI_MODE_H_
#define _EVDI_MODE_H_

#include <algorithm>
#include <array>
#include <cstdint>
#include <display_resolution.h>

namespace crossdesk::evdi {

// An EDID 1.4 detailed timing has 12-bit active dimensions and a 16-bit
// pixel clock in units of 10 kHz. Use the same timings for XRandR user
// modes. CVT rounds some widths to multiples of eight, losing e.g. 1366.
struct Timing {
  static constexpr int h_blank = 160, v_blank = 32;
  static constexpr int h_front = 48, h_sync = 32, v_front = 3, v_sync = 6;
  DisplayResolution size;
  int Clock() const {
    return ((size.width + h_blank) * (size.height + v_blank) * 60 + 5000) / 10000;
  }
  bool Valid() const {
    return FitsVirtualFramebuffer(size, {4094, 4094}) && Clock() <= 65535;
  }
};

using Edid = std::array<uint8_t, 128>;
inline Edid MakeEdid(Timing timing, uint32_t serial) {
  if (!timing.Valid()) return {};
  const auto [w, h] = timing.size;
  Edid edid{0, 255, 255, 255, 255, 255, 255, 0, 0x0c, 0x93, 1, 0}; // CDS
  for (int i = 0; i < 4; ++i) edid[12 + i] = serial >> (i * 8);
  edid[17] = 36;
  edid[18] = 1;
  edid[19] = 4;
  edid[20] = 0x80;
  // Give desktop hotplug policy a realistic 96 dpi instead of a 0 mm panel.
  const int mm_w = (w * 254 + 480) / 960, mm_h = (h * 254 + 480) / 960;
  edid[21] = (mm_w + 5) / 10;
  edid[22] = (mm_h + 5) / 10;
  edid[23] = 120;
  edid[24] = 0x02;
  std::fill(edid.begin() + 38, edid.begin() + 54, 1);
  auto* d = edid.data() + 54;
  d[0] = timing.Clock();
  d[1] = timing.Clock() >> 8;
  d[2] = w;
  d[3] = Timing::h_blank;
  d[4] = (w >> 8) << 4;
  d[5] = h;
  d[6] = Timing::v_blank;
  d[7] = (h >> 8) << 4;
  d[8] = Timing::h_front;
  d[9] = Timing::h_sync;
  d[10] = (Timing::v_front << 4) | Timing::v_sync;
  d[12] = mm_w;
  d[13] = mm_h;
  d[14] = ((mm_w >> 8) << 4) | (mm_h >> 8);
  d[17] = 0x1a; // separate sync, +H -V
  edid[75] = 0xfc;
  constexpr char name[] = "CrossDesk\n   ";
  std::copy_n(name, 13, edid.begin() + 77);
  edid[93] = edid[111] = 0x10; // unused descriptors
  for (int i = 0; i < 127; ++i) edid.back() -= edid[i];
  return edid;
}

}  // namespace crossdesk::evdi

#endif
