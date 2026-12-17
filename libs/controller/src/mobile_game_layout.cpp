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
constexpr int kMinSize = 50;
constexpr int kMaxSize = 300;
using Position = std::array<int, 2>;  // Thousandths of the available travel.
struct Placement {
  Position pos{-1, -1};
  int size = 100;
  bool full_height = false;
};
struct Button {
  int key;
  Placement placement;
};
// Old manual positions were normalized below the editor. Mark new positions
// per control so opening a profile on another screen never rewrites its layout.
void AppendPlacement(json& j, const Placement& p) {
  j.push_back(p.pos[0]);
  j.push_back(p.pos[1]);
  if (p.size != 100 || p.full_height) j.push_back(p.size);
  if (p.full_height) j.push_back(true);
}
Placement ReadPlacement(const json& j, size_t offset) {
  return {{j.at(offset).get<int>(), j.at(offset + 1).get<int>()},
          j.size() > offset + 2 ? j.at(offset + 2).get<int>() : 100,
          j.size() > offset + 3 && j.at(offset + 3).get<bool>()};
}
void to_json(json& j, const Placement& p) {
  j = json::array();
  AppendPlacement(j, p);
}
void from_json(const json& j, Placement& p) { p = ReadPlacement(j, 0); }
void to_json(json& j, const Button& b) {
  j = json::array({b.key});
  AppendPlacement(j, b.placement);
}
void from_json(const json& j, Button& b) {
  b = {j.at(0).get<int>(), ReadPlacement(j, 1)};
}
struct Profile {
  std::string name;
  std::array<int, 4> dirs = {'W', 'A', 'S', 'D'};
  // Retain the bindings and placement when the stick is removed and re-added.
  bool has_stick = false;
  Placement stick;
  std::vector<Button> buttons;
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Profile, name, dirs, has_stick, stick,
                                  buttons)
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
bool ValidPlacement(const Placement& p) {
  auto [x, y] = p.pos;
  return p.size >= kMinSize && p.size <= kMaxSize &&
         ((x == -1 && y == -1) || (x >= 0 && x <= 1000 && y >= 0 && y <= 1000));
}
bool Valid(const Library& lib) {
  if (lib.profiles.empty() || lib.profiles.size() > kProfileLimit ||
      lib.active < 0 || size_t(lib.active) >= lib.profiles.size())
    return false;
  for (const auto& p : lib.profiles) {
    if (p.name.empty() || p.name.size() > 64 || !ValidPlacement(p.stick) ||
        !std::all_of(p.dirs.begin(), p.dirs.end(), ValidKey))
      return false;
    for (const auto& b : p.buttons)
      if (!ValidButton(b.key) || !ValidPlacement(b.placement)) return false;
  }
  return true;
}

Profile WasdProfile(int first = 32, int second = 82) {
  Profile p;
  p.name = "WASD";
  p.has_stick = true;
  p.buttons = {{-1, {}},
               {-2, {}},
               {ValidKey(first) ? first : 32, {}},
               {ValidKey(second) ? second : 82, {}}};
  return p;
}

void AddMissingPreset(Library& lib, const Profile& preset) {
  if (lib.profiles.size() >= kProfileLimit) return;
  for (const auto& profile : lib.profiles)
    if (profile.name == preset.name) return;
  lib.profiles.push_back(preset);
}

