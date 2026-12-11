#include "drop_directory.h"
#include "windows_thread_dpi.h"

#include <exdisp.h>
#include <shlguid.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <UIAutomation.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <optional>
#include <string>

namespace crossdesk {
namespace {
using Microsoft::WRL::ComPtr;
using Path = std::filesystem::path;

Path ShellPath(IShellItem* item) {
  PWSTR value = nullptr;
  if (!item || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &value))) return {};
  Path path(value);
  CoTaskMemFree(value);
  return path;
}

// Explorer exposes the list item through UI Automation even when the point
// hits its icon, filename, or a secondary column in Details view.
struct ShellHit {
  HWND window = nullptr;
  std::wstring item_name;
};

std::optional<ShellHit> FileViewHit(POINT point) {
  ComPtr<IUIAutomation> automation;
  ComPtr<IUIAutomationElement> element;
  ComPtr<IUIAutomationTreeWalker> walker;
  if (FAILED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
          IID_PPV_ARGS(&automation))) || FAILED(automation->ElementFromPoint(point, &element)) ||
      FAILED(automation->get_RawViewWalker(&walker))) return {};
  ShellHit hit;
  bool in_list = false;
  for (int depth = 0; element && depth < 24; ++depth) {
    if (!hit.window) {
      UIA_HWND handle{};
      if (SUCCEEDED(element->get_CurrentNativeWindowHandle(&handle)))
        hit.window = reinterpret_cast<HWND>(handle);
    }
    CONTROLTYPEID type = 0;
    if (FAILED(element->get_CurrentControlType(&type))) return {};
    if (type == UIA_ListItemControlTypeId || type == UIA_DataItemControlTypeId) {
      BSTR name = nullptr;
      if (FAILED(element->get_CurrentName(&name)) || !name) return {};
      hit.item_name.assign(name, SysStringLen(name));
      SysFreeString(name);
      if (hit.item_name.empty()) return {};
      in_list = true;
    } else if (type == UIA_ListControlTypeId || type == UIA_DataGridControlTypeId) {
      in_list = true;
    }
    if (in_list && hit.window) return hit;
    ComPtr<IUIAutomationElement> parent;
    if (FAILED(walker->GetParentElement(element.Get(), &parent))) return {};
    element = std::move(parent);
  }
  return {};
}

using Paths = std::vector<Path>;

