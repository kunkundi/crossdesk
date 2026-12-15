// Adapted from the native Windows clipboard providers in CrossDesk #398 and #689.
#include "clipboard_image_win.h"

#include <wincodec.h>
#include <wrl/client.h>

#include <array>
#include <cstring>
#include <filesystem>
#include <memory>
#include <vector>

#include "clipboard.h"

namespace crossdesk {
namespace {

using Microsoft::WRL::ComPtr;
constexpr uint64_t kImageLimit = ClipboardImage::kMaxBytes;

struct ComApartment {
  HRESULT status = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  ~ComApartment() {
    if (SUCCEEDED(status)) CoUninitialize();
  }
};

struct CloseClipboardOnExit {
  ~CloseClipboardOnExit() { CloseClipboard(); }
};

struct LocalImage {
  UINT width = 0;
  UINT height = 0;
  std::vector<BYTE> bytes;

  bool Write(const std::filesystem::path& path) const {
    ComApartment apartment;
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> output;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IWICBitmap> bitmap;
    auto format = GUID_WICPixelFormat24bppBGR;
    return SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(&factory))) &&
           SUCCEEDED(factory->CreateStream(&output)) &&
           SUCCEEDED(output->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
           SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
           SUCCEEDED(encoder->Initialize(output.Get(), WICBitmapEncoderNoCache)) &&
           SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) &&
           SUCCEEDED(frame->Initialize(nullptr)) &&
           SUCCEEDED(frame->SetSize(width, height)) &&
           SUCCEEDED(frame->SetPixelFormat(&format)) &&
           SUCCEEDED(factory->CreateBitmapFromMemory(
               width, height, GUID_WICPixelFormat32bppBGR, width * 4u,
               static_cast<UINT>(bytes.size()), const_cast<BYTE*>(bytes.data()), &bitmap)) &&
           SUCCEEDED(frame->WriteSource(bitmap.Get(), nullptr)) &&
           SUCCEEDED(frame->Commit()) &&
           SUCCEEDED(encoder->Commit());
  }
};

}  // namespace

std::optional<ClipboardImage> Clipboard::GetImage(uint64_t& sequence,
                                                  const std::vector<std::string>& files) {
  if (!ClipboardImage::CanPreferImage(files)) return ClipboardImage{};
  static const std::array<UINT, 2> png_formats = {
      RegisterClipboardFormatW(L"PNG"), RegisterClipboardFormatW(L"image/png")};
  if (!IsClipboardFormatAvailable(CF_BITMAP) &&
      !IsClipboardFormatAvailable(CF_DIB) &&
      !IsClipboardFormatAvailable(CF_DIBV5) &&
      !IsClipboardFormatAvailable(png_formats[0]) &&
      !IsClipboardFormatAvailable(png_formats[1])) {
    return ClipboardImage{};
  }
  if (!OpenClipboard(nullptr)) return std::nullopt;
  CloseClipboardOnExit close;
  const bool has_drop = IsClipboardFormatAvailable(CF_HDROP) != FALSE;
  if (sequence != ChangeCount() || has_drop != (files.size() == 1)) return std::nullopt;
  if (has_drop) {
    // Preserve Explorer selections even when the shell provides a thumbnail.
    static const UINT shell_items = RegisterClipboardFormatW(L"Shell IDList Array");
    if (IsClipboardFormatAvailable(shell_items)) return ClipboardImage{};
  } else if (IsClipboardFormatAvailable(CF_UNICODETEXT) || IsClipboardFormatAvailable(CF_TEXT)) {
    // A nonempty text selection wins over its preview. Windows also renders
    // CF_UNICODETEXT for an ANSI source while we hold the clipboard lock.
    const auto data = GetClipboardData(CF_UNICODETEXT);
    if (!data || GlobalSize(data) < sizeof(wchar_t)) return ClipboardImage{};
    const auto* text = static_cast<const wchar_t*>(GlobalLock(data));
    if (!text) return std::nullopt;
    const bool empty = !*text;
    GlobalUnlock(data);
    if (!empty) return ClipboardImage{};
  }
  for (const UINT format : png_formats) {
    if (!format || !IsClipboardFormatAvailable(format)) continue;
    const auto data = GetClipboardData(format);
    const SIZE_T size = data ? GlobalSize(data) : 0;
    if (size < 33 || static_cast<uint64_t>(size) > kImageLimit) continue;
    const auto* bytes = static_cast<const BYTE*>(GlobalLock(data));
    if (!bytes) continue;
    auto png = ClipboardImage::FromPng(bytes, size);
    GlobalUnlock(data);
    if (png) {
      sequence = ChangeCount();
      return png;
    }
  }
  auto image = std::make_shared<LocalImage>();
  {
    // Windows synthesizes CF_BITMAP from CF_DIB and CF_DIBV5 automatically.
    auto bitmap = static_cast<HBITMAP>(GetClipboardData(CF_BITMAP));
    BITMAP description{};
    if (!bitmap || !GetObjectW(bitmap, sizeof(description), &description) ||
        description.bmWidth <= 0 || description.bmHeight <= 0 ||
        !ClipboardImage::ValidSize(description.bmWidth, description.bmHeight)) {
      return ClipboardImage{};
    }
    image->width = static_cast<UINT>(description.bmWidth);
    image->height = static_cast<UINT>(description.bmHeight);
    image->bytes.resize(static_cast<size_t>(image->width) * static_cast<size_t>(image->height) * 4u);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = description.bmWidth;
    info.bmiHeader.biHeight = -description.bmHeight;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    HDC dc = GetDC(nullptr);
    if (!dc) return ClipboardImage{};
    const int rows =
        GetDIBits(dc, bitmap, 0, image->height, image->bytes.data(), &info, DIB_RGB_COLORS);
    ReleaseDC(nullptr, dc);
    if (rows != description.bmHeight) return ClipboardImage{};
  }
  sequence = ChangeCount();
  return ClipboardImage{{}, [image](const std::filesystem::path& path) { return image->Write(path); }};
}

