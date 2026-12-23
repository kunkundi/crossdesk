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

#include "follow_controller_resolution.h"
#include "mttvdd_virtual_display.h"
#include "remote_action.h"
#include "remote_display_settings_store.h"
#include "usbmmidd_policy.h"
#include "virtual_display_binding.h"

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
    ok &= Expect(store.RememberToolbarSetting(
                     "host-12345",
                     &crossdesk::ToolbarPreferences::follow_controller_resolution,
                     true),
                 "RememberToolbarSetting(follow_controller_resolution) failed");
  }
  {
    crossdesk::RemoteDisplaySettingsStore reloaded;
    ok &= Expect(reloaded.Load(temp_file), "Reloaded store Load failed");
    const auto loaded = reloaded.GetSuperScreenPreference("host-12345");
    ok &= Expect(loaded.has_value() && !loaded->turn_off_physical_displays &&
                     loaded->width == 3440 && loaded->height == 1440 &&
                     loaded->refresh_rate == 120 && loaded->sync_capture_fps,
                 "Reloaded SuperScreenPreference mismatch");
    const auto toolbar = reloaded.GetToolbarPreferences("host-12345");
    ok &= Expect(toolbar.follow_controller_resolution,
                 "Reloaded follow_controller_resolution should be true");
  }
  std::filesystem::remove_all(temp_dir, ec);

  // 5. Follow controller resolution evaluation.
  {
    crossdesk::DisplayResolutionInfo primary_4k{};
    primary_4k.modes = {{3840, 2160}, {2560, 1440}, {1920, 1080}, {1280, 720}};
    const auto exact = crossdesk::EvaluateFollowControllerResolution(
        primary_4k, {2560, 1440});
    ok &= Expect(
        exact.kind == crossdesk::FollowResolutionDecision::Kind::exact_match &&
            exact.target.width == 2560 && exact.target.height == 1440 &&
            !exact.max_below_local,
        "4K monitor with 2K mode must exact-match 2560x1440");

    crossdesk::DisplayResolutionInfo secondary_1080p{};
    secondary_1080p.modes = {{1920, 1080}, {1600, 900}, {1280, 720}};
    const auto limited = crossdesk::EvaluateFollowControllerResolution(
        secondary_1080p, {2560, 1440});
    ok &= Expect(
        limited.kind ==
                crossdesk::FollowResolutionDecision::Kind::hardware_limited &&
            limited.target.width == 1920 && limited.target.height == 1080 &&
            limited.max_mode.width == 1920 && limited.max_mode.height == 1080 &&
            limited.max_below_local,
        "1080p secondary monitor vs 2K local must report hardware_limited and max_below_local");

    crossdesk::DisplayResolutionInfo ratio_16_10{};
    ratio_16_10.modes = {{2560, 1600}, {1920, 1200}};
    const auto mismatch = crossdesk::EvaluateFollowControllerResolution(
        ratio_16_10, {2560, 1440});
    ok &= Expect(
        mismatch.kind ==
                crossdesk::FollowResolutionDecision::Kind::hardware_limited &&
            mismatch.max_mode.width == 2560 &&
            mismatch.max_mode.height == 1600 && !mismatch.max_below_local,
        "16:10 monitor >= 2K local must report hardware_limited with max_below_local=false");

    crossdesk::DisplayResolutionInfo empty{};
    const auto unavail =
        crossdesk::EvaluateFollowControllerResolution(empty, {2560, 1440});
    ok &= Expect(
        unavail.kind == crossdesk::FollowResolutionDecision::Kind::unavailable,
        "Empty modes must return unavailable");
  }

  // 6. In-place multi-monitor replacement layout geometry (Scheme 1).
  {
    const std::vector<crossdesk::DisplayRectBounds> right_sub = {
        {0, 0, 2560, 1440}, {2560, 0, 4480, 1080}};
    const auto res_right =
        crossdesk::ComputeInPlaceReplacementLayout(right_sub, 1, 2560, 1440);
    ok &= Expect(
        res_right.size() == 2 &&
            res_right[0].left == 0 && res_right[0].top == 0 &&
            res_right[0].right == 2560 && res_right[0].bottom == 1440 &&
            res_right[1].left == 2560 && res_right[1].top == 0 &&
            res_right[1].right == 5120 && res_right[1].bottom == 1440,
        "Right 1080p secondary replaced with 2K must stay at x=2560 without disturbing primary");

    const std::vector<crossdesk::DisplayRectBounds> left_sub = {
        {-1920, 0, 0, 1080}, {0, 0, 2560, 1440}};
    const auto res_left =
        crossdesk::ComputeInPlaceReplacementLayout(left_sub, 0, 2560, 1440);
    ok &= Expect(
        res_left.size() == 2 &&
            res_left[0].left == -2560 && res_left[0].top == 0 &&
            res_left[0].right == 0 && res_left[0].bottom == 1440 &&
            res_left[1].left == 0 && res_left[1].top == 0 &&
            res_left[1].right == 2560 && res_left[1].bottom == 1440,
        "Left 1080p secondary replaced with 2K must align flush at x=0 with zero overlap");

    const std::vector<crossdesk::DisplayRectBounds> primary_grow = {
        {0, 0, 1920, 1080}, {1920, 0, 3840, 1080}};
    const auto res_primary =
        crossdesk::ComputeInPlaceReplacementLayout(primary_grow, 0, 2560, 1440);
    ok &= Expect(
        res_primary.size() == 2 &&
            res_primary[0].left == 0 && res_primary[0].top == 0 &&
            res_primary[0].right == 2560 && res_primary[0].bottom == 1440 &&
            res_primary[1].left == 2560 && res_primary[1].top == 0 &&
            res_primary[1].right == 4480 && res_primary[1].bottom == 1080,
        "Growing primary from 1080p to 2K must shift right secondary to x=2560");

    // Real-world topology from host log: DISPLAY2 (0,0;1920,1080) + DISPLAY1 (1920,-243;4480,1197).
    const std::vector<crossdesk::DisplayRectBounds> real_dual = {
        {0, 0, 1920, 1080}, {1920, -243, 4480, 1197}};
    const auto res_real =
        crossdesk::ComputeInPlaceReplacementLayout(real_dual, 0, 2560, 1440);
    ok &= Expect(
        res_real.size() == 2 &&
            res_real[0].left == 0 && res_real[0].top == 0 &&
            res_real[0].right == 2560 && res_real[0].bottom == 1440 &&
            res_real[1].left == 2560 && res_real[1].top == -243 &&
            res_real[1].right == 5120 && res_real[1].bottom == 1197,
        "Real dual topology must shift DISPLAY1 right to x=2560 while preserving y=-243");

    ok &= Expect(
        crossdesk::SameDisplayDeviceName("DISPLAY2", "\\\\.\\DISPLAY2") &&
            crossdesk::SameDisplayDeviceName("\\\\.\\display1", "DISPLAY1") &&
            !crossdesk::SameDisplayDeviceName("DISPLAY1", "DISPLAY2") &&
            !crossdesk::SameDisplayDeviceName("", ""),
        "Display device name normalization must ignore Win32 \\\\.\\ prefix and case");
  }

  // 7. Wire round-trip for in-place replacement fields.
  {
    crossdesk::RemoteAction cmd{};
    cmd.type = crossdesk::ControlType::super_screen_command;
    cmd.super_screen_command.flag = crossdesk::SuperScreenCommandFlag::enable;
    cmd.super_screen_command.request_id = 7;
    cmd.super_screen_command.width = 2560;
    cmd.super_screen_command.height = 1440;
    cmd.super_screen_command.refresh_rate = 144;
    cmd.super_screen_command.turn_off_physical_displays = false;
    cmd.super_screen_command.sync_capture_fps = false;
    cmd.super_screen_command.replace_display_index = 1;
    cmd.super_screen_command.replace_display_name = "DISPLAY2";
    crossdesk::RemoteAction parsed{};
    ok &= Expect(parsed.from_json(cmd.to_json()) &&
                     parsed.super_screen_command.replace_display_index == 1 &&
                     parsed.super_screen_command.replace_display_name ==
                         "DISPLAY2" &&
                     !parsed.super_screen_command.turn_off_physical_displays,
                 "SuperScreenCommand replace_display_index/name must round-trip when not solo");

    cmd.super_screen_command.turn_off_physical_displays = true;
    ok &= Expect(parsed.from_json(cmd.to_json()) &&
                     parsed.super_screen_command.replace_display_index == -1 &&
                     parsed.super_screen_command.replace_display_name.empty(),
                 "Solo SuperScreenCommand must force replace_display_index=-1 and empty name");

    const std::string legacy_cmd =
        R"({"type":24,"super_screen_command":{"flag":1,"request_id":1,"width":2560,"height":1440,"refresh_rate":60,"turn_off_physical_displays":false,"sync_capture_fps":true}})";
    ok &= Expect(parsed.from_json(legacy_cmd) &&
                     parsed.super_screen_command.replace_display_index == -1 &&
                     parsed.super_screen_command.replace_display_name.empty(),
                 "Legacy SuperScreenCommand omitting replace fields must default cleanly");

    crossdesk::RemoteAction st{};
    st.type = crossdesk::ControlType::super_screen_status;
    st.super_screen_status.state = crossdesk::SuperScreenState::active;
    st.super_screen_status.supported = true;
    st.super_screen_status.physical_displays_off = false;
    st.super_screen_status.width = 2560;
    st.super_screen_status.height = 1440;
    st.super_screen_status.refresh_rate = 144;
    st.super_screen_status.display_index = 1;
    st.super_screen_status.replaced_display_index = 1;
    st.super_screen_status.virtual_display_name = "DISPLAY26";
    ok &= Expect(parsed.from_json(st.to_json()) &&
                     parsed.super_screen_status.replaced_display_index == 1 &&
                     parsed.super_screen_status.virtual_display_name ==
                         "DISPLAY26",
                 "SuperScreenStatus replaced_display_index and virtual_display_name must round-trip");

    const std::string legacy_status =
        R"({"type":25,"super_screen_status":{"state":3,"supported":true,"high_refresh_supported":false,"fallback_60hz":true,"physical_displays_off":false,"width":2560,"height":1440,"refresh_rate":60,"display_index":1,"revision":2,"request_id":1,"error_code":""}})";
    ok &= Expect(parsed.from_json(legacy_status) &&
                     parsed.super_screen_status.replaced_display_index == -1 &&
                     parsed.super_screen_status.virtual_display_name.empty(),
                 "Legacy SuperScreenStatus omitting virtual_display_name must default empty");
  }

  // 8. Two-pass canonical slot rebinding across in-place replacement and restore.
  {
    void* h_display2 = reinterpret_cast<void*>(0x101);
    void* h_display1 = reinterpret_cast<void*>(0x102);
    void* h_display26 = reinterpret_cast<void*>(0x126);

    // 8a. Dual physical -> replace primary DISPLAY2 with DISPLAY26 (slot 2).
    std::vector<crossdesk::DisplayInfo> canonical = {
        {h_display2, "DISPLAY2", true, 0, 0, 1920, 1080},
        {h_display1, "DISPLAY1", false, 1920, -243, 4480, 1197}};
    std::vector<int> b2c = {0, 1};
    const std::vector<crossdesk::DisplayInfo> replaced_primary = {
        {nullptr, "DISPLAY2", false, 0, 0, 0, 0},
        {h_display1, "DISPLAY1", false, 2560, -243, 5120, 1197},
        {h_display26, "DISPLAY26", true, 0, 0, 2560, 1440}};
    crossdesk::RebindCanonicalSlotsPreservingTopology(replaced_primary,
                                                      &canonical, &b2c);
    ok &= Expect(
        canonical.size() == 2 &&
            canonical[0].name == "DISPLAY26" &&
            canonical[0].width == 2560 && canonical[0].height == 1440 &&
            canonical[1].name == "DISPLAY1" &&
            canonical[1].width == 2560 && canonical[1].height == 1440 &&
            b2c == std::vector<int>({-1, 1, 0}),
        "Replacing primary DISPLAY2 with DISPLAY26 must bind DISPLAY26 into canonical slot 0 and keep DISPLAY1 in slot 1");

    // 8b. Restore back to physical dual monitors (DISPLAY2 revives, DISPLAY26 dies).
    const std::vector<crossdesk::DisplayInfo> restored_primary = {
        {h_display2, "DISPLAY2", true, 0, 0, 1920, 1080},
        {h_display1, "DISPLAY1", false, 1920, -243, 4480, 1197},
        {nullptr, "DISPLAY26", false, 0, 0, 0, 0}};
    crossdesk::RebindCanonicalSlotsPreservingTopology(restored_primary,
                                                      &canonical, &b2c);
    ok &= Expect(
        canonical.size() == 2 &&
            canonical[0].name == "DISPLAY2" &&
            canonical[0].width == 1920 && canonical[0].height == 1080 &&
            canonical[1].name == "DISPLAY1" &&
            canonical[1].width == 2560 && canonical[1].height == 1440 &&
            b2c == std::vector<int>({0, 1, -1}),
        "Restoring physical dual displays must rebind DISPLAY2 back into canonical slot 0");

    // 8c. Replace secondary DISPLAY1 instead of primary DISPLAY2, then restore.
    canonical = {
        {h_display2, "DISPLAY2", true, 0, 0, 1920, 1080},
        {h_display1, "DISPLAY1", false, 1920, -243, 4480, 1197}};
    b2c = {0, 1};
    const std::vector<crossdesk::DisplayInfo> replaced_secondary = {
        {h_display2, "DISPLAY2", true, 0, 0, 1920, 1080},
        {nullptr, "DISPLAY1", false, 0, 0, 0, 0},
        {h_display26, "DISPLAY26", false, 1920, 0, 4480, 1440}};
    crossdesk::RebindCanonicalSlotsPreservingTopology(replaced_secondary,
                                                      &canonical, &b2c);
    ok &= Expect(
        canonical[0].name == "DISPLAY2" && canonical[0].width == 1920 &&
            canonical[1].name == "DISPLAY26" && canonical[1].width == 2560 &&
            canonical[1].height == 1440 &&
            b2c == std::vector<int>({0, -1, 1}),
        "Replacing secondary DISPLAY1 must keep DISPLAY2 in slot 0 and bind DISPLAY26 into slot 1");
    crossdesk::RebindCanonicalSlotsPreservingTopology(restored_primary,
                                                      &canonical, &b2c);
    ok &= Expect(
        canonical[0].name == "DISPLAY2" && canonical[0].width == 1920 &&
            canonical[1].name == "DISPLAY1" && canonical[1].width == 2560 &&
            b2c == std::vector<int>({0, 1, -1}),
        "Restoring after secondary replacement must return DISPLAY1 to canonical slot 1");

    // 8d. Genuine physical unplug without replacement marks slot 1 dead (0x0).
    canonical = {
        {h_display2, "DISPLAY2", true, 0, 0, 1920, 1080},
        {h_display1, "DISPLAY1", false, 1920, -243, 4480, 1197}};
    b2c = {0, 1};
    const std::vector<crossdesk::DisplayInfo> unplugged = {
        {h_display2, "DISPLAY2", true, 0, 0, 1920, 1080},
        {nullptr, "DISPLAY1", false, 0, 0, 0, 0}};
    crossdesk::RebindCanonicalSlotsPreservingTopology(unplugged, &canonical,
                                                      &b2c);
    ok &= Expect(
        canonical[0].name == "DISPLAY2" && canonical[0].width == 1920 &&
            canonical[1].width == 0 && canonical[1].height == 0 &&
            b2c == std::vector<int>({0, 1}),
        "Unplugging DISPLAY1 without replacement must mark canonical slot 1 as 0x0");

    // 8e. Solo Super Screen binds DISPLAY26 into slot 0 and leaves slot 1 dead (0x0).
    canonical = {
        {h_display2, "DISPLAY2", true, 0, 0, 1920, 1080},
        {h_display1, "DISPLAY1", false, 1920, -243, 4480, 1197}};
    b2c = {0, 1};
    const std::vector<crossdesk::DisplayInfo> solo = {
        {nullptr, "DISPLAY2", false, 0, 0, 0, 0},
        {nullptr, "DISPLAY1", false, 0, 0, 0, 0},
        {h_display26, "DISPLAY26", true, 0, 0, 2560, 1440}};
    crossdesk::RebindCanonicalSlotsPreservingTopology(solo, &canonical, &b2c);
    ok &= Expect(
        canonical[0].name == "DISPLAY26" && canonical[0].width == 2560 &&
            canonical[0].height == 1440 && canonical[1].width == 0 &&
            canonical[1].height == 0 &&
            b2c == std::vector<int>({-1, 1, 0}),
        "Solo Super Screen must bind DISPLAY26 into slot 0 and keep slot 1 as 0x0");
  }

  // 9. Selecting Follow Remote must disable any active/starting/pending Super Screen.
  {
    ok &= Expect(
        crossdesk::ShouldDisableSuperScreenOnRestoreRemote(
            true, crossdesk::SuperScreenState::active, false, false),
        "Standalone active Super Screen must be disabled on Follow Remote");
    ok &= Expect(
        crossdesk::ShouldDisableSuperScreenOnRestoreRemote(
            true, crossdesk::SuperScreenState::starting, false, false),
        "Starting Super Screen must be disabled on Follow Remote");
    ok &= Expect(
        crossdesk::ShouldDisableSuperScreenOnRestoreRemote(
            true, crossdesk::SuperScreenState::off, true, false),
        "Pending Super Screen command must send disable on Follow Remote");
    ok &= Expect(
        crossdesk::ShouldDisableSuperScreenOnRestoreRemote(
            false, crossdesk::SuperScreenState::off, false, true),
        "Follow-initiated Super Screen flag must send disable on Follow Remote");
    ok &= Expect(
        !crossdesk::ShouldDisableSuperScreenOnRestoreRemote(
            true, crossdesk::SuperScreenState::off, false, false),
        "Idle off Super Screen must not send disable on Follow Remote");
    ok &= Expect(
        !crossdesk::ShouldDisableSuperScreenOnRestoreRemote(
            true, crossdesk::SuperScreenState::failed, false, false) &&
            !crossdesk::ShouldDisableSuperScreenOnRestoreRemote(
                true, crossdesk::SuperScreenState::unsupported, false, false),
        "Failed or unsupported Super Screen must not send disable on Follow Remote");
  }

  // 10. GDI display slot refresh appends returning physical display after virtual screen closes.
  {
    void* h_display2 = reinterpret_cast<void*>(0x201);
    void* h_display1 = reinterpret_cast<void*>(0x202);
    void* h_display26 = reinterpret_cast<void*>(0x226);

    std::vector<crossdesk::DisplayInfo> gdi_slots = {
        {h_display26, "DISPLAY26", true, 0, 0, 2560, 1440},
        {h_display1, "DISPLAY1", false, 2560, -243, 5120, 1197}};
    std::vector<crossdesk::DisplayInfo> canonical = gdi_slots;
    std::vector<int> b2c = {0, 1};

    // Virtual screen closes; Windows restores DISPLAY2 alongside DISPLAY1.
    const std::vector<crossdesk::DisplayInfo> restored_enum = {
        {h_display2, "DISPLAY2", true, 0, 0, 1920, 1080},
        {h_display1, "DISPLAY1", false, 1920, -243, 4480, 1197}};
    const bool changed_restore =
        crossdesk::UpdateGdiDisplaySlots(restored_enum, &gdi_slots);
    crossdesk::RebindCanonicalSlotsPreservingTopology(gdi_slots, &canonical,
                                                      &b2c);
    ok &= Expect(
        changed_restore && gdi_slots.size() == 3 &&
            gdi_slots[0].name == "DISPLAY26" && gdi_slots[0].width == 0 &&
            gdi_slots[1].name == "DISPLAY1" && gdi_slots[1].width == 2560 &&
            gdi_slots[2].name == "DISPLAY2" && gdi_slots[2].width == 1920 &&
            canonical.size() == 2 &&
            canonical[0].name == "DISPLAY2" && canonical[0].width == 1920 &&
            canonical[1].name == "DISPLAY1" && canonical[1].width == 2560 &&
            b2c == std::vector<int>({-1, 1, 0}),
        "GDI slot refresh must append returning DISPLAY2 and rebind it into canonical slot 0");

    // Re-enable virtual screen; must reuse existing slots without duplicating.
    const std::vector<crossdesk::DisplayInfo> replaced_enum = {
        {h_display1, "DISPLAY1", false, 2560, -243, 5120, 1197},
        {h_display26, "DISPLAY26", true, 0, 0, 2560, 1440}};
    const bool changed_replace =
        crossdesk::UpdateGdiDisplaySlots(replaced_enum, &gdi_slots);
    crossdesk::RebindCanonicalSlotsPreservingTopology(gdi_slots, &canonical,
                                                      &b2c);
    ok &= Expect(
        changed_replace && gdi_slots.size() == 3 &&
            gdi_slots[0].name == "DISPLAY26" && gdi_slots[0].width == 2560 &&
            gdi_slots[2].name == "DISPLAY2" && gdi_slots[2].width == 0 &&
            canonical.size() == 2 &&
            canonical[0].name == "DISPLAY26" && canonical[0].width == 2560 &&
            canonical[1].name == "DISPLAY1" && canonical[1].width == 2560 &&
            b2c == std::vector<int>({0, 1, -1}),
        "Re-enabling virtual display under GDI must reuse slots without duplicates");
  }

  return ok ? 0 : 1;
}
