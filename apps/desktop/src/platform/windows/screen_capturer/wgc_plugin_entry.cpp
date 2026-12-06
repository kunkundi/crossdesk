#include <mutex>

#include "captured_cursor_state.h"
#include "path_manager.h"
#include "rd_log.h"
#include "screen_capturer_wgc.h"
#include "wgc_plugin_api.h"

namespace {

void InitializePluginLogger() {
  static std::once_flag once;
  std::call_once(once, []() {
    crossdesk::PathManager path_manager("CrossDesk");
    crossdesk::InitLogger(path_manager.GetLogPath().string(), "crossdesk-wgc");
  });
}

}  // namespace

extern "C" {

crossdesk::ScreenCapturer* CrossDeskCreateWgcCapturer() {
  return CrossDeskCreateWgcCapturerWithFrameRate(nullptr, nullptr);
}

crossdesk::ScreenCapturer* CrossDeskCreateWgcCapturerWithFrameRate(
    CrossDeskWgcReadFrameRate read_rate, const void* context) {
  InitializePluginLogger();
  return new crossdesk::ScreenCapturerWgc(read_rate, context);
}

void CrossDeskDestroyWgcCapturer(crossdesk::ScreenCapturer* capturer) {
  delete capturer;
}

int CrossDeskSetWgcCursorCapture(crossdesk::ScreenCapturer* capturer, bool enabled) {
  return static_cast<crossdesk::ScreenCapturerWgc*>(capturer)->SetCursorCapture(enabled);
}

void CrossDeskSetWgcPointerRefresh(crossdesk::ScreenCapturer* capturer, bool enabled) {
  static_cast<crossdesk::ScreenCapturerWgc*>(capturer)->SetPointerRefresh(enabled);
}

bool CrossDeskWgcFrameIsRepeat() {
  return crossdesk::current_capture_frame.repeated;
}

bool CrossDeskWgcFrameCapturesCursor() {
  return crossdesk::current_capture_frame.cursor_embedded;
}
}