Library Load(const json& q) {
  Profile blank;
  blank.name = q.value("blankName", "Blank layout");
  if (blank.name.empty() || blank.name.size() > 64) blank.name = "Blank layout";
  const auto saved = q.value("saved", std::string());
  if (!saved.empty()) {
    try {
      auto data = json::parse(saved);
      auto& profiles = data.at("profiles");
      // Old libraries always included a stick. Migrate once so deleting the
      // blank profile later never causes it to be recreated.
      const bool legacy =
          !profiles.empty() && !profiles.front().contains("has_stick");
      if (legacy) {
        for (auto& item : profiles) item["has_stick"] = true;
      }
      auto lib = data.get<Library>();
      if (Valid(lib)) {
        if (!legacy) return lib;
        // Merely opening game mode used to save the stock WASD layout.
        const auto wasd = WasdProfile();
        if (lib.profiles.size() == 1 && json(lib.profiles.front()) == json(wasd))
          return {0, {blank, wasd}};
        AddMissingPreset(lib, blank);
        AddMissingPreset(lib, wasd);
        return lib;
      }
    } catch (const json::exception&) {
    }
  }
  return {0, {blank, WasdProfile(q.value("first", 32), q.value("second", 82))}};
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
Bounds Travel(double w, double h, double r, bool full_height = true) {
  const double left = std::min(w / 2, r + 4);
  const double top = std::min(h / 2, r + (full_height ? 4 : 54));
  return {left, top, std::max(left, w - r - 4), std::max(top, h - r - 4)};
}

struct Control {
  int id, key, size;
  double x, y, r;
};
double Radius(int id, int size) { return (id == 1 ? 56. : 26.) * size / 100; }

double DistanceSquared(Point a, Point b) {
  const double dx = a.x - b.x, dy = a.y - b.y;
  return dx * dx + dy * dy;
}

// Build the search grid only on the first collision. Cache clearance at each
// point so a crowded layout never rescans every button for every candidate.
class PlacementSearch {
 public:
  PlacementSearch(double w, double h) : width_(w), height_(h) {}

  void Place(Control& c) {
    const Point desired{c.x, c.y};
    const bool collision = std::any_of(
        placed_.begin(), placed_.end(), [&](const Control* other) {
          const double gap = c.r + other->r + 2;
          return DistanceSquared(desired, {other->x, other->y}) < gap * gap;
        });
    if (collision) {
      if (spots_.empty()) {
        constexpr double step = 14;
        const int columns = int(width_ / 2 / step), rows = int(height_ / 2 / step);
        spots_.reserve((2 * rows + 1) * (2 * columns + 1));
        for (int y = -rows; y <= rows; ++y)
          for (int x = -columns; x <= columns; ++x)
            spots_.push_back({{width_ / 2 + x * step, height_ / 2 + y * step}});
        for (const auto* other : placed_) Reserve(*other);
      }
      const auto bounds = Travel(width_, height_, c.r);
      double best_room = -std::numeric_limits<double>::infinity();
      double best_distance = std::numeric_limits<double>::infinity();
      for (const auto& spot : spots_) {
        const auto p = spot.center;
        if (p.x < bounds.left || p.x > bounds.right || p.y < bounds.top ||
            p.y > bounds.bottom)
          continue;
        // Prefer the closest free point. If the screen is full, spread new
        // buttons into the largest gaps instead of stacking them in a corner.
        const double room = std::min(c.r, spot.room);
        if (room < best_room) continue;
        const double distance = DistanceSquared(desired, p);
        if (room > best_room || distance < best_distance) {
          best_room = room;
          best_distance = distance;
          c.x = p.x;
          c.y = p.y;
        }
      }
    }
    if (!spots_.empty()) Reserve(c);
    placed_.push_back(&c);
  }

 private:
  struct Spot {
    Point center;
    double room = Radius(3, kMaxSize);
  };
  void Reserve(const Control& c) {
    for (auto& spot : spots_) {
      const double distance = DistanceSquared({c.x, c.y}, spot.center);
      const double reach = spot.room + c.r + 2;
      if (reach > 0 && distance < reach * reach)
        spot.room = std::sqrt(distance) - c.r - 2;
    }
  }

  double width_, height_;
  std::vector<Spot> spots_;
  std::vector<const Control*> placed_;
};

std::vector<Control> Project(const Profile& profile, double w, double h) {
  auto project = [&](int id, int key, const Placement& place, Point initial) {
    const double r = Radius(id, place.size);
    const auto [x, y] = place.pos;
    const Bounds bounds = Travel(w, h, r, x < 0 || place.full_height);
    const Point p = x < 0 ? bounds.clamp(initial) : bounds.decode(x, y);
    return Control{id, key, place.size, p.x, p.y, r};
  };
  std::vector<Control> controls;
  controls.reserve(profile.buttons.size() + 1);
  if (profile.has_stick)
    controls.push_back(project(1, 0, profile.stick, {72, h - 72}));
  const size_t first_button = controls.size();
  const size_t columns = std::max(1, int((w - 72) / 58) + 1);
  for (size_t i = 0; i < profile.buttons.size(); ++i) {
    const auto& b = profile.buttons[i];
    // Keep the original four controls in their familiar two-by-two arrangement.
    // Wrap additional pairs upward once they reach the left edge.
    const size_t column = i >= 4 ? (i / 2) % columns : size_t(i == 1 || i == 2);
    const size_t row = i >= 4 ? 2 * (i / 2 / columns) + i % 2 : size_t(i >= 2);
    controls.push_back(project(int(i) + 3, b.key, b.placement,
                               {w - 42 - 58 * column, h - 42 - 58 * row}));
  }
  // Reserve the stick and explicitly placed buttons before laying out automatic
  // buttons. Re-evaluate collisions after rotation, retaining saved positions.
  PlacementSearch search(w, h);
  if (profile.has_stick) search.Place(controls.front());
  for (bool manual : {true, false}) {
    for (size_t i = 0; i < profile.buttons.size(); ++i) {
      if ((profile.buttons[i].placement.pos[0] >= 0) != manual) continue;
      search.Place(controls[first_button + i]);
    }
  }
  return controls;
}

void Edit(Library& lib, const json& q, double w, double h) {
  auto& p = lib.profiles[lib.active];
  const auto op = q.value("op", std::string());
  const int id = q.value("id", 0), key = q.value("key", 0);
  const bool stick = id == 1 && p.has_stick;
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
  } else if (op == "addStick")
    p.has_stick = true;
  else if (op == "direction" && p.has_stick && id >= 0 && id < 4 &&
           ValidKey(key))
    p.dirs[id] = key;
  else if (op == "add" && ValidButton(key))
    p.buttons.push_back({key, {}});
  else if (op == "bind" && button && ValidButton(key))
    p.buttons[id - 3].key = key;
  else if (op == "remove" && stick)
    p.has_stick = false;
  else if (op == "remove" && button)
    p.buttons.erase(p.buttons.begin() + (id - 3));
  else if ((op == "move" || op == "resize") && (stick || button)) {
    auto& place = stick ? p.stick : p.buttons[id - 3].placement;
    const double radius = Radius(id, place.size);
    if (op == "move") {
      place.pos = Travel(w, h, radius).encode(
          {q.at("x").get<double>(), q.at("y").get<double>()});
      place.full_height = true;
    } else {
      const int size = q.value("size", 0);
      if (size < kMinSize || size > kMaxSize || size == place.size) return;
      if (place.pos[0] >= 0) {
        const Point center = Travel(w, h, radius, place.full_height)
                                 .decode(place.pos[0], place.pos[1]);
        place.pos = Travel(w, h, Radius(id, size)).encode(center);
        place.full_height = true;
      }
      place.size = size;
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
      controls.push_back({{"id", c.id},
                          {"key", c.key},
                          {"x", c.x},
                          {"y", c.y},
                          {"size", c.size},
                          {"radius", c.r}});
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
                {"minSize", kMinSize},
                {"maxSize", kMaxSize},
                {"canCopy", lib.profiles.size() < kProfileLimit}}
        .dump(-1, ' ', true);
  } catch (const json::exception&) {
    return {};
  }
}
}  // namespace crossdesk::mobile_controller
