#include "clipboard.h"

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <string>
#include <cstring>
#include <vector>

#include "platform/clipboard_backend.h"
#include "rd_log.h"
#include "filesystem_utf8.h"

namespace crossdesk {
namespace {

HWND g_clipboard_window = nullptr;
constexpr const char* kClipboardWindowClass = "CrossDeskClipboardMonitor";

LRESULT CALLBACK ClipboardWindowProc(HWND window, UINT message, WPARAM wparam,
                                     LPARAM lparam) {
  if (message == WM_CLIPBOARDUPDATE) {
    platform::HandleClipboardChange();
    return 0;
  }
  return DefWindowProc(window, message, wparam, lparam);
}

}  // namespace

std::string Clipboard::GetText() {
  if (!OpenClipboard(nullptr)) {
    LOG_ERROR("Clipboard::GetText: failed to open clipboard");
    return {};
  }

  std::string result;
  HANDLE data = GetClipboardData(CF_UNICODETEXT);
  if (data) {
    const wchar_t* text = static_cast<const wchar_t*>(GlobalLock(data));
    if (text) {
      const int size =
          WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
      if (size > 1) {
        result.resize(static_cast<size_t>(size));
        WideCharToMultiByte(CP_UTF8, 0, text, -1, result.data(), size,
                            nullptr, nullptr);
        result.resize(static_cast<size_t>(size - 1));
      }
      GlobalUnlock(data);
    }
  }
  CloseClipboard();
  return result;
}

bool Clipboard::SetText(const std::string& text) {
  if (!OpenClipboard(nullptr)) {
    LOG_ERROR("Clipboard::SetText: failed to open clipboard");
    return false;
  }
  if (!EmptyClipboard()) {
    LOG_ERROR("Clipboard::SetText: failed to empty clipboard");
    CloseClipboard();
    return false;
  }

  const int size =
      MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
  HGLOBAL memory =
      size > 0 ? GlobalAlloc(GMEM_MOVEABLE, size * sizeof(wchar_t)) : nullptr;
  if (!memory) {
    LOG_ERROR("Clipboard::SetText: failed to allocate memory");
    CloseClipboard();
    return false;
  }

  wchar_t* output = static_cast<wchar_t*>(GlobalLock(memory));
  if (!output) {
    GlobalFree(memory);
    CloseClipboard();
    return false;
  }
  MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, output, size);
  GlobalUnlock(memory);
  if (!SetClipboardData(CF_UNICODETEXT, memory)) {
    GlobalFree(memory);
    CloseClipboard();
    return false;
  }
  CloseClipboard();
  return true;
}

bool Clipboard::HasText() {
  if (!OpenClipboard(nullptr)) return false;
  const bool result = IsClipboardFormatAvailable(CF_UNICODETEXT) ||
                      IsClipboardFormatAvailable(CF_TEXT);
  CloseClipboard();
  return result;
}

std::optional<std::vector<std::string>> Clipboard::GetFiles() {
  if (!IsClipboardFormatAvailable(CF_HDROP)) return std::vector<std::string>{};
  // Preserve file precedence when another process briefly holds the clipboard.
  if (!OpenClipboard(nullptr)) return std::nullopt;
  const auto drop = static_cast<HDROP>(GetClipboardData(CF_HDROP));
  std::vector<std::string> paths;
  const UINT count = drop ? DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0) : 0;
  if (count <= 128) for (UINT i = 0; i < count; ++i) {
    const UINT size = DragQueryFileW(drop, i, nullptr, 0);
    std::wstring path(size + 1, L'\0');
    if (!size || !DragQueryFileW(drop, i, path.data(), size + 1)) break;
    path.resize(size);
    const auto utf8 = std::filesystem::path(path).u8string();
    paths.emplace_back(utf8.begin(), utf8.end());
  }
  CloseClipboard();
  if (!count || paths.size() != count) return std::nullopt;
  return paths;
}

uint64_t Clipboard::ChangeCount() { return GetClipboardSequenceNumber(); }

