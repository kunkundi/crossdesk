#include "runtime/display_window_frames.h"

#include <display_stream_id.h>
#include <libyuv.h>
#include <vector>

#include "runtime/display_window_frame.h"

namespace crossdesk::gui_detail {

void DisplayWindowFrame::Update(const MiniRtcVideoFrame& frame) {
  if (!visible.load(std::memory_order_relaxed)) return;
  const auto now = std::chrono::steady_clock::now();
  const auto* native = frame.native_frame;
  if (native && (native->struct_size < sizeof(MiniRtcNativeVideoFrame) ||
                 !native->owner || !native->copy_to_nv12)) return;
  const int w = native ? native->width : frame.width;
  const int h = native ? native->height : frame.height;
  if (w <= 0 || h <= 0 || (w & 1) || (h & 1) || w > 16384 || h > 16384) return;
  const size_t pixel_count = size_t(w) * h;
  const auto bytes = pixel_count * 3 / 2;
  const auto* data = reinterpret_cast<const uint8_t*>(frame.data);
  if (native) {
    thread_local std::vector<uint8_t> nv12;
    nv12.resize(bytes);
    if (native->copy_to_nv12(native->owner, nv12.data(), bytes) != 0) return;
    data = nv12.data();
  } else if (!data || frame.size < bytes) {
    return;
  }
  slint::SharedPixelBuffer<slint::Rgba8Pixel> buffer(w, h);
  if (libyuv::NV12ToABGR(data, w, data + pixel_count, w,
                          reinterpret_cast<uint8_t*>(buffer.begin()), w * 4, w, h))
    return;
  std::lock_guard lock(mutex);
  if (now < updated) return;
  pixels = std::move(buffer);
  updated = now;
}

std::shared_ptr<DisplayWindowFrame> DisplayWindowFrames::Open(int display) {
  std::lock_guard lock(mutex_);
  auto& target = windows_[MakeDisplayStreamId(display)];
  if (!target) target = std::make_shared<DisplayWindowFrame>();
  routing_ = true;
  return target;
}

void DisplayWindowFrames::Close(int display) {
  std::lock_guard lock(mutex_);
  windows_.erase(MakeDisplayStreamId(display));
}

void DisplayWindowFrames::Reset() {
  std::lock_guard lock(mutex_);
  windows_.clear();
  routing_ = false;
}

bool DisplayWindowFrames::Deliver(std::string_view stream, int selected,
                                  const MiniRtcVideoFrame& frame) {
  if (!routing_) return true;
  std::shared_ptr<DisplayWindowFrame> target;
  {
    std::lock_guard lock(mutex_);
    const auto found = windows_.find(std::string(stream));
    if (found != windows_.end()) target = found->second;
  }
  if (target) target->Update(frame);
  return stream == MakeDisplayStreamId(selected);
}

}  // namespace crossdesk::gui_detail
