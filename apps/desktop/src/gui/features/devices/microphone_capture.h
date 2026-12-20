/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-02
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _MICROPHONE_CAPTURE_H_
#define _MICROPHONE_CAPTURE_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

struct SDL_AudioStream;

namespace crossdesk {

class SpeakerCapturerLinux;

// Owned and polled by the controller UI thread. A frame is valid only for the
// duration of its callback. Stop also cancels a pending macOS permission request.
class MicrophoneCapture {
 public:
  MicrophoneCapture();
  ~MicrophoneCapture();
  MicrophoneCapture(const MicrophoneCapture&) = delete;
  MicrophoneCapture& operator=(const MicrophoneCapture&) = delete;

  bool CanRestore() {
#ifdef __APPLE__
    return CheckPermission(false) == Permission::granted;
#else
    return true;
#endif
  }
  bool Start();
  bool Drain(const std::function<void(const char*, size_t)>& send);
  void Stop();
  const std::string& error() const { return error_; }

 private:
#ifdef __APPLE__
  enum class Permission { pending, granted, denied };
  Permission CheckPermission(bool request);
  bool waiting_for_permission_ = false;
#endif
#if defined(__linux__) && !defined(__OHOS__)
  std::unique_ptr<SpeakerCapturerLinux> pulse_capture_;
#endif
  bool Open();
  SDL_AudioStream* stream_ = nullptr;
  std::array<int16_t, 480> frame_{};  // MiniRTC consumes 10 ms at 48 kHz.
  int filled_bytes_ = 0;
  std::string error_;
};

}  // namespace crossdesk

#endif