bool Clipboard::SetFiles(const std::vector<std::string>& paths) {
  if (paths.empty()) return false;
  std::wstring list;
  for (const auto& path : paths) {
    const auto native = PathFromUtf8(path);
    if (!native.is_absolute()) return false;
    list.append(native.native()); list.push_back(L'\0');
  }
  list.push_back(L'\0');
  HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT,
                               sizeof(DROPFILES) + list.size() * sizeof(wchar_t));
  if (!memory) return false;
  auto* drop = static_cast<DROPFILES*>(GlobalLock(memory));
  if (!drop) { GlobalFree(memory); return false; }
  drop->pFiles = sizeof(DROPFILES); drop->fWide = TRUE;
  memcpy(reinterpret_cast<char*>(drop) + sizeof(DROPFILES), list.data(),
         list.size() * sizeof(wchar_t));
  GlobalUnlock(memory);
  // OpenClipboard(NULL) cannot own a clipboard after EmptyClipboard().
  static HWND owner = CreateWindowExW(0, L"STATIC", L"CrossDesk file clipboard",
      0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
  if (!owner || !OpenClipboard(owner)) { GlobalFree(memory); return false; }
  const bool ok = EmptyClipboard() && SetClipboardData(CF_HDROP, memory);
  if (!ok) GlobalFree(memory);
  if (ok) {
    // Explorer must copy these temporary files, even if the source used Cut.
    HGLOBAL effect = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
    if (effect) {
      auto* value = static_cast<DWORD*>(GlobalLock(effect));
      if (value) {
        *value = DROPEFFECT_COPY; GlobalUnlock(effect);
        if (!SetClipboardData(RegisterClipboardFormatW(L"Preferred DropEffect"), effect))
          GlobalFree(effect);
      } else GlobalFree(effect);
    }
  }
  CloseClipboard();
  return ok;
}

namespace {

using Microsoft::WRL::ComPtr;

constexpr UINT kMaxImageDimension = 16384;
constexpr size_t kMaxImageBytes = 16 * 1024 * 1024;

class ComInitializer {
 public:
  ComInitializer() {
    const HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    initialized_ = SUCCEEDED(result);
  }
  ~ComInitializer() {
    if (initialized_) CoUninitialize();
  }
  ComInitializer(const ComInitializer&) = delete;
  ComInitializer& operator=(const ComInitializer&) = delete;

 private:
  bool initialized_ = false;
};

bool IsPngBytes(const void* data, size_t size) {
  static constexpr unsigned char kSignature[8] = {0x89, 'P', 'N', 'G',
                                                  0x0d, 0x0a, 0x1a, 0x0a};
  return data && size >= sizeof(kSignature) &&
         std::equal(std::begin(kSignature), std::end(kSignature),
                    static_cast<const unsigned char*>(data));
}

bool CreateWicFactory(ComPtr<IWICImagingFactory>* factory) {
  return SUCCEEDED(CoCreateInstance(
      CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
      IID_PPV_ARGS(factory->ReleaseAndGetAddressOf())));
}

bool EncodePng(IWICImagingFactory* factory, IWICBitmapSource* source,
               std::string* png) {
  ComPtr<IStream> stream;
  if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream))) return false;
  ComPtr<IWICBitmapEncoder> encoder;
  if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr,
                                    &encoder))) return false;
  if (FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)))
    return false;
  ComPtr<IWICBitmapFrameEncode> frame;
  ComPtr<IPropertyBag2> properties;
  if (FAILED(encoder->CreateNewFrame(&frame, &properties))) return false;
  if (FAILED(frame->Initialize(properties.Get()))) return false;
  WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
  if (FAILED(frame->SetPixelFormat(&format))) return false;
  UINT width = 0, height = 0;
  if (FAILED(source->GetSize(&width, &height)) || !width || !height)
    return false;
  if (FAILED(frame->SetSize(width, height))) return false;
  if (FAILED(frame->WriteSource(source, nullptr))) return false;
  if (FAILED(frame->Commit()) || FAILED(encoder->Commit())) return false;

  STATSTG stat = {};
  if (FAILED(stream->Stat(&stat, STATFLAG_NONAME))) return false;
  const ULONGLONG size = stat.cbSize.QuadPart;
  if (!size || size > kMaxImageBytes) return false;
  LARGE_INTEGER start = {};
  if (FAILED(stream->Seek(start, STREAM_SEEK_SET, nullptr))) return false;
  png->resize(static_cast<size_t>(size));
  ULONG read = 0;
  if (FAILED(stream->Read(png->data(), static_cast<ULONG>(png->size()), &read)) ||
      static_cast<size_t>(read) != png->size()) return false;
  return true;
}

