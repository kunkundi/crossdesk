#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

#ifdef _WIN32
#include "../src/platform/windows/input/mouse/touch_input.h"
#endif

namespace {

std::filesystem::path FindRepoRoot() {
  std::filesystem::path current = std::filesystem::current_path();
  while (!current.empty()) {
    if (std::filesystem::exists(current / "xmake.lua") &&
        std::filesystem::exists(
            current /
            "apps/desktop/src/platform/windows/input/mouse/mouse_controller.cpp")) {
      return current;
    }
    current = current.parent_path();
  }
  return {};
}

std::string ReadFile(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    return {};
  }

  std::ostringstream stream;
  stream << file.rdbuf();
  return stream.str();
}

bool ExpectContains(const char* name, const std::string& value,
                    const std::string& expected) {
  if (value.find(expected) != std::string::npos) {
    return true;
  }

  std::cerr << name << " missing expected text: " << expected << "\n";
  return false;
}

#ifdef _WIN32
bool TestNativeTouch() {
  bool ok = true;
  auto expect = [&](bool condition, const char* message) {
    if (!condition) {
      std::cerr << "native touch: " << message << "\n";
      ok = false;
    }
  };

  POINTER_TOUCH_INFO touch{};
  touch.pointerInfo.ptPixelLocation = {110, 60};
  touch.pointerInfo.pointerFlags = POINTER_FLAG_DOWN | POINTER_FLAG_INCONTACT;
  crossdesk::SetTouchContactArea(touch, 8);
  expect(touch.touchMask == (TOUCH_MASK_CONTACTAREA | TOUCH_MASK_ORIENTATION |
                             TOUCH_MASK_PRESSURE) &&
             touch.orientation == 90 && touch.pressure == 512,
         "missing contact properties");
  expect(touch.rcContact.left == 102 && touch.rcContact.right == 118 &&
             touch.rcContact.top == 52 && touch.rcContact.bottom == 68,
         "contact area must be centered on the final point");

  touch.pointerInfo.ptPixelLocation = {20, 25};
  touch.pointerInfo.pointerFlags = POINTER_FLAG_UP;
  crossdesk::SetTouchContactArea(touch, 5);
  expect(touch.pressure == 0 && touch.rcContact.left == 15 && touch.rcContact.top == 20,
         "lift must use the new coordinates with no pressure");
  touch.pointerInfo.pointerFlags = POINTER_FLAG_UPDATE | POINTER_FLAG_INCONTACT;
  crossdesk::SetTouchContactArea(touch, 5);
  expect(touch.pressure == 512, "final drag update must restore pressure");
  touch.pointerInfo.pointerFlags = POINTER_FLAG_UP | POINTER_FLAG_CANCELED;
  crossdesk::SetTouchContactArea(touch, 5);
  expect(touch.pressure == 0, "cancel must clear pressure");

  auto snap = [](LONG icon, LONG last, POINT point) {
    return crossdesk::ShouldSnapDesktopTap(icon, last, point, {-200, 300}, {16, 18});
  };
  expect(snap(3, 3, {-150, 310}), "same icon must tolerate a wider double-tap");
  expect(snap(0, 3, {-184, 282}), "nearby background should snap");
  expect(!snap(0, 3, {-183, 300}) && !snap(0, 3, {-200, 319}),
         "distant background must stay precise");
  expect(!snap(4, 3, {-199, 301}), "a different icon must keep its own tap");
  expect(!snap(-1, 3, {-199, 301}) && !snap(0, 0, {-199, 301}),
         "missing hit data must not create an icon tap");

  using crossdesk::TouchDragStart;
  auto drag = [](POINT point, int ms) {
    return crossdesk::ClassifyTouchDrag(point, {100, 100}, crossdesk::TouchContactRadius(48),
                                         std::chrono::milliseconds(ms));
  };
  expect(drag({100, 100}, 2000) == TouchDragStart::pending,
         "a stationary long tap must not turn into a drag");
  expect(drag({115, 100}, 90) == TouchDragStart::pending &&
             drag({112, 91}, 800) == TouchDragStart::pending,
         "finger jitter must not consume a later long-press drag");
  expect(drag({116, 100}, 80) == TouchDragStart::direct,
         "immediate motion must keep its native stream");
  expect(drag({115, 104}, 650) == TouchDragStart::after_hold,
         "diagonal movement must start the drag before a right-button event");
  expect(drag({84, 100}, 350) == TouchDragStart::after_hold &&
             drag({100, 136}, 2300) == TouchDragStart::after_hold,
         "a held finger moving past the contact must start a normal drag");
  expect(crossdesk::IsMouseDragControl(L"SysListView32") &&
             crossdesk::IsMouseDragControl(L"SysTreeView32"),
         "Windows list and tree controls need held-drag handling");
  expect(!crossdesk::IsMouseDragControl(L"Chrome_RenderWidgetHostHWND") &&
             !crossdesk::IsMouseDragControl(L"DrawingCanvas") &&
             !crossdesk::IsMouseDragControl(L"Button"),
         "never split a held touch on a web page, drawing surface or button");
  return ok;
}
#endif

}  // namespace

int main() {
  const std::filesystem::path repo_root = FindRepoRoot();
  if (repo_root.empty()) {
    std::cerr << "failed to locate repository root\n";
    return 1;
  }

  const std::string mouse_controller = ReadFile(
      repo_root / "apps/desktop/src/platform/windows/input/mouse/mouse_controller.cpp");

  bool ok = true;
  ok &= ExpectContains("mouse_controller.cpp", mouse_controller,
                       "INPUT ip = {0};");
  ok &= ExpectContains("mouse_controller.cpp", mouse_controller,
                       "SendInput failed for mouse");
  ok &= ExpectContains("mouse_controller.cpp", mouse_controller,
                       "SetTouchContactArea(");
#ifdef _WIN32
  ok &= TestNativeTouch();
#endif
  return ok ? 0 : 1;
}
