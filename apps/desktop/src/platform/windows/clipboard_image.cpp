#include "clipboard_image.h"

#include <wincodec.h>
#include <wrl/client.h>

#include <array>
#include <cstring>
#include <fstream>
#include <memory>
#include <vector>

#include "clipboard.h"

namespace crossdesk {
namespace {
using Microsoft::WRL::ComPtr;
constexpr auto kImageLimit = ClipboardFilePromise::kMaxScreenshotBytes;

bool ValidDimensions(UINT width, UINT height) {
  return width && height && width <= 16384 && height <= 16384 &&
         uint64_t(width) * height * 4 <= kImageLimit;
}

struct ComApartment {
  HRESULT status = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  ~ComApartment() { if (SUCCEEDED(status)) CoUninitialize(); }
};

struct CloseClipboardOnExit {
  ~CloseClipboardOnExit() { CloseClipboard(); }
};

struct LocalImage {
  UINT width = 0, height = 0;
  std::vector<BYTE> bytes;

  // With no dimensions the source already supplied a PNG.
  bool Write(const std::filesystem::path& path) const {
    if (!width) {
      std::ofstream output(path, std::ios::binary);
      output.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
      output.close();
      return !output.fail();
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
        SUCCEEDED(frame->Initialize(nullptr)) && SUCCEEDED(frame->SetSize(width, height)) &&
        SUCCEEDED(frame->SetPixelFormat(&format)) &&
        SUCCEEDED(factory->CreateBitmapFromMemory(width, height, GUID_WICPixelFormat32bppBGR,
            width * 4, static_cast<UINT>(bytes.size()), const_cast<BYTE*>(bytes.data()), &bitmap)) &&
        SUCCEEDED(frame->WriteSource(bitmap.Get(), nullptr)) &&
        SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
  }
};
}  // namespace

std::optional<ClipboardFilePromise::WriteScreenshot> Clipboard::GetScreenshot() {
  using Writer = ClipboardFilePromise::WriteScreenshot;
  static const std::array<UINT, 2> png_formats =
      {RegisterClipboardFormatW(L"PNG"), RegisterClipboardFormatW(L"image/png")};
  if (!IsClipboardFormatAvailable(CF_BITMAP) &&
      !IsClipboardFormatAvailable(png_formats[0]) && !IsClipboardFormatAvailable(png_formats[1]))
    return Writer{};
  if (!OpenClipboard(nullptr)) return std::nullopt;
  CloseClipboardOnExit close;
  auto image = std::make_shared<LocalImage>();
  for (const UINT format : png_formats) {
    if (!IsClipboardFormatAvailable(format)) continue;
    const auto data = GetClipboardData(format);
    const SIZE_T size = data ? GlobalSize(data) : 0;
    if (size < 24 || size > kImageLimit) continue;
    const auto* bytes = static_cast<const BYTE*>(GlobalLock(data));
    if (!bytes) continue;
    constexpr BYTE signature[] = {137, 80, 78, 71, 13, 10, 26, 10};
    if (!std::memcmp(bytes, signature, sizeof(signature)))
      image->bytes.assign(bytes, bytes + size);
    GlobalUnlock(data);
    if (!image->bytes.empty()) break;
  }
  if (image->bytes.empty()) {
    // Windows also synthesizes CF_BITMAP from CF_DIB and CF_DIBV5.
    auto bitmap = static_cast<HBITMAP>(GetClipboardData(CF_BITMAP));
    BITMAP description{};
    if (!bitmap || !GetObjectW(bitmap, sizeof(description), &description) ||
        !ValidDimensions(description.bmWidth, description.bmHeight)) return Writer{};
    image->width = description.bmWidth;
    image->height = description.bmHeight;
    image->bytes.resize(size_t(image->width) * image->height * 4);
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), description.bmWidth, -description.bmHeight,
                      1, 32, BI_RGB};
    HDC dc = GetDC(nullptr);
    if (!dc) return Writer{};
    const int rows = GetDIBits(dc, bitmap, 0, image->height, image->bytes.data(), &info, DIB_RGB_COLORS);
    ReleaseDC(nullptr, dc);
    if (rows != description.bmHeight) return Writer{};
  }
  return Writer{[image](const std::filesystem::path& path) { return image->Write(path); }};
}

HRESULT RenderClipboardScreenshot(const std::filesystem::path& path, bool dib, HGLOBAL* result) {
  *result = nullptr;
  std::error_code ec;
  const auto file_size = std::filesystem::file_size(path, ec);
  if (ec || !file_size || file_size > kImageLimit) return DV_E_FORMATETC;
  ComApartment apartment;
  ComPtr<IWICImagingFactory> factory;
  ComPtr<IWICBitmapDecoder> decoder;
  ComPtr<IWICBitmapFrameDecode> frame;
  GUID container{};
  UINT width = 0, height = 0;
  if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(&factory))) ||
      FAILED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                WICDecodeMetadataCacheOnDemand, &decoder)) ||
      FAILED(decoder->GetContainerFormat(&container)) || container != GUID_ContainerFormatPng ||
      FAILED(decoder->GetFrame(0, &frame)) || FAILED(frame->GetSize(&width, &height)) ||
      !ValidDimensions(width, height)) return DV_E_FORMATETC;
  const UINT stride = width * 4, pixels = stride * height;
  const size_t size = dib ? sizeof(BITMAPINFOHEADER) + pixels : static_cast<size_t>(file_size);
  HGLOBAL buffer = GlobalAlloc(GMEM_MOVEABLE, size);
  auto* dest = buffer ? static_cast<BYTE*>(GlobalLock(buffer)) : nullptr;
  if (!dest) { if (buffer) GlobalFree(buffer); return E_OUTOFMEMORY; }
  bool ok;
  if (dib) {
    // Positive-height CF_DIB is bottom-up. WIC's native image rows are top-down.
    auto* header = reinterpret_cast<BITMAPINFOHEADER*>(dest);
    *header = {sizeof(*header), static_cast<LONG>(width), static_cast<LONG>(height), 1, 32, BI_RGB, pixels};
    ComPtr<IWICFormatConverter> converter;
    ComPtr<IWICBitmapFlipRotator> flipped;
    ok = SUCCEEDED(factory->CreateFormatConverter(&converter)) &&
         SUCCEEDED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGR,
             WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) &&
         SUCCEEDED(factory->CreateBitmapFlipRotator(&flipped)) &&
         SUCCEEDED(flipped->Initialize(converter.Get(), WICBitmapTransformFlipVertical)) &&
         SUCCEEDED(flipped->CopyPixels(nullptr, stride, pixels, dest + sizeof(*header)));
  } else {
    std::ifstream input(path, std::ios::binary);
    ok = bool(input.read(reinterpret_cast<char*>(dest), size));
  }
  GlobalUnlock(buffer);
  if (!ok) { GlobalFree(buffer); return DV_E_FORMATETC; }
  *result = buffer;
  return S_OK;
}

}  // namespace crossdesk
