// Exercise the actual Windows clipboard and both transfer workers without touching
// the user's clipboard. A private window station owns this test's clipboard.
#include <windows.h>
#include <ole2.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <future>
#include <memory>
#include <vector>

#include "clipboard.h"
#include "clipboard_file_transfer.h"
#include "clipboard_image_utils.h"

using namespace crossdesk;
using namespace std::chrono_literals;

static void Check(bool pass, const char* step) {
  if (!pass) {
    std::fprintf(stderr, "Failed: %s (Win32 %lu)\n", step, GetLastError());
    std::exit(1);
  }
}

static void SetFormat(HWND owner, UINT format, const std::vector<BYTE>& bytes) {
  HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes.size());
  auto* data = GlobalLock(memory);
  Check(data != nullptr, "allocate source");
  std::memcpy(data, bytes.data(), bytes.size());
  GlobalUnlock(memory);
  Check(OpenClipboard(owner) && EmptyClipboard() && SetClipboardData(format, memory) &&
            CloseClipboard(),
        "publish source");
}

static std::vector<BYTE> GetFormat(UINT format) {
  Check(OpenClipboard(nullptr), "open received clipboard");
  const auto memory = GetClipboardData(format);
  const auto* bytes = static_cast<const BYTE*>(GlobalLock(memory));
  Check(bytes != nullptr, "render received clipboard");
  std::vector<BYTE> result(bytes, bytes + GlobalSize(memory));
  GlobalUnlock(memory);
  CloseClipboard();
  return result;
}

