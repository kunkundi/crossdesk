#include <windows.h>
#include <shlobj.h>
#include <wrl/client.h>

#include <filesystem>
#include <iostream>
#include <string>

#include "platform/windows/executable_path.h"
#include "platform/windows/gui/desktop_shortcut.h"

namespace {
namespace fs = std::filesystem;
using crossdesk::platform::CreateRecentShortcutIn;

bool CheckLink(const fs::path& path, const std::string& token) {
  Microsoft::WRL::ComPtr<IShellLinkW> link;
  Microsoft::WRL::ComPtr<IPersistFile> file;
  wchar_t target[32768]{}, arguments[256]{};
  if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(&link))) ||
      FAILED(link.As(&file)) || FAILED(file->Load(path.c_str(), STGM_READ)) ||
      FAILED(link->GetPath(target, 32768, nullptr, SLGP_RAWPATH)) ||
      FAILED(link->GetArguments(arguments, 256)))
    return false;
  return fs::equivalent(target, crossdesk::platform::CurrentExecutablePath()) &&
         arguments == L"--recent-shortcut " + std::wstring(token.begin(), token.end());
}

bool Test(const fs::path& directory) {
  const std::string first = "0123456789abcdef0123456789abcdef";
  const std::string second = "abcdef0123456789abcdef0123456789";
  if (CreateRecentShortcutIn(directory, "invalid", first + " --other") ||
      !fs::is_empty(directory))
    return false;

  // A label is never a path or an argument. Reopen both links via the shell
  // so replacing the original file or appending extra arguments fails here.
  const std::string name = "../家\\CON:?\u202e. ";
  if (!CreateRecentShortcutIn(directory, name, first) ||
      !CreateRecentShortcutIn(directory, name, second) ||
      !CheckLink(directory / L"CrossDesk - _家_CON___.lnk", first) ||
      !CheckLink(directory / L"CrossDesk - _家_CON___ (2).lnk", second))
    return false;

  const auto prefix = std::string(119, 'a');
  return CreateRecentShortcutIn(directory, "CON", first) &&
         CheckLink(directory / L"CrossDesk - CON.lnk", first) &&
         CreateRecentShortcutIn(directory, prefix + "\U0001F4BB", first) &&
         CheckLink(directory / ("CrossDesk - " + prefix + ".lnk"), first);
}

}  // namespace

int main() {
  const auto directory = fs::temp_directory_path() /
      (L"CrossDesk-shortcut-test-" + std::to_wstring(GetCurrentProcessId()));
  if (!fs::create_directory(directory)) return 1;
  struct Cleanup {
    fs::path directory;
    ~Cleanup() {
      std::error_code ignored;
      fs::remove_all(directory, ignored);
    }
  } cleanup{directory};
  if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;
  const bool passed = Test(directory);
  CoUninitialize();
  if (!passed) std::cerr << "Windows desktop shortcut test failed\n";
  return passed ? 0 : 1;
}
