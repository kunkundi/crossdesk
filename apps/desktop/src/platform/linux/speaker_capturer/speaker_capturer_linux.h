/*
 * @Author: DI JUNKUN
 * @Date: 2025-07-15
 * Copyright (c) 2025 by DI JUNKUN, All Rights Reserved.
 */

#ifndef CROSSDESK_SPEAKER_CAPTURER_LINUX_H_
#define CROSSDESK_SPEAKER_CAPTURER_LINUX_H_

#include <pulse/pulseaudio.h>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <system_audio_format.h>
#include <thread>

#include "speaker_capturer.h"

namespace crossdesk {
class SpeakerCapturerLinux : public SpeakerCapturer {
 public:
  enum class Input { speaker_monitor, microphone };
  explicit SpeakerCapturerLinux(Input input = Input::speaker_monitor) : input_(input) {}
  ~SpeakerCapturerLinux() override;
  int Init(speaker_data_cb cb) override;
  int Destroy() override;
  int Start() override;
  int Stop() override;
  bool IsRunning() const override;
  int Pause();
  int Resume();

 private:
  void Run();
  bool Prepare();
  using Deadline = std::chrono::steady_clock::time_point;
  std::string DefaultSink(Deadline deadline);
  std::string Monitor(const std::string& sink, Deadline deadline, uint32_t* index = nullptr);
  bool WaitOperation(pa_operation* operation, Deadline deadline);
  bool SetDefaultSink(const std::string& sink, Deadline deadline);
  bool RouteLocalOutput(Deadline deadline);
  void RestoreLocalOutput();
  void MovePlaybackStream(const pa_sink_input_info* input);
  static void OnPlaybackStream(pa_context*, const pa_sink_input_info*, int, void*);
  bool PumpUntil(const std::function<bool()>& ready,
                 std::chrono::steady_clock::time_point deadline);
  void Cleanup();
  void ReadAudio(pa_stream* stream);

  const Input input_;
  speaker_data_cb cb_;
  bool inited_ = false;
  std::atomic<bool> paused_{false};
  std::atomic<bool> stop_flag_{false};
  std::atomic<bool> running_{false};
  std::thread mainloop_thread_;
  std::mutex state_mtx_;
  std::condition_variable startup_wake_;
  bool startup_done_ = false;
  bool startup_success_ = false;

  // These objects are created, driven and freed exclusively by Run(). Stop
  // only changes an atomic flag and joins, never races PulseAudio callbacks.
  pa_mainloop* mainloop_ = nullptr;
  pa_context* context_ = nullptr;
  pa_stream* stream_ = nullptr;
  std::string original_sink_;
  std::string remote_sink_;
  uint32_t original_index_ = PA_INVALID_INDEX;
  uint32_t remote_module_ = PA_INVALID_INDEX;
  bool routing_failed_ = false;
  alignas(int16_t) std::array<uint8_t, system_audio::kSamplesPerPacket * system_audio::kBytesPerFrame> frame_{};
  size_t frame_bytes_ = 0;
  size_t filled_bytes_ = 0;
};
}  // namespace crossdesk
#endif
