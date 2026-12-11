#include "crossdesk_ui.h"
#include "rendering/video_geometry.h"
#include "slint_render_test_platform.h"

#include <cmath>
#include <iostream>
#include <vector>

namespace {
bool Check(bool value, const char* message) {
  if (!value) std::cerr << message << '\n';
  return value;
}

bool Near(float actual, float expected) {
  return std::abs(actual - expected) < 0.1f;
}

bool VerifyToolbar(RenderTestPlatform& platform, bool custom_titlebar) {
  auto stream = crossdesk::ui::StreamWindow::create();
  auto& screen = *platform.adapter;
  stream->set_custom_titlebar(custom_titlebar);
  stream->window().set_size(slint::LogicalSize({1280, 720}));
  stream->set_video_settings_enabled(true);
  stream->set_shortcuts_visible(true);
  stream->set_remote_cursor_frame_width(1920);
  stream->set_remote_cursor_frame_height(1080);
  slint::SharedPixelBuffer<slint::Rgb8Pixel> frame_pixels(192, 108);
  for (auto& pixel : frame_pixels) pixel = slint::Rgb8Pixel{20, 80, 160};
  stream->set_frame(slint::Image(std::move(frame_pixels)));
  stream->set_has_frame(true);
  stream->show();
  screen.Settle();
  const float regular_top = stream->get_video_area_top();
  const float regular_height = stream->get_video_area_height();
  int remote_presses = 0, remote_releases = 0, remote_scrolls = 0;
  float remote_x = 0, remote_y = 0;
  stream->on_pointer_input([&](auto, auto kind, float pointer_x, float pointer_y) {
    if (kind == slint::PointerEventKind::Down) ++remote_presses;
    if (kind == slint::PointerEventKind::Up) ++remote_releases;
    remote_x = pointer_x;
    remote_y = pointer_y;
  });
  stream->on_scroll_input([&](float, float, float, float) { ++remote_scrolls; });
  stream->on_toggle_stats([&] { stream->set_stats_visible(!stream->get_stats_visible()); });
  int shortcut_count = 0, quality_changes = 0;
  stream->on_send_shortcut([&](const slint::SharedString&) { ++shortcut_count; });
  stream->on_change_video_settings([&](int quality, int rate, int policy) {
    stream->set_video_quality_index(quality);
    stream->set_frame_rate_index(rate);
    stream->set_adaptation_policy_index(policy);
    ++quality_changes;
  });
  stream->set_toolbar_outside_image(true);
  screen.Settle();
  if (!Check(!stream->get_toolbar_strip_visible() && Near(stream->get_video_area_top(), regular_top),
             "A collapsed toolbar must keep the regular viewport")) return false;
  screen.Click(19, regular_top + 19);
  if (!Check(stream->get_toolbar_strip_visible() && Near(stream->get_toolbar_strip_height(), 38)
                 && Near(stream->get_video_area_top(), regular_top + 38)
                 && Near(stream->get_video_area_height(), regular_height - 38),
             "Expanding the toolbar must reserve exactly its own strip")) return false;
  if (!Check(screen.Light(900, int(regular_top + 19)),
             "The whole strip must be painted")) return false;
  if (!Check(stream->invoke_is_local_control_area(900, -19),
             "The whole strip must be owned locally")) return false;
  screen.Click(900, regular_top + 19);
  stream->window().dispatch_pointer_scroll_event(slint::LogicalPosition({900, regular_top + 19}), 0, -60);
  screen.Settle();
  if (!Check(remote_presses == 0 && remote_releases == 0 && remote_scrolls == 0,
             "Blank strip clicks and scrolling must never reach the peer")) return false;
  auto frame_visible = [&] {
    const int center_x = int(stream->get_video_area_width() / 2);
    const int center_y = int(stream->get_video_area_top() + stream->get_video_area_height() / 2);
    const auto pixel = screen.pixels.at(center_y * screen.extent.width + center_x);
    return pixel.r == 20 && pixel.g == 80 && pixel.b == 160;
  };
  auto verify_frame = [&] {
    const float top = stream->get_video_area_top();
    const float height = stream->get_video_area_height();
    const float width = stream->get_video_area_width();
    const auto expected = crossdesk::ContainedVideoBounds(width, height, 1920, 1080);
    const auto frame = stream->get_video_frame();
    return Check(expected && Near(frame.x, expected->left) && Near(frame.y, expected->top)
                     && Near(frame.width, expected->right - expected->left)
                     && Near(frame.height, expected->bottom - expected->top)
                     && Near(top + height, regular_top + regular_height)
                     && (stream->get_native_video_enabled() || frame_visible()),
                 "Slint frame bounds and native presenter viewport must agree");
  };
  if (!verify_frame()) return false;
  const float center_y = stream->get_video_area_top() + stream->get_video_area_height() / 2;
  screen.Click(640, center_y);
  const auto mapped = crossdesk::MapVideoPoint(remote_x, remote_y, stream->get_video_area_width(),
      stream->get_video_area_height(), 1920, 1080, 1);
  if (!Check(remote_presses == 1 && remote_releases == 1 && Near(remote_y, center_y - stream->get_video_area_top())
                 && mapped && Near(mapped->x, 0.5f) && Near(mapped->y, 0.5f),
             "Video input must use the resized viewport's local coordinates")) return false;
  stream->window().dispatch_pointer_press_event(slint::LogicalPosition({640, center_y}), slint::PointerEventButton::Left);
  stream->window().dispatch_pointer_move_event(slint::LogicalPosition({900, regular_top + 19}));
  screen.Settle();
  stream->window().dispatch_pointer_release_event(slint::LogicalPosition({900, regular_top + 19}), slint::PointerEventButton::Left);
  screen.Settle();
  if (!Check(remote_presses == 2 && remote_releases == 2 && Near(remote_y, -19),
             "A remote drag crossing the strip must retain its owner and release coordinates")) return false;
  const int presses_before_menus = remote_presses;
  screen.Click(57, regular_top + 19);
  if (!Check(stream->get_toolbar_strip_height() > 140 && screen.Light(55, int(regular_top + 60)),
             "Shortcut menu must open above the video and receive pointer input")) return false;
  screen.Click(90, regular_top + 96);
  if (!Check(shortcut_count == 1 && Near(stream->get_toolbar_strip_height(), 38),
             "Selecting a shortcut must close the reserved menu")) return false;
  screen.Click(249, regular_top + 19);
  if (!Check(stream->get_video_menu_open() && stream->get_toolbar_strip_height() > 330
                 && screen.Light(540, int(regular_top + 60)) && verify_frame(),
             "Settings must reserve their entire visible panel above the frame")) return false;
  screen.Click(276, regular_top + 80, 4);
  if (!Check(quality_changes == 1, "Video settings must remain interactive in the strip")) return false;
  screen.Click(900, regular_top + 19);
  if (!Check(!stream->get_video_menu_open() && Near(stream->get_toolbar_strip_height(), 38),
             "Blank strip must dismiss menus and release their space")) return false;
  screen.Click(281, regular_top + 19);
  if (!Check(stream->get_stats_visible() && stream->get_toolbar_strip_height() > 200
                 && verify_frame(), "Stats must be fully reserved above the frame")) return false;
  screen.Click(281, regular_top + 19);
  screen.Click(353, regular_top + 19);
  if (!Check(stream->get_local_input_active() && stream->get_toolbar_strip_height() > 100,
             "Disconnect confirmation must open within the reserved strip")) return false;
  screen.Click(900, regular_top + 19);
  if (!Check(!stream->get_local_input_active() && remote_presses == presses_before_menus,
             "Toolbar controls and panels must never generate remote presses")) return false;
  const slint::LogicalPosition logo_press({19, regular_top + 19});
  const slint::LogicalPosition logo_release({19, regular_top + 20});
  for (const float menu_x : {57.f, 249.f, 353.f}) {
    screen.Click(menu_x, regular_top + 19);
    if (!Check(stream->get_local_input_active() && stream->get_toolbar_strip_height() > 38,
               "The menu must move the video origin before the logo press")) return false;
    stream->window().dispatch_pointer_move_event(logo_press);
    stream->window().dispatch_pointer_press_event(logo_press, slint::PointerEventButton::Left);
    stream->window().dispatch_pointer_move_event(logo_release);
    stream->window().dispatch_pointer_release_event(logo_release, slint::PointerEventButton::Left);
    screen.Settle();
    if (!Check(!stream->get_toolbar_strip_visible() && Near(stream->get_video_area_top(), regular_top),
               "A small logo movement while closing a menu must still collapse the toolbar")) return false;
    screen.Click(19, regular_top + 19);
  }
  stream->window().dispatch_pointer_press_event(slint::LogicalPosition({19, regular_top + 19}), slint::PointerEventButton::Left);
  stream->window().dispatch_pointer_move_event(slint::LogicalPosition({1240, regular_top + 19}));
  screen.Settle();
  stream->window().dispatch_pointer_release_event(slint::LogicalPosition({1240, regular_top + 19}), slint::PointerEventButton::Left);
  screen.Settle();
  screen.Click(1261, regular_top + 19);
  if (!Check(!stream->get_toolbar_strip_visible() && Near(stream->get_video_area_top(), regular_top),
             "Dragging must dock right and collapse from the same strip logo")) return false;
  screen.Click(1261, regular_top + 19);
  stream->set_fullscreen_enabled(true);
  screen.Settle();
  if (!Check(!stream->get_toolbar_strip_visible() && Near(stream->get_toolbar_strip_height(), 0),
             "Fullscreen must keep the existing overlay toolbar")) return false;
  stream->set_fullscreen_enabled(false);
  screen.Settle();
  if (!Check(stream->get_toolbar_strip_visible() && stream->get_toolbar_outside_image(),
             "Returning from fullscreen must restore the strip preference")) return false;
  stream->set_native_video_enabled(true);
  screen.Settle();
  if (!verify_frame()) return false;
  stream->set_native_video_enabled(false);
  stream->invoke_begin_control_drag(1261, -19);
  stream->invoke_move_control_drag(19, -19);
  stream->invoke_end_control_drag();
  screen.Settle();
  for (const auto width : {640.f, 820.f, 1280.f}) {
    stream->window().set_size(slint::LogicalSize({width, 400}));
    screen.Settle();
    screen.Click(249, regular_top + 19);
    if (!Check(stream->get_video_menu_open() && stream->get_video_area_height() >= 96
                   && Near(stream->get_video_area_top() + stream->get_video_area_height(), 400)
                   && frame_visible(),
               "Settings must scroll within a bounded strip after narrow resizes")) return false;
    if (!Check(screen.Black(536, int(stream->get_video_area_top()) + 4),
               "Scrollable settings must be clipped before the video viewport")) return false;
    if (width == 640.f) {
      stream->window().dispatch_pointer_scroll_event(slint::LogicalPosition({300, regular_top + 60}), 0, -1000);
      screen.Settle();
      screen.Click(512, stream->get_video_area_top() - 30);
      if (!Check(!stream->get_toolbar_outside_image() && !stream->get_video_menu_open(),
                 "The placement switch must remain reachable by scrolling a narrow panel")) return false;
      stream->set_toolbar_outside_image(true);
      screen.Settle();
    }
    screen.Click(width - 30, regular_top + 19);
  }
  stream->window().set_size(slint::LogicalSize({1280, 720}));
  screen.Settle();
  screen.Click(249, regular_top + 19);
  const float settings_bottom = stream->get_video_area_top();
  screen.Click(526, settings_bottom - 30);
  if (!Check(!stream->get_toolbar_outside_image() && !stream->get_toolbar_strip_visible()
                 && Near(stream->get_video_area_top(), regular_top),
             "The settings switch must revert to the regular toolbar placement")) return false;
  stream->invoke_begin_control_drag(19, 19);
  stream->invoke_move_control_drag(19, 199);
  stream->invoke_end_control_drag();
  stream->set_toolbar_outside_image(true);
  screen.Settle();
  stream->invoke_begin_control_drag(19, -19);
  stream->invoke_move_control_drag(1240, 150);
  stream->invoke_end_control_drag();
  stream->set_toolbar_outside_image(false);
  screen.Settle();
  if (!Check(stream->invoke_is_local_control_area(1261, 199)
                 && !stream->invoke_is_local_control_area(1261, 19),
             "Horizontal strip docking must preserve the regular toolbar's vertical position")) return false;
  auto secondary = crossdesk::ui::DisplayWindow::create();
  secondary->set_custom_titlebar(custom_titlebar);
  secondary->set_control_enabled(true);
  secondary->set_frame(stream->get_frame());
  secondary->window().set_size(slint::LogicalSize({640, 400}));
  secondary->show();
  auto& secondary_screen = *platform.adapter;
  secondary_screen.Settle();
  const float secondary_top = secondary->get_video_area_top();
  const float secondary_height = secondary->get_video_area_height();
  int secondary_presses = 0, secondary_releases = 0;
  secondary->on_pointer_input([&](auto, auto kind, float pointer_x, float pointer_y, bool) {
    if (kind == slint::PointerEventKind::Down) ++secondary_presses;
    if (kind == slint::PointerEventKind::Up) ++secondary_releases;
    remote_x = pointer_x;
    remote_y = pointer_y;
  });
  stream->set_toolbar_outside_image(true);
  stream->window().set_size(slint::LogicalSize({820, 400}));
  secondary_screen.Settle();
  secondary_screen.Click(320, secondary_top + secondary_height / 2);
  const auto secondary_point = crossdesk::MapVideoPoint(remote_x, remote_y,
      secondary->get_video_area_width(), secondary_height, 1920, 1080, 1);
  if (!Check(Near(secondary->get_video_area_top(), secondary_top)
                 && Near(secondary->get_video_area_height(), secondary_height)
                 && secondary_presses == 1 && secondary_releases == 1
                 && secondary_point && Near(secondary_point->x, 0.5f) && Near(secondary_point->y, 0.5f),
             "Main-window toolbar changes must preserve secondary-display geometry and pointer mapping")) return false;
  secondary->hide();
  stream->hide();
  return true;
}

bool VerifyPrivacyDialog(RenderTestPlatform& platform, bool custom_titlebar) {
  auto stream = crossdesk::ui::StreamWindow::create();
  auto& screen = *platform.adapter;
  stream->set_custom_titlebar(custom_titlebar);
  stream->window().set_size(slint::LogicalSize({640, 400}));
  auto& strings = stream->global<crossdesk::ui::StreamStrings>();
  strings.set_privacy_unlocked_title("Privacy unlocked");
  strings.set_privacy_unlocked_message("Lock the privacy screen again.");
  stream->set_stats_rows(std::make_shared<slint::VectorModel<crossdesk::ui::NetworkStatsRow>>(
      std::vector<crossdesk::ui::NetworkStatsRow>(8)));
  stream->set_toolbar_outside_image(true);
  stream->set_stats_visible(true);
  stream->set_privacy_can_lock(true);
  int dismissed = 0, locked = 0;
  stream->on_dismiss_privacy_unlock([&] { ++dismissed; });
  stream->on_lock_privacy([&] { ++locked; });
  stream->show();
  screen.Settle();
  const float content_top = stream->get_video_area_top();
  screen.Click(19, content_top + 19);
  if (!Check(Near(stream->get_video_area_height(), 96),
             "Stats must leave only the minimum video height for this test")) return false;
  stream->set_privacy_unlock_visible(true);
  screen.Settle();
  // With one-line labels, the 166px dialog centers in the 400px client
  // area below the titlebar. Its buttons are 42px from the dialog bottom.
  const float action_y = (400 + content_top + 166) / 2 - 42;
  screen.Click(358, action_y);
  screen.Click(474, action_y);
  stream->hide();
  return Check(dismissed == 1 && locked == 1,
               "Both privacy dialog buttons must remain clickable with the stats strip open");
}
}

int main() {
  auto platform = std::make_unique<RenderTestPlatform>();
  auto* backend = platform.get();
  slint::platform::set_platform(std::move(platform));
  const bool toolbar_passed = VerifyToolbar(*backend, false) && VerifyToolbar(*backend, true);
  const bool privacy_passed = VerifyPrivacyDialog(*backend, false) && VerifyPrivacyDialog(*backend, true);
  if (!toolbar_passed || !privacy_passed) return 1;
  std::cout << "Toolbar strip layout, menu, drag, fullscreen, resize and pointer checks passed\n";
}
