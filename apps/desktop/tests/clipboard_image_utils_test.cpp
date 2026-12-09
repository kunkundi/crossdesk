#include "clipboard_file_promise.h"
#include "clipboard_image_utils.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace std::chrono_literals;

bool ExpectTrue(const char* name, bool condition) {
  if (condition) return true;
  std::cerr << "FAIL: " << name << "\n";
  return false;
}

std::vector<uint8_t> MakeMinimalPngBytes() {
  // Valid 1x1 transparent PNG (67 bytes).
  return {
      0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D,
      0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
      0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4, 0x89, 0x00, 0x00, 0x00,
      0x0A, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9C, 0x63, 0x00, 0x01, 0x00, 0x00,
      0x05, 0x00, 0x01, 0x0D, 0x0A, 0x2D, 0xB4, 0x00, 0x00, 0x00, 0x00, 0x49,
      0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82,
  };
}

bool TestPngValidationAndDimensions() {
  bool ok = true;
  const auto png = MakeMinimalPngBytes();
  ok &= ExpectTrue("valid PNG passes IsPngBytes",
                   crossdesk::clipboard_image::IsPngBytes(png.data(), png.size()));
  ok &= ExpectTrue("nullptr fails IsPngBytes",
                   !crossdesk::clipboard_image::IsPngBytes(nullptr, png.size()));
  ok &= ExpectTrue("truncated PNG fails IsPngBytes",
                   !crossdesk::clipboard_image::IsPngBytes(png.data(), 32));

  auto bad_sig = png;
  bad_sig[0] = 0x00;
  ok &= ExpectTrue("bad signature fails IsPngBytes",
                   !crossdesk::clipboard_image::IsPngBytes(bad_sig.data(), bad_sig.size()));

  auto bad_ihdr = png;
  bad_ihdr[12] = 'X';
  ok &= ExpectTrue("missing IHDR fails IsPngBytes",
                   !crossdesk::clipboard_image::IsPngBytes(bad_ihdr.data(), bad_ihdr.size()));

  constexpr uint64_t kLimit = crossdesk::ClipboardFilePromise::kMaxScreenshotBytes;
  ok &= ExpectTrue("1080p dimensions valid",
                   crossdesk::clipboard_image::IsValidDimensions(1920, 1080, kLimit));
  ok &= ExpectTrue("4K dimensions valid",
                   crossdesk::clipboard_image::IsValidDimensions(3840, 2160, kLimit));
  ok &= ExpectTrue("zero width invalid",
                   !crossdesk::clipboard_image::IsValidDimensions(0, 100, kLimit));
  ok &= ExpectTrue("zero height invalid",
                   !crossdesk::clipboard_image::IsValidDimensions(100, 0, kLimit));
  ok &= ExpectTrue("width > 16384 invalid",
                   !crossdesk::clipboard_image::IsValidDimensions(16385, 1, kLimit));
  ok &= ExpectTrue("exceeding max_rgba_bytes invalid",
                   !crossdesk::clipboard_image::IsValidDimensions(8192, 8192, kLimit));
  return ok;
}

bool TestFingerprintDetection() {
  bool ok = true;
  ok &= ExpectTrue("empty fingerprint",
                   crossdesk::clipboard_image::ComputeFingerprint(nullptr, 0).empty());

  std::vector<uint8_t> small(4096, 0x11);
  const auto fp1 = crossdesk::clipboard_image::ComputeFingerprint(small.data(), small.size());
  const auto fp2 = crossdesk::clipboard_image::ComputeFingerprint(small.data(), small.size());
  ok &= ExpectTrue("small fingerprint deterministic", !fp1.empty() && fp1 == fp2);
  small[2048] ^= 0xFF;
  const auto fp3 = crossdesk::clipboard_image::ComputeFingerprint(small.data(), small.size());
  ok &= ExpectTrue("small fingerprint detects edit", fp3 != fp1);

  std::vector<uint8_t> large(512 * 1024, 0x22);
  const auto lfp1 = crossdesk::clipboard_image::ComputeFingerprint(large.data(), large.size());
  large[10] ^= 0x01;
  const auto lfp_head = crossdesk::clipboard_image::ComputeFingerprint(large.data(), large.size());
  ok &= ExpectTrue("large fingerprint detects head change", lfp_head != lfp1);

  large[10] ^= 0x01;
  large[large.size() - 10] ^= 0x01;
  const auto lfp_tail = crossdesk::clipboard_image::ComputeFingerprint(large.data(), large.size());
  ok &= ExpectTrue("large fingerprint detects tail change", lfp_tail != lfp1);

  large.push_back(0x33);
  const auto lfp_size = crossdesk::clipboard_image::ComputeFingerprint(large.data(), large.size());
  ok &= ExpectTrue("large fingerprint detects size change", lfp_size != lfp_tail);
  return ok;
}

