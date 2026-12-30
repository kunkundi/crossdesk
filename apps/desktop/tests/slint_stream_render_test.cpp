#include "crossdesk_ui.h"
#include "ui/model_update.h"

#include <slint-platform.h>

#include <chrono>
#include <cmath>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

namespace {
// Match the retained software buffer used by the Harmony desktop adapter.
// A full window snapshot would conceal missing damage/redraw notifications.
class TestWindow : public slint::platform::WindowAdapter {
 public:
  slint::platform::SoftwareRenderer software{
      slint::platform::SoftwareRenderer::RepaintBufferType::ReusedBuffer};
  std::vector<slint::Rgb8Pixel> pixels = std::vector<slint::Rgb8Pixel>(1280 * 720);
  bool dirty = true;
  slint::PhysicalSize size() override { return slint::PhysicalSize({1280, 720}); }
  slint::platform::AbstractRenderer& renderer() override { return software; }
  void request_redraw() override { dirty = true; }
  void Render() {
    if (!dirty && !window().has_active_animations()) return;
    dirty = false;
    software.render(pixels, 1280);
  }
};

class TestPlatform : public slint::platform::Platform {
 public:
  TestWindow* adapter = nullptr;
  std::unique_ptr<slint::platform::WindowAdapter> create_window_adapter() override {
    auto result = std::make_unique<TestWindow>();
    adapter = result.get();
    return result;
  }
};

// Exercise the Windows 10 caption even on hosts with native caption buttons.
bool VerifyWindowsCaption(TestPlatform& backend) {
  auto stream = crossdesk::ui::StreamWindow::create();
  auto& window = stream->window();
  stream->set_windows_titlebar(true);
  stream->set_displays(std::make_shared<slint::VectorModel<slint::SharedString>>(
      std::vector{slint::SharedString("Display 1"), slint::SharedString("Display 2")}));
  window.dispatch_resize_event(slint::LogicalSize({1280, 720}));
  stream->show();
  std::vector<std::string> actions;
  stream->on_minimize_stream_window([&] { actions.emplace_back("minimize"); });
  stream->on_toggle_maximize_stream_window([&] { actions.emplace_back("toggle"); });
  stream->on_close_stream_window([&] { actions.emplace_back("close"); });
  for (bool maximized : {false, true}) {
    const float height = maximized ? 23.f : 31.f;
    stream->set_window_maximized(maximized);
    stream->set_windows_caption_height(height);
    backend.adapter->Render();
    if (stream->get_video_area_top() != height) {
      std::cerr << "Video starts at " << stream->get_video_area_top() << " instead of " << height << '\n';
      return false;
    }
    const float width = stream->get_windows_buttons_width() / 3;
    for (int i = 0; i < 3; ++i) {
      const float x = 1280 - (2.5f - i) * width;
      const int offset = int(height / 2) * 1280 + int(x);
      // All three icons cross the centerline. Green also distinguishes a
      // white glyph from the red Close button after a pointer click.
      const auto& pixels = backend.adapter->pixels;
      bool visible = false;
      for (int dx = -5; dx <= 5; ++dx)
        visible |= std::abs(pixels[offset + dx].g - pixels[offset - 10].g) > 64;
      if (!visible) {
        std::cerr << "Missing caption glyph " << i << " at height " << height << '\n';
        return false;
      }
      const slint::LogicalPosition center({x, height / 2});
      window.dispatch_pointer_press_event(center, slint::PointerEventButton::Left);
      window.dispatch_pointer_release_event(center, slint::PointerEventButton::Left);
    }
    if (actions != std::vector<std::string>{"minimize", "toggle", "close"}) {
      std::cerr << "Unexpected caption actions at height " << height << '\n';
      return false;
    }
    actions.clear();
  }
  stream->set_fullscreen_enabled(true);
  const bool hidden = stream->get_video_area_top() == 0 && stream->get_windows_tabs_width() == 0;
  if (!hidden) std::cerr << "Fullscreen caption must not occupy space\n";
  stream->hide();
  return hidden;
}

// The source keeps the grab while the application routes the drag to another display.
bool VerifyOutsideDrag(const auto& source, float outside_x) {
  using Button = slint::PointerEventButton;
  using Kind = slint::PointerEventKind;
  using Event = std::tuple<Button, Kind, float>;
  std::vector<Event> events;
  auto& window = source->window();
  const slint::LogicalPosition start({640, 360}), outside({outside_x, 360});
  window.dispatch_pointer_move_event(start);
  source->on_pointer_input([&](Button button, Kind kind, float x, float, auto...) {
    events.emplace_back(button, kind, x);
  });
  window.dispatch_pointer_press_event(start, Button::Left);
  window.dispatch_pointer_move_event(outside);
  window.dispatch_pointer_release_event(outside, Button::Left);
  source->on_pointer_input([](auto...) {});
  return events == std::vector<Event>{{Button::Left, Kind::Down, 640},
                                      {Button::Other, Kind::Move, outside_x},
                                      {Button::Left, Kind::Up, outside_x}};
}
}  // namespace

