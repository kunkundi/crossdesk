#include "clipboard_image.h"

#include <wincodec.h>
#include <wrl/client.h>

#include <array>
#include <cstring>
#include <fstream>
#include <memory>
#include <vector>

#include "clipboard.h"
#include "clipboard_image_utils.h"

namespace crossdesk {
namespace {

using Microsoft::WRL::ComPtr;
constexpr uint64_t kImageLimit = ClipboardFilePromise::kMaxScreenshotBytes;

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

  // When width == 0, bytes already holds validated raw PNG data.
  bool Write(const std::filesystem::path& path) const {
    if (width == 0) {
      return clipboard_image::WritePngFile(
          path, reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(),
          kImageLimit);
    }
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

std::optional<ClipboardFilePromise::ScreenshotSnapshot> Clipboard::GetScreenshot() {
  using Snapshot = ClipboardFilePromise::ScreenshotSnapshot;
  // Preserve text precedence for rich copies (e.g. spreadsheets/documents that
  // publish both CF_UNICODETEXT and a bitmap preview).
  if (IsClipboardFormatAvailable(CF_UNICODETEXT) || IsClipboardFormatAvailable(CF_TEXT)) {
    return Snapshot{};
  }
  static const std::array<UINT, 2> png_formats = {
      RegisterClipboardFormatW(L"PNG"), RegisterClipboardFormatW(L"image/png")};
  if (!IsClipboardFormatAvailable(CF_BITMAP) &&
      !IsClipboardFormatAvailable(CF_DIB) &&
      !IsClipboardFormatAvailable(CF_DIBV5) &&
      !IsClipboardFormatAvailable(png_formats[0]) &&
      !IsClipboardFormatAvailable(png_formats[1])) {
    return Snapshot{};
  }
  if (!OpenClipboard(nullptr)) return std::nullopt;
  CloseClipboardOnExit close;
  auto image = std::make_shared<LocalImage>();
  for (const UINT format : png_formats) {
    if (!format || !IsClipboardFormatAvailable(format)) continue;
    const auto data = GetClipboardData(format);
    const SIZE_T size = data ? GlobalSize(data) : 0;
    if (size < 33 || static_cast<uint64_t>(size) > kImageLimit) continue;
    const auto* bytes = static_cast<const BYTE*>(GlobalLock(data));
    if (!bytes) continue;
    if (clipboard_image::IsPngBytes(bytes, static_cast<size_t>(size))) {
      image->bytes.assign(bytes, bytes + static_cast<size_t>(size));
    }
    GlobalUnlock(data);
    if (!image->bytes.empty()) break;
  }
  if (image->bytes.empty()) {
    // Windows synthesizes CF_BITMAP from CF_DIB and CF_DIBV5 automatically.
    auto bitmap = static_cast<HBITMAP>(GetClipboardData(CF_BITMAP));
    BITMAP description{};
    if (!bitmap || !GetObjectW(bitmap, sizeof(description), &description) ||
        description.bmWidth <= 0 || description.bmHeight <= 0 ||
        !clipboard_image::IsValidDimensions(static_cast<uint32_t>(description.bmWidth),
                                            static_cast<uint32_t>(description.bmHeight),
                                            kImageLimit)) {
      return Snapshot{};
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
    if (!dc) return Snapshot{};
    const int rows =
        GetDIBits(dc, bitmap, 0, image->height, image->bytes.data(), &info, DIB_RGB_COLORS);
    ReleaseDC(nullptr, dc);
    if (rows != description.bmHeight) return Snapshot{};
  }
  const auto fp = clipboard_image::ComputeFingerprint(image->bytes.data(), image->bytes.size());
  return Snapshot{
      [image](const std::filesystem::path& path) { return image->Write(path); },
      fp.hash,
      fp.size,
  };
}

HRESULT RenderClipboardScreenshot(const std::filesystem::path& path, bool dib, HGLOBAL* result) {
  if (!result) return E_POINTER;
  *result = nullptr;
  std::error_code ec;
  const auto file_size = std::filesystem::file_size(path, ec);
  if (ec || file_size == 0 || file_size > kImageLimit) return DV_E_FORMATETC;
  ComApartment apartment;
  ComPtr<IWICImagingFactory> factory;
  ComPtr<IWICBitmapDecoder> decoder;
  ComPtr<IWICBitmapFrameDecode> frame;
  GUID container{};
  UINT width = 0;
  UINT height = 0;
  if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(&factory))) ||
      FAILED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                WICDecodeMetadataCacheOnDemand, &decoder)) ||
      FAILED(decoder->GetContainerFormat(&container)) || container != GUID_ContainerFormatPng ||
      FAILED(decoder->GetFrame(0, &frame)) || FAILED(frame->GetSize(&width, &height)) ||
      !clipboard_image::IsValidDimensions(width, height, kImageLimit)) {
    return DV_E_FORMATETC;
  }
  const UINT stride = width * 4u;
  const UINT pixels = stride * height;
  const size_t size = dib ? sizeof(BITMAPINFOHEADER) + static_cast<size_t>(pixels)
                          : static_cast<size_t>(file_size);
  HGLOBAL buffer = GlobalAlloc(GMEM_MOVEABLE, size);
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
    std::ifstream input(path, std::ios::binary);
    ok = static_cast<bool>(
        input.read(reinterpret_cast<char*>(dest), static_cast<std::streamsize>(size)));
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
