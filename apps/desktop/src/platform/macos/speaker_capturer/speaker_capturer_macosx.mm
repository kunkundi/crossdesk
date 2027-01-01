#import <AVFoundation/AVFoundation.h>
#import <Foundation/Foundation.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <system_audio_format.h>
#include <type_traits>
#include <utility>
#include <vector>

#include "rd_log.h"
#include "speaker_capturer_macosx.h"
#include "system_audio_tap.h"

namespace {
constexpr auto kCaptureTimeout = std::chrono::seconds(2);

std::string NSErrorToString(NSError* error) {
  if (!error) return "";
  NSString* message = [NSString
      stringWithFormat:@"%@ (%@:%ld), reason=%@", error.localizedDescription, error.domain,
                       (long)error.code, error.localizedFailureReason ?: @""];
  return message.UTF8String ?: "";
}

// Late system replies own only their result, never the capturer or stack data.
// Complete() also tells a late successful start to stop its abandoned stream.
template <typename T>
class CaptureReply {
 public:
  bool Complete(T value) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (expired_) return false;
    value_ = std::move(value);
    ready_ = true;
    wake_.notify_one();
    return true;
  }
  bool Wait(T& value) {
    std::unique_lock<std::mutex> lock(mutex_);
    if (!wake_.wait_for(lock, kCaptureTimeout, [&] { return ready_; })) {
      expired_ = true;
      return false;
    }
    value = value_;
    return true;
  }

 private:
  std::mutex mutex_;
  std::condition_variable wake_;
  bool ready_ = false;
  bool expired_ = false;
  T value_{};
};

struct ContentReply {
  SCShareableContent* content = nil;
  NSError* error = nil;
};
struct StreamReply {
  NSError* error = nil;
};
struct AudioCallbackState {
  std::mutex mutex;
  crossdesk::SpeakerCapturer::speaker_data_cb callback;
  std::atomic<bool> running{false};
  std::vector<int16_t> stereo;
};

// ScreenCaptureKit supplies mono or stereo PCM. Each AudioBuffer is
// contiguous, including when the original CMBlockBuffer was fragmented.
template <typename Sample>
void DeliverPcm(AudioCallbackState& state, const AudioBuffer* buffers,
                size_t frames, unsigned channels, bool planar) {
  const unsigned stride = planar ? 1 : channels;
  const auto* left = static_cast<const Sample*>(buffers[0].mData);
  const auto* right = channels == 1 ? left :
      (planar ? static_cast<const Sample*>(buffers[1].mData) : left + 1);
  const auto to_s16 = [](Sample sample) -> int16_t {
    if constexpr (std::is_same_v<Sample, float>) {
      if (!std::isfinite(sample)) return 0;
      return static_cast<int16_t>(std::clamp(sample, -1.0f, 1.0f) * 32767.f);
    } else {
      return sample;
    }
  };
  state.stereo.resize(frames * 2);
  for (size_t i = 0; i < frames; ++i) {
    state.stereo[2 * i] = to_s16(left[i * stride]);
    state.stereo[2 * i + 1] = to_s16(right[i * stride]);
  }
  state.callback(reinterpret_cast<unsigned char*>(state.stereo.data()),
                 state.stereo.size() * sizeof(int16_t), "audio");
}
}  // namespace

@interface SpeakerCaptureDelegate : NSObject <SCStreamDelegate, SCStreamOutput> {
  std::shared_ptr<AudioCallbackState> state_;
}
- (instancetype)initWithState:(std::shared_ptr<AudioCallbackState>)state;
@end

@implementation SpeakerCaptureDelegate
- (instancetype)initWithState:(std::shared_ptr<AudioCallbackState>)state {
  self = [super init];
  if (self) state_ = std::move(state);
  return self;
}

- (void)stream:(SCStream*)stream didStopWithError:(NSError*)error {
  state_->running = false;
  SPDLOG_LOGGER_WARN(crossdesk::get_logger(), "System audio stream stopped: {}",
                     NSErrorToString(error));
}

