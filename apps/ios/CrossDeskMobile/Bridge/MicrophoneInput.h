/*
 * @Author: DI JUNKUN
 * @Date: 2026-12-09
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _MICROPHONE_INPUT_H_
#define _MICROPHONE_INPUT_H_

#import <AVFAudio/AVFAudio.h>
#import <AudioToolbox/AudioToolbox.h>
#include "../../../../libs/controller/include/mobile_microphone.h"

namespace crossdesk::ios {
class MicrophoneInput : public mobile_controller::MicrophoneSamples {
 public:
  // The player and PiP may both activate audio while the input queue is live.
  static bool ActivatePlayback() {
    AVAudioSession* session = AVAudioSession.sharedInstance;
    @synchronized (session) {
      if (![session.category isEqualToString:AVAudioSessionCategoryPlayAndRecord] &&
          !SetPlayback(session)) return false;
      return [session setActive:YES error:nil];
    }
  }
  bool Start() {
    AVAudioSession* session = AVAudioSession.sharedInstance;
    @synchronized (session) {
      if (![session setCategory:AVAudioSessionCategoryPlayAndRecord mode:AVAudioSessionModeDefault
                        options:AVAudioSessionCategoryOptionDefaultToSpeaker |
                                AVAudioSessionCategoryOptionAllowBluetoothHFP |
                                AVAudioSessionCategoryOptionMixWithOthers error:nil]) return false;
      duplex_ = true;
      if (![session setActive:YES error:nil]) return false;
    }
    AudioStreamBasicDescription format{};
    format.mSampleRate = 48000;
    format.mFormatID = kAudioFormatLinearPCM;
    format.mFormatFlags = kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked;
    format.mBytesPerPacket = format.mBytesPerFrame = sizeof(int16_t);
    format.mFramesPerPacket = format.mChannelsPerFrame = 1;
    format.mBitsPerChannel = 16;
    if (AudioQueueNewInput(&format, Read, this, nullptr, nullptr, 0, &queue_) != noErr) return false;
    for (int i = 0; i < 3; ++i) {
      AudioQueueBufferRef buffer = nullptr;
      if (AudioQueueAllocateBuffer(queue_, kFrameBytes, &buffer) != noErr ||
          AudioQueueEnqueueBuffer(queue_, buffer, 0, nullptr) != noErr) return false;
    }
    return AudioQueueStart(queue_, nullptr) == noErr;
  }
  void Stop() {
    if (queue_) {
      AudioQueueDispose(queue_, true);
      queue_ = nullptr;
    }
    if (duplex_) {
      AVAudioSession* session = AVAudioSession.sharedInstance;
      @synchronized (session) { SetPlayback(session); }
      duplex_ = false;
    }
  }
 private:
  static bool SetPlayback(AVAudioSession* session) {
    return [session setCategory:AVAudioSessionCategoryPlayback mode:AVAudioSessionModeMoviePlayback
                        options:AVAudioSessionCategoryOptionMixWithOthers error:nil];
  }
  static void Read(void* user, AudioQueueRef queue, AudioQueueBufferRef buffer,
                   const AudioTimeStamp*, UInt32, const AudioStreamPacketDescription*) {
    static_cast<MicrophoneInput*>(user)->Push(buffer->mAudioData, buffer->mAudioDataByteSize);
    AudioQueueEnqueueBuffer(queue, buffer, 0, nullptr);
  }
  AudioQueueRef queue_ = nullptr;
  bool duplex_ = false;
};
}  // namespace crossdesk::ios

#endif
