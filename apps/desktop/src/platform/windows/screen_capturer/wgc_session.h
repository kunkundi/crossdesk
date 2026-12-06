#ifndef _WGC_SESSION_H_
#define _WGC_SESSION_H_

#include <Windows.h>

#include <chrono>

namespace crossdesk {

class WgcSession {
 public:
  struct wgc_session_frame {
    unsigned int width;
    unsigned int height;
    unsigned int row_pitch;

    const unsigned char* data;
    bool cursor_captured;
  };

  class wgc_session_observer {
   public:
    virtual ~wgc_session_observer() {}
    virtual void OnFrame(const wgc_session_frame& frame, int id) = 0;
    virtual void FrameAvailable() = 0;
    virtual void RepeatFrame(int id) = 0;
  };

 public:
  virtual void Release() = 0;

  virtual int Initialize(HWND hwnd) = 0;
  virtual int Initialize(HMONITOR hmonitor) = 0;

  virtual void RegisterObserver(wgc_session_observer* observer) = 0;

  virtual int Start(bool show_cursor) = 0;
  virtual int Stop() = 0;

  virtual int Pause() = 0;
  virtual int Resume() = 0;
  // Returns the next scheduled repeat deadline, or a default time_point when
  // no cached delivery is pending.
  virtual std::chrono::steady_clock::time_point Sample(
      int fps, bool pointer_changed) = 0;

  virtual ~WgcSession() {};
};
}  // namespace crossdesk
#endif
