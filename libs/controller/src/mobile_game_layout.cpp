#include "mobile_game_layout.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <vector>

namespace crossdesk::mobile_controller {
namespace {
using json = nlohmann::json;
constexpr int kProfileLimit = 12;
using Position = std::array<int, 2>;  // Thousandths of the available travel.
using Button =
    std::array<int, 3>;  // Binding, horizontal and vertical position.
struct Profile {
  std::string name;
  std::array<int, 4> dirs = {'W', 'A', 'S', 'D'};
  Position stick = {-1, -1};
  std::vector<Button> buttons;
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Profile, name, dirs, stick, buttons)
struct Library {
  int active = 0;
  std::vector<Profile> profiles;
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Library, active, profiles)

// Windows virtual-key codes used by the mobile editor and the existing input
// protocol.
const std::vector<std::pair<int, std::string>>& KeyboardChoices() {
  static const auto choices = [] {
    std::vector<std::pair<int, std::string>> result = {
        {32, "Space"}, {16, "Shift"}, {17, "Ctrl"}, {18, "Alt"},
        {9, "Tab"},    {13, "Enter"}, {27, "Esc"},  {37, "←"},
        {38, "↑"},     {39, "→"},     {40, "↓"}};
    for (int k = 'A'; k <= 'Z'; ++k)
      result.emplace_back(k, std::string(1, char(k)));
    for (int k = '0'; k <= '9'; ++k)
      result.emplace_back(k, std::string(1, char(k)));
    for (int i = 0; i < 24; ++i)
      result.emplace_back(112 + i, "F" + std::to_string(i + 1));
    for (int i = 0; i < 10; ++i)
      result.emplace_back(96 + i, "Num" + std::to_string(i));
    result.insert(
        result.end(),
        {{106, "Num *"},   {107, "Num +"},   {109, "Num -"},   {110, "Num ."},
         {111, "Num /"},   {8, "Backspace"}, {20, "CapsLock"}, {45, "Insert"},
         {46, "Delete"},   {36, "Home"},     {35, "End"},      {33, "PageUp"},
         {34, "PageDown"}, {192, "`"},       {189, "-"},       {187, "="},
         {219, "["},       {221, "]"},       {220, "\\"},      {186, ";"},
         {222, "'"},       {188, ","},       {190, "."},       {191, "/"}});
    return result;
  }();
  return choices;
}
bool ValidKey(int k) {
  const auto& keys = KeyboardChoices();
  return std::any_of(keys.begin(), keys.end(),
                     [k](const auto& choice) { return choice.first == k; });
}
bool ValidButton(int k) { return ValidKey(k) || (k >= -3 && k <= -1); }
bool ValidPosition(int x, int y) {
  return (x == -1 && y == -1) || (x >= 0 && x <= 1000 && y >= 0 && y <= 1000);
}
bool Valid(const Library& lib) {
  if (lib.profiles.empty() || lib.profiles.size() > kProfileLimit ||
      lib.active < 0 || size_t(lib.active) >= lib.profiles.size())
    return false;
  for (const auto& p : lib.profiles) {
    if (p.name.empty() || p.name.size() > 64 ||
        p.buttons.size() > kGameButtonLimit ||
        !ValidPosition(p.stick[0], p.stick[1]) ||
        !std::all_of(p.dirs.begin(), p.dirs.end(), ValidKey))
      return false;
    for (auto b : p.buttons)
      if (!ValidButton(b[0]) || !ValidPosition(b[1], b[2])) return false;
  }
  return true;
}
Library Load(const json& q) {
  const auto saved = q.value("saved", std::string());
  if (!saved.empty() && saved.size() < 8192) {
    try {
      auto lib = json::parse(saved).get<Library>();
      if (Valid(lib)) return lib;
    } catch (const json::exception&) {
    }
  }
  int first = q.value("first", 32), second = q.value("second", 82);
  Profile initial;
  initial.name = "WASD";
  initial.buttons = {{-1, -1, -1},
                     {-2, -1, -1},
                     {ValidKey(first) ? first : 32, -1, -1},
                     {ValidKey(second) ? second : 82, -1, -1}};
  return {0, {initial}};
}

struct Point {
  double x, y;
};
struct Bounds {
  double left, top, right, bottom;
  Point clamp(Point p) const {
    return {std::clamp(p.x, left, right), std::clamp(p.y, top, bottom)};
  }
  Position encode(Point p) const {
    p = clamp(p);
    return {int(std::lround(1000 * (p.x - left) / std::max(1., right - left))),
            int(std::lround(1000 * (p.y - top) / std::max(1., bottom - top)))};
  }
  Point decode(int x, int y) const {
    return {left + (right - left) * x / 1000, top + (bottom - top) * y / 1000};
  }
};
Bounds Travel(double w, double h, double r) {
  double left = std::min(w / 2, r + 4), top = std::min(h / 2, r + 54);
  return {left, top, std::max(left, w - r - 4), std::max(top, h - r - 4)};
}

struct Control {
  int id, key;
  double x, y, r;
  bool placed;
};
std::vector<Control> Project(const Profile& profile, double w, double h) {
  const Bounds stickBounds = Travel(w, h, 56), buttonBounds = Travel(w, h, 26);
  Point stick = profile.stick[0] < 0
                    ? stickBounds.clamp({72, h - 72})
                    : stickBounds.decode(profile.stick[0], profile.stick[1]);
  std::vector<Control> controls{{1, 0, stick.x, stick.y, 56, true}};
  for (size_t i = 0; i < profile.buttons.size(); ++i) {
    auto b = profile.buttons[i];
    // Keep the original four controls in their familiar two-by-two arrangement.
    // Grow additional pairs toward the left and reflow around the stick on
    // narrow screens.
    const size_t column = i >= 4 ? i / 2 : size_t(i == 1 || i == 2);
    const size_t row = i >= 4 ? i % 2 : size_t(i >= 2);
    Point p =
        b[1] >= 0
            ? buttonBounds.decode(b[1], b[2])
            : buttonBounds.clamp({w - 42 - 58 * column, h - 42 - 58 * row});
    controls.push_back({int(i) + 3, b[0], p.x, p.y, 26, false});
  }
  // Reserve the stick and explicitly placed buttons before laying out automatic
  // buttons. Re-evaluate collisions after rotation, retaining saved positions.
  for (bool manual : {true, false}) {
    for (size_t i = 1; i < controls.size(); ++i) {
      if ((profile.buttons[i - 1][1] >= 0) != manual) continue;
      auto& c = controls[i];
      auto free = [&](Point p) {
        for (const auto& other : controls)
          if (other.placed &&
              std::hypot(p.x - other.x, p.y - other.y) < c.r + other.r + 2)
            return false;
        return true;
      };
      if (!free({c.x, c.y})) {
        double best = std::numeric_limits<double>::max();
        Point result{c.x, c.y};
        for (double y = buttonBounds.bottom; y >= buttonBounds.top; y -= 14)
          for (double x = buttonBounds.right; x >= buttonBounds.left; x -= 14) {
            double distance = std::hypot(x - c.x, y - c.y);
            if (distance < best && free({x, y})) {
              best = distance;
              result = {x, y};
            }
          }
        c.x = result.x;
        c.y = result.y;
      }
      c.placed = true;
    }
  }
  return controls;
}

void Edit(Library& lib, const json& q, double w, double h) {
  auto& p = lib.profiles[lib.active];
  const auto op = q.value("op", std::string());
  const int id = q.value("id", 0), key = q.value("key", 0);
  const bool button = id >= 3 && size_t(id - 3) < p.buttons.size();
  if (op == "select" && id >= 0 && size_t(id) < lib.profiles.size())
    lib.active = id;
  if (op == "copy" || op == "rename") {
    const auto name = q.value("name", std::string());
    if (name.empty() || name.size() > 64) return;
    for (const auto& other : lib.profiles)
      if (other.name == name) return;
    if (op == "rename")
      p.name = name;
    else if (lib.profiles.size() < kProfileLimit) {
      Profile copy = p;
      copy.name = name;
      lib.profiles.push_back(std::move(copy));
      lib.active = int(lib.profiles.size()) - 1;
    }
  } else if (op == "deleteProfile" && lib.profiles.size() > 1) {
    lib.profiles.erase(lib.profiles.begin() + lib.active);
    lib.active = std::min(lib.active, int(lib.profiles.size()) - 1);
  } else if (op == "direction" && id >= 0 && id < 4 && ValidKey(key))
    p.dirs[id] = key;
  else if (op == "add" && p.buttons.size() < kGameButtonLimit &&
           ValidButton(key))
    p.buttons.push_back({key, -1, -1});
  else if (op == "bind" && button && ValidButton(key))
    p.buttons[id - 3][0] = key;
  else if (op == "remove" && button)
    p.buttons.erase(p.buttons.begin() + id - 3);
  else if (op == "move" && (id == 1 || button)) {
    auto pos = Travel(w, h, id == 1 ? 56 : 26)
                   .encode({q.at("x").get<double>(), q.at("y").get<double>()});
    if (id == 1)
      p.stick = pos;
    else {
      p.buttons[id - 3][1] = pos[0];
      p.buttons[id - 3][2] = pos[1];
    }
  }
}
}  // namespace

std::string UpdateGameLayout(const std::string& request) {
  try {
    auto q = json::parse(request);
    double w = std::clamp(q.value("w", 640.), 1., 4096.),
           h = std::clamp(q.value("h", 360.), 1., 4096.);
    auto lib = Load(q);
    Edit(lib, q, w, h);
    const auto& p = lib.profiles[lib.active];
    json names = json::array(), controls = json::array();
    for (const auto& item : lib.profiles) names.push_back(item.name);
    for (const auto& c : Project(p, w, h))
      controls.push_back(
          {{"id", c.id}, {"key", c.key}, {"x", c.x}, {"y", c.y}});
    static const json keys = [] {
      json options = json::array();
      for (const auto& [key, label] : KeyboardChoices())
        options.push_back({{"key", key}, {"label", label}});
      return options;
    }();
    return json{{"saved", json(lib).dump()},
                {"keys", keys},
                {"active", lib.active},
                {"names", names},
                {"dirs", p.dirs},
                {"controls", controls},
                {"canAdd", p.buttons.size() < kGameButtonLimit},
                {"canCopy", lib.profiles.size() < kProfileLimit}}
        .dump(-1, ' ', true);
  } catch (const json::exception&) {
    return {};
  }
}
}  // namespace crossdesk::mobile_controller
