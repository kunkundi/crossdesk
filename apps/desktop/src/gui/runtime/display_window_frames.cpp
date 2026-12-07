#include "runtime/display_window_frames.h"

#include <display_stream_id.h>
#include <cstring>
#include <utility>

#include "runtime/display_window_frame.h"

namespace crossdesk::gui_detail {

DisplayWindowFrame::DisplayWindowFrame(std::string stream, Wakeup wakeup)
    : stream(std::move(stream)), renderer(CreateVideoRenderer()), wakeup_(std::move(wakeup)) {}

void DisplayWindowFrame::MarkDirty() {
  dirty = true;
  if (wakeup_) (*wakeup_)();
}

void DisplayWindowFrame::Update(const MiniRtcVideoFrame& frame) {
  if (!visible.load(std::memory_order_relaxed)) return;
  const auto now = std::chrono::steady_clock::now();
  const auto* native = frame.native_frame;
  if (native && (native->struct_size < sizeof(MiniRtcNativeVideoFrame) ||
                 !native->owner || !native->copy_to_nv12)) return;
  const int w = native ? native->width : frame.width;
  const int h = native ? native->height : frame.height;
  if (w <= 0 || h <= 0 || (w & 1) || (h & 1) || w > 16384 || h > 16384) return;
  const size_t bytes = size_t(w) * h * 3 / 2;
  const auto* data = reinterpret_cast<const uint8_t*>(frame.data);
  if (!native && (!data || frame.size < bytes)) return;

  {
    std::lock_guard lock(mutex);
    if (now < updated) return;
    auto result = VideoRenderer::SubmitResult::failed;
    if (renderer->IsActive()) {
      result = native ? renderer->SubmitNativeFrame(stream, *native)
                      : renderer->SubmitNv12(stream, data, bytes, w, h);
    }
    if (result == VideoRenderer::SubmitResult::failed) {
      // Keep a packed frame for software presentation and for seeding a
      // native surface that is still being attached. The UI may own a snapshot.
      if (scratch_.use_count() != 1)
        scratch_ = std::make_shared<std::vector<unsigned char>>();
      scratch_->resize(bytes);
      if (native) {
        if (native->copy_to_nv12(native->owner, scratch_->data(), bytes) != 0) {
          return;
        }
      } else {
        std::memcpy(scratch_->data(), data, bytes);
      }
      if (renderer->IsActive())
        result = renderer->SubmitNv12(stream, scratch_->data(), bytes, w, h);
    }
    if (result == VideoRenderer::SubmitResult::dropped ||
        result == VideoRenderer::SubmitResult::not_selected) return;
    if (result == VideoRenderer::SubmitResult::submitted) latest.nv12.reset();
    else latest.nv12.swap(scratch_);
    latest.width = w;
    latest.height = h;
    ++latest.sequence;
    updated = now;
  }
  MarkDirty();
}

std::shared_ptr<DisplayWindowFrame> DisplayWindowFrames::Open(
    int display, DisplayWindowFrame::Wakeup wakeup) {
  const auto stream = MakeDisplayStreamId(display);
  std::lock_guard lock(mutex_);
  auto& target = windows_[stream];
  if (!target) target = std::make_shared<DisplayWindowFrame>(stream, std::move(wakeup));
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