int main() {
  auto platform = std::make_unique<TestPlatform>();
  auto* backend = platform.get();
  slint::platform::set_platform(std::move(platform));
  if (!VerifyWindowsCaption(*backend)) {
    std::cerr << "Windows caption buttons and video must follow the current caption height\n";
    return 1;
  }
  auto stream = crossdesk::ui::StreamWindow::create();
  auto& adapter = *backend->adapter;
  stream->window().dispatch_resize_event(slint::LogicalSize({1280, 720}));
  stream->show();
  stream->set_privacy_visible(true);
  auto rows = std::make_shared<slint::VectorModel<crossdesk::ui::NetworkStatsRow>>();
  stream->set_stats_rows(rows);
  std::vector<crossdesk::ui::NetworkStatsRow> stats(4);
  unsigned samples = 0;
  bool stats_visible = false;
  stream->on_toggle_stats([&] { stats_visible = !stats_visible; });
  // Synchronize inside a Slint timer, exactly as GuiApplication does. Updating
  // before update_timers_and_animations would use the previous animation tick.
  slint::Timer sync;
  sync.start(slint::TimerMode::Repeated, std::chrono::milliseconds(16), [&] {
    stream->set_stats_visible(stats_visible);
    // Keep values changing while the panel animates, as during a live session.
    stats[0].inbound = slint::SharedString(std::to_string(++samples) + " kbps");
    crossdesk::ui::UpdateModelRows(*rows, stats);
  });
  const auto tick = [&] {
    slint::platform::update_timers_and_animations();
    adapter.Render();
  };
  const auto settle = [&](int frames = 12) {
    for (int i = 0; i < frames; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(16));
      tick();
    }
  };
  settle();
  const float top = stream->get_video_area_top();
  // The initial control is only the logo. Wait for the toolbar reveal before
  // clicking network status, just as a user does in a new session.
  const slint::LogicalPosition logo({19, top + 19});
  stream->window().dispatch_pointer_move_event(logo);
  stream->window().dispatch_pointer_press_event(logo, slint::PointerEventButton::Left);
  stream->window().dispatch_pointer_release_event(logo, slint::PointerEventButton::Left);
  settle(20);
  for (bool dock_right : {false, true}) {
    if (dock_right) {
      stream->invoke_begin_control_drag(5, 20);
      stream->invoke_move_control_drag(1275, 20);
      stream->invoke_end_control_drag();
      settle();
    }
    // With privacy and key mapping visible, the toolbar is 376 px.
    // Its logo moves to the trailing edge when docked on the right.
    const int control_x = dock_right ? int(stream->get_video_area_width()) - 376 : 0;
    const slint::LogicalPosition button({float(control_x + (dock_right ? 246 : 282)), top + 19});
    stream->window().dispatch_pointer_move_event(button);
    settle(35); // Include the tooltip that appears before the click.
    for (bool expanded : {true, false, true, false}) {
      stream->window().dispatch_pointer_press_event(button, slint::PointerEventButton::Left);
      stream->window().dispatch_pointer_release_event(button, slint::PointerEventButton::Left);
      settle(); // No pointer movement: animation must finish on its own.
      if (stats_visible != expanded) {
        std::cerr << "Network status button did not toggle the panel; dock_right="
                  << dock_right << '\n';
        return 1;
      }
      for (int y : {65, 195}) {
        const auto pixel = adapter.pixels[(int(top) + y) * 1280 + control_x + 4];
        const bool painted = pixel.r >= 240 && pixel.g >= 240 && pixel.b >= 240;
        const bool cleared = pixel.r == 0 && pixel.g == 0 && pixel.b == 0;
        if (expanded ? !painted : !cleared) {
          std::cerr << "Stats must fully " << (expanded ? "expand" : "collapse")
                    << " without pointer movement; dock_right=" << dock_right
                    << ", y=" << y << ", pixel=" << int(pixel.r) << ','
                    << int(pixel.g) << ',' << int(pixel.b) << '\n';
          return 1;
        }
        if (stream->invoke_is_local_control_area(control_x + 4, y) != expanded) {
          std::cerr << "Stats input area must match the rendered panel\n";
          return 1;
        }
      }
    }
  }
  // A 4:3 source in the 16:9 window produces pillarboxes.
  stream->set_has_frame(true);
  stream->set_remote_cursor_active(true);
  stream->set_remote_cursor_frame_width(1920);
  stream->set_remote_cursor_frame_height(1440);
  constexpr float scale = 21.f / 32.f;
  stream->set_remote_cursor_bitmap_scale(scale);
  stream->set_remote_cursor_image_width(32);
  stream->set_remote_cursor_image_height(32);
  stream->set_remote_cursor_hotspot_x(12);
  stream->set_remote_cursor_hotspot_y(8);
  slint::SharedPixelBuffer<slint::Rgba8Pixel> cursor_pixels(32, 32);
  for (auto& pixel : cursor_pixels) pixel = {255, 0, 0, 255};
  stream->set_remote_cursor_image(slint::Image(std::move(cursor_pixels)));
  stream->set_remote_cursor_use_bitmap(true);
  const auto red = [&](int x, int y) {
    const auto pixel = adapter.pixels[(int(top) + y) * 1280 + x];
    return pixel.r == 255 && pixel.g == 0 && pixel.b == 0;
  };
  stream->window().dispatch_pointer_move_event(slint::LogicalPosition({640, top + 320}));
  tick();
  if (std::abs(stream->get_remote_cursor_draw_x() - (640 - 12 * scale)) > 0.01f ||
      std::abs(stream->get_remote_cursor_draw_y() - (320 - 8 * scale)) > 0.01f ||
      std::abs(stream->get_remote_cursor_draw_width() - 32 * scale) > 0.01f ||
      !red(640, 320)) {
    std::cerr << "Remote bitmap must align its scaled hotspot with the pointer\n";
    return 1;
  }
  stream->set_remote_cursor_frame_width(3840);
  stream->set_remote_cursor_frame_height(2880);
  tick();
  if (std::abs(stream->get_remote_cursor_draw_width() - 32 * scale) > 0.01f) {
    std::cerr << "Changing stream resolution must preserve the on-screen cursor size\n";
    return 1;
  }
  const slint::LogicalPosition first({640, top + 320});
  const slint::LogicalPosition dragged({700, top + 350});
  stream->window().dispatch_pointer_press_event(first, slint::PointerEventButton::Left);
  stream->window().dispatch_pointer_move_event(dragged);
  tick();
  if (!red(700, 350) || red(640, 320)) {
    std::cerr << "Remote bitmap must track the pointer throughout a captured drag\n";
    return 1;
  }
  stream->window().dispatch_pointer_release_event(dragged, slint::PointerEventButton::Left);
  stream->set_use_remote_cursor(false);
  tick();
  if (red(700, 350)) {
    std::cerr << "Disabling the setting must clear the displayed bitmap immediately\n";
    return 1;
  }
  stream->set_use_remote_cursor(true);
  tick();
  if (!red(700, 350)) {
    std::cerr << "Re-enabling the setting must restore the bitmap without a pointer move\n";
    return 1;
  }
  stream->set_remote_cursor_suppressed(true);
  tick();
  if (red(700, 350)) {
    std::cerr << "An embedded/hidden remote cursor must suppress a cached bitmap\n";
    return 1;
  }
  stream->set_remote_cursor_suppressed(false);
  stream->window().dispatch_pointer_move_event(slint::LogicalPosition({60, top + 320}));
  tick();
  if (red(60, 320) || red(700, 350)) {
    std::cerr << "Remote cursor must clear when the pointer leaves the contained frame\n";
    return 1;
  }
  // Exercise native-mode arbitration with the same retained software buffer.
  stream->set_native_cursor_supported(true);
  stream->window().dispatch_pointer_move_event(dragged);
  tick();
  if (!stream->get_native_cursor_wants_bitmap() || red(700, 350)) {
    std::cerr << "Normal remote control must request a native cursor without a software duplicate\n";
    return 1;
  }
  stream->set_native_cursor_active(true);
  stream->set_window_active(false);
  tick();
  if (stream->get_native_cursor_wants_bitmap() || stream->get_native_cursor_wants_transparent() ||
      red(700, 350)) {
    std::cerr << "Focus loss must release cursor ownership and clear the overlay\n";
    return 1;
  }
  stream->set_native_cursor_active(false);
  stream->set_window_active(true);
  tick();
  if (!stream->get_native_cursor_wants_bitmap() || red(700, 350)) {
    std::cerr << "Returning to the video must reacquire only the native cursor\n";
    return 1;
  }

  auto& adjusted = stream->global<crossdesk::ui::RemoteCursor>();
  adjusted.set_adjusted_x(720);
  adjusted.set_adjusted_y(350);
  tick();
  if (red(720, 350)) {
    std::cerr << "Software cursor must wait for the transparent native cursor\n";
    return 1;
  }
  stream->set_native_cursor_transparent(true);
  tick();
  if (stream->get_native_cursor_wants_bitmap() || !stream->get_native_cursor_wants_transparent() ||
      !red(720, 350) || red(700, 350)) {
    std::cerr << "Adjusted control needs one overlay at the virtual hotspot and a transparent local cursor\n";
    return 1;
  }
  stream->set_use_remote_cursor(false);
  tick();
  const auto arrow = adapter.pixels[(int(top) + 355) * 1280 + 723];
  const auto unadjusted = adapter.pixels[(int(top) + 355) * 1280 + 703];
  if (stream->get_native_cursor_wants_bitmap() || !stream->get_native_cursor_wants_transparent() ||
      red(720, 350) || arrow.r != 32 || arrow.g != 32 || arrow.b != 32 ||
      unadjusted.r != 0 || unadjusted.g != 0 || unadjusted.b != 0) {
    std::cerr << "Disabling the remote cursor must keep a local arrow at the adjusted hotspot\n";
    return 1;
  }
  stream->window().dispatch_pointer_move_event(slint::LogicalPosition({60, top + 350}));
  tick();
  const auto bounds = stream->get_remote_cursor_frame();
  if (!stream->get_native_cursor_wants_transparent() || bounds.x != 0 ||
      bounds.width != stream->get_video_area_width()) {
    std::cerr << "A hotspot inside the frame must keep the adjusted cursor when the native pointer crosses a black bar\n";
    return 1;
  }
  stream->window().dispatch_pointer_move_event(dragged);
  stream->set_use_remote_cursor(true);
  stream->set_native_cursor_transparent(false);
  stream->set_sensitivity_capture_active(true);
  stream->window().dispatch_pointer_move_event(slint::LogicalPosition({60, top + 350}));
  tick();
  if (stream->get_native_cursor_wants_bitmap() || stream->get_native_cursor_wants_transparent() ||
      !red(720, 350)) {
    std::cerr << "Relative capture must draw its bitmap at the virtual hotspot independently of native hover\n";
    return 1;
  }
  unsigned captured_presses = 0;
  stream->on_pointer_input([&](slint::PointerEventButton, slint::PointerEventKind kind, float, float) {
    if (kind == slint::PointerEventKind::Down) ++captured_presses;
  });
  const slint::LogicalPosition toolbar({1270, top + 19});
  stream->window().dispatch_pointer_press_event(toolbar, slint::PointerEventButton::Left);
  stream->window().dispatch_pointer_release_event(toolbar, slint::PointerEventButton::Left);
  tick();
  if (captured_presses != 1 || !red(720, 350)) {
    std::cerr << "The captured pointer must take clicks even when the physical pointer is over the toolbar\n";
    return 1;
  }
  stream->set_use_remote_cursor(false);
  tick();
  if (red(720, 350) || adapter.pixels[(int(top) + 355) * 1280 + 723].r != 32) {
    std::cerr << "Relative capture must draw the local arrow when remote cursors are disabled\n";
    return 1;
  }
  stream->set_sensitivity_capture_active(false);
  stream->set_use_remote_cursor(true);
  stream->window().dispatch_pointer_move_event(dragged);
  stream->set_native_cursor_transparent(true);
  stream->set_native_cursor_active(true);
  tick();
  if (red(720, 350)) {
    std::cerr << "A native bitmap and a software overlay must never be drawn together\n";
    return 1;
  }
  stream->set_native_cursor_active(false);
  adjusted.invoke_reset();
  stream->set_native_cursor_transparent(false);
  stream->set_remote_cursor_suppressed(true);
  tick();
  if (stream->get_native_cursor_wants_bitmap() || !stream->get_native_cursor_wants_transparent() ||
      red(700, 350)) {
    std::cerr << "An embedded cursor must request a transparent native cursor without an overlay\n";
    return 1;
  }
  stream->window().dispatch_pointer_move_event(slint::LogicalPosition({60, top + 320}));
  tick();
  if (stream->get_native_cursor_wants_bitmap() || stream->get_native_cursor_wants_transparent()) {
    std::cerr << "The video black bars must remain under system cursor control\n";
    return 1;
  }
  // Dividing then multiplying the width in float rounds up for this ratio.
  stream->set_remote_cursor_frame_width(1058);
  stream->set_remote_cursor_frame_height(500);
  const auto full_width = stream->get_video_frame();
  if (full_width.x != 0 || full_width.width != stream->get_video_area_width()) {
    std::cerr << "Aspect-ratio rounding must keep the left cursor edge inside the video surface\n";
    return 1;
  }
  auto detached = crossdesk::ui::DisplayWindow::create();
  detached->window().dispatch_resize_event(slint::LogicalSize({1280, 720}));
  detached->set_frame(slint::Image(slint::SharedPixelBuffer<slint::Rgba8Pixel>(144, 256)));
  detached->set_control_enabled(true);
  detached->set_owns_pointer(true);
  detached->set_suppress_local_cursor(true);
  detached->show();
  detached->set_fullscreen_enabled(true);
  if (!detached->invoke_is_local_control_area(640, 16) ||
      detached->invoke_is_local_control_area(64, 16) ||
      detached->invoke_is_local_control_area(640, 32)) {
    std::cerr << "Only the fullscreen exit panel should block a drag over the detached video\n";
    return 1;
  }
  detached->set_fullscreen_enabled(false);
  if (detached->invoke_is_local_control_area(640, 16)) {
    std::cerr << "The hidden exit panel must not block a windowed display\n";
    return 1;
  }
  if (!VerifyOutsideDrag(stream, 1400) || !VerifyOutsideDrag(detached, -120)) {
    std::cerr << "Both display windows must forward the captured move and one release outside their bounds\n";
    return 1;
  }
  const auto move = [&](float x, float y) {
    detached->window().dispatch_pointer_move_event(slint::LogicalPosition({x, y}));
    return detached->get_local_cursor_hidden();
  };
  if (!move(640, 360) || move(50, 360) || move(1250, 360)) {
    std::cerr << "A detached portrait stream must hide the local cursor only over its picture\n";
    return 1;
  }
  move(640, 360);
  detached->set_status("Waiting");
  if (detached->get_local_cursor_hidden()) return 1;
  detached->set_status("");
  detached->set_control_enabled(false);
  if (detached->get_local_cursor_hidden()) return 1;
  detached->set_control_enabled(true);
  detached->set_suppress_local_cursor(false);
  if (detached->get_local_cursor_hidden()) return 1;
  // A separate bitmap follows the local hotspot immediately, including when
  // the video stays static.
  detached->set_remote_cursor_image(stream->get_remote_cursor_image());
  detached->set_remote_cursor_hotspot_x(8);
  detached->set_remote_cursor_hotspot_y(8);
  detached->set_remote_cursor_bitmap_scale(scale);
  auto& display_adapter = *backend->adapter;
  const auto display_red = [&](int x, int y) {
    const auto pixel = display_adapter.pixels[y * 1280 + x];
    return pixel.r == 255 && pixel.g == 0 && pixel.b == 0;
  };
  move(640, 360);
  display_adapter.Render();
  if (!detached->get_native_cursor_wants_bitmap() || !display_red(636, 356) || display_red(631, 351)) {
    std::cerr << "The detached cursor bitmap must use its scaled hotspot\n";
    return 1;
  }
  move(690, 360);
  display_adapter.Render();
  if (!display_red(686, 356) || display_red(636, 356)) return 1;
  detached->set_native_cursor_active(true);
  display_adapter.Render();
  if (display_red(686, 356)) return 1;
  detached->set_native_cursor_active(false);
  detached->set_control_enabled(false);
  auto position = detached->get_host_cursor();
  position.valid = true;
  position.x = position.y = 0.25f;
  detached->set_host_cursor(position);
  display_adapter.Render();
  if (detached->get_local_cursor_hidden() || !display_red(538, 180) || display_red(686, 356)) {
    std::cerr << "A view-only detached window must draw the host position without capturing input\n";
    return 1;
  }
  position.valid = false;
  detached->set_host_cursor(position);
  display_adapter.Render();
  if (display_red(538, 180)) return 1;
  // Merging a screen routes its reported position to the main window. The
  // same bitmap must be visible there even when mouse input is disabled.
  stream->set_mouse_control_enabled(false);
  stream->set_remote_cursor_suppressed(false);
  stream->set_remote_cursor_frame_width(144);
  stream->set_remote_cursor_frame_height(256);
  position.valid = true;
  position.x = position.y = 0.5f;
  stream->set_host_cursor(position);
  tick();
  const auto merged_frame = stream->get_video_frame();
  const int mx = int(merged_frame.x + merged_frame.width / 2);
  const int my = int(merged_frame.y + merged_frame.height / 2);
  if (!red(mx, my)) return 1;
  position.valid = false;
  stream->set_host_cursor(position);
  tick();
  if (red(mx, my)) return 1;
  std::cout << "Stream stats and cursor retained-buffer rendering passed.\n";
}
