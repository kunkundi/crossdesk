#include "platform/windows/privacy/privacy_display_layout.h"

#include <iostream>
#include <stdexcept>
#include <string>

using crossdesk::privacy_display_detail::Layout;
using crossdesk::privacy_display_detail::SetSingleSourceMode;

namespace {
void Expect(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

Layout Fixture() {
  Layout layout;
  layout.paths.resize(2);
  layout.modes.resize(2);
  for (UINT32 i = 0; i < 2; ++i) {
    auto& path = layout.paths[i];
    path.flags = DISPLAYCONFIG_PATH_ACTIVE;
    path.sourceInfo.adapterId = {i + 1, 0};
    path.sourceInfo.id = i;
    path.sourceInfo.modeInfoIdx = i;
    path.targetInfo.adapterId = path.sourceInfo.adapterId;
    path.targetInfo.id = 100 + i;
    path.targetInfo.targetAvailable = TRUE;
    path.targetInfo.rotation = DISPLAYCONFIG_ROTATION_IDENTITY;
    path.targetInfo.scaling = DISPLAYCONFIG_SCALING_IDENTITY;
    auto& mode = layout.modes[i];
    mode.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
    mode.adapterId = path.sourceInfo.adapterId;
    mode.id = i;
    mode.sourceMode.width = i ? 1280 : 1920;
    mode.sourceMode.height = i ? 720 : 1080;
    mode.sourceMode.position = {i ? -1280 : 0, 0};
  }
  auto& virtual_path = layout.paths[1];
  virtual_path.flags |= DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE;
  virtual_path.sourceInfo.cloneGroupId = 23;
  virtual_path.sourceInfo.sourceModeInfoIdx = 1;
  return layout;
}
}  // namespace

int main(int argc, char** argv) {
  try {
    const auto original = Fixture();
    Expect(original.SourceMode(original.paths[0]) == &original.modes[0], "legacy source mode");
    Expect(original.SourceMode(original.paths[1]) == &original.modes[1], "virtual source index must exclude clone group bits");
    auto bad = original.paths[1];
    bad.sourceInfo.sourceModeInfoIdx = DISPLAYCONFIG_PATH_SOURCE_MODE_IDX_INVALID;
    Expect(!original.SourceMode(bad), "invalid virtual source index");
    bad = original.paths[0];
    bad.sourceInfo.modeInfoIdx = 900;
    Expect(!original.SourceMode(bad), "out-of-range legacy source index");

    auto isolated = original.paths[1];
    const auto adapter = isolated.targetInfo.adapterId;
    const auto target = isolated.targetInfo.id;
    SetSingleSourceMode(isolated);
    Expect(isolated.sourceInfo.sourceModeInfoIdx == 0 &&
               isolated.sourceInfo.cloneGroupId == DISPLAYCONFIG_PATH_CLONE_GROUP_INVALID &&
               isolated.targetInfo.desktopModeInfoIdx == DISPLAYCONFIG_PATH_DESKTOP_IMAGE_IDX_INVALID &&
               isolated.targetInfo.targetModeInfoIdx == DISPLAYCONFIG_PATH_TARGET_MODE_IDX_INVALID,
           "isolated virtual path must clear clone/desktop/target indexes");
    Expect(isolated.targetInfo.id == target && isolated.targetInfo.adapterId.LowPart == adapter.LowPart,
           "isolating a mode must preserve target identity");
    isolated = original.paths[0];
    SetSingleSourceMode(isolated);
    Expect(isolated.sourceInfo.modeInfoIdx == 0 &&
               isolated.targetInfo.modeInfoIdx == DISPLAYCONFIG_PATH_MODE_IDX_INVALID,
           "isolated legacy mode indexes");

    auto connected = original;
    connected.paths[1].flags &= ~DISPLAYCONFIG_PATH_ACTIVE;
    Expect(connected.ConnectedPathTo(original.paths[1].targetInfo), "inactive connected target must remain reusable");
    connected.paths[1].targetInfo.targetAvailable = FALSE;
    Expect(!connected.ConnectedPathTo(original.paths[1].targetInfo), "unavailable connector must not be borrowed");
    connected = original;
    connected.paths[1].targetInfo.adapterId.HighPart += 1;
    Expect(!connected.ConnectedPathTo(original.paths[1].targetInfo), "connected targets must match the full adapter identity");

    auto actual = original;
    std::reverse(actual.paths.begin(), actual.paths.end());
    Expect(original.Matches(actual), "restoration must accept path order changes");
    actual.paths[0].sourceInfo.cloneGroupId = 99;
    Expect(original.Matches(actual), "clone identifiers are not physical target identity");
    actual = original;
    actual.paths[1].targetInfo.adapterId.LowPart += 10;
    Expect(!original.Matches(actual), "same numeric target on another adapter is not restored");
    actual = original;
    actual.modes[1].sourceMode.position.x = 0;
    Expect(!original.Matches(actual), "extended layout must not silently become cloned");
    actual = original;
    actual.modes[1].sourceMode.width = 1024;
    Expect(!original.Matches(actual), "different resolution is not restored");
    actual = original;
    actual.paths[1].targetInfo.rotation = DISPLAYCONFIG_ROTATION_ROTATE90;
    Expect(!original.Matches(actual), "different rotation is not restored");
    actual = original;
    actual.paths[1].targetInfo.targetAvailable = FALSE;
    Expect(!original.Matches(actual), "unavailable target is not restored");
    actual = original;
    actual.paths.pop_back();
    Expect(!original.Matches(actual), "missing display target");
    actual = original;
    actual.paths.push_back(original.paths[0]);
    Expect(!original.Matches(actual), "extra display target");
    actual = original;
    actual.modes[1].infoType = DISPLAYCONFIG_MODE_INFO_TYPE_TARGET;
    Expect(!actual.SourceMode(actual.paths[1]) && !original.Matches(actual), "target mode cannot be used as source mode");

    if (argc == 2 && std::string(argv[1]) == "--read-only-current") {
      Layout live;
      Expect(live.Read(), "read virtual-aware live layout");
      for (const auto& path : live.paths) Expect(live.SourceMode(path), "live source mode index");
      constexpr UINT32 flags = SDC_VALIDATE | SDC_USE_SUPPLIED_DISPLAY_CONFIG |
                               SDC_ALLOW_CHANGES | SDC_VIRTUAL_MODE_AWARE;
      static_assert((flags & SDC_APPLY) == 0);
      Expect(SetDisplayConfig(static_cast<UINT32>(live.paths.size()), live.paths.data(),
                             static_cast<UINT32>(live.modes.size()), live.modes.data(), flags) == ERROR_SUCCESS,
             "validate the unchanged live layout");
      Layout after;
      Expect(after.Read() && live.Matches(after), "read-only validation must not change the live layout");
      std::cout << "Read-only live layout validated: " << live.paths.size() << " active paths\n";
    }
    std::cout << "Privacy display layout regression checks passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