Paths ViewPaths(IDispatch* dispatch, const ShellHit& hit, bool desktop, bool source, bool exact_window = false) {
  ComPtr<IServiceProvider> provider;
  ComPtr<IShellBrowser> browser;
  ComPtr<IShellView> shell_view;
  ComPtr<IFolderView> view;
  HWND window = nullptr;
  if (!dispatch || FAILED(dispatch->QueryInterface(IID_PPV_ARGS(&provider))) ||
      FAILED(provider->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(&browser))) ||
      FAILED(browser->QueryActiveShellView(&shell_view)) ||
      FAILED(shell_view->GetWindow(&window)) || (window != hit.window && (exact_window || !IsChild(window, hit.window))) ||
      FAILED(shell_view.As(&view))) return {};

  ComPtr<IShellFolder> folder;
  if (FAILED(view->GetFolder(IID_PPV_ARGS(&folder)))) return {};
  if (!hit.item_name.empty()) {
    // Resolve the shell's display name inside this view (also works for the
    // merged public/user Desktop). Hidden extensions need not match disk names.
    ComPtr<IEnumIDList> entries;
    if (FAILED(view->Items(SVGIO_ALLVIEW, IID_PPV_ARGS(&entries)))) return {};
    PITEMID_CHILD child = nullptr;
    Path destination;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (entries->Next(1, &child, nullptr) == S_OK) {
      ComPtr<IShellItem> item;
      SHCreateItemWithParent(nullptr, folder.Get(), child, IID_PPV_ARGS(&item));
      CoTaskMemFree(child);
      if (std::chrono::steady_clock::now() >= deadline) return {};
      PWSTR label = nullptr;
      if (!item || FAILED(item->GetDisplayName(SIGDN_NORMALDISPLAY, &label))) continue;
      const bool matches = hit.item_name == label;
      CoTaskMemFree(label);
      if (matches) {
        auto path = ShellPath(item.Get());
        std::error_code ec;
        if (path.empty()) return {};
        if (!std::filesystem::is_directory(path, ec)) {
          if (!std::filesystem::is_regular_file(path, ec)) return {};
          if (!source) path = path.parent_path();
        }
        // Hidden extensions can give a file and a folder the same display name.
        if (!destination.empty() && destination != path) return {};
        destination = std::move(path);
      }
    }
    if (destination.empty()) return {};
    if (source) {
      ComPtr<IFolderView2> view2;
      ComPtr<IShellItemArray> selection;
      DWORD count = 0;
      if (SUCCEEDED(view.As(&view2)) && SUCCEEDED(view2->GetSelection(FALSE, &selection)) &&
          selection && SUCCEEDED(selection->GetCount(&count)) && count > 1) {
        if (count > 256) return {};
        Paths paths;
        for (DWORD index = 0; index < count; ++index) {
          ComPtr<IShellItem> item;
          if (FAILED(selection->GetItemAt(index, &item))) return {};
          auto path = ShellPath(item.Get());
          if (path.empty()) return {};
          paths.push_back(std::move(path));
        }
        if (std::find(paths.begin(), paths.end(), destination) != paths.end()) return paths;
      }
    }
    return {destination};
  }
  if (source) return {};
  if (desktop) {
    PWSTR directory = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &directory))) return {};
    Path path(directory);
    CoTaskMemFree(directory);
    return {path};
  }
  ComPtr<IPersistFolder2> location;
  PIDLIST_ABSOLUTE pidl = nullptr;
  if (FAILED(folder.As(&location)) || FAILED(location->GetCurFolder(&pidl))) return {};
  ComPtr<IShellItem> item;
  SHCreateItemFromIDList(pidl, IID_PPV_ARGS(&item));
  CoTaskMemFree(pidl);
  auto path = ShellPath(item.Get());
  return path.empty() ? Paths{} : Paths{path};
}

Paths PathsAtPoint(int x, int y, bool source) {
  ScopedWindowsPhysicalCoordinates dpi;
  const POINT point{ x, y };
  const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  if (FAILED(init) && init != RPC_E_CHANGED_MODE) return {};
  struct Apartment { HRESULT init; ~Apartment() { if (SUCCEEDED(init)) CoUninitialize(); } } apartment{init};
  const auto hit = FileViewHit(point);
  if (source && (!hit || hit->item_name.empty())) return {};
  ComPtr<IShellWindows> windows;
  if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_ALL,
                              IID_PPV_ARGS(&windows)))) return {};
  long count = 0;
  windows->get_Count(&count);
  VARIANT index{};
  index.vt = VT_I4;
  for (long i = 0; hit && i < count; ++i) {
    index.lVal = i;
    ComPtr<IDispatch> dispatch;
    if (windows->Item(index, &dispatch) == S_OK) {
      auto path = ViewPaths(dispatch.Get(), *hit, false, source);
      if (!path.empty()) return path;
    }
  }
  VARIANT empty{};
  long hwnd = 0;
  ComPtr<IDispatch> desktop;
  if (windows->FindWindowSW(&empty, &empty, SWC_DESKTOP, &hwnd, SWFO_NEEDDISPATCH,
                            &desktop) != S_OK) return {};
  if (hit) return ViewPaths(desktop.Get(), *hit, true, source);
  // With desktop icons hidden UIA sees only Progman. Require the actual
  // desktop shell view at the point, including when another window overlaps.
  const HWND native = WindowFromPoint(point);
  if (!native) return {};
  return ViewPaths(desktop.Get(), {native, {}}, true, false, true);
}
}  // namespace

std::filesystem::path DropDirectoryAtPoint(int x, int y) {
  auto paths = PathsAtPoint(x, y, false);
  return paths.empty() ? Path{} : paths.front();
}

std::vector<std::filesystem::path> DragFilesAtPoint(int x, int y) {
  return PathsAtPoint(x, y, true);
}

bool SupportsFolderHitTesting() { return true; }
}  // namespace crossdesk