- (void)stream:(SCStream*)stream
    didOutputSampleBuffer:(CMSampleBufferRef)sampleBuffer
                   ofType:(SCStreamOutputType)type {
  if (type != SCStreamOutputTypeAudio) return;
  const auto state = state_;
  std::lock_guard<std::mutex> lock(state->mutex);
  if (!state->callback || !state->running) return;

  const auto desc = CMSampleBufferGetFormatDescription(sampleBuffer);
  const auto* format = desc ? CMAudioFormatDescriptionGetStreamBasicDescription(desc) : nullptr;
  const auto frames = CMSampleBufferGetNumSamples(sampleBuffer);
  if (!format || frames <= 0 || format->mFormatID != kAudioFormatLinearPCM ||
      format->mSampleRate != crossdesk::system_audio::kSampleRate || (format->mFormatFlags & kAudioFormatFlagIsBigEndian))
    return;
  const auto channels = format->mChannelsPerFrame;
  if (channels != 1 && channels != 2) return;
  const bool planar = format->mFormatFlags & kAudioFormatFlagIsNonInterleaved;
  const bool floating = format->mFormatFlags & kAudioFormatFlagIsFloat;
  const size_t sample_size = floating ? sizeof(float) : sizeof(int16_t);
  if ((!floating && !(format->mFormatFlags & kAudioFormatFlagIsSignedInteger)) ||
      format->mBitsPerChannel != sample_size * 8 ||
      format->mBytesPerFrame != sample_size * (planar ? 1 : channels)) return;

  struct {
    UInt32 count;
    AudioBuffer buffers[2];
  } audio{};
  const unsigned planes = planar ? channels : 1;
  const size_t list_size = offsetof(AudioBufferList, mBuffers) + planes * sizeof(AudioBuffer);
  CMBlockBufferRef retained = nullptr;
  if (CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(
          sampleBuffer, nullptr, reinterpret_cast<AudioBufferList*>(&audio), list_size,
          nullptr, nullptr, kCMSampleBufferFlag_AudioBufferList_Assure16ByteAlignment,
          &retained) != noErr) return;

  bool valid = audio.count == planes;
  for (unsigned i = 0; valid && i < planes; ++i) {
    const auto& buffer = audio.buffers[i];
    valid = buffer.mData && buffer.mNumberChannels == (planar ? 1 : channels) &&
            static_cast<size_t>(frames) <= buffer.mDataByteSize / format->mBytesPerFrame;
  }
  if (valid) {
    if (floating) {
      DeliverPcm<float>(*state, audio.buffers, frames, channels, planar);
    } else if (!planar && channels == 2) {
      state->callback(static_cast<unsigned char*>(audio.buffers[0].mData),
                      frames * format->mBytesPerFrame, "audio");
    } else {
      DeliverPcm<int16_t>(*state, audio.buffers, frames, channels, planar);
    }
  }
  CFRelease(retained);
}
@end

namespace {
void StopAudioStream(SCStream* stream, SpeakerCaptureDelegate* output,
                     std::shared_ptr<CaptureReply<StreamReply>> reply = {}) {
  [stream stopCaptureWithCompletionHandler:^(NSError* error) {
    // Keep both outputs alive until SCK stops, even if the caller timed out.
    (void)output;
    if (reply) reply->Complete({error});
  }];
}
}  // namespace

