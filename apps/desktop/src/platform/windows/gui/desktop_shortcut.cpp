#include "desktop_shortcut.h"

#include <windows.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wrl/client.h>

#include <memory>
#include <string_view>
#include <system_error>

#include "common/filesystem_utf8.h"
#include "common/recent_shortcut.h"
#include "platform/windows/executable_path.h"

namespace crossdesk::platform {
namespace {

std::wstring ShortcutStem(const std::string& display_name) {
  auto name = PathFromUtf8(display_name).native();
  // Leave room for the prefix and collision suffix. Never split a UTF-16 pair.
  if (name.size() > 120) {
    name.resize(120);
    if (IS_HIGH_SURROGATE(name.back())) name.pop_back();
  }
  constexpr std::wstring_view invalid = L"<>:\"/\\|?*";
  for (auto& c : name) {
    if (c < 32 || invalid.find(c) != std::wstring_view::npos ||
        (c >= 0x202a && c <= 0x202e) || (c >= 0x2066 && c <= 0x2069))
      c = L'_';
  }
  name.erase(0, name.find_first_not_of(L" ."));
  if (name.empty()) return L"CrossDesk";
  name.erase(name.find_last_not_of(L" .") + 1);
  // Keep remote-provided names recognizable as shortcuts to CrossDesk and
  // keep reserved DOS names (CON, AUX, COM1, etc.) out of the first component.
  return L"CrossDesk - " + name;
}

}  // namespace

bool CreateDesktopShortcut(const std::string& display_name, const std::string& token) {
  PWSTR desktop = nullptr;
  const auto result = SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desktop);
  const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> path(desktop, CoTaskMemFree);
  return SUCCEEDED(result) && desktop && CreateRecentShortcutIn(desktop, display_name, token);
}

bool CreateRecentShortcutIn(const std::filesystem::path& directory,
                            const std::string& display_name, const std::string& token) try {
  if (directory.empty() || !shortcut::ValidToken(token)) return false;
  const std::filesystem::path executable(CurrentExecutablePath());
  if (executable.empty()) return false;
  const auto stem = ShortcutStem(display_name);
  std::wstring arguments(shortcut::kArgument.begin(), shortcut::kArgument.end());
  arguments += L' ';
  arguments.append(token.begin(), token.end());

  struct Apartment {
    const HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ~Apartment() { if (SUCCEEDED(result)) CoUninitialize(); }
  } apartment;
  if (FAILED(apartment.result) && apartment.result != RPC_E_CHANGED_MODE) return false;
  Microsoft::WRL::ComPtr<IShellLinkW> link;
  Microsoft::WRL::ComPtr<IPersistStream> persistence;
  if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(&link))) ||
      FAILED(link->SetPath(executable.c_str())) ||
      FAILED(link->SetWorkingDirectory(executable.parent_path().c_str())) ||
      FAILED(link->SetArguments(arguments.c_str())) ||
      FAILED(link.As(&persistence)))
    return false;

  for (int i = 1; i <= 1000; ++i) {
    const auto suffix = i == 1 ? L"" : L" (" + std::to_wstring(i) + L")";
    const auto path = directory / (stem + suffix + L".lnk");
    // STGM_FAILIFTHERE with fCreate=TRUE creates exclusively. Checking for
    // existence before IPersistFile::Save would race other desktop writers.
    Microsoft::WRL::ComPtr<IStream> stream;
    constexpr DWORD mode = STGM_WRITE | STGM_SHARE_EXCLUSIVE | STGM_FAILIFTHERE;
    if (FAILED(SHCreateStreamOnFileEx(path.c_str(), mode, FILE_ATTRIBUTE_NORMAL,
                                      TRUE, nullptr, &stream))) {
      if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) continue;
      return false;
    }
    if (SUCCEEDED(persistence->Save(stream.Get(), TRUE)) &&
        SUCCEEDED(stream->Commit(STGC_DEFAULT)))
      return true;
    stream.Reset();
    DeleteFileW(path.c_str());
    return false;
  }
  return false;
} catch (const std::system_error&) {
  return false;
}

}  // namespace crossdesk::platform
