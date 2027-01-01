#import "system_audio_tap.h"

#import <CoreAudio/AudioHardwareTapping.h>
#import <CoreAudio/CATapDescription.h>
#import <Foundation/Foundation.h>
#include <SDL3/SDL_audio.h>
#include <algorithm>
#include <chrono>
#include <system_audio_format.h>
#include <unistd.h>
#include <utility>

#include "rd_log.h"

namespace crossdesk {
namespace {
bool Succeeded(OSStatus status, const char* operation) {
  if (status == noErr) return true;
  LOG_WARN("System audio tap failed during {}: {}", operation, status);
  return false;
}
}  // namespace

SystemAudioTap::~SystemAudioTap() { Stop(); }

bool SystemAudioTap::Start(SpeakerCapturer::speaker_data_cb callback, bool mute_local_output) {
  if (@available(macOS 14.2, *)) {
    const pid_t pid = getpid();
    AudioObjectID process = kAudioObjectUnknown;
    UInt32 size = sizeof(process);
    const AudioObjectPropertyAddress address{kAudioHardwarePropertyTranslatePIDToProcessObject,
        kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    if (!Succeeded(AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, sizeof(pid),
            &pid, &size, &process), "resolve process") || process == kAudioObjectUnknown) return false;

    CATapDescription* desc = [[CATapDescription alloc] initStereoGlobalTapButExcludeProcesses:@[@(process)]];
    desc.name = @"CrossDesk remote audio";
    desc.privateTap = YES;
    desc.muteBehavior = mute_local_output ? CATapMutedWhenTapped : CATapUnmuted;
    if (!Succeeded(AudioHardwareCreateProcessTap(desc, &tap_), "create tap")) return false;

    NSString* uid = NSUUID.UUID.UUIDString;
    NSDictionary* device = @{
      @kAudioAggregateDeviceNameKey: desc.name,
      @kAudioAggregateDeviceUIDKey: uid,
      @kAudioAggregateDeviceIsPrivateKey: @YES,
      @kAudioAggregateDeviceTapAutoStartKey: @NO,
      @kAudioAggregateDeviceTapListKey: @[@{@kAudioSubTapUIDKey: desc.UUID.UUIDString}]
    };
    if (!Succeeded(AudioHardwareCreateAggregateDevice((__bridge CFDictionaryRef)device,
            &aggregate_), "create aggregate")) return false;

    const AudioObjectPropertyAddress input_format{kAudioDevicePropertyStreamFormat,
        kAudioObjectPropertyScopeInput, kAudioObjectPropertyElementMain};
    AudioStreamBasicDescription format{};
    size = sizeof(format);
    if (!Succeeded(AudioObjectGetPropertyData(aggregate_, &input_format, 0, nullptr, &size, &format),
                   "read tap format") || format.mFormatID != kAudioFormatLinearPCM ||
        !(format.mFormatFlags & kAudioFormatFlagIsFloat) || format.mBitsPerChannel != 32 ||
        (format.mChannelsPerFrame != 1 && format.mChannelsPerFrame != 2) || format.mSampleRate <= 0) {
      LOG_WARN("Unsupported audio tap format: {} channels at {} Hz",
               format.mChannelsPerFrame, format.mSampleRate);
      return false;
    }

    const SDL_AudioSpec input{SDL_AUDIO_F32, static_cast<int>(format.mChannelsPerFrame),
                              static_cast<int>(format.mSampleRate)};
    const SDL_AudioSpec output{SDL_AUDIO_S16, system_audio::kChannels, system_audio::kSampleRate};
    pcm_ = SDL_CreateAudioStream(&input, &output);
    if (!pcm_) {
      LOG_WARN("Failed to create system audio converter: {}", SDL_GetError());
      return false;
    }
    callback_ = std::move(callback);
    // Keep transport delivery off the HAL I/O thread. Only enqueue tap samples here.
    // Bound the backlog to 250 ms of float PCM if the network stalls.
    const int max_queued_bytes = input.freq * input.channels * sizeof(float) / 4;
    auto receive = ^(const AudioTimeStamp*, const AudioBufferList* buffers,
                     const AudioTimeStamp*, AudioBufferList*, const AudioTimeStamp*) {
      if (!buffers || !buffers->mNumberBuffers || SDL_GetAudioStreamQueued(pcm_) >= max_queued_bytes)
        return;
      const auto& first = buffers->mBuffers[0];
      if (!first.mData) return;
      if (first.mNumberChannels == format.mChannelsPerFrame) {
        SDL_PutAudioStreamData(pcm_, first.mData, static_cast<int>(first.mDataByteSize));
        return;
      }
      // HAL may deliver stereo in separate planes. Interleave without allocating.
      if (input.channels != 2 || buffers->mNumberBuffers != 2 || first.mNumberChannels != 1) return;
      const auto& second = buffers->mBuffers[1];
      if (!second.mData || second.mNumberChannels != 1 || first.mDataByteSize != second.mDataByteSize)
        return;
      const auto* left = static_cast<const float*>(first.mData);
      const auto* right = static_cast<const float*>(second.mData);
      const size_t frames = first.mDataByteSize / sizeof(float);
      constexpr size_t chunk = system_audio::kSamplesPerPacket;
      float stereo[2 * chunk];
      for (size_t start = 0; start < frames; start += chunk) {
        const size_t count = std::min(chunk, frames - start);
        for (size_t i = 0; i < count; ++i) {
          stereo[2 * i] = left[start + i];
          stereo[2 * i + 1] = right[start + i];
        }
        SDL_PutAudioStreamData(pcm_, stereo, static_cast<int>(count * 2 * sizeof(float)));
      }
    };
    if (!Succeeded(AudioDeviceCreateIOProcIDWithBlock(&io_, aggregate_, nullptr, receive),
                   "attach tap reader") ||
        !Succeeded(AudioDeviceStart(aggregate_, io_), "start tap reader")) return false;
    running_ = true;
    delivery_ = std::thread([this] { Deliver(); });
    return true;
  }
  return false;
}

void SystemAudioTap::Deliver() {
  int16_t frame[system_audio::kSamplesPerPacket * system_audio::kChannels];
  while (running_) {
    if (SDL_GetAudioStreamAvailable(pcm_) >= static_cast<int>(sizeof(frame)) &&
        SDL_GetAudioStreamData(pcm_, frame, sizeof(frame)) == sizeof(frame)) {
      callback_(reinterpret_cast<unsigned char*>(frame), sizeof(frame), "audio");
    } else {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }
}

bool SystemAudioTap::IsRunning() const {
  if (!running_) return false;
  const AudioObjectPropertyAddress address{kAudioDevicePropertyDeviceIsAlive,
      kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
  UInt32 alive = 0, size = sizeof(alive);
  return AudioObjectGetPropertyData(aggregate_, &address, 0, nullptr, &size, &alive) == noErr && alive;
}

void SystemAudioTap::Stop() {
  running_ = false;
  if (io_) {
    AudioDeviceStop(aggregate_, io_);
    AudioDeviceDestroyIOProcID(aggregate_, std::exchange(io_, nullptr));
  }
  if (delivery_.joinable()) delivery_.join();
  if (pcm_) SDL_DestroyAudioStream(std::exchange(pcm_, nullptr));
  callback_ = {};
  if (aggregate_) AudioHardwareDestroyAggregateDevice(std::exchange(aggregate_, kAudioObjectUnknown));
  if (@available(macOS 14.2, *)) {
    if (tap_) AudioHardwareDestroyProcessTap(std::exchange(tap_, kAudioObjectUnknown));
  }
}
}  // namespace crossdesk
