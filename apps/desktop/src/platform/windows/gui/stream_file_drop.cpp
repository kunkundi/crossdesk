#include "stream_file_drop.h"

#include <commctrl.h>
#include <ole2.h>
#include <shellapi.h>

#include <memory>
#include <type_traits>

#include "filesystem_utf8.h"
#include "rd_log.h"

namespace crossdesk {
namespace {

bool Elevated() {
  HANDLE token = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
  TOKEN_ELEVATION elevation{};
  DWORD size = 0;
  const bool elevated = GetTokenInformation(token, TokenElevation, &elevation,
      sizeof(elevation), &size) && elevation.TokenIsElevated;
  CloseHandle(token);
  return elevated;
}

std::vector<std::string> DroppedPaths(HDROP drop) {
  const UINT count = DragQueryFileW(drop, 0xffffffff, nullptr, 0);
  if (!count || count > 256) return {};
  std::vector<std::string> paths;
  for (UINT i = 0; i < count; ++i) {
    const UINT size = DragQueryFileW(drop, i, nullptr, 0);
    if (!size || size >= 32768) return {};
    std::wstring value(size + 1, L'\0');
    if (DragQueryFileW(drop, i, value.data(), size + 1) != size) return {};
    value.resize(size);
    const std::filesystem::path path(value);
    if (!path.is_absolute() || value.find_first_of(L"\r\n") != value.npos) return {};
    paths.push_back(PathToUtf8(path));
  }
  return paths;
}

LRESULT CALLBACK DropProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam,
                          UINT_PTR id, DWORD_PTR data) {
  auto* callback = reinterpret_cast<WindowsFileDrop*>(data);
  if (message == WM_NCDESTROY) {
    RemoveWindowSubclass(window, DropProc, id);
    delete callback;
  } else if (message == WM_DROPFILES) {
    std::unique_ptr<std::remove_pointer_t<HDROP>, decltype(&DragFinish)> drop(
        reinterpret_cast<HDROP>(wparam), DragFinish);
    POINT point{};
    if (!drop || !IsWindowVisible(window) || !IsWindowEnabled(window) ||
        !DragQueryPoint(drop.get(), &point)) return 0;
    try {
      auto paths = DroppedPaths(drop.get());
      if (!paths.empty()) (*callback)(point, std::move(paths));
    } catch (const std::exception&) {
      LOG_WARN("Could not read Windows file drop");
    }
    return 0;
  }
  return DefSubclassProc(window, message, wparam, lparam);
}

}  // namespace

void ConfigureWindowsFileDrop(HWND window, const WindowsFileDrop& drop) {
  static const bool elevated = Elevated();
  if (!elevated || !window || !drop) return;
  DWORD_PTR data = 0;
  if (GetWindowSubclass(window, DropProc, 1, &data)) return;
  auto handler = std::make_unique<WindowsFileDrop>(drop);
  if (!SetWindowSubclass(window, DropProc, 1, reinterpret_cast<DWORD_PTR>(handler.get()))) return;
  handler.release();

  // Explorer cannot call an elevated OLE drop target. Let the shell deliver
  // HDROP only on this stream HWND. Keep the process-wide filter intact.
  constexpr UINT kCopyGlobalData = 0x0049;
  if (!ChangeWindowMessageFilterEx(window, kCopyGlobalData, MSGFLT_ALLOW, nullptr) ||
      !ChangeWindowMessageFilterEx(window, WM_DROPFILES, MSGFLT_ALLOW, nullptr)) {
    ChangeWindowMessageFilterEx(window, kCopyGlobalData, MSGFLT_RESET, nullptr);
    LOG_WARN("Could not enable Explorer file drops on the remote window");
    return;
  }
  RevokeDragDrop(window);
  DragAcceptFiles(window, TRUE);
}

bool ConfirmWindowsFileDrop(HWND window, const std::string& prompt,
                            const std::vector<std::string>& paths) {
  // A lower-integrity process can supply the drop message. Never open the
  // submitted paths with the GUI's privileges without explicit user consent.
  if (!window || !IsWindowVisible(window) || !IsWindowEnabled(window)) return false;
  wchar_t title[512]{};
  GetWindowTextW(window, title, 512);
  std::wstring message = PathFromUtf8(prompt).native() + L" (" + std::to_wstring(paths.size()) + L")?";
  for (const auto& path : paths) message += L"\n" + PathFromUtf8(path).native();
  return MessageBoxW(window, message.c_str(), title,
      MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) == IDYES;
}

}  // namespace crossdesk