HRESULT RenderClipboardImage(const std::vector<uint8_t>& png, bool dib, HGLOBAL* result) {
  if (!result) return E_POINTER;
  *result = nullptr;
  if (png.empty() || png.size() > kImageLimit) return DV_E_FORMATETC;
  ComApartment apartment;
  ComPtr<IWICStream> input;
  ComPtr<IWICImagingFactory> factory;
  ComPtr<IWICBitmapDecoder> decoder;
  ComPtr<IWICBitmapFrameDecode> frame;
  GUID container{};
  UINT width = 0;
  UINT height = 0;
  if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(&factory))) ||
      FAILED(factory->CreateStream(&input)) ||
      FAILED(input->InitializeFromMemory(const_cast<BYTE*>(png.data()), static_cast<DWORD>(png.size()))) ||
      FAILED(factory->CreateDecoderFromStream(input.Get(), nullptr, WICDecodeMetadataCacheOnDemand,
                                               &decoder)) ||
      FAILED(decoder->GetContainerFormat(&container)) || container != GUID_ContainerFormatPng ||
      FAILED(decoder->GetFrame(0, &frame)) || FAILED(frame->GetSize(&width, &height)) ||
      !ClipboardImage::ValidSize(width, height)) {
    return DV_E_FORMATETC;
  }
  const UINT stride = width * 4u;
  const UINT pixels = stride * height;
  const size_t size = dib ? sizeof(BITMAPINFOHEADER) + static_cast<size_t>(pixels)
                          : png.size();
  HGLOBAL buffer = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, size);
  auto* dest = buffer ? static_cast<BYTE*>(GlobalLock(buffer)) : nullptr;
  if (!dest) {
    if (buffer) GlobalFree(buffer);
    return E_OUTOFMEMORY;
  }
  bool ok = false;
  if (dib) {
    // Positive-height CF_DIB is bottom-up while WIC rows are top-down.
    auto* header = reinterpret_cast<BITMAPINFOHEADER*>(dest);
    *header = {};
    header->biSize = sizeof(BITMAPINFOHEADER);
    header->biWidth = static_cast<LONG>(width);
    header->biHeight = static_cast<LONG>(height);
    header->biPlanes = 1;
    header->biBitCount = 32;
    header->biCompression = BI_RGB;
    header->biSizeImage = pixels;
    ComPtr<IWICFormatConverter> converter;
    ComPtr<IWICBitmapFlipRotator> flipped;
    ok = SUCCEEDED(factory->CreateFormatConverter(&converter)) &&
         SUCCEEDED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGR,
                                         WICBitmapDitherTypeNone, nullptr, 0.0,
                                         WICBitmapPaletteTypeCustom)) &&
         SUCCEEDED(factory->CreateBitmapFlipRotator(&flipped)) &&
         SUCCEEDED(flipped->Initialize(converter.Get(), WICBitmapTransformFlipVertical)) &&
         SUCCEEDED(flipped->CopyPixels(nullptr, stride, pixels, dest + sizeof(BITMAPINFOHEADER)));
  } else {
    std::memcpy(dest, png.data(), png.size());
    ok = true;
  }
  GlobalUnlock(buffer);
  if (!ok) {
    GlobalFree(buffer);
    return DV_E_FORMATETC;
  }
  *result = buffer;
  return S_OK;
}

}  // namespace crossdesk
