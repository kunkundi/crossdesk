#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include "web_clipboard_protocol.h"

namespace clip = crossdesk::web_clipboard;

namespace {

int failures = 0;

void Check(bool condition, const char* name) {
  if (!condition) {
    std::cerr << "FAIL: " << name << "\n";
    ++failures;
  }
}

std::string Png(size_t size) {
  std::string png = "\x89PNG\r\n\x1a\n";
  if (size > png.size()) png.resize(size, 'x');
  return png;
}

}  // namespace

int main() {
  const auto capabilities = clip::CapabilitiesFrame(clip::kCapabilityImage);
  Check(capabilities.size() == clip::kHeaderBytes + 4,
        "capabilities frame size");
  Check(clip::Read32(capabilities.data()) == clip::kCapabilities,
        "capabilities kind");
  Check(clip::Read32(capabilities.data() + clip::kHeaderBytes) ==
            clip::kCapabilityImage,
        "capabilities bits");

  const std::string image = Png(40 * 1024);
  std::vector<std::string> frames;
  Check(clip::SendImage(image, 7, 16 * 1024,
                        [&frames](const std::string& frame) {
                          frames.push_back(frame);
                          return true;
                        }),
        "send image");
  Check(frames.size() > 1, "image is chunked");

  clip::ImageAssembler assembler;
  std::string assembled;
  for (const auto& frame : frames) assembled = assembler.Receive(frame);
  Check(!assembled.empty(), "image assembled");
  Check(assembled.size() == image.size() + clip::kHeaderBytes,
        "assembled frame size");
  Check(std::string_view(assembled.data() + clip::kHeaderBytes,
                         image.size()) == image,
        "assembled payload");

  clip::ImageAssembler invalid;
  const std::string not_png = "not a png";
  Check(invalid
            .Receive(clip::Frame(clip::kImage, 1,
                                 static_cast<uint32_t>(not_png.size()), 0,
                                 not_png))
            .empty(),
        "non-PNG payload rejected");

  Check(!clip::SendImage(Png(clip::kMaxImageBytes + 1), 1, 16 * 1024,
                         [](const std::string&) { return true; }),
        "oversized image rejected");

  clip::ImageAssembler out_of_order;
  const std::string second = Png(20 * 1024);
  std::vector<std::string> second_frames;
  clip::SendImage(second, 3, 16 * 1024, [&second_frames](const std::string& f) {
    second_frames.push_back(f);
    return true;
  });
  if (second_frames.size() > 1) {
    Check(out_of_order.Receive(second_frames[1]).empty(),
          "out-of-order chunk resets");
  }

  if (failures) {
    std::cerr << failures << " failure(s)\n";
    return 1;
  }
  std::cout << "web_clipboard_protocol_test passed\n";
  return 0;
}
