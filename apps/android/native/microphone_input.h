/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-09
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _MICROPHONE_INPUT_H_
#define _MICROPHONE_INPUT_H_

#include <aaudio/AAudio.h>
#include <mobile_microphone.h>

namespace crossdesk::android_controller {
class MicrophoneInput : public mobile_controller::MicrophoneSamples {
 public:
  bool Start() {
    AAudioStreamBuilder* builder = nullptr;
    if (AAudio_createStreamBuilder(&builder) != AAUDIO_OK) return false;
    AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_INPUT);
    AAudioStreamBuilder_setSampleRate(builder, 48000);
    AAudioStreamBuilder_setChannelCount(builder, 1);
    AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setFramesPerDataCallback(builder, 480);
    AAudioStreamBuilder_setDataCallback(builder, [](AAudioStream*, void* user, void* pcm, int32_t frames) -> aaudio_data_callback_result_t {
      if (frames > 0) static_cast<MicrophoneInput*>(user)->Push(pcm, size_t(frames) * sizeof(int16_t));
      return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }, this);
    const auto result = AAudioStreamBuilder_openStream(builder, &stream_);
    AAudioStreamBuilder_delete(builder);
    return result == AAUDIO_OK && AAudioStream_requestStart(stream_) == AAUDIO_OK;
  }
  void Stop() {
    if (!stream_) return;
    AAudioStream_requestStop(stream_);
    AAudioStream_close(stream_);
    stream_ = nullptr;
  }
 private:
  AAudioStream* stream_ = nullptr;
};
}  // namespace crossdesk::android_controller

#endif
