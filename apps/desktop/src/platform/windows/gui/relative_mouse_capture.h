#ifndef CROSSDESK_WINDOWS_RELATIVE_MOUSE_CAPTURE_H_
#define CROSSDESK_WINDOWS_RELATIVE_MOUSE_CAPTURE_H_

#include <windows.h>

#include <cstdint>
#include <functional>

namespace crossdesk {

// UI-thread-only capture for a middle-button game drag. Legacy button events
// still go through Slint; WM_INPUT supplies motion even at the screen edge.
class RelativeMouseCapture {
 public:
  ~RelativeMouseCapture();
  RelativeMouseCapture() = default;
  RelativeMouseCapture(const RelativeMouseCapture&) = delete;
  RelativeMouseCapture& operator=(const RelativeMouseCapture&) = delete;

  bool Start(HWND window, std::function<void(LONG, LONG)> motion,
             std::function<void()> cancel);
  void Stop();
  void Flush();
  bool Active() const { return window_ != nullptr; }

 private:
  static LRESULT CALLBACK WindowProc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
  HWND window_ = nullptr;
  RAWINPUTDEVICE previous_device_{};
  bool had_previous_device_ = false;
  bool restore_unclipped_ = true;
  RECT previous_clip_{}, capture_clip_{};
  int64_t pending_x_ = 0, pending_y_ = 0;
  std::function<void(LONG, LONG)> motion_;
  std::function<void()> cancel_;
};

}  // namespace crossdesk

#endif
