/*
 * @Author: DI JUNKUN
 * @Date: 2024-07-22
 * Copyright (c) 2024 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SPEAKER_CAPTURER_H_
#define _SPEAKER_CAPTURER_H_

#include <functional>

namespace crossdesk {

class SpeakerCapturer {
 public:
  // System audio callbacks deliver whole 48 kHz S16 frames, left then right.
  // The microphone input mode of the Linux backend remains mono.
  typedef std::function<void(unsigned char*, size_t, const char*)>
      speaker_data_cb;

 public:
  virtual ~SpeakerCapturer() {}
  static bool SupportsMutedOutput() {
#if defined(__APPLE__)
    if (__builtin_available(macOS 14.2, *)) return true;
    return false;
#elif defined(_WIN32) || (defined(__linux__) && !defined(__OHOS__))
    return true;
#else
    return false;
#endif
  }
  // Configured by the capture worker before Init, never during capture.
  void SetMuteLocalOutput(bool mute) { mute_local_output_ = mute; }
  void SetCaptureAllOutputs(bool enabled) { capture_all_outputs_ = enabled; }

 public:
  virtual int Init(speaker_data_cb cb) = 0;
  virtual int Destroy() = 0;
  virtual int Start() = 0;
  virtual int Stop() = 0;
  // Periodic maintenance on the control worker, outside the queue lock.
  // Backends may reopen a changed device here before reporting its health.
  virtual bool RefreshCapture() { return IsRunning(); }
  // Called on the same control worker as Init/Start/Stop. Must not block.
  virtual bool IsRunning() const = 0;

 protected:
  bool mute_local_output_ = false;
  bool capture_all_outputs_ = false;
};
}  // namespace crossdesk
#endif
