#include <iostream>
#include <vector>

#include <remote_action.h>

#include "captured_cursor_image.h"
#include "cursor_image.h"
#include "cursor_position.h"
#include "cursor_presentation.h"
#include "display_info.h"

namespace {

bool Expect(bool condition, const char* message) {
  if (condition) return true;
  std::cerr << message << '\n';
  return false;
}

}  // namespace

int main() {
  const std::vector<crossdesk::DisplayInfo> displays = {
      crossdesk::DisplayInfo("Test Display", 0, 0, 1920, 1080)};
  crossdesk::CursorState normalized_cursor{};
  bool ok = Expect(
      crossdesk::NormalizeCursorPosition(960.0, 540.0, displays, 0,
                                         &normalized_cursor) &&
          normalized_cursor.position_valid &&
          normalized_cursor.x == 0.5f && normalized_cursor.y == 0.5f,
      "cursor position should use continuous display extents");
  crossdesk::CursorImageCache<int> images;
  for (int id = 1; id <= 64; ++id) images.Insert(id, id);
  ok &= Expect(images.Touch(1), "the existing cursor image should be reusable");
  images.Insert(65, 65);
  ok &= Expect(images.Find(1) && !images.Find(2) && images.Find(65),
               "eviction must follow wire reference order");
  images.Clear();
  ok &= Expect(!images.Find(1) && !images.Find(65),
               "a new connection must start with an empty cursor cache");
  ok &= Expect(crossdesk::StraightCursorChannel(64, 128) == 128 &&
                   crossdesk::StraightCursorChannel(32, 128) == 64 &&
                   crossdesk::StraightCursorChannel(255, 0) == 0,
               "premultiplied cursor channels must convert to straight RGBA");

  using Mode = crossdesk::CursorRenderMode;
  using Shape = crossdesk::RemoteCursorShape;
  using Reason = crossdesk::CursorHiddenReason;
  using Platform = crossdesk::HostPlatform;
  using Presentation = crossdesk::CursorPresentation;
  normalized_cursor.visible = true;
  normalized_cursor.render_mode = Mode::embedded;
  ok &= Expect(Presentation::SuppressCursor(normalized_cursor, Shape::default_cursor),
               "embedded must suppress the local pointer even with an arrow selected");

  normalized_cursor.visible = false;
  normalized_cursor.render_mode = Mode::hidden;
  normalized_cursor.hidden_reason = Reason::no_pointing_device;
  Presentation windows;
  windows.Observe(normalized_cursor, 100);
  ok &= Expect(Presentation::SuppressCursor(normalized_cursor, windows.Resolve(100, Platform::Windows)),
               "Windows without a pointing device should wait for input before showing a fallback");
  windows.NoteInput(200);
  const auto windows_shape = windows.Resolve(200, Platform::Windows);
  ok &= Expect(windows_shape == Shape::default_cursor &&
                   !Presentation::SuppressCursor(normalized_cursor, windows_shape),
               "Windows without a pointing device must show its fallback arrow during input");

  normalized_cursor.render_mode = Mode::separate;
  normalized_cursor.visible = true;
  normalized_cursor.shape = Shape::default_cursor;
  Presentation mac;
  mac.Observe(normalized_cursor, 100);
  normalized_cursor.render_mode = Mode::hidden;
  normalized_cursor.visible = false;
  normalized_cursor.hidden_reason = Reason::system_hidden;
  mac.Observe(normalized_cursor, 200);
  const auto mac_shape = mac.Resolve(200, Platform::MacOS);
  ok &= Expect(mac_shape == Shape::default_cursor &&
                   !Presentation::SuppressCursor(normalized_cursor, mac_shape),
               "macOS hiding its cursor after typing must retain its local locator");
  return ok ? 0 : 1;
}
