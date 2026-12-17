/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-09
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _WGC_PLUGIN_CAPTURER_H_
#define _WGC_PLUGIN_CAPTURER_H_

#include <Windows.h>
#include <atomic>
#include <filesystem>
#include <memory>
#include <utility>
#include "captured_cursor_state.h"
#include "wgc_plugin_api.h"

namespace crossdesk {
class WgcPluginCapturer final : public ScreenCapturer {
 public:
  using CreateFn = ScreenCapturer* (*)();
  using DestroyFn = void (*)(ScreenCapturer*);
  using SetCursorFn = decltype(&CrossDeskSetWgcCursorCapture);
  using FrameCursorFn = decltype(&CrossDeskWgcFrameCapturesCursor);

  // The rate source, when supplied, outlives the plugin instance.
  static std::unique_ptr<ScreenCapturer> Create(const std::atomic<int>* frame_rate = nullptr) {
    wchar_t module_path[MAX_PATH] = {0};
    const DWORD len = GetModuleFileNameW(nullptr, module_path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
      return nullptr;
    }
    const auto plugin_path =
        std::filesystem::path(module_path).parent_path() / L"wgc_plugin.dll";

    HMODULE module = LoadLibraryW(plugin_path.c_str());
    if (!module) {
      return nullptr;
    }

    auto create_fn = reinterpret_cast<CreateFn>(
        GetProcAddress(module, "CrossDeskCreateWgcCapturer"));
    auto destroy_fn = reinterpret_cast<DestroyFn>(
        GetProcAddress(module, "CrossDeskDestroyWgcCapturer"));
    if (!create_fn || !destroy_fn) {
      FreeLibrary(module);
      return nullptr;
    }

    auto create_with_rate = reinterpret_cast<decltype(&CrossDeskCreateWgcCapturerWithFrameRate)>(
        GetProcAddress(module, "CrossDeskCreateWgcCapturerWithFrameRate"));
    const auto read_rate = [](const void* context) {
      return static_cast<const std::atomic<int>*>(context)->load(std::memory_order_relaxed);
    };
    ScreenCapturer* impl = frame_rate && create_with_rate
        ? create_with_rate(read_rate, frame_rate) : create_fn();
    if (!impl) {
      FreeLibrary(module);
      return nullptr;
    }

    return std::unique_ptr<ScreenCapturer>(
        new WgcPluginCapturer(module, impl, destroy_fn));
  }

  ~WgcPluginCapturer() override {
    destroy_fn_(impl_);
    FreeLibrary(module_);
  }

  int Init(const int fps, cb_desktop_data cb) override {
    return impl_->Init(fps, [this, cb = std::move(cb)](
        unsigned char* data, int size, int width, int height,
        const char* stream_id, const MiniRtcNativeVideoFrame* native_frame) {
      bool embedded = false;
      if (frame_cursor_fn_) {
        embedded = frame_cursor_fn_();
      } else if (legacy_capture_cursor_.load(std::memory_order_relaxed)) {
        CURSORINFO info{};
        info.cbSize = sizeof(info);
        embedded = GetCursorInfo(&info) && (info.flags & CURSOR_SHOWING) != 0;
      }
      // The plugin has its own globals. Bridge only this callback's metadata
      // into the executable before the wrapper accepts/publishes the frame.
      CapturedFrameScope frame_scope({embedded, frame_repeat_fn_ && frame_repeat_fn_(), "WGC"});
      cb(data, size, width, height, stream_id, native_frame);
    });
  }
  int Destroy() override { return impl_->Destroy(); }
  int Start(bool show_cursor) override {
    if (!frame_cursor_fn_) {
      legacy_capture_cursor_.store(show_cursor, std::memory_order_relaxed);
    }
    return impl_->Start(show_cursor);
  }
  bool ReportsIdleFrames() const { return frame_repeat_fn_ != nullptr; }
  bool SetPointerRefresh(bool enabled) {
    if (!pointer_refresh_fn_) return false;
    pointer_refresh_fn_(impl_, enabled);
    return true;
  }
  int SetCursorCapture(bool enabled) {
    if (set_cursor_fn_) return set_cursor_fn_(impl_, enabled);
    // Older plugins only apply the cursor setting at startup.
    const int ret = impl_->Stop();
    return ret == 0 ? Start(enabled) : ret;
  }
  int Stop() override { return impl_->Stop(); }
  int Pause(int monitor_index) override {
    return impl_->Pause(monitor_index);
  }
  int Resume(int monitor_index) override {
    return impl_->Resume(monitor_index);
  }
  std::vector<DisplayInfo> GetDisplayInfoList() override {
    return impl_->GetDisplayInfoList();
  }
  int GetCurrentMonitorIndex() const override { return monitor_index_.load(); }
  int SwitchTo(int monitor_index) override {
    const int result = impl_->SwitchTo(monitor_index);
    if (result == 0) monitor_index_ = monitor_index;
    return result;
  }
  int ResetToInitialMonitor() override {
    const int result = impl_->ResetToInitialMonitor();
    if (result == 0) monitor_index_ = 0;
    return result;
  }

 private:
  WgcPluginCapturer(HMODULE module, ScreenCapturer* impl, DestroyFn destroy_fn)
      : module_(module), impl_(impl), destroy_fn_(destroy_fn) {
    set_cursor_fn_ = reinterpret_cast<SetCursorFn>(
        GetProcAddress(module, "CrossDeskSetWgcCursorCapture"));
    frame_cursor_fn_ = reinterpret_cast<FrameCursorFn>(
        GetProcAddress(module, "CrossDeskWgcFrameCapturesCursor"));
    frame_repeat_fn_ = reinterpret_cast<decltype(frame_repeat_fn_)>(
        GetProcAddress(module, "CrossDeskWgcFrameIsRepeat"));
    pointer_refresh_fn_ = reinterpret_cast<decltype(pointer_refresh_fn_)>(
        GetProcAddress(module, "CrossDeskSetWgcPointerRefresh"));
    // Use the legacy restart path unless both parts of the extension exist.
    if (!frame_cursor_fn_) set_cursor_fn_ = nullptr;
  }

  // Create() validates these before constructing the wrapper.
  HMODULE module_;
  ScreenCapturer* impl_;
  DestroyFn destroy_fn_;
  decltype(&CrossDeskSetWgcPointerRefresh) pointer_refresh_fn_ = nullptr;
  decltype(&CrossDeskWgcFrameIsRepeat) frame_repeat_fn_ = nullptr;
  SetCursorFn set_cursor_fn_ = nullptr;
  FrameCursorFn frame_cursor_fn_ = nullptr;
  std::atomic<bool> legacy_capture_cursor_{false};
  // WGC starts on slot zero. Track successful switches here so a topology
  // refresh can preserve the selection even with older plugin vtables.
  std::atomic<int> monitor_index_{0};
};

}  // namespace crossdesk

#endif