bool PngFromDib(HGLOBAL handle, std::string* png) {
  auto* base = static_cast<BYTE*>(GlobalLock(handle));
  if (!base) return false;
  bool ok = false;
  const auto* header = reinterpret_cast<const BITMAPINFOHEADER*>(base);
  if (header->biSize >= sizeof(BITMAPINFOHEADER)) {
    const LONG width = header->biWidth;
    const LONG height =
        header->biHeight < 0 ? -header->biHeight : header->biHeight;
    const WORD bits = header->biBitCount;
    const DWORD compression = header->biCompression;
    const bool valid =
        width > 0 && height > 0 &&
        static_cast<UINT>(width) <= kMaxImageDimension &&
        static_cast<UINT>(height) <= kMaxImageDimension && bits > 0 &&
        (compression == BI_RGB || compression == BI_BITFIELDS);
    if (valid) {
      size_t palette = 0;
      if (bits <= 8) palette = (size_t(1) << bits) * sizeof(RGBQUAD);
      else if (compression == BI_BITFIELDS) palette = 3 * sizeof(DWORD);
      const size_t header_bytes = header->biSize + palette;
      size_t image_bytes = header->biSizeImage;
      if (!image_bytes) {
        const size_t stride =
            ((static_cast<size_t>(width) * bits + 31) / 32) * 4;
        image_bytes = stride * static_cast<size_t>(height);
      }
      const size_t total = header_bytes + image_bytes;
      if (total <= kMaxImageBytes * 4 &&
          total <= static_cast<size_t>(GlobalSize(handle))) {
        std::vector<BYTE> dib(total);
        memcpy(dib.data(), base, total);
        BITMAPINFO* info = reinterpret_cast<BITMAPINFO*>(dib.data());
        void* pixels = nullptr;
        HBITMAP bitmap =
            CreateDIBSection(nullptr, info, DIB_RGB_COLORS, &pixels, nullptr, 0);
        if (bitmap && pixels) {
          memcpy(pixels, dib.data() + header_bytes, image_bytes);
          ComPtr<IWICImagingFactory> factory;
          ComPtr<IWICBitmap> source;
          if (CreateWicFactory(&factory) &&
              SUCCEEDED(factory->CreateBitmapFromHBITMAP(
                  bitmap, nullptr, WICBitmapIgnoreAlpha, &source))) {
            ok = EncodePng(factory.Get(), source.Get(), png);
          }
        }
        if (bitmap) DeleteObject(bitmap);
      }
    }
  }
  GlobalUnlock(handle);
  return ok;
}

bool DecodePngToDib(const std::string& png, std::vector<BYTE>* dib) {
  ComPtr<IStream> stream;
  if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream))) return false;
  ULONG written = 0;
  if (FAILED(stream->Write(png.data(), static_cast<ULONG>(png.size()),
                           &written)) ||
      static_cast<size_t>(written) != png.size()) return false;
  LARGE_INTEGER start = {};
  if (FAILED(stream->Seek(start, STREAM_SEEK_SET, nullptr))) return false;

  ComPtr<IWICImagingFactory> factory;
  if (!CreateWicFactory(&factory)) return false;
  ComPtr<IWICBitmapDecoder> decoder;
  if (FAILED(factory->CreateDecoderFromStream(
          stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)))
    return false;
  ComPtr<IWICBitmapFrameDecode> frame;
  if (FAILED(decoder->GetFrame(0, &frame))) return false;
  ComPtr<IWICFormatConverter> converter;
  if (FAILED(factory->CreateFormatConverter(&converter))) return false;
  if (FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA,
                                   WICBitmapDitherTypeNone, nullptr, 0.0,
                                   WICBitmapPaletteTypeCustom)))
    return false;
  UINT width = 0, height = 0;
  if (FAILED(converter->GetSize(&width, &height)) || !width || !height ||
      width > kMaxImageDimension || height > kMaxImageDimension)
    return false;
  const size_t stride = static_cast<size_t>(width) * 4;
  const size_t pixels = stride * height;
  if (pixels > kMaxImageBytes * 4) return false;

  BITMAPINFOHEADER header = {};
  header.biSize = sizeof(header);
  header.biWidth = static_cast<LONG>(width);
  header.biHeight = -static_cast<LONG>(height);
  header.biPlanes = 1;
  header.biBitCount = 32;
  header.biCompression = BI_RGB;
  header.biSizeImage = static_cast<DWORD>(pixels);
  dib->resize(sizeof(header) + pixels);
  memcpy(dib->data(), &header, sizeof(header));
  return SUCCEEDED(converter->CopyPixels(
      nullptr, static_cast<UINT>(stride), static_cast<UINT>(pixels),
      dib->data() + sizeof(header)));
}

}  // namespace

bool Clipboard::HasImage() {
  const UINT png = RegisterClipboardFormatW(L"PNG");
  return IsClipboardFormatAvailable(CF_DIB) ||
         IsClipboardFormatAvailable(CF_DIBV5) ||
         (png && IsClipboardFormatAvailable(png));
}