bool TestPngFileRoundTrip() {
  bool ok = true;
  const auto png = MakeMinimalPngBytes();
  std::error_code ec;
  const auto temp_dir =
      std::filesystem::temp_directory_path(ec) / "crossdesk-clipboard-image-utils-test";
  std::filesystem::remove_all(temp_dir, ec);
  std::filesystem::create_directories(temp_dir, ec);
  const auto path = temp_dir / "Screenshot.png";

  ok &= ExpectTrue(
      "WritePngFile succeeds for valid PNG",
      crossdesk::clipboard_image::WritePngFile(
          path, png.data(), png.size(), crossdesk::ClipboardFilePromise::kMaxScreenshotBytes));

  std::vector<uint8_t> loaded;
  ok &= ExpectTrue(
      "ReadPngFile succeeds and matches bytes",
      crossdesk::clipboard_image::ReadPngFile(
          path, crossdesk::ClipboardFilePromise::kMaxScreenshotBytes, &loaded) &&
          loaded == png);

  ok &= ExpectTrue("ReadPngFile rejects oversized file",
                   !crossdesk::clipboard_image::ReadPngFile(path, png.size() - 1, &loaded));

  const std::vector<uint8_t> not_png(64, 'A');
  ok &= ExpectTrue(
      "WritePngFile rejects non-PNG bytes",
      !crossdesk::clipboard_image::WritePngFile(
          temp_dir / "bad.png", not_png.data(), not_png.size(),
          crossdesk::ClipboardFilePromise::kMaxScreenshotBytes));

  std::filesystem::remove_all(temp_dir, ec);
  return ok;
}

bool TestPromiseScreenshotMetadataAndWaitFor() {
  bool ok = true;

  crossdesk::ClipboardFilePromise screenshot_offer(
      {{1, "Screenshot.png", 1024, /*screenshot=*/true}});
  ok &= ExpectTrue("single screenshot entry is screenshot offer",
                   screenshot_offer.IsScreenshotOffer());

  crossdesk::ClipboardFilePromise regular_png_file(
      {{1, "Screenshot.png", 1024, /*screenshot=*/false}});
  ok &= ExpectTrue("ordinary .png file is NOT screenshot offer",
                   !regular_png_file.IsScreenshotOffer());

  crossdesk::ClipboardFilePromise multi_offer(
      {{1, "a.png", 512, true}, {2, "b.png", 512, true}});
  ok &= ExpectTrue("multi-entry offer is NOT screenshot offer",
                   !multi_offer.IsScreenshotOffer());

  // Snapshot content equality helper.
  crossdesk::ClipboardFilePromise::ScreenshotSnapshot s1{
      [](const std::filesystem::path&) { return true; }, 0x1234, 500};
  crossdesk::ClipboardFilePromise::ScreenshotSnapshot s2{
      [](const std::filesystem::path&) { return true; }, 0x1234, 500};
  crossdesk::ClipboardFilePromise::ScreenshotSnapshot s3{
      [](const std::filesystem::path&) { return true; }, 0x5678, 500};
  crossdesk::ClipboardFilePromise::ScreenshotSnapshot empty{};
  ok &= ExpectTrue("same hash/size snapshots match", s1.SameContent(s2));
  ok &= ExpectTrue("different hash snapshots differ", !s1.SameContent(s3));
  ok &= ExpectTrue("empty vs non-empty snapshots differ", !s1.SameContent(empty));

  // WaitFor resolves when background thread finishes transfer.
  auto promise = std::make_shared<crossdesk::ClipboardFilePromise>(
      std::vector<crossdesk::ClipboardFilePromise::Entry>{{1, "Screenshot.png", 67, true}});
  std::atomic<int> request_count{0};
  promise->SetRequest([promise, &request_count] {
    ++request_count;
    std::thread([promise] {
      std::this_thread::sleep_for(20ms);
      auto files = std::make_shared<crossdesk::ClipboardFilePromise::Files>();
      files->paths.push_back("/tmp/mock-screenshot.png");
      promise->Resolve(std::move(files));
    }).detach();
  });
  const auto resolved = promise->WaitFor(2000ms);
  ok &= ExpectTrue("WaitFor resolves asynchronously",
                   resolved && resolved->paths.size() == 1 && request_count.load() == 1);

  // WaitFor times out cleanly when peer stalls.
  auto stalled = std::make_shared<crossdesk::ClipboardFilePromise>(
      std::vector<crossdesk::ClipboardFilePromise::Entry>{{2, "Screenshot.png", 67, true}});
  stalled->SetRequest([] {});
  const auto timed_out = stalled->WaitFor(40ms);
  ok &= ExpectTrue("WaitFor returns nullptr on timeout", timed_out == nullptr);

  // WaitFor wakes immediately when cancelled.
  auto cancellable = std::make_shared<crossdesk::ClipboardFilePromise>(
      std::vector<crossdesk::ClipboardFilePromise::Entry>{{3, "Screenshot.png", 67, true}});
  cancellable->SetRequest([cancellable] {
    std::thread([cancellable] {
      std::this_thread::sleep_for(20ms);
      cancellable->Cancel();
    }).detach();
  });
  const auto start = std::chrono::steady_clock::now();
  const auto cancelled = cancellable->WaitFor(5000ms);
  const auto elapsed = std::chrono::steady_clock::now() - start;
  ok &= ExpectTrue("WaitFor returns nullptr on cancel", cancelled == nullptr);
  ok &= ExpectTrue("WaitFor wakes promptly on cancel", elapsed < 1000ms);

  return ok;
}

}  // namespace

int main() {
  bool ok = true;
  ok &= TestPngValidationAndDimensions();
  ok &= TestFingerprintDetection();
  ok &= TestPngFileRoundTrip();
  ok &= TestPromiseScreenshotMetadataAndWaitFor();
  return ok ? 0 : 1;
}
