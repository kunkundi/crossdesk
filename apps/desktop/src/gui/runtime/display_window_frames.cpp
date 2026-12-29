#include "runtime/display_window_frames.h"

#include <display_stream_id.h>
#include <algorithm>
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

void DisplayWindowFrames::SetDisplays(std::span<const DisplayInfo> previous,
                                      std::span<const DisplayInfo> current) {
  std::lock_guard lock(mutex_);
  // Windows can reuse a slot without changing the stream or wire revision.
  // Remember even a change that was undone before a queued drop is replayed.
  const auto next = layout_generation_.load() + 1;
  const size_t count = current.size();
  for (size_t i = 0; i < std::min(changed_.size(), std::max(previous.size(), count)); ++i) {
    if (i >= count || current[i].width <= 0 || current[i].height <= 0)
      changed_[i] = 0;
    else if (i >= previous.size() || current[i] != previous[i])
      changed_[i] = next;
  }
  layout_generation_ = next;
  count_ = count;
  if (displays_.Live()) {
    std::erase_if(windows_, [&](const auto& entry) { return displays_.Slot(entry.first) < 0; });
    return;
  }
  if (size_t(legacy_.current) >= count) legacy_.current = 0;
  if (legacy_.pending >= int(count)) legacy_.pending = -1;
  if (!count) last_received_ = 0;
}

void DisplayWindowFrames::Request(int display) {
  std::lock_guard lock(mutex_);
  if (displays_.Live()) return;
  legacy_.pending = display;
  request_deadline_ = Clock::now() + std::chrono::seconds(2);
}

DisplayWindowFrames::Selection DisplayWindowFrames::Poll(Clock::time_point now) {
  std::lock_guard lock(mutex_);
  if (now >= request_deadline_) legacy_.pending = -1;
  if (follow_after_ != Clock::time_point{} && now >= follow_after_) {
    routing_ = false;
    follow_after_ = {};
  }
  return displays_.SelectionOr(legacy_);
}

std::shared_ptr<DisplayWindowFrame> DisplayWindowFrames::Open(
    int display, DisplayWindowFrame::Wakeup wakeup) {
  std::lock_guard lock(mutex_);
  const auto selection = displays_.SelectionOr(legacy_);
  if (display == selection.current || display == selection.pending || size_t(display) >= count_)
    return {};
  const auto stream = displays_.Stream(display);
  if (stream.empty()) return {};
  auto& target = windows_[stream];
  if (!target) target = std::make_shared<DisplayWindowFrame>(stream, std::move(wakeup));
  follow_after_ = {};
  routing_ = true;
  return target;
}

void DisplayWindowFrames::Close(int display) {
  std::lock_guard lock(mutex_);
  windows_.erase(displays_.Stream(display));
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
  legacy_.pending = -1;
  last_received_ = 0;
}

int DisplayWindowFrames::Deliver(std::string_view stream, const MiniRtcVideoFrame& frame) {
  int slot = -1;
  std::unique_lock lock(mutex_);
  const bool live = displays_.Live();
  if (live) {
    slot = displays_.Slot(stream);
    if (slot < 0) return -1;
  } else if (stream.starts_with("Display")) {
    const auto digits = stream.substr(7);
    if (digits.empty() || digits.front() == '0') return -1;
    const auto end = digits.data() + digits.size();
    const auto [ptr, error] = std::from_chars(digits.data(), end, slot);
    if (error != std::errc{} || ptr != end || slot <= 0) return -1;
    --slot;
  }
  std::shared_ptr<DisplayWindowFrame> target;
  if (slot < 0) {
    if (routing_) return -1;
    // Legacy unnamed streams have no other way to identify a switch.
    slot = legacy_.pending >= 0 ? legacy_.pending : legacy_.current;
  }
  if (count_ && size_t(slot) >= count_) return -1;
  if (routing_) {
    const auto found = windows_.find(std::string(stream));
    if (found != windows_.end()) target = found->second;
    if (!live && !target && slot != legacy_.current && slot != legacy_.pending) return -1;
  }
  if (!target) {
    // Display decoders can finish out of order across a switch.
    if (frame.received_timestamp && frame.received_timestamp < last_received_) return -1;
    if (live && !displays_.AcceptFrame(stream)) return -1;
    last_received_ = frame.received_timestamp;
    if (!live) {
      legacy_.current = slot;
      if (legacy_.pending == slot) legacy_.pending = -1;
    }
    return slot;
  }
  lock.unlock();
  target->Update(frame);
  return -1;
}

}  // namespace crossdesk::gui_detail
