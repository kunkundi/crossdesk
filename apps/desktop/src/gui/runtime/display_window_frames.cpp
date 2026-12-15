#include "runtime/display_window_frames.h"

#include <display_stream_id.h>
#include <charconv>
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

void DisplayWindowFrames::SetDisplayCount(size_t count) {
  std::lock_guard lock(mutex_);
  count_ = count;
  if (size_t(selection_.current) >= count) selection_.current = 0;
  if (selection_.pending >= int(count)) selection_.pending = -1;
  if (!count) last_received_ = 0;
}

void DisplayWindowFrames::Request(int display) {
  std::lock_guard lock(mutex_);
  selection_.pending = display;
  request_deadline_ = Clock::now() + std::chrono::seconds(2);
}

DisplayWindowFrames::Selection DisplayWindowFrames::Poll(Clock::time_point now) {
  std::lock_guard lock(mutex_);
  if (now >= request_deadline_) selection_.pending = -1;
  if (follow_after_ != Clock::time_point{} && now >= follow_after_) {
    routing_ = false;
    follow_after_ = {};
  }
  return selection_;
}

std::shared_ptr<DisplayWindowFrame> DisplayWindowFrames::Open(
    int display, DisplayWindowFrame::Wakeup wakeup) {
  const auto stream = MakeDisplayStreamId(display);
  std::lock_guard lock(mutex_);
  if (display == selection_.current || display == selection_.pending || size_t(display) >= count_)
    return {};
  auto& target = windows_[stream];
  if (!target) target = std::make_shared<DisplayWindowFrame>(stream, std::move(wakeup));
  follow_after_ = {};
  routing_ = true;
  return target;
}

void DisplayWindowFrames::Close(int display) {
  std::lock_guard lock(mutex_);
  windows_.erase(MakeDisplayStreamId(display));
}

void DisplayWindowFrames::Unsubscribed() {
  std::lock_guard lock(mutex_);
  // Media and reliable control are independent. Drain queued secondary
  // frames before following the host's single stream again.
  if (windows_.empty() && routing_ && follow_after_ == Clock::time_point{})
    follow_after_ = Clock::now() + std::chrono::milliseconds(500);
}

void DisplayWindowFrames::Reset() {
  std::lock_guard lock(mutex_);
  windows_.clear();
  routing_ = false;
  follow_after_ = {};
  selection_.pending = -1;
  last_received_ = 0;
}

int DisplayWindowFrames::Deliver(std::string_view stream, const MiniRtcVideoFrame& frame) {
  int slot = -1;
  if (stream.starts_with("Display")) {
    const auto digits = stream.substr(7);
    if (digits.empty() || digits.front() == '0') return -1;
    const auto end = digits.data() + digits.size();
    const auto [ptr, error] = std::from_chars(digits.data(), end, slot);
    if (error != std::errc{} || ptr != end || slot <= 0) return -1;
    --slot;
  }
  std::shared_ptr<DisplayWindowFrame> target;
  {
    std::lock_guard lock(mutex_);
    if (slot < 0) {
      if (routing_) return -1;
      // Legacy unnamed streams have no other way to identify a switch.
      slot = selection_.pending >= 0 ? selection_.pending : selection_.current;
    }
    if (count_ && size_t(slot) >= count_) return -1;
    if (routing_) {
      const auto found = windows_.find(std::string(stream));
      if (found != windows_.end()) target = found->second;
      if (!target && slot != selection_.current && slot != selection_.pending) return -1;
    }
    if (!target) {
      // Display decoders can finish out of order across a switch.
      if (frame.received_timestamp && frame.received_timestamp < last_received_) return -1;
      last_received_ = frame.received_timestamp;
      selection_.current = slot;
      if (selection_.pending == slot) selection_.pending = -1;
      return slot;
    }
  }
  target->Update(frame);
  return -1;
}

}  // namespace crossdesk::gui_detail
