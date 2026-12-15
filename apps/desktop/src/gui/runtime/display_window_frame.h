#ifndef CROSSDESK_DISPLAY_WINDOW_FRAME_H_
#define CROSSDESK_DISPLAY_WINDOW_FRAME_H_

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

#include "platform/video_renderer.h"
#include "rendering/slint_video_presenter.h"

namespace crossdesk::gui_detail {

struct DisplayWindowFrame {
  using Presenter = SlintVideoPresenter<ui::DisplayWindow>;
  using Wakeup = std::shared_ptr<const std::function<void()>>;

  DisplayWindowFrame(std::string stream, Wakeup wakeup);
  void Update(const MiniRtcVideoFrame& frame);
  void MarkDirty();

  const std::string stream;
  const std::shared_ptr<VideoRenderer> renderer;
  std::atomic<bool> visible{true};
  std::atomic<bool> dirty{false};
  std::mutex mutex;
  Presenter::Frame latest;
  std::chrono::steady_clock::time_point updated{};

 private:
  const Wakeup wakeup_;
  std::shared_ptr<std::vector<unsigned char>> scratch_;
};

}  // namespace crossdesk::gui_detail

#endif