bool Clipboard::GetImage(std::string* png) {
  if (!png) return false;
  ComInitializer com;
  if (!OpenClipboard(nullptr)) return false;
  bool ok = false;
  const UINT png_format = RegisterClipboardFormatW(L"PNG");
  if (png_format) {
    if (HANDLE data = GetClipboardData(png_format)) {
      if (const void* bytes = GlobalLock(data)) {
        const size_t size = static_cast<size_t>(GlobalSize(data));
        if (size <= kMaxImageBytes && IsPngBytes(bytes, size)) {
          png->assign(static_cast<const char*>(bytes), size);
          ok = true;
        }
        GlobalUnlock(data);
      }
    }
  }
  if (!ok) {
    const UINT format =
        IsClipboardFormatAvailable(CF_DIBV5) ? CF_DIBV5 : CF_DIB;
    if (HANDLE data = GetClipboardData(format)) ok = PngFromDib(data, png);
  }
  CloseClipboard();
  return ok;
}

bool Clipboard::SetImage(const std::string& png) {
  if (png.empty() || png.size() > kMaxImageBytes ||
      !IsPngBytes(png.data(), png.size())) return false;
  ComInitializer com;
  std::vector<BYTE> dib;
  if (!DecodePngToDib(png, &dib)) return false;

  HGLOBAL dib_memory = GlobalAlloc(GMEM_MOVEABLE, dib.size());
  HGLOBAL png_memory = GlobalAlloc(GMEM_MOVEABLE, png.size());
  if (!dib_memory || !png_memory) {
    if (dib_memory) GlobalFree(dib_memory);
    if (png_memory) GlobalFree(png_memory);
    return false;
  }
  void* dib_dst = GlobalLock(dib_memory);
  void* png_dst = GlobalLock(png_memory);
  if (!dib_dst || !png_dst) {
    if (dib_dst) GlobalUnlock(dib_memory);
    if (png_dst) GlobalUnlock(png_memory);
    GlobalFree(dib_memory);
    GlobalFree(png_memory);
    return false;
  }
  memcpy(dib_dst, dib.data(), dib.size());
  memcpy(png_dst, png.data(), png.size());
  GlobalUnlock(dib_memory);
  GlobalUnlock(png_memory);

  static HWND owner =
      CreateWindowExW(0, L"STATIC", L"CrossDesk image clipboard", 0, 0, 0, 0, 0,
                      HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
  if (!owner || !OpenClipboard(owner)) {
    GlobalFree(dib_memory);
    GlobalFree(png_memory);
    return false;
  }
  if (!EmptyClipboard()) {
    CloseClipboard();
    GlobalFree(dib_memory);
    GlobalFree(png_memory);
    return false;
  }
  bool ok = SetClipboardData(CF_DIB, dib_memory) != nullptr;
  if (!ok) GlobalFree(dib_memory);
  const UINT png_format = RegisterClipboardFormatW(L"PNG");
  if (png_format) {
    if (!SetClipboardData(png_format, png_memory)) GlobalFree(png_memory);
  } else {
    GlobalFree(png_memory);
  }
  CloseClipboard();
  return ok;
}

namespace platform {

void RunClipboardMonitor(int) {
  WNDCLASSA window_class = {};
  window_class.lpfnWndProc = ClipboardWindowProc;
  window_class.hInstance = GetModuleHandle(nullptr);
  window_class.lpszClassName = kClipboardWindowClass;
  RegisterClassA(&window_class);

  g_clipboard_window = CreateWindowA(
      kClipboardWindowClass, nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr,
      nullptr, nullptr);
  if (!g_clipboard_window ||
      !AddClipboardFormatListener(g_clipboard_window)) {
    LOG_ERROR("Failed to initialize clipboard monitor window");
    if (g_clipboard_window) DestroyWindow(g_clipboard_window);
    g_clipboard_window = nullptr;
    return;
  }

  LOG_INFO("Clipboard event monitoring started (Windows)");
  MSG message = {};
  while (ClipboardMonitoring()) {
    const BOOL result = GetMessage(&message, nullptr, 0, 0);
    if (result == 0 || result == -1) break;
    TranslateMessage(&message);
    DispatchMessage(&message);
  }

  RemoveClipboardFormatListener(g_clipboard_window);
  DestroyWindow(g_clipboard_window);
  g_clipboard_window = nullptr;
  UnregisterClassA(kClipboardWindowClass, GetModuleHandle(nullptr));
}

void WakeClipboardMonitor() {
  if (g_clipboard_window) PostMessage(g_clipboard_window, WM_QUIT, 0, 0);
}

}  // namespace platform
}  // namespace crossdesk
