#include "crossdesk_ui.h"
#include "assets/fonts/fa_solid_900.h"
#include "slint_render_test_platform.h"
#include "ui/model_update.h"

#include <chrono>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {
bool VerifyNetworkBar(RenderTestPlatform& platform) {
  auto stream = crossdesk::ui::StreamWindow::create();
  if (stream->window().window_handle().register_font_from_data(fa_solid_900_ttf, fa_solid_900_ttf_len)) {
    std::cerr << "Could not register the network indicator font\n";
    return false;
  }
  auto& screen = *platform.adapter;
  stream->set_custom_titlebar(true);
  stream->window().set_size(slint::LogicalSize({640, 392}));
  stream->set_stats_bar_visible(true);
  stream->show();
  screen.Settle();
  const auto bottom_pixels = [&] {
    return screen.Region(0, screen.extent.height - 80, screen.extent.width, 80);
  };
  const auto check_redraw = [&](auto update, const char* field) {
    const auto before = bottom_pixels();
    update();
    screen.Settle(2);
    if (bottom_pixels() != before) return true;
    std::cerr << "Network bar did not redraw " << field << " at minimum window width\n";
    return false;
  };
  if (!check_redraw([&] { stream->set_stats_connection_mode("P2P"); }, "connection mode") ||
      !check_redraw([&] { stream->set_stats_connection_latency("34 ms"); }, "latency") ||
      !check_redraw([&] { stream->set_stats_inbound_bitrate("8 Mbps"); }, "bitrate") ||
      !check_redraw([&] { stream->set_stats_inbound_loss("2.5%"); }, "loss") ||
      !check_redraw([&] { stream->set_stats_resolution("1920x1080"); }, "resolution") ||
      !check_redraw([&] { stream->set_stats_fps("60"); }, "frame rate") ||
      !check_redraw([&] { stream->set_stats_network_severity(2); }, "network warning") ||
      !check_redraw([&] { stream->set_stats_network_severity(3); }, "poor network quality") ||
      !check_redraw([&] { stream->set_stats_network_severity(0); }, "unknown network quality")) return false;

  int presses = 0, releases = 0, scrolls = 0;
  stream->on_pointer_input([&](auto, slint::PointerEventKind kind, float, float) {
    if (kind == slint::PointerEventKind::Down) ++presses;
    if (kind == slint::PointerEventKind::Up) ++releases;
  });
  stream->on_scroll_input([&](float, float, float, float) { ++scrolls; });
  for (bool fullscreen : {false, true}) {
    stream->set_fullscreen_enabled(fullscreen);
    if (fullscreen) stream->window().set_size(slint::LogicalSize({1280, 720}));
    screen.Settle();
    const float icon_x = stream->get_video_area_width() - 24;
    const float body_x = icon_x - 72;
    const float video_y = stream->get_video_area_height() - 24;
    const float window_y = stream->get_video_area_top() + video_y;
    if (!stream->invoke_is_local_control_area(body_x, video_y) ||
        !stream->invoke_is_local_control_area(icon_x, video_y)) {
      std::cerr << "Expanded network bar is outside its local input area\n";
      return false;
    }
    stream->set_stats_visible(true);
    stream->window().dispatch_pointer_scroll_event(slint::LogicalPosition({body_x, window_y}), 0, 120);
    screen.Click(body_x, window_y);
    if (!stream->get_stats_bar_collapsed() || !stream->get_stats_visible() ||
        stream->invoke_is_local_control_area(body_x, video_y) ||
        !stream->invoke_is_local_control_area(icon_x, video_y) ||
        !screen.Black(int(body_x), int(window_y)) || presses || releases || scrolls) {
      std::cerr << "Collapsing the network bar must clear its pixels and release its input area\n";
      return false;
    }
    // The former bar body is now remote video. The icon still owns its click.
    screen.Click(body_x, window_y);
    screen.Click(icon_x, window_y);
    if (stream->get_stats_bar_collapsed() || !stream->get_stats_visible() ||
        !stream->invoke_is_local_control_area(body_x, video_y) ||
        presses != 1 || releases != 1 || scrolls != 0) {
      std::cerr << "Restoring the network bar must consume only the icon's click\n";
      return false;
    }
    presses = releases = 0;
    stream->set_stats_visible(false);
  }
  stream->set_stats_bar_visible(false);
  screen.Settle(2);
  const int x = int(stream->get_video_area_width()) - 24;
  const int y = int(stream->get_video_area_height()) - 24;
  if (stream->invoke_is_local_control_area(x, y) || !screen.Black(x, y + int(stream->get_video_area_top()))) {
    std::cerr << "Hiding the network bar must clear its pixels and input area\n";
    return false;
  }
  stream->set_stats_bar_visible(true);
  stream->invoke_begin_control_drag(19, 19);
  stream->invoke_move_control_drag(stream->get_video_area_width(), stream->get_video_area_height());
  stream->invoke_end_control_drag();
  screen.Settle();
  // The 38px toolbar now occupies the lower-right corner. The bar moves
  // above it, with both its pixels and its local hit area following.
  screen.Click(x - 72, stream->get_video_area_top() + y - 38);
  if (!stream->get_stats_bar_collapsed() || presses || releases) {
    std::cerr << "The docked toolbar must leave the network bar reachable\n";
    return false;
  }
  return true;
}
}  // namespace

int main() {
  auto platform = std::make_unique<RenderTestPlatform>();
  auto* backend = platform.get();
  slint::platform::set_platform(std::move(platform));
  if (!VerifyNetworkBar(*backend)) return 1;
  auto stream = crossdesk::ui::StreamWindow::create();
  auto& adapter = *backend->adapter;
  stream->window().dispatch_resize_event(slint::LogicalSize({1280, 720}));
  stream->show();
  stream->set_secure_attention_supported(false);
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
    // With privacy visible and no Windows shortcuts, the toolbar is 344 px.
    // Its logo moves to the trailing edge when docked on the right.
    const int control_x = dock_right ? int(stream->get_video_area_width()) - 344 : 0;
    const slint::LogicalPosition button({float(control_x + (dock_right ? 214 : 250)), top + 19});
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
  std::cout << "Stream stats retained-buffer rendering passed.\n";
}