namespace crossdesk {
class SpeakerCapturerMacosx::Impl {
 public:
  speaker_data_cb callback;
  SystemAudioTap tap;
  SCStream* stream = nil;
  SpeakerCaptureDelegate* delegate = nil;
  dispatch_queue_t queue = nil;
  std::shared_ptr<AudioCallbackState> state;
};

SpeakerCapturerMacosx::SpeakerCapturerMacosx() : impl_(new Impl) {}
SpeakerCapturerMacosx::~SpeakerCapturerMacosx() {
  Destroy();
  delete impl_;
}

int SpeakerCapturerMacosx::Init(speaker_data_cb cb) {
  impl_->callback = std::move(cb);
  return 0;
}

int SpeakerCapturerMacosx::Start() {
  @autoreleasepool {
    if (!impl_->callback) return -1;
    if (IsRunning()) return 0;
    if (Stop() != 0) return -1;

    // A Core Audio tap captures system sound without starting a second display stream.
    if (@available(macOS 14.2, *)) {
      if (impl_->tap.Start(impl_->callback, mute_local_output_)) {
        LOG_INFO("Started system audio capture with Core Audio tap");
        return 0;
      }
      impl_->tap.Stop();
      if (!mute_local_output_) LOG_WARN("System audio tap unavailable, falling back to ScreenCaptureKit");
    }
    // ScreenCaptureKit cannot honor controller-only playback.
    if (mute_local_output_) return -1;

    // A cached SCDisplay becomes invalid after hotplug, sleep or a display
    // reconfiguration. Obtain a fresh snapshot on every start/reconnection.
    auto content_reply = std::make_shared<CaptureReply<ContentReply>>();
    [SCShareableContent
        getShareableContentWithCompletionHandler:^(SCShareableContent* content, NSError* error) {
          content_reply->Complete({content, error});
        }];
    ContentReply content;
    if (!content_reply->Wait(content)) {
      LOG_ERROR("Timed out refreshing system audio capture displays");
      return -1;
    }
    if (content.error || !content.content) {
      LOG_ERROR("Failed to refresh system audio capture displays: {}",
                NSErrorToString(content.error));
      return -1;
    }
    SCDisplay* display = nil;
    const auto main_id = CGMainDisplayID();
    for (SCDisplay* candidate in content.content.displays) {
      if (candidate.displayID == main_id) {
        display = candidate;
        break;
      }
    }
    if (!display) display = content.content.displays.firstObject;
    if (!display) {
      LOG_ERROR("No display available for system audio capture");
      return -1;
    }
    LOG_INFO("Starting system audio capture with current display {}", display.displayID);

    SCStreamConfiguration* config = [[SCStreamConfiguration alloc] init];
    // SCK produces video even for audio capture. Drain tiny, infrequent frames
    // through the delegate's non-audio fast path instead of dropping them in SCK.
    config.width = 2;
    config.height = 2;
    config.minimumFrameInterval = CMTimeMake(1, 1);
    config.showsCursor = NO;
    config.capturesAudio = YES;
    // Keep audio written to the virtual microphone out of the desktop return stream.
    config.excludesCurrentProcessAudio = YES;
    config.sampleRate = system_audio::kSampleRate;
    config.channelCount = system_audio::kChannels;
    SCContentFilter* filter = [[SCContentFilter alloc] initWithDisplay:display
                                                      excludingWindows:@[]];
    impl_->state = std::make_shared<AudioCallbackState>();
    impl_->state->callback = impl_->callback;
    if (!impl_->queue)
      impl_->queue = dispatch_queue_create("SpeakerAudio.Queue", DISPATCH_QUEUE_SERIAL);
    SpeakerCaptureDelegate* output = [[SpeakerCaptureDelegate alloc] initWithState:impl_->state];
    impl_->delegate = output;
    impl_->stream = [[SCStream alloc] initWithFilter:filter
                                       configuration:config
                                            delegate:output];
    for (auto type : {SCStreamOutputTypeAudio, SCStreamOutputTypeScreen}) {
      NSError* output_error = nil;
      if (![impl_->stream addStreamOutput:output type:type sampleHandlerQueue:impl_->queue
                                     error:&output_error]) {
        LOG_ERROR("Failed to attach {} output for system audio capture: {}",
                  type == SCStreamOutputTypeAudio ? "audio" : "screen", NSErrorToString(output_error));
        Stop();
        return -1;
      }
    }

    auto start_reply = std::make_shared<CaptureReply<StreamReply>>();
    SCStream* stream = impl_->stream;
    impl_->state->running = true;
    [stream startCaptureWithCompletionHandler:^(NSError* error) {
      if (!start_reply->Complete({error}) && !error) {
        StopAudioStream(stream, output);
      }
    }];
    StreamReply started;
    if (!start_reply->Wait(started)) {
      LOG_ERROR("Timed out starting system audio capture");
      Stop();
      return -1;
    }
    if (started.error || !impl_->state->running) {
      LOG_ERROR("Failed to start system audio capture: {}", NSErrorToString(started.error));
      Stop();
      return -1;
    }
    return 0;
  }
}

int SpeakerCapturerMacosx::Stop() {
  @autoreleasepool {
    impl_->tap.Stop();
    if (auto state = std::exchange(impl_->state, {})) {
      std::lock_guard<std::mutex> lock(state->mutex);
      state->running = false;
      state->callback = nullptr;
    }
    SCStream* stream = impl_->stream;
    SpeakerCaptureDelegate* output = impl_->delegate;
    impl_->stream = nil;
    impl_->delegate = nil;
    if (!stream) return 0;
    auto stop_reply = std::make_shared<CaptureReply<StreamReply>>();
    StopAudioStream(stream, output, stop_reply);
    StreamReply stopped;
    if (!stop_reply->Wait(stopped)) {
      LOG_ERROR("Timed out stopping system audio capture; callbacks revoked");
      return -1;
    }
    // A start failure or daemon restart can leave an already stopped stream.
    // Its references have been discarded, so future starts can recover.
    if (stopped.error) LOG_WARN("System audio stop reply: {}", NSErrorToString(stopped.error));
    return 0;
  }
}

bool SpeakerCapturerMacosx::IsRunning() const {
  return impl_->state ? impl_->state->running.load() : impl_->tap.IsRunning();
}

int SpeakerCapturerMacosx::Destroy() {
  const int result = Stop();
  impl_->callback = nullptr;
  impl_->queue = nil;
  return result;
}
int SpeakerCapturerMacosx::Pause() { return Stop(); }
int SpeakerCapturerMacosx::Resume() { return Start(); }
}  // namespace crossdesk