int main(int argc, char**) {
  auto station = CreateWindowStationW(nullptr, 0, WINSTA_ALL_ACCESS, nullptr);
  Check(station && SetProcessWindowStation(station), "private window station");
  auto desktop = CreateDesktopW(L"ClipboardTest", nullptr, nullptr, 0, GENERIC_ALL, nullptr);
  Check(desktop && SetThreadDesktop(desktop), "private desktop");
  Check(SUCCEEDED(OleInitialize(nullptr)), "OLE");
  HWND owner = CreateWindowW(L"STATIC", L"source", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr,
                             GetModuleHandleW(nullptr), nullptr);
  Check(owner != nullptr, "source window");
  const UINT png = RegisterClipboardFormatW(L"PNG");
  std::vector<BYTE> saved_png;
  const int w = argc > 1 ? 3840 : 512;
  const int h = argc > 1 ? 2160 : 256;
  std::vector<BYTE> dib(sizeof(BITMAPINFOHEADER) + static_cast<size_t>(w) * h * 4);
  BITMAPINFOHEADER header{};
  header.biSize = sizeof(header);
  header.biWidth = w;
  header.biHeight = h;
  header.biPlanes = 1;
  header.biBitCount = 32;
  header.biCompression = BI_RGB;
  header.biSizeImage = static_cast<DWORD>(static_cast<size_t>(w) * h * 4);
  std::memcpy(dib.data(), &header, sizeof(header));
  uint32_t random = 12345;
  for (size_t i = sizeof(header); i < dib.size(); i += 4) {
    random = 1664525u * random + 1013904223u;
    std::memcpy(dib.data() + i, &random, 3);
  }
  for (int direction = 0; direction < 2; ++direction) {
    SetFormat(owner, direction ? png : CF_DIB, direction ? saved_png : dib);
    auto snapshot = Clipboard::GetScreenshot();
    Check(snapshot && bool(*snapshot), "capture screenshot");
    std::unique_ptr<ClipboardFileTransfer> left, right;
    auto& sender = direction ? right : left;
    auto& receiver = direction ? left : right;
    std::promise<std::shared_ptr<ClipboardFilePromise>> published;
    auto ready = published.get_future();
    auto revision = [] { return std::optional<uint64_t>{1}; };
    auto no_offer = [](auto, auto, auto) { Check(false, "unexpected echo"); };
    receiver = std::make_unique<ClipboardFileTransfer>(
        [&](const std::string& frame) {
          sender->Receive(frame.data(), frame.size());
          return true;
        },
        revision,
        [&](auto offer, auto, uint32_t token) {
          offer->SetRequest([&, token] { receiver->Paste(token); });
          published.set_value(offer);
        });
    sender = std::make_unique<ClipboardFileTransfer>(
        [&](const std::string& frame) {
          receiver->Receive(frame.data(), frame.size());
          return true;
        },
        revision, no_offer);
    sender->Copy({}, snapshot->write);
    Check(ready.wait_for(10s) == std::future_status::ready, "image offer");
    auto offer = ready.get();
    Check(offer->IsScreenshotOffer(), "image metadata");
    Check(Clipboard::SetFileOffer(offer), "publish remote OLE formats");
    Check(Clipboard::OwnsFileOffer(offer), "remote clipboard ownership");
    Check(IsClipboardFormatAvailable(png) && IsClipboardFormatAvailable(CF_DIB), "paste formats");
    // 首次读取 CF_DIB 由 OLE 触发下载；保持它作为首个传输触发点，并校验像素与行序。
    const auto received = GetFormat(CF_DIB);
    Check(received.size() >= dib.size(), "image size");
    for (size_t i = sizeof(header); i < dib.size(); i += 4)
      Check(std::memcmp(received.data() + i, dib.data() + i, 3) == 0, "pixel and row order");
    // 此时下载已完成，取 offer 实际传输到本地的 PNG 文件作为独立基准。用限时等待，
    // 不引入新的无界等待；也不从原始位图重新编码或拿同一次 OLE 输出自比。
    const auto payload_files = offer->WaitFor(10s);
    Check(payload_files && payload_files->paths.size() == 1, "transferred PNG file");
    std::vector<uint8_t> payload;
    Check(clipboard_image::ReadPngFile(payload_files->paths.front(),
                                       ClipboardFilePromise::kMaxScreenshotBytes, &payload),
          "read transferred PNG");
    Check(payload.size() == offer->entries().front().size, "payload matches promised size");
    const auto png_readback = GetFormat(png);
    const auto mime_readback = GetFormat(RegisterClipboardFormatW(L"image/png"));
    Check(png_readback.size() >= payload.size() &&
              std::memcmp(png_readback.data(), payload.data(), payload.size()) == 0,
          "PNG read-back matches transferred payload");
    Check(mime_readback.size() >= payload.size() &&
              std::memcmp(mime_readback.data(), payload.data(), payload.size()) == 0,
          "image/png read-back matches transferred payload");
    saved_png = png_readback;
    Check(saved_png.size() > 65536, "multi-chunk PNG");
    Clipboard::ClearFileOffer();
    sender->Stop();
    receiver->Stop();
    std::printf("direction %d: PNG and DIB, %zu bytes, all pixels matched\n", direction + 1,
                saved_png.size());
  }

  // Ordinary text keeps text precedence even when accompanied by a bitmap.
  const wchar_t text[] = L"ordinary clipboard text";
  const auto* text_bytes = reinterpret_cast<const BYTE*>(text);
  {
    HGLOBAL text_mem = GlobalAlloc(GMEM_MOVEABLE, sizeof(text));
    HGLOBAL dib_mem = GlobalAlloc(GMEM_MOVEABLE, dib.size());
    Check(text_mem && dib_mem, "allocate text+dib");
    std::memcpy(GlobalLock(text_mem), text_bytes, sizeof(text));
    GlobalUnlock(text_mem);
    std::memcpy(GlobalLock(dib_mem), dib.data(), dib.size());
    GlobalUnlock(dib_mem);
    Check(OpenClipboard(owner) && EmptyClipboard() &&
              SetClipboardData(CF_UNICODETEXT, text_mem) &&
              SetClipboardData(CF_DIB, dib_mem) && CloseClipboard(),
          "publish text+dib");
  }
  auto text_image = Clipboard::GetScreenshot();
  Check(text_image && !*text_image && IsClipboardFormatAvailable(CF_UNICODETEXT),
        "text+bitmap keeps text precedence");

  // Ordinary copied .png file remains a file offer without bitmap formats.
  auto file = std::make_shared<ClipboardFilePromise>(
      std::vector<ClipboardFilePromise::Entry>{{1, "Screenshot.png", saved_png.size(), false}});
  Check(Clipboard::SetFileOffer(file), "ordinary PNG file offer");
  Check(IsClipboardFormatAvailable(RegisterClipboardFormatW(L"FileGroupDescriptorW")) &&
            !IsClipboardFormatAvailable(png) && !IsClipboardFormatAvailable(CF_DIB),
        "ordinary copied file keeps file formats");
  Clipboard::ClearFileOffer();
  DestroyWindow(owner);
  OleUninitialize();
  return 0;
}
