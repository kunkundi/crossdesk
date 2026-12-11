/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-11
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#include "mttvdd_virtual_display.h"
#include "remote_action.h"
#include "remote_display_settings_store.h"
#include "usbmmidd_policy.h"

namespace {

bool Expect(bool condition, const char* message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << "\n";
    return false;
  }
  return true;
}

}  // namespace

int main() {
  bool ok = true;

  // 1. MttVDD XML generation includes custom resolution & refresh rate cleanly.
  const std::string xml =
      crossdesk::GenerateMttVddSettingsXml(3440, 1440, 165);
  ok &= Expect(xml.find("<count>1</count>") != std::string::npos,
               "XML should request 1 virtual monitor");
  ok &= Expect(xml.find("<g_refresh_rate>165</g_refresh_rate>") !=
                   std::string::npos,
               "XML should include global 165Hz rate");
  ok &= Expect(xml.find("<width>3440</width>") != std::string::npos &&
                   xml.find("<height>1440</height>") != std::string::npos &&
                   xml.find("<refresh_rate>165</refresh_rate>") !=
                       std::string::npos,
               "XML should include requested custom resolution and refresh rate");
  ok &= Expect(xml.find("<logging>false</logging>") != std::string::npos,
               "XML should keep driver logging disabled");

  // 2. Display mode selection with refresh rate fallback.
  const std::vector<crossdesk::VirtualDisplayModeWithHz> modes = {
      {1920, 1080, 60},  {1920, 1080, 120}, {2560, 1440, 60},
      {2560, 1440, 144}, {2560, 1440, 240}, {3840, 2160, 60},
  };
  crossdesk::VirtualDisplayModeWithHz chosen{};
  ok &= Expect(crossdesk::ChooseDisplayModeWithRefreshRate(modes, 2560, 1440,
                                                           144, &chosen) &&
                   chosen.width == 2560 && chosen.height == 1440 &&
                   chosen.refresh_rate == 144,
               "Exact WxH@Hz mode must be selected when available");
  ok &= Expect(crossdesk::ChooseDisplayModeWithRefreshRate(modes, 2560, 1440,
                                                           165, &chosen) &&
                   chosen.width == 2560 && chosen.height == 1440 &&
                   chosen.refresh_rate == 144,
               "Should pick highest refresh rate <= requested when exact missing");
  ok &= Expect(crossdesk::ChooseDisplayModeWithRefreshRate(modes, 3440, 1440,
                                                           120, &chosen) &&
                   chosen.width == 2560 && chosen.height == 1440 &&
                   chosen.refresh_rate == 60,
               "Should pick largest fitting size and highest refresh rate <= requested");

  // 3. Session helper IPC super-screen-plug command round-trip & validation.
  const std::string cmd =
      crossdesk::BuildSuperScreenPlugCommand(2560, 1440, 144);
  ok &= Expect(cmd == "super-screen-plug:2560x1440@144",
               "BuildSuperScreenPlugCommand formatting mismatch");
  int w = 0, h = 0, hz = 0;
  ok &= Expect(crossdesk::ParseSuperScreenPlugCommand(cmd, &w, &h, &hz) &&
                   w == 2560 && h == 1440 && hz == 144,
               "ParseSuperScreenPlugCommand failed on valid command");
  ok &= Expect(!crossdesk::ParseSuperScreenPlugCommand(
                   "super-screen-plug:1921x1080@60", &w, &h, &hz),
               "Odd width must be rejected");
  ok &= Expect(!crossdesk::ParseSuperScreenPlugCommand(
                   "super-screen-plug:2560x1440@500", &w, &h, &hz),
               "Out-of-range refresh rate must be rejected");
  ok &= Expect(!crossdesk::ParseSuperScreenPlugCommand(
                   "super-screen-plug:2560x1440@144extra", &w, &h, &hz),
               "Trailing junk must be rejected");

  // 4. RemoteDisplaySettingsStore SuperScreenPreference persistence.
  std::error_code ec;
  const std::filesystem::path temp_dir =
      std::filesystem::temp_directory_path(ec) /
      "crossdesk_super_screen_pref_test_dir";
  std::filesystem::remove_all(temp_dir, ec);
  const std::filesystem::path temp_file = temp_dir / "store.json";
  {
    crossdesk::RemoteDisplaySettingsStore store;
    ok &= Expect(store.Load(temp_file), "Initial store Load should succeed");
    const crossdesk::RemoteDisplaySettingsStore::SuperScreenPreference pref{
        false, 3440, 1440, 120, true};
    ok &= Expect(store.RememberSuperScreenPreference("host-12345", pref),
                 "RememberSuperScreenPreference failed");
  }
  {
    crossdesk::RemoteDisplaySettingsStore reloaded;
    ok &= Expect(reloaded.Load(temp_file), "Reloaded store Load failed");
    const auto loaded = reloaded.GetSuperScreenPreference("host-12345");
    ok &= Expect(loaded.has_value() && !loaded->turn_off_physical_displays &&
                     loaded->width == 3440 && loaded->height == 1440 &&
                     loaded->refresh_rate == 120 && loaded->sync_capture_fps,
                 "Reloaded SuperScreenPreference mismatch");
  }
  std::filesystem::remove_all(temp_dir, ec);

  return ok ? 0 : 1;
}
