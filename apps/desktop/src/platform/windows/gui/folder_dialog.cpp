#include "folder_dialog.h"

#include <commctrl.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <memory>
#include <system_error>

#include "filesystem_utf8.h"

namespace crossdesk {
namespace {

void CheckDialogResult(HRESULT result) {
  if (FAILED(result))
    throw std::system_error(result, std::system_category(), "Windows file dialog");
}

constexpr HRESULT kCancelled = HRESULT_FROM_WIN32(ERROR_CANCELLED);

LRESULT CALLBACK CancelPathDialog(HWND window, UINT message, WPARAM wparam,
                                  LPARAM lparam, UINT_PTR id, DWORD_PTR data) {
  if (message == WM_CLOSE || (message == WM_TIMER && wparam == id)) {
    // Show can pump messages before the shell finishes creating the dialog.
    // Retry on this STA until Show returns and the notification window is removed.
    if (message == WM_CLOSE) SetTimer(window, id, 50, nullptr);
    reinterpret_cast<IFileDialog*>(data)->Close(kCancelled);
    return 0;
  }
  return DefSubclassProc(window, message, wparam, lparam);
}

HRESULT ShowPathDialog(IFileDialog* dialog, HWND owner, std::stop_token stop) {
  if (stop.stop_requested()) return kCancelled;
  const HWND window = CreateWindowExW(0, L"STATIC", nullptr, 0, 0, 0, 0, 0,
                                      HWND_MESSAGE, nullptr, nullptr, nullptr);
  if (!window) return E_FAIL;
  HRESULT result = E_FAIL;
  if (SetWindowSubclass(window, CancelPathDialog, 1,
                        reinterpret_cast<DWORD_PTR>(dialog))) {
    // Only the worker apartment touches the COM interface. The UI thread posts
    // cancellation even if the shell is currently inside its modal message loop.
    std::stop_callback on_stop(stop, [window] {
      PostMessageW(window, WM_CLOSE, 0, 0);
    });
    result = stop.stop_requested() ? kCancelled : dialog->Show(owner);
    RemoveWindowSubclass(window, CancelPathDialog, 1);
  }
  DestroyWindow(window);
  return result;
}

}  // namespace

std::string ChooseWindowsPath(HWND owner, WindowsPathKind kind,
                              const std::string& title, const std::string& initial,
                              std::stop_token stop) {
  if (stop.stop_requested()) return {};
  struct Apartment {
    const HRESULT result =
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    ~Apartment() {
      if (SUCCEEDED(result)) CoUninitialize();
    }
  } apartment;
  CheckDialogResult(apartment.result);

  const bool save = kind == WindowsPathKind::diagnostic_zip;
  Microsoft::WRL::ComPtr<IFileDialog> dialog;
  CheckDialogResult(CoCreateInstance(save ? __uuidof(FileSaveDialog) : __uuidof(FileOpenDialog),
                                     nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)));
  FILEOPENDIALOGOPTIONS options{};
  CheckDialogResult(dialog->GetOptions(&options));
  options |= FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR;
  options |= save ? (FOS_OVERWRITEPROMPT | FOS_DONTADDTORECENT) : FOS_PICKFOLDERS;
  CheckDialogResult(dialog->SetOptions(options));
  if (!title.empty()) dialog->SetTitle(PathFromUtf8(title).c_str());
  if (save) {
    static constexpr COMDLG_FILTERSPEC filter{L"ZIP archive", L"*.zip"};
    CheckDialogResult(dialog->SetFileTypes(1, &filter));
    CheckDialogResult(dialog->SetDefaultExtension(L"zip"));
    CheckDialogResult(dialog->SetFileName(PathFromUtf8(initial).c_str()));
  } else if (!initial.empty()) {
    Microsoft::WRL::ComPtr<IShellItem> folder;
    if (SUCCEEDED(SHCreateItemFromParsingName(PathFromUtf8(initial).c_str(), nullptr,
                                             IID_PPV_ARGS(&folder))))
      dialog->SetFolder(folder.Get());
  }
  const HRESULT result = ShowPathDialog(dialog.Get(), owner, stop);
  if (result == kCancelled || stop.stop_requested()) return {};
  CheckDialogResult(result);

  Microsoft::WRL::ComPtr<IShellItem> selection;
  PWSTR path = nullptr;
  CheckDialogResult(dialog->GetResult(&selection));
  CheckDialogResult(selection->GetDisplayName(SIGDN_FILESYSPATH, &path));
  const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> selected_path(
      path, CoTaskMemFree);
  return PathToUtf8(selected_path.get());
}

}  // namespace crossdesk
