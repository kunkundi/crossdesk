/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-24
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _MAXIMIZED_WINDOW_RECOVERY_H_
#define _MAXIMIZED_WINDOW_RECOVERY_H_

#include <Windows.h>

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace crossdesk {

// The shell can finish moving windows after CCD has confirmed the new paths.
// Run independently of the taskbar repair snapshot, including on VDD entry.
class OffscreenWindowRecovery {
 public:
  bool Poll();

 private:
  static BOOL CALLBACK Check(HWND hwnd, LPARAM context);
  std::map<HWND, unsigned> attempts_;
  int width_ = 0, height_ = 0;
  ULONGLONG next_ = 0, deadline_ = 0;
};

// Keep the baseline from before a temporary mode change. Only the thread
// performing that change owns and polls the snapshot.
class MaximizedWindowRecovery {
 public:
  explicit MaximizedWindowRecovery(const std::string& display = {});
  void BeforeRestore(bool leaving_virtual_display);
  bool Poll(bool desktop_ready = true);
  // After releasing the display and snapshot lock, recheck a repaired
  // custom frame once if the user opens it during the handoff.
  bool PollReopened();
  size_t size() const { return windows_.size(); }

 private:
  struct Window {
    HWND hwnd{};
    DWORD thread{}, process{};
    LONG style{};
    UINT dpi{};
    RECT bounds{}, client{};
    UINT border_x{}, border_y{};
    MONITORINFOEXW monitor{};
    WINDOWPLACEMENT placement{};
    bool zoomed{};
    bool retryable{};

    const char* Read(HWND window, const Window* original = nullptr);
    bool SameWindow(const Window& current) const;
    bool SameState(const Window& current) const;
    bool Minimized() const { return placement.showCmd == SW_SHOWMINIMIZED; }
    bool CustomMaximized() const { return zoomed && !(style & WS_CAPTION); }
    bool Fullscreen() const;
    bool CoversWorkArea() const;
    bool HasMonitorFrame() const;
    bool HasMinimizedMonitorFrame() const;
    bool NeedsRepair(const Window& current) const;
    bool NeedsNormalPlacement(const Window& current) const;
    bool Repair(const Window& current, bool fallback) const;
    void Log(const char* stage, const char* reason) const;
  };

  struct Candidate {
    Window original;
    Window last;
    RECT virtual_restore_frame{};
    ULONGLONG stable_since{}, requested_at{};
    unsigned requests{};
    bool normal_requested{};
    const char* waiting = "desktop";
  };

  struct UserActivity;
  static BOOL CALLBACK Save(HWND window, LPARAM context);
  std::shared_ptr<UserActivity> activity_;
  std::vector<Candidate> windows_;
  std::vector<Window> waiting_for_open_;
  ULONGLONG reopen_deadline_ = 0;
  RECT taskbar_{};
  ULONGLONG next_poll_ = 0;
  ULONGLONG deadline_ = 0;
};

}  // namespace crossdesk

#endif
