#import "CrossDeskRTCBridge.h"
#import "MicrophoneInput.h"

#import <CoreMedia/CoreMedia.h>
#import <Security/Security.h>
#import <UIKit/UIKit.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "../../../../libs/controller/include/display_receiver.h"
#include <app_version.h>
#include "../../../../libs/controller/include/file_transfer_core.h"
#include "../../../../libs/controller/include/mobile_file_browser.h"
#include <remote_action.h>
#include "../../../../libs/controller/include/mobile_display_resolution.h"
#include <stream_names.h>
#include "../../../../libs/controller/include/system_audio_stream.h"
#include "minirtc.h"
#include "../../../../libs/controller/include/mobile_id_proxy.h"
#include "../../../../libs/controller/include/mobile_game_input.h"
#include "../../../../libs/controller/include/mobile_game_layout.h"
#include "../../../../libs/controller/include/mobile_keyboard_mapping.h"
#include "../../../../libs/controller/include/mobile_cursor_presentation.h"
#include "../../../../libs/controller/include/mobile_focus_tap.h"
#include "../../../../libs/controller/include/mobile_device_trust.h"
#include "../../../../libs/controller/include/mobile_wake.h"
#include "../../../../libs/controller/include/mobile_windows_unlock.h"
#include "../../../../libs/controller/include/mobile_direct_connection.h"
#include "../../../../libs/controller/include/history_server_endpoint.h"

namespace {

using crossdesk::mobile_controller::DeviceTrustIdentity;
using crossdesk::mobile_controller::DirectConnection;

using crossdesk::ControlType;
using FileSession = crossdesk::file_transfer::Session;
using crossdesk::KeyFlag;
using crossdesk::MouseFlag;
using crossdesk::RemoteAction;
using crossdesk::ServiceCommandFlag;
using crossdesk::kAudioStream;
using crossdesk::kClipboardStream;
using crossdesk::kControlStream;
using crossdesk::kDataStream;
using crossdesk::kFileFeedbackStream;
using crossdesk::kFileStream;
using crossdesk::kKeyboardStream;
using crossdesk::kMaxClipboardBytes;
using crossdesk::kMouseStream;

enum class PeerRole { Identity, Controller };

struct CallbackContext {
  __weak CrossDeskRTCBridge *owner = nil;
  PeerRole role = PeerRole::Identity;
  DirectConnection *direct = nullptr;
  uint64_t generation = 0;
};

struct PresenceRequest {
  uint64_t generation;
  bool subscription;
};

UIImage *CursorUIImage(const crossdesk::CapturedCursorImage& bitmap, CGFloat scale) {
  NSData *bytes = [NSData dataWithBytes:bitmap.rgba.data() length:bitmap.rgba.size()];
  CGDataProviderRef provider = CGDataProviderCreateWithCFData((__bridge CFDataRef)bytes);
  if (!provider) return nil;
  CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
  CGImageRef cg = space ? CGImageCreate(bitmap.width, bitmap.height, 8, 32, bitmap.width * 4,
      space, kCGBitmapByteOrder32Big | static_cast<CGBitmapInfo>(kCGImageAlphaLast),
      provider, nullptr, true, kCGRenderingIntentDefault) : nullptr;
  if (space) CGColorSpaceRelease(space);
  CGDataProviderRelease(provider);
  if (!cg) return nil;
  UIImage *image = [UIImage imageWithCGImage:cg scale:scale orientation:UIImageOrientationUp];
  CGImageRelease(cg);
  return image;
}

struct RTCState {
  crossdesk::mobile_controller::MobileMicrophone<crossdesk::ios::MicrophoneInput> microphone;
  std::shared_ptr<const crossdesk::CapturedCursorImage> rendered_cursor;
  UIImage *cursor_image = nil;
  crossdesk::mobile_controller::MobileCursorPresentation cursor;
  crossdesk::mobile_controller::GameInput game;
  crossdesk::mobile_controller::MobileKeyboardMapping keyboard_mapping;
  crossdesk::mobile_controller::GamePointer game_pointer;
  crossdesk::RemoteDisplayCatalog displays;
  bool wayland_pointer = false;
  void GameEvent(crossdesk::mobile_controller::GameControl control, float x = 0,
                 float y = 0, int binding = 0) {
    game.Update(control, x, y, binding, game_pointer, [this](const RemoteAction& action) {
      crossdesk::SendDisplayAction(controller_peer, displays, action,
          action.type == ControlType::mouse ? kMouseStream : kKeyboardStream);
    });
  }
  DirectConnection direct;
  crossdesk::mobile_controller::WindowsUnlock windows_unlock;
  crossdesk::mobile_controller::MobileWake wake;
  std::unique_ptr<DeviceTrustIdentity> trust;
  MiniRtcPeerPtr *identity_peer = nullptr;
  MiniRtcPeerPtr *controller_peer = nullptr;
  CallbackContext identity_context;
  CallbackContext controller_context;
  std::string signal_host;
  std::string signaling_proxy;
  bool proxy_remote_session = false;
  int signal_port = 0;
  bool force_relay = false;
  MiniRtcVideoDegradationPreference video_adaptation_policy =
      MiniRtcVideoDegradationPreferenceMaintainResolution;
  bool identity_ready = false;
  std::deque<PresenceRequest> presence_requests;
  bool identity_recovery_attempted = false;
  std::string identity_with_password;
  std::string identity_base;
  std::string controller_login;
  std::string pending_remote_id;
  std::vector<crossdesk::DisplayResolutionPreference> preferred_display_resolutions;
  uint64_t pending_controller_generation = 0;
  std::string pending_password, expected_host_key;
  bool using_saved_password = false;
  std::string transmission_id;
  std::string log_path;
  std::unique_ptr<FileSession> files;
  std::unique_ptr<crossdesk::mobile_controller::MobileFileBrowser> browser;
};

char kRTCQueueSpecificKey;

bool IsReusableIdentity(const std::string &identity) {
  const size_t separator = identity.find('@');
  return separator != std::string::npos && separator > 0 &&
         separator + 1 < identity.size();
}

std::string ProvisionedIdentityCredential(const std::string &received,
                                          const std::string &current) {
  // A successful re-login can acknowledge the ID without echoing its password.
  // Retain the credential used to authenticate that same ID.
  if (!IsReusableIdentity(received) && IsReusableIdentity(current) &&
      current.substr(0, current.find('@')) == received) return current;
  return received;
}

NSString *MobileCacheDirectory() {
  NSString *cache = NSSearchPathForDirectoriesInDomains(NSCachesDirectory, NSUserDomainMask, YES).firstObject;
  return [cache stringByAppendingPathComponent:@"CrossDeskMobile"];
}

NSString *IdentityCredentialAccount(NSString *host, NSInteger port) {
  // Preserve the old server-scoped key so upgrades retain the same identity.
  return [NSString stringWithFormat:@"CrossDeskIdentity.%@.%ld", host, (long)port];
}

NSMutableDictionary *IdentityCredentialQuery(NSString *account) {
  return [@{
    (__bridge id)kSecClass: (__bridge id)kSecClassGenericPassword,
    (__bridge id)kSecAttrService: @"cn.crossdesk.mobile.signaling-identity",
    (__bridge id)kSecAttrAccount: account,
    (__bridge id)kSecAttrSynchronizable: @NO,
  } mutableCopy];
}

bool IsReusableIdentityValue(NSString *value) {
  return [value isKindOfClass:NSString.class] && value.UTF8String &&
         IsReusableIdentity(std::string(value.UTF8String));
}

OSStatus SaveIdentityCredential(NSString *account, NSString *value) {
  if (!IsReusableIdentityValue(value)) return errSecParam;
  NSMutableDictionary *query = IdentityCredentialQuery(account);
  NSDictionary *attributes = @{
    (__bridge id)kSecValueData: [value dataUsingEncoding:NSUTF8StringEncoding],
    (__bridge id)kSecAttrAccessible:
        (__bridge id)kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly,
  };
  // Update in place: deleting first could lose a valid credential on failure.
  OSStatus status = SecItemUpdate((__bridge CFDictionaryRef)query,
                                  (__bridge CFDictionaryRef)attributes);
  if (status == errSecItemNotFound) {
    NSMutableDictionary *item = [query mutableCopy];
    [item addEntriesFromDictionary:attributes];
    status = SecItemAdd((__bridge CFDictionaryRef)item, nullptr);
    if (status == errSecDuplicateItem) {
      status = SecItemUpdate((__bridge CFDictionaryRef)query,
                             (__bridge CFDictionaryRef)attributes);
    }
  }
  if (status == errSecSuccess) {
    [[NSUserDefaults standardUserDefaults] removeObjectForKey:account];
  }
  return status;
}

OSStatus LoadIdentityCredential(NSString *account, NSString **value) {
  *value = nil;
  NSMutableDictionary *query = IdentityCredentialQuery(account);
  query[(__bridge id)kSecReturnData] = @YES;
  query[(__bridge id)kSecMatchLimit] = (__bridge id)kSecMatchLimitOne;
  CFTypeRef result = nullptr;
  OSStatus status = SecItemCopyMatching((__bridge CFDictionaryRef)query, &result);
  id object = CFBridgingRelease(result);
  NSUserDefaults *defaults = NSUserDefaults.standardUserDefaults;
  if (status == errSecSuccess) {
    NSString *stored = [object isKindOfClass:NSData.class]
        ? [[NSString alloc] initWithData:object encoding:NSUTF8StringEncoding] : nil;
    if (!IsReusableIdentityValue(stored)) return errSecDecode;
    *value = stored;
    // A Keychain value wins over a stale copy left by an interrupted migration.
    [defaults removeObjectForKey:account];
    return errSecSuccess;
  }
  if (status != errSecItemNotFound) return status;

  NSString *legacy = [defaults objectForKey:account];
  if (!legacy) return errSecItemNotFound;
  if (!IsReusableIdentityValue(legacy)) {
    // Older passwordless IDs cannot authenticate on a subsequent app launch.
    [defaults removeObjectForKey:account];
    return errSecItemNotFound;
  }
  status = SaveIdentityCredential(account, legacy);
  if (status == errSecSuccess) *value = legacy;
  return status;
}

OSStatus MigrateLegacyIdentityCredentials() {
  OSStatus first_error = errSecSuccess;
  for (NSString *key in NSUserDefaults.standardUserDefaults.dictionaryRepresentation) {
    if (![key hasPrefix:@"CrossDeskIdentity."]) continue;
    NSString *unused = nil;
    OSStatus status = LoadIdentityCredential(key, &unused);
    if (status != errSecSuccess && status != errSecItemNotFound &&
        first_error == errSecSuccess) first_error = status;
  }
  return first_error;
}

OSStatus RemoveIdentityCredential(NSString *account) {
  OSStatus status = SecItemDelete((__bridge CFDictionaryRef)IdentityCredentialQuery(account));
  if (status == errSecSuccess || status == errSecItemNotFound) {
    [[NSUserDefaults standardUserDefaults] removeObjectForKey:account];
    return errSecSuccess;
  }
  return status;
}

std::unique_ptr<DeviceTrustIdentity> LoadDeviceTrustIdentity() {
  // Pairing export and all bridges share one installation-wide Keychain item.
  static std::mutex mutex;
  std::lock_guard<std::mutex> lock(mutex);
  NSDictionary *query = @{
    (__bridge id)kSecClass: (__bridge id)kSecClassGenericPassword,
    (__bridge id)kSecAttrService: @"cn.crossdesk.mobile.device-trust",
    (__bridge id)kSecAttrAccount: @"v1",
    (__bridge id)kSecAttrSynchronizable: @NO,
  };
  for (int attempt = 0; attempt < 2; ++attempt) {
    NSMutableDictionary *read = [query mutableCopy];
    read[(__bridge id)kSecReturnData] = @YES;
    read[(__bridge id)kSecMatchLimit] = (__bridge id)kSecMatchLimitOne;
    CFTypeRef result = nullptr;
    OSStatus status = SecItemCopyMatching((__bridge CFDictionaryRef)read, &result);
    id object = CFBridgingRelease(result);
    std::string seed;
    struct Clean { std::string& value; ~Clean() { DeviceTrustIdentity::ClearSecret(value); } } clean{seed};
    if (status == errSecSuccess && [object isKindOfClass:NSData.class]) {
      NSData *data = object;
      seed.assign(static_cast<const char *>(data.bytes), data.length);
    } else if (status == errSecItemNotFound &&
        ![NSUserDefaults.standardUserDefaults boolForKey:@"CrossDeskDeviceTrustInitialized.v1"]) {
      seed = DeviceTrustIdentity::GeneratePrivateKey();
      NSMutableDictionary *item = [query mutableCopy];
      item[(__bridge id)kSecValueData] = [NSData dataWithBytes:seed.data() length:seed.size()];
      item[(__bridge id)kSecAttrAccessible] = (__bridge id)kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly;
      status = SecItemAdd((__bridge CFDictionaryRef)item, nullptr);
      if (status == errSecDuplicateItem) continue;
      if (status != errSecSuccess) throw std::runtime_error("Device signing identity save failed");
    } else {
      throw std::runtime_error("Device signing identity unavailable");
    }
    auto identity = std::make_unique<DeviceTrustIdentity>(seed);
    [NSUserDefaults.standardUserDefaults setBool:YES forKey:@"CrossDeskDeviceTrustInitialized.v1"];
    return identity;
  }
  throw std::runtime_error("Device signing identity unavailable");
}

void CopyCString(char *destination, size_t capacity,
                 const std::string &source) {
  if (!destination || capacity == 0) return;
  std::strncpy(destination, source.c_str(), capacity - 1);
  destination[capacity - 1] = '\0';
}

std::string BaseIdentity(const std::string &identity) {
  const size_t separator = identity.find('@');
  return separator == std::string::npos ? identity
                                        : identity.substr(0, separator);
}

RemoteAction MouseAction(float x, float y, int wheel, MouseFlag flag, bool precise = false) {
  RemoteAction action{};
  action.type = ControlType::mouse;
  action.m = {std::clamp(x, 0.0f, 1.0f), std::clamp(y, 0.0f, 1.0f),
              precise ? 0 : wheel, flag};
  if (precise) action.m.wheel_delta = wheel;
  return action;
}

std::string KeyJSON(NSUInteger key_code, bool is_down) {
  RemoteAction action{};
  action.type = ControlType::keyboard;
  action.k = {static_cast<std::size_t>(key_code), 0, false,
              is_down ? KeyFlag::key_down : KeyFlag::key_up};
  return action.to_json();
}

struct KeyMapping {
  NSUInteger key_code = 0;
  bool shift = false;
  bool valid = false;
};

KeyMapping MapASCII(unsigned char character) {
  if (character >= 'a' && character <= 'z') {
    return {static_cast<NSUInteger>(character - 'a' + 'A'), false, true};
  }
  if (character >= 'A' && character <= 'Z') {
    return {static_cast<NSUInteger>(character), true, true};
  }
  if (character >= '0' && character <= '9') {
    return {static_cast<NSUInteger>(character), false, true};
  }
  switch (character) {
    case ' ': return {0x20, false, true};
    case '\n': return {0x0D, false, true};
    case '\t': return {0x09, false, true};
    case '-': return {0xBD, false, true};
    case '_': return {0xBD, true, true};
    case '=': return {0xBB, false, true};
    case '+': return {0xBB, true, true};
    case '[': return {0xDB, false, true};
    case '{': return {0xDB, true, true};
    case ']': return {0xDD, false, true};
    case '}': return {0xDD, true, true};
    case '\\': return {0xDC, false, true};
    case '|': return {0xDC, true, true};
    case ';': return {0xBA, false, true};
    case ':': return {0xBA, true, true};
    case '\'': return {0xDE, false, true};
    case '"': return {0xDE, true, true};
    case ',': return {0xBC, false, true};
    case '<': return {0xBC, true, true};
    case '.': return {0xBE, false, true};
    case '>': return {0xBE, true, true};
    case '/': return {0xBF, false, true};
    case '?': return {0xBF, true, true};
    case '`': return {0xC0, false, true};
    case '~': return {0xC0, true, true};
    case '!': return {'1', true, true};
    case '@': return {'2', true, true};
    case '#': return {'3', true, true};
    case '$': return {'4', true, true};
    case '%': return {'5', true, true};
    case '^': return {'6', true, true};
    case '&': return {'7', true, true};
    case '*': return {'8', true, true};
    case '(': return {'9', true, true};
    case ')': return {'0', true, true};
    default: return {};
  }
}

void DispatchMain(dispatch_block_t block) {
  if ([NSThread isMainThread]) {
    block();
  } else {
    dispatch_async(dispatch_get_main_queue(), block);
  }
}

}  // namespace

@interface CrossDeskRTCBridge ()
- (void)handleSignalState:(CrossDeskSignalState)state
                     role:(PeerRole)role
               generation:(uint64_t)generation;
- (void)handleSignalMessage:(const char *)message
                       size:(size_t)size
                       role:(PeerRole)role
                 generation:(uint64_t)generation;
- (void)handleProvisionedIdentity:(const std::string &)identity
                       generation:(uint64_t)generation;
- (void)handleConnectionState:(CrossDeskConnectionState)state
                      remoteID:(const std::string &)remoteID
                    generation:(uint64_t)generation;
- (void)handleConnectionState:(CrossDeskConnectionState)state
                     remoteID:(const std::string &)remoteID
                   generation:(uint64_t)generation
                       detail:(NSString *)detail;
- (BOOL)isControllerGenerationActive:(uint64_t)generation;
- (BOOL)isControllerGenerationCurrent:(uint64_t)generation;
- (void)handleVideoFrame:(const MiniRtcVideoFrame *)frame
                sourceID:(const char *)sourceID
            sourceIDSize:(size_t)sourceIDSize
    controllerGeneration:(uint64_t)controllerGeneration;
- (void)enqueueVideoPixelBuffer:(CVPixelBufferRef)pixelBuffer
                           width:(NSInteger)width
                          height:(NSInteger)height
                   captureUptime:(NSTimeInterval)captureUptime
              deliveryGeneration:(uint64_t)generation;
- (void)resetVideoDeliveryForDisplay:(int)display;
- (void)notifyVideoSettings:(crossdesk::VideoSettings)settings
                generation:(uint64_t)generation;
- (void)handleAudio:(const char *)data size:(size_t)size generation:(uint64_t)generation;
- (void)handleData:(const char *)data
              size:(size_t)size
          sourceID:(const char *)sourceID
      sourceIDSize:(size_t)sourceIDSize
            sender:(std::string_view)sender
        generation:(uint64_t)generation;
- (void)handleStats:(const MiniRtcNetTrafficStats *)stats
               mode:(MiniRtcTraversalMode)mode
         generation:(uint64_t)generation;
- (void)sendAction:(const RemoteAction &)input stream:(const char *)stream;
- (void)createIdentityPeer;
- (void)createControllerPeer;
- (void)destroyIdentityPeer;
- (void)reportIdentityStorageStatus:(OSStatus)status;
- (void)destroyControllerPeer;
@end

namespace {

void OnVideoFrame(const MiniRtcVideoFrame *frame, const char *, size_t,
                  const char *source_id, size_t source_id_size,
                  void *user_data) {
  auto *context = static_cast<CallbackContext *>(user_data);
  CrossDeskRTCBridge *owner = context ? context->owner : nil;
  if (owner && context->role == PeerRole::Controller && frame) {
    [owner handleVideoFrame:frame
                   sourceID:source_id
               sourceIDSize:source_id_size
       controllerGeneration:context->generation];
  }
}

void OnAudioBuffer(const char *data, size_t size, const char *, size_t,
                   const char *stream, size_t length, void *user_data) {
  if (!crossdesk::system_audio::IsSystemStream(stream, length)) return;
  auto *context = static_cast<CallbackContext *>(user_data);
  CrossDeskRTCBridge *owner = context ? context->owner : nil;
  if (owner && context->role == PeerRole::Controller && data && size > 0 &&
      [owner isControllerGenerationActive:context->generation]) {
    [owner handleAudio:data size:size generation:context->generation];
  }
}

void OnDataBuffer(const char *data, size_t size, const char *sender, size_t sender_size,
                  const char *source_id, size_t source_id_size,
                  void *user_data) {
  auto *context = static_cast<CallbackContext *>(user_data);
  CrossDeskRTCBridge *owner = context ? context->owner : nil;
  if (owner && context->role == PeerRole::Controller &&
      [owner isControllerGenerationActive:context->generation]) {
    [owner handleData:data
                 size:size
             sourceID:source_id
         sourceIDSize:source_id_size
               sender:(sender ? std::string_view(sender, sender_size) : std::string_view())
           generation:context->generation];
  }
}

void OnSignalState(MiniRtcSignalStatus status, const char *, size_t, void *user_data) {
  auto *context = static_cast<CallbackContext *>(user_data);
  CrossDeskRTCBridge *owner = context ? context->owner : nil;
  if (owner &&
      (context->role == PeerRole::Identity ||
       [owner isControllerGenerationActive:context->generation])) {
    const auto state = status == MiniRtcSignalServerRestarting
        ? CrossDeskSignalStateServerRestarting : static_cast<CrossDeskSignalState>(status);
    [owner handleSignalState:state
                        role:context->role
                  generation:context->generation];
  }
}

void OnSignalMessage(const char *message, size_t size, void *user_data) {
  auto *context = static_cast<CallbackContext *>(user_data);
  CrossDeskRTCBridge *owner = context ? context->owner : nil;
  if (owner && message && size > 0) {
    [owner handleSignalMessage:message size:size role:context->role
                     generation:context->generation];
  }
}

void OnConnectionState(MiniRtcConnectionStatus status, const char *remote_id,
                       size_t remote_id_size, void *user_data) {
  auto *context = static_cast<CallbackContext *>(user_data);
  CrossDeskRTCBridge *owner = context ? context->owner : nil;
  if (!owner || context->role != PeerRole::Controller ||
      ![owner isControllerGenerationActive:context->generation]) {
    return;
  }
  if (context->direct && context->direct->Status(status)) return;
  const std::string identifier(remote_id ? remote_id : "", remote_id_size);
  [owner handleConnectionState:static_cast<CrossDeskConnectionState>(status)
                       remoteID:identifier
                     generation:context->generation];
}

void OnNetworkStats(const char *peer_id, size_t peer_id_size,
                    MiniRtcTraversalMode mode, const MiniRtcNetTrafficStats *stats,
                    const char *, size_t, void *user_data) {
  auto *context = static_cast<CallbackContext *>(user_data);
  CrossDeskRTCBridge *owner = context ? context->owner : nil;
  if (!owner) return;
  if (context->role == PeerRole::Identity && mode == MiniRtcTraversalUnknown &&
      peer_id && peer_id_size > 0) {
    [owner handleProvisionedIdentity:std::string(peer_id, peer_id_size)
                           generation:context->generation];
  } else if (context->role == PeerRole::Controller && stats &&
             [owner isControllerGenerationActive:context->generation]) {
    [owner handleStats:stats mode:mode generation:context->generation];
  }
}

MiniRtcParams MakeParams(const RTCState &state, const std::string &user_id,
                  CallbackContext *context) {
  MiniRtcParams params{};
  params.use_cfg_file = false;
  CopyCString(params.signal_server_ip, sizeof(params.signal_server_ip),
              state.signal_host);
  params.signal_server_port = state.signal_port;
  CopyCString(params.log_path, sizeof(params.log_path), state.log_path);
  // iOS H.264 is provided exclusively by VideoToolbox.
  params.hardware_acceleration = true;
  params.native_video_output = true;
  params.av1_encoding = false;
  params.turn_mode = MiniRtcTurnAutoUdpTcp;
  params.enable_srtp = true;
  params.video_content_type = MiniRtcVideoContentTypeScreenContent;
  params.video_quality = MiniRtcVideoQualityHigh;
  params.video_frame_rate = 60;
  params.video_degradation_preference = state.video_adaptation_policy;
  params.on_receive_video_buffer = nullptr;
  params.on_receive_audio_buffer = OnAudioBuffer;
  params.on_receive_data_buffer = OnDataBuffer;
  params.on_receive_video_frame = OnVideoFrame;
  if (context->role == PeerRole::Controller) crossdesk::EnableDisplayReception(params);
  params.on_signal_status = OnSignalState;
  params.on_signal_message = OnSignalMessage;
  params.on_connection_status = OnConnectionState;
  params.on_net_status_report = OnNetworkStats;
  params.user_id = user_id.c_str();
  params.user_data = context;
  return params;
}

}  // namespace

@implementation CrossDeskRTCBridge {
  crossdesk::mobile_controller::MobileFocusTap _focusTap;  // Main thread.
  std::unique_ptr<RTCState> _state;
  dispatch_queue_t _rtcQueue;
  dispatch_queue_t _audioQueue;
  void (^_audioHandler)(NSData *, NSTimeInterval);
  CVPixelBufferPoolRef _videoPool;
  size_t _videoPoolWidth;
  size_t _videoPoolHeight;
  std::mutex _videoPoolMutex;
  std::mutex _pendingVideoMutex;
  CVPixelBufferRef _pendingVideoBuffer;
  NSInteger _pendingVideoWidth;
  NSInteger _pendingVideoHeight;
  NSTimeInterval _pendingVideoCaptureUptime;
  bool _videoDeliveryScheduled;
  uint64_t _videoDeliveryGeneration;
  dispatch_source_t _fileTimer;
  std::atomic<int> _selectedDisplay;
  std::atomic<uint64_t> _receivedVideoFrames;
  std::atomic<uint64_t> _controllerGenerationCounter;
  std::atomic<uint64_t> _activeControllerGeneration;
  std::atomic<uint64_t> _identityGeneration;
  std::atomic<uint64_t> _signalGeneration;
  std::atomic<uint64_t> _presenceGeneration;
  std::atomic<uint64_t> _networkingGeneration;
}

+ (NSString *)matchDisplayResolution:(NSString *)request {
  const auto result = crossdesk::mobile_controller::MatchDisplayResolution(request.UTF8String ?: "");
  return [NSString stringWithUTF8String:result.c_str()];
}

+ (NSString *)keyboardMapping:(NSString *)request {
  const auto result = crossdesk::mobile_controller::UpdateKeyboardMapping(request.UTF8String ?: "", true);
  return [NSString stringWithUTF8String:result.c_str()];
}

+ (NSString *)gameLayout:(NSString *)request {
  return [NSString stringWithUTF8String:crossdesk::mobile_controller::UpdateGameLayout(request.UTF8String ?: "").c_str()];
}

+ (NSURL *)diagnosticDirectory {
  NSURL *support = [NSFileManager.defaultManager URLsForDirectory:NSApplicationSupportDirectory
                                                       inDomains:NSUserDomainMask].firstObject;
  NSURL *directory = [support URLByAppendingPathComponent:@"CrossDeskMobile/Diagnostics" isDirectory:YES];
  if (![NSFileManager.defaultManager createDirectoryAtURL:directory withIntermediateDirectories:YES
                                               attributes:@{NSFilePosixPermissions: @0700} error:nil]) return nil;
  if (![directory setResourceValue:@YES forKey:NSURLIsExcludedFromBackupKey error:nil]) return nil;
  return directory;
}

+ (NSString *)diagnosticReport:(NSString *)host port:(NSInteger)port lastFailure:(BOOL)failure {
  char report[2048]{};
  MiniRtcReadDiagnosticReport(self.diagnosticDirectory.fileSystemRepresentation, host.UTF8String,
                              (int)port, failure, report, sizeof(report));
  return [NSString stringWithUTF8String:report];
}

+ (NSString *)historyEndpoint:(NSString *)host port:(NSInteger)port {
  const auto endpoint = crossdesk::HistoryServerEndpoint(host.UTF8String ?: "", static_cast<int>(port));
  return [NSString stringWithUTF8String:endpoint.c_str()];
}

+ (BOOL)isDomainEndpoint:(NSString *)input {
  return DirectConnection::IsDomain(
      std::string(input.UTF8String ?: "", [input lengthOfBytesUsingEncoding:NSUTF8StringEncoding]));
}
+ (nullable NSString *)normalizedProxy:(NSString *)input full:(BOOL)full {
  char url[MiniRtcSignalingProxyCapacity];
  const auto normalize = full ? MiniRtcNormalizeNetworkProxy : MiniRtcNormalizeSignalingProxy;
  if (normalize(input.UTF8String, [input lengthOfBytesUsingEncoding:NSUTF8StringEncoding],
                                     url, sizeof(url)) != 0) return nil;
  return [NSString stringWithUTF8String:url];
}

+ (nullable NSString *)directEndpoint:(NSString *)input {
  const auto endpoint = DirectConnection::Endpoint(
      std::string(input.UTF8String ?: "", [input lengthOfBytesUsingEncoding:NSUTF8StringEncoding]));
  return endpoint.empty() ? nil : [NSString stringWithUTF8String:endpoint.c_str()];
}

+ (nullable NSDictionary<NSString *, NSString *> *)deviceTrustInfoForDeviceID:(NSString *)deviceID {
  try {
    auto trust = LoadDeviceTrustIdentity();
    auto pairing = trust->PairingInfo(BaseIdentity(deviceID.UTF8String ?: ""), "CrossDesk iOS");
    return @{@"pairing": [NSString stringWithUTF8String:pairing.c_str()],
             @"fingerprint": [NSString stringWithUTF8String:trust->Fingerprint().c_str()]};
  } catch (const std::exception&) { return nil; }
}

+ (nullable NSString *)availableUpdateForAppVersion:(NSString *)appVersion
                                       releaseJSON:(NSData *)releaseJSON {
  const auto latest = crossdesk::ParseVersionInfoJSON(std::string_view(
      static_cast<const char *>(releaseJSON.bytes), releaseJSON.length));
  if (!latest) return nil;
  const auto update = crossdesk::AvailableAppUpdate(appVersion.UTF8String ?: "",
                                                   *latest);
  return update ? [NSString stringWithUTF8String:update->c_str()] : nil;
}

- (instancetype)initWithAudioQueue:(dispatch_queue_t)queue
                      audioHandler:(void (^)(NSData *, NSTimeInterval))handler {
  self = [super init];
  if (self) {
    _audioQueue = queue;
    _audioHandler = [handler copy];
    _state = std::make_unique<RTCState>();
    _state->identity_context.owner = self;
    _state->identity_context.role = PeerRole::Identity;
    _state->controller_context.owner = self;
    _state->controller_context.role = PeerRole::Controller;
    _state->controller_context.direct = &_state->direct;
    _rtcQueue = dispatch_queue_create("cn.crossdesk.mobile.minirtc",
                                      DISPATCH_QUEUE_SERIAL);
    dispatch_queue_set_specific(_rtcQueue, &kRTCQueueSpecificKey,
                                _state.get(), nullptr);
    _videoPool = nullptr;
    _videoPoolWidth = 0;
    _videoPoolHeight = 0;
    _pendingVideoBuffer = nullptr;
    _pendingVideoWidth = 0;
    _pendingVideoHeight = 0;
    _pendingVideoCaptureUptime = 0;
    _videoDeliveryScheduled = false;
    _videoDeliveryGeneration = 0;
    _selectedDisplay.store(0);
    _receivedVideoFrames.store(0);
    _controllerGenerationCounter.store(0);
    _activeControllerGeneration.store(0);
    _identityGeneration.store(0);
    _signalGeneration.store(0);
    _presenceGeneration.store(0);
    _networkingGeneration.store(0);
  }
  return self;
}

- (void)dealloc {
  _activeControllerGeneration.store(0);
  _state->identity_context.owner = nil;
  _state->controller_context.owner = nil;
  if (dispatch_get_specific(&kRTCQueueSpecificKey) == _state.get()) {
    [self destroyControllerPeer];
    [self destroyIdentityPeer];
  } else {
    dispatch_sync(_rtcQueue, ^{
      [self destroyControllerPeer];
      [self destroyIdentityPeer];
    });
  }
  [self resetVideoDeliveryForDisplay:0];
  std::lock_guard<std::mutex> lock(_videoPoolMutex);
  if (_videoPool) {
    CVPixelBufferPoolRelease(_videoPool);
    _videoPool = nullptr;
  }
}

- (void)configureWithSignalHost:(NSString *)host
                     signalPort:(NSInteger)signalPort
                          proxy:(NSString *)proxy full:(BOOL)full {
  NSString *trimmed = [host stringByTrimmingCharactersInSet:
                                NSCharacterSet.whitespaceAndNewlineCharacterSet];
  const char *host_c_string = trimmed.UTF8String;
  const std::string host_value = host_c_string ? host_c_string : "";
  const auto proxy_value = std::string(proxy.UTF8String);
  if (host_value.empty() || signalPort <= 0) return;

  NSString *logDirectory = [MobileCacheDirectory() stringByAppendingPathComponent:@"MiniRTC"];
  [[NSFileManager defaultManager] createDirectoryAtPath:logDirectory
                           withIntermediateDirectories:YES
                                            attributes:nil
                                                 error:nil];
  const char *log_c_string = logDirectory.UTF8String;
  const std::string log_path = log_c_string ? log_c_string : "logs";

  const uint64_t networking_generation = _networkingGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (networking_generation != self->_networkingGeneration.load()) return;
    const bool unchanged = self->_state->signal_host == host_value &&
                           self->_state->signal_port == signalPort &&
                           self->_state->signaling_proxy == proxy_value &&
                           self->_state->proxy_remote_session == bool(full) &&
                           self->_state->identity_peer != nullptr;
    const OSStatus migration_status = MigrateLegacyIdentityCredentials();
    [self reportIdentityStorageStatus:migration_status];
    if (unchanged) {
      if (IsReusableIdentity(self->_state->identity_with_password)) {
        NSString *value = [NSString stringWithUTF8String:self->_state->identity_with_password.c_str()];
        [self reportIdentityStorageStatus:SaveIdentityCredential(
            IdentityCredentialAccount(trimmed, signalPort), value)];
      }
      return;
    }

    [self destroyControllerPeer];
    [self destroyIdentityPeer];
    self->_state->signal_host = host_value;
    self->_state->signaling_proxy = proxy_value;
    self->_state->proxy_remote_session = full;
    self->_state->signal_port = static_cast<int>(signalPort);
    self->_state->log_path = log_path;
    self->_state->identity_ready = false;
    self->_state->identity_recovery_attempted = false;
    self->_state->identity_with_password.clear();
    self->_state->identity_base.clear();

    try {
      self->_state->trust = LoadDeviceTrustIdentity();
    } catch (const std::exception&) {
      [self reportIdentityStorageStatus:errSecDecode];
      [self handleSignalState:CrossDeskSignalStateCredentialUnavailable
                        role:PeerRole::Identity generation:self->_identityGeneration.load()];
      return;
    }

    NSString *cached = nil;
    OSStatus load_status = LoadIdentityCredential(
        IdentityCredentialAccount(trimmed, signalPort), &cached);
    if (load_status == errSecSuccess) {
      self->_state->identity_with_password = cached.UTF8String;
      self->_state->identity_base = BaseIdentity(self->_state->identity_with_password);
    } else if (load_status != errSecItemNotFound) {
      [self reportIdentityStorageStatus:load_status];
      // Locked/unavailable Keychain is not the same as a missing identity.
      [self handleSignalState:CrossDeskSignalStateCredentialUnavailable
                         role:PeerRole::Identity
                   generation:self->_identityGeneration.load()];
      return;
    }
    [self createIdentityPeer];
    if (load_status == errSecSuccess) {
      NSString *identifier = [NSString stringWithUTF8String:self->_state->identity_base.c_str()];
      const uint64_t identity_generation = self->_identityGeneration.load();
      DispatchMain(^{
        if (networking_generation != self->_networkingGeneration.load() ||
            identity_generation != self->_identityGeneration.load()) return;
        id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
        if ([delegate respondsToSelector:@selector(rtcBridge:didProvisionIdentity:)]) {
          [delegate rtcBridge:self didProvisionIdentity:identifier];
        }
      });
    }
  });
}

- (void)setVideoAdaptationPolicy:(CrossDeskVideoAdaptationPolicy)policy {
  dispatch_async(_rtcQueue, ^{
    switch (policy) {
      case CrossDeskVideoAdaptationPolicyFrameRatePriority:
        self->_state->video_adaptation_policy =
            MiniRtcVideoDegradationPreferenceMaintainFrameRate;
        break;
      case CrossDeskVideoAdaptationPolicyBalanced:
        self->_state->video_adaptation_policy =
            MiniRtcVideoDegradationPreferenceBalanced;
        break;
      case CrossDeskVideoAdaptationPolicyQualityPriority:
      default:
        self->_state->video_adaptation_policy =
            MiniRtcVideoDegradationPreferenceMaintainResolution;
        break;
    }
  });
}

- (void)wake:(NSData *)command completion:(void (^)(NSData *))completion {
  const auto generation = _identityGeneration.load();
  const auto networking = _networkingGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (generation != self->_identityGeneration.load() ||
        networking != self->_networkingGeneration.load()) {
      DispatchMain(^{ completion([NSData data]); });
      return;
    }
    auto& state = *self->_state;
    auto bytes = static_cast<const char *>(command.bytes);
    auto result = state.wake.Run(std::string_view(bytes, command.length),
        state.identity_base, state.trust.get(), [&state](const std::string& wire) {
          return state.identity_ready && state.identity_peer &&
              MiniRtcSendSignalMessage(state.identity_peer, wire.data(), wire.size()) == 0;
        });
    NSData *payload = [NSData dataWithBytes:result.data() length:result.size()];
    DispatchMain(^{ completion(payload); });
  });
}

- (void)invalidatePresence {
  _presenceGeneration.fetch_add(1);
}

- (void)sendAnnouncementRequest:(NSData *)request requestID:(NSString *)requestID {
  NSData *payload = [request copy];
  NSString *identifier = [requestID copy];
  const uint64_t generation = _identityGeneration.load();
  const uint64_t signal_generation = _signalGeneration.load();
  const uint64_t networking_generation = _networkingGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (generation != self->_identityGeneration.load() ||
        signal_generation != self->_signalGeneration.load() ||
        networking_generation != self->_networkingGeneration.load()) return;
    if (self->_state->identity_peer && self->_state->identity_ready &&
        !self->_state->identity_base.empty() &&
        MiniRtcSendSignalMessage(self->_state->identity_peer,
                          static_cast<const char *>(payload.bytes), payload.length) == 0) return;
    DispatchMain(^{
      if (generation != self->_identityGeneration.load() ||
          signal_generation != self->_signalGeneration.load() ||
          networking_generation != self->_networkingGeneration.load()) return;
      id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
      if ([delegate respondsToSelector:@selector(rtcBridge:didFailAnnouncementRequest:)]) {
        [delegate rtcBridge:self didFailAnnouncementRequest:identifier];
      }
    });
  });
}

- (void)sendVideoSettingsWithQuality:(NSInteger)quality
                          frameRate:(NSInteger)frameRate
                         preference:(NSInteger)preference
                          requestID:(uint32_t)requestID {
  if (quality < 0 || quality > 2 || !crossdesk::IsVideoFrameRate(frameRate) ||
      preference < 0 || preference > 2) return;
  const uint64_t generation = _activeControllerGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation] ||
        !self->_state->controller_peer) return;
    RemoteAction action{};
    action.type = ControlType::video_settings;
    action.vs = {static_cast<int>(quality), static_cast<int>(frameRate),
                 static_cast<int>(preference), requestID, false};
    const auto message = action.to_json();
    if (MiniRtcSendReliableDataFrame(self->_state->controller_peer, message.data(),
                              message.size(), kControlStream) != 0) {
      [self notifyVideoSettings:action.vs generation:generation];
    }
  });
}

- (void)notifyDisconnectLockResult:(uint32_t)requestID accepted:(BOOL)accepted generation:(uint64_t)generation {
  DispatchMain(^{
    if (![self isControllerGenerationActive:generation]) return;
    id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
    if ([delegate respondsToSelector:@selector(rtcBridge:disconnectLockResult:accepted:)])
      [delegate rtcBridge:self disconnectLockResult:requestID accepted:accepted];
  });
}

- (void)requestDisconnectLock:(uint32_t)requestID {
  const uint64_t generation = _activeControllerGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation] || !requestID) return;
    RemoteAction action{};
    action.type = ControlType::disconnect_lock_request;
    action.lock_request_id = requestID;
    const auto bytes = action.to_json();
    if (!self->_state->controller_peer || MiniRtcSendReliableDataFrame(
            self->_state->controller_peer, bytes.data(), bytes.size(), kControlStream) != 0)
      [self notifyDisconnectLockResult:requestID accepted:NO generation:generation];
  });
}

- (void)sendDisplayResolution:(NSInteger)displayID
                  displayKey:(NSString *)displayKey
                       width:(NSInteger)width
                      height:(NSInteger)height
                   requestID:(uint32_t)requestID
               virtualFollow:(BOOL)virtualFollow
               viewportScale:(NSInteger)viewportScale
                scalePercent:(NSInteger)scalePercent {
  if (displayID < 0 || displayID >= crossdesk::kMaxResolutionDisplays ||
      width < 0 || width > 32768 || height < 0 || height > 32768 ||
      scalePercent < 0 || scalePercent > 500 || !requestID) return;
  NSString *key = [displayKey copy];
  const uint64_t generation = _activeControllerGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation] ||
        !self->_state->controller_peer) return;
    if (self.viewOnly) return;
    auto action = crossdesk::mobile_controller::DisplayResolutionAction(
        int(displayID), key.UTF8String ?: "", int(width), int(height), requestID,
        virtualFollow, int(viewportScale), int(scalePercent));
    if (!crossdesk::SendDisplayAction(self->_state->controller_peer, self->_state->displays,
                                      std::move(action))) {
      DispatchMain(^{
        if (![self isControllerGenerationActive:generation]) return;
        id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
        if ([delegate respondsToSelector:@selector(rtcBridge:didFailDisplayResolutionRequest:)])
          [delegate rtcBridge:self didFailDisplayResolutionRequest:requestID];
      });
    }
  });
}

- (void)notifyVideoSettings:(crossdesk::VideoSettings)settings
                generation:(uint64_t)generation {
  DispatchMain(^{
    if (![self isControllerGenerationActive:generation]) return;
    id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
    if ([delegate respondsToSelector:
            @selector(rtcBridge:didReceiveVideoSettingsQuality:frameRate:
                                preference:requestID:accepted:)]) {
      [delegate rtcBridge:self
          didReceiveVideoSettingsQuality:settings.quality
                              frameRate:settings.frame_rate
                             preference:settings.preference
                              requestID:settings.request_id
                               accepted:settings.accepted];
    }
  });
}

- (void)requestPresenceForRemoteIDs:(NSArray<NSString *> *)remoteIDs
                         subscribe:(BOOL)subscribe {
  NSArray<NSString *> *owned_ids = [remoteIDs copy];
  const uint64_t generation = _presenceGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (generation != self->_presenceGeneration.load() ||
        !self->_state->identity_peer || !self->_state->identity_ready ||
        self->_state->identity_base.empty()) {
      return;
    }

    NSMutableArray<NSString *> *devices =
        [NSMutableArray arrayWithCapacity:owned_ids.count];
    for (NSString *remote_id in owned_ids) {
      if (![remote_id isKindOfClass:NSString.class]) continue;
      NSString *trimmed = [remote_id
          stringByTrimmingCharactersInSet:
              NSCharacterSet.whitespaceAndNewlineCharacterSet];
      if (trimmed.length > 0) [devices addObject:trimmed];
    }
    NSString *user_id = [NSString
        stringWithUTF8String:self->_state->identity_base.c_str()];
    NSDictionary *request = @{
      @"type" : @"recent_connections_presence",
      @"user_id" : user_id ?: @"",
      @"devices" : devices,
      @"subscribe" : @(subscribe),
    };
    NSData *payload = [NSJSONSerialization dataWithJSONObject:request
                                                      options:0
                                                        error:nil];
    if (!payload) return;
    if (MiniRtcSendSignalMessage(self->_state->identity_peer,
                           static_cast<const char *>(payload.bytes),
                           payload.length) == 0) {
      // Both old and new servers return snapshots in request order. Retain the
      // epoch so a pre-foreground response cannot satisfy a fresh query.
      self->_state->presence_requests.push_back({generation, bool(subscribe)});
    }
  });
}

- (void)connectToRemoteID:(NSString *)remoteID
                 password:(NSString *)password
              expectedKey:(NSString *)expectedKey
                    saved:(BOOL)saved
            windowsUnlock:(BOOL)windowsUnlock
               forceRelay:(BOOL)forceRelay
       displayResolutions:(NSData *)displayResolutions {
  std::vector<crossdesk::DisplayResolutionPreference> preferences;
  if (displayResolutions.length > 0 && displayResolutions.length <= 65536) {
    const auto *bytes = static_cast<const char *>(displayResolutions.bytes);
    crossdesk::ParseDisplayResolutionPreferences(
        std::string(bytes, displayResolutions.length), preferences);
  }
  NSString *cleanID = [remoteID
      stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
  NSString *cleanPassword = [password
      stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
  const char *identifier_c_string = cleanID.UTF8String;
  const char *password_c_string = cleanPassword.UTF8String;
  const std::string identifier =
      identifier_c_string ? identifier_c_string : "";
  const std::string password_value =
      password_c_string ? password_c_string : "";
  if (identifier.empty()) return;

  // Invalidate queued callbacks immediately, before asynchronous teardown. A
  // canceled attempt for the same remote must not close a newly started one.
  const uint64_t generation = _controllerGenerationCounter.fetch_add(1) + 1;
  _activeControllerGeneration.store(0);
  dispatch_async(_rtcQueue, ^{
    if (generation != self->_controllerGenerationCounter.load()) return;
    self->_state->force_relay = forceRelay;
    self->_state->pending_remote_id = identifier;
    self->_state->preferred_display_resolutions = preferences;
    self->_state->pending_controller_generation = generation;
    self->_state->pending_password = password_value;
    self->_state->expected_host_key = expectedKey.UTF8String ?: "";
    self->_state->using_saved_password = saved;
    self->_state->windows_unlock.Start(windowsUnlock, self->_state->signal_host,
                                       self->_state->signal_port, identifier);
    [self destroyControllerPeer];
    if (identifier.find(':') != std::string::npos ||
        (self->_state->identity_ready && !self->_state->identity_base.empty())) {
      [self createControllerPeer];
    }
  });
}

- (void)submitWindowsUnlock:(NSString *)target password:(NSString *)password blank:(BOOL)blank
                 completion:(void (^)(BOOL))completion {
  const auto generation = _activeControllerGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation]) return;
    auto& state = *self->_state;
    const auto packet = state.windows_unlock.Submit(target.UTF8String ?: "",
        std::string_view(password.UTF8String ?: "", [password lengthOfBytesUsingEncoding:NSUTF8StringEncoding]), blank);
    const BOOL sent = self.windowsUnlockPending && !self.viewOnly && state.controller_peer && !packet.empty() &&
        MiniRtcSendReliableDataFrame(state.controller_peer, packet.data(), packet.size(), kControlStream) == 0;
    DispatchMain(^{
      if ([self isControllerGenerationActive:generation]) completion(sent);
    });
  });
}

- (void)disconnect {
  _supportsTextFocus = NO;
  _focusTap.Reset();
  _controllerGenerationCounter.fetch_add(1);
  _activeControllerGeneration.store(0);
  dispatch_async(_rtcQueue, ^{
    self->_state->pending_remote_id.clear();
    self->_state->pending_password.clear();
    [self destroyControllerPeer];
  });
}

- (void)verifySignalingAfterBackground:(BOOL)afterBackground {
  dispatch_async(_rtcQueue, ^{
    const auto verify = afterBackground ? MiniRtcResumeSignal : MiniRtcVerifySignal;
    if (self->_state->identity_peer) verify(self->_state->identity_peer);
    if (self->_state->controller_peer && self->_state->pending_remote_id.find(':') == std::string::npos)
      verify(self->_state->controller_peer);
  });
}

- (void)stopNetworking {
  _networkingGeneration.fetch_add(1);
  _controllerGenerationCounter.fetch_add(1);
  _activeControllerGeneration.store(0);
  _identityGeneration.fetch_add(1);
  _signalGeneration.fetch_add(1);
  _presenceGeneration.fetch_add(1);
  dispatch_async(_rtcQueue, ^{
    self->_state->pending_remote_id.clear();
    self->_state->pending_password.clear();
    [self destroyControllerPeer];
    [self destroyIdentityPeer];
    self->_state->signal_host.clear();
    self->_state->identity_with_password.clear();
    self->_state->identity_base.clear();
  });
}

- (void)requestKeyFrame {
  const auto generation = _activeControllerGeneration.load();
  const int display = _selectedDisplay.load();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation] ||
        !self->_state->controller_peer || display != self->_selectedDisplay.load()) return;
    const auto& target = self->_state->pending_remote_id;
    const auto id = target.find(':') == std::string::npos
        ? target : self->_state->direct.RemotePeerId();
    const auto stream = self->_state->displays.Stream(display);
    if (stream.empty()) return;
    MiniRtcRequestRemoteVideoKeyFrame(self->_state->controller_peer, id.data(),
                                    id.size(), stream.c_str());
  });
}

- (void)gameControl:(NSInteger)control x:(float)x y:(float)y binding:(NSInteger)binding
           pointerX:(float)pointerX pointerY:(float)pointerY {
  if (self.viewOnly) return;
  const auto generation = _activeControllerGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation]) return;
    const auto input = static_cast<crossdesk::mobile_controller::GameControl>(control);
    self->_state->game_pointer.x = pointerX;
    self->_state->game_pointer.y = pointerY;
    self->_state->GameEvent(input, x, y, static_cast<int>(binding));
  });
}

- (void)sendTouchContacts:(NSArray<NSArray<NSNumber *> *> *)contacts display:(NSInteger)display
             focusRequest:(uint32_t)request {
  if (self.viewOnly) return;
  RemoteAction frame{};
  frame.type = ControlType::touch_frame;
  frame.touch_display = static_cast<int>(display);
  for (NSArray<NSNumber *> *point in contacts) {
    if (point.count != 4 && point.count != 8) return;
    crossdesk::TouchContact contact{point[0].intValue, static_cast<crossdesk::TouchPhase>(point[1].intValue),
                                    point[2].floatValue, point[3].floatValue};
    if (point.count == 8)
      contact.pen = crossdesk::PenSample{point[4].floatValue, point[5].intValue, point[6].intValue, point[7].intValue};
    frame.contacts.push_back(contact);
  }
  _focusTap.Observe(frame, request);
  [self sendAction:frame stream:kMouseStream];
}

- (void)sendPointerAtX:(float)x
                     y:(float)y
                action:(CrossDeskPointerAction)action
          focusRequest:(uint32_t)request {
  if (self.viewOnly) return;
  RemoteAction pointer{};
  pointer.type = ControlType::mouse;
  pointer.m = {std::clamp(x, 0.0f, 1.0f), std::clamp(y, 0.0f, 1.0f), 0, static_cast<MouseFlag>(action)};
  _focusTap.Observe(pointer, request);
  // Keep movement, button transitions, and scrolling ordered on the reliable
  // mouse stream.
#if DEBUG
  if (action != CrossDeskPointerActionMove) {
    NSLog(@"CrossDesk pointer action=%ld normalized=(%.5f, %.5f)",
          static_cast<long>(action), x, y);
  }
#endif
  [self sendAction:pointer stream:kMouseStream];
}

- (void)sendScrollX:(float)x y:(float)y vertical:(BOOL)vertical
             amount:(NSInteger)amount precise:(BOOL)precise {
  if (self.viewOnly || amount == 0) return;
  const auto flag = vertical ? MouseFlag::wheel_vertical : MouseFlag::wheel_horizontal;
  const NSInteger limit = precise ? INT16_MAX : 120;
  const int wheel = static_cast<int>(std::clamp(amount, -limit, limit));
  const uint64_t generation = _activeControllerGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation] || self.viewOnly) return;
    auto &state = *self->_state;
    if (!state.controller_peer) return;
    const bool linux_host = state.cursor.platform == crossdesk::HostPlatform::Linux;
    const bool invert = linux_host && (vertical == state.wayland_pointer);
    state.cursor.NoteInput();
    if (linux_host) {
      crossdesk::SendDisplayAction(state.controller_peer, state.displays,
                                   MouseAction(x, y, 0, MouseFlag::move), kMouseStream);
    }
    crossdesk::SendDisplayAction(state.controller_peer, state.displays,
        MouseAction(x, y, invert ? -wheel : wheel, flag, precise), kMouseStream);
  });
}

- (void)sendWindowsKeyCode:(NSUInteger)keyCode isDown:(BOOL)isDown
                   profile:(NSString *)profile swap:(BOOL)swap {
  if (!keyCode || keyCode > 255) return;
  const uint64_t generation = _activeControllerGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation] || !self->_state->controller_peer) return;
    auto& mapping = self->_state->keyboard_mapping;
    for (const auto& edge : mapping.Apply(static_cast<int>(keyCode), isDown, profile.UTF8String ?: "", swap)) {
      const auto message = KeyJSON(edge.key.key_value, edge.down);
      MiniRtcSendReliableDataFrame(self->_state->controller_peer, message.data(),
                                   message.size(), kKeyboardStream);
    }
  });
}

- (void)sendKeyChord:(NSUInteger)keyCode modifiers:(NSArray<NSNumber *> *)modifiers {
  if (!keyCode || keyCode > 255 || modifiers.count > 4) return;
  std::vector<NSUInteger> keys;
  for (NSUInteger code : {17u, 16u, 18u, 91u}) {
    if ([modifiers containsObject:@(code)]) keys.push_back(code);
  }
  std::vector<std::string> messages;
  for (NSUInteger code : keys) messages.push_back(KeyJSON(code, true));
  messages.push_back(KeyJSON(keyCode, true));
  messages.push_back(KeyJSON(keyCode, false));
  for (auto it = keys.rbegin(); it != keys.rend(); ++it)
    messages.push_back(KeyJSON(*it, false));
  const uint64_t generation = _activeControllerGeneration.load();
  // A whole chord shares one RTC task and can never spill into a new session.
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation] ||
        !self->_state->controller_peer) return;
    for (const auto& message : messages) {
      MiniRtcSendReliableDataFrame(self->_state->controller_peer,
                                  message.data(), message.size(), kKeyboardStream);
    }
  });
}

- (void)sendText:(NSString *)text {
  NSData *utf8 = [text dataUsingEncoding:NSUTF8StringEncoding];
  if (!utf8.length) return;
  const std::string bytes(static_cast<const char *>(utf8.bytes), utf8.length);
  const uint64_t generation = _activeControllerGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation] ||
        !self->_state->controller_peer) return;
    for (unsigned char character : bytes) {
      KeyMapping mapping = MapASCII(character);
      if (!mapping.valid) continue;
      if (mapping.shift) {
        const std::string shift_down = KeyJSON(0x10, true);
        MiniRtcSendReliableDataFrame(self->_state->controller_peer,
                              shift_down.data(), shift_down.size(),
                              kKeyboardStream);
      }
      const std::string key_down = KeyJSON(mapping.key_code, true);
      const std::string key_up = KeyJSON(mapping.key_code, false);
      MiniRtcSendReliableDataFrame(self->_state->controller_peer, key_down.data(),
                            key_down.size(), kKeyboardStream);
      MiniRtcSendReliableDataFrame(self->_state->controller_peer, key_up.data(),
                            key_up.size(), kKeyboardStream);
      if (mapping.shift) {
        const std::string shift_up = KeyJSON(0x10, false);
        MiniRtcSendReliableDataFrame(self->_state->controller_peer, shift_up.data(),
                              shift_up.size(), kKeyboardStream);
      }
    }
  });
}

- (void)sendCommittedText:(NSString *)text {
  NSData *utf8 = [text dataUsingEncoding:NSUTF8StringEncoding];
  if (!utf8.length || utf8.length > crossdesk::kMaxTextInputBytes ||
      std::memchr(utf8.bytes, '\0', utf8.length)) return;
  RemoteAction action{};
  action.type = ControlType::text_input;
  action.text.assign(static_cast<const char *>(utf8.bytes), utf8.length);
  [self sendAction:action stream:kKeyboardStream];
}

- (void)followDisplay:(NSInteger)displayIndex {
  if (displayIndex < -1 || displayIndex >= crossdesk::kMaxResolutionDisplays) return;
  [self resetVideoDeliveryForDisplay:static_cast<int>(displayIndex)];
  [self requestKeyFrame];
}

- (void)switchToDisplay:(NSInteger)displayIndex {
  if (displayIndex < 0 || displayIndex >= crossdesk::kMaxResolutionDisplays) return;
  const bool live = _state->displays.Live();
  if (!live) [self resetVideoDeliveryForDisplay:static_cast<int>(displayIndex)];
  RemoteAction action{};
  action.type = ControlType::display_id;
  action.d = static_cast<int>(displayIndex);
  [self sendAction:action stream:kControlStream];
  if (!live) [self requestKeyFrame];
}

- (void)submittedDisplay:(NSInteger)displayIndex epoch:(NSInteger)epoch {
  if (epoch > 0 && _selectedDisplay.load() == displayIndex)
    _state->displays.Presented(static_cast<int>(displayIndex), static_cast<uint64_t>(epoch));
}

+ (BOOL)activatePlaybackAudio {
  return crossdesk::ios::MicrophoneInput::ActivatePlayback();
}

- (void)tickMicrophone:(uint32_t)request generation:(uint64_t)generation {
  if (![self isControllerGenerationActive:generation] || _state->microphone.request() != request) return;
  _state->microphone.Tick();
  if (!_state->microphone.pending()) return;
  __weak CrossDeskRTCBridge *owner = self;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, _state->microphone.pollDelayMs() * NSEC_PER_MSEC), _rtcQueue, ^{
    [owner tickMicrophone:request generation:generation];
  });
}

- (void)setMicrophoneRequest:(uint32_t)request windows:(BOOL)windows {
  const auto generation = _activeControllerGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation]) return;
    if (!request) { self->_state->microphone.Stop(); return; }
    const auto& remote = self->_state->pending_remote_id;
    const auto target = remote.find(':') == std::string::npos ? remote : self->_state->direct.RemotePeerId();
    __weak CrossDeskRTCBridge *owner = self;
    self->_state->microphone.Start(self->_state->controller_peer, target, request, windows,
        [owner, generation](uint32_t id, bool sharing, const char* error) {
          NSString *message = [NSString stringWithUTF8String:error];
          DispatchMain(^{
            CrossDeskRTCBridge *bridge = owner;
            if ([bridge isControllerGenerationActive:generation])
              [bridge.delegate rtcBridge:bridge microphoneRequest:id sharing:sharing error:message];
          });
        });
    [self tickMicrophone:request generation:generation];
  });
}

- (void)setAudioEnabled:(BOOL)enabled {
  RemoteAction action{};
  action.type = ControlType::audio_capture;
  action.a = enabled;
  [self sendAction:action stream:kControlStream];
}

- (void)sendClipboardText:(NSString *)text completion:(void (^)(BOOL))completion {
  NSData *data = [text dataUsingEncoding:NSUTF8StringEncoding];
  if (!data.length || data.length > kMaxClipboardBytes) { completion(NO); return; }
  const uint64_t generation = _activeControllerGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation]) return;
    const BOOL sent = !self.viewOnly && self->_state->controller_peer &&
        MiniRtcSendReliableDataFrame(self->_state->controller_peer,
            static_cast<const char *>(data.bytes), data.length, kClipboardStream) == 0;
    DispatchMain(^{
      if ([self isControllerGenerationActive:generation]) completion(sent);
    });
  });
}

// All file I/O, ACKs and timer ticks are serialized with the controller peer.
// Keep Documents/Received flat and never delete the document picker's original.
- (void)configureFilesForGeneration:(uint64_t)generation {
  NSURL *documents = [NSFileManager.defaultManager URLsForDirectory:NSDocumentDirectory
                                                          inDomains:NSUserDomainMask].firstObject;
  NSURL *directory = [documents URLByAppendingPathComponent:@"Received" isDirectory:YES];
  if (!directory.fileSystemRepresentation) return;
  __weak CrossDeskRTCBridge *owner = self;
  _state->files = std::make_unique<FileSession>(
      [owner, generation](const char *stream, const char *data, size_t size) -> int {
        CrossDeskRTCBridge *bridge = owner;
        if (![bridge isControllerGenerationActive:generation] || !bridge->_state->controller_peer) return -1;
        return MiniRtcSendReliableDataFrame(bridge->_state->controller_peer, data, size, stream);
      },
      [owner, generation](uint32_t fileID, const std::string &name, double progress,
                          bool sending, const std::string &path) {
        [owner reportFile:fileID name:[NSString stringWithUTF8String:name.c_str()] ?: @"file"
                  progress:progress sending:sending
              completedURL:path.empty() ? nil : [NSURL fileURLWithFileSystemRepresentation:path.c_str()
                                                                               isDirectory:NO relativeToURL:nil]
                generation:generation];
      }, crossdesk::file_transfer::Options{false, false, 4});
  _state->files->SetDirectory(directory.fileSystemRepresentation);
  _state->browser = std::make_unique<crossdesk::mobile_controller::MobileFileBrowser>(
      *_state->files,
      [owner, generation](const std::string& message) {
        CrossDeskRTCBridge *bridge = owner;
        return [bridge isControllerGenerationActive:generation] && bridge->_state->controller_peer &&
            MiniRtcSendReliableDataFrame(bridge->_state->controller_peer, message.data(),
                                         message.size(), kControlStream) == 0;
      },
      [owner, generation](const std::string& event) {
        NSData *data = [NSData dataWithBytes:event.data() length:event.size()];
        DispatchMain(^{
          CrossDeskRTCBridge *bridge = owner;
          if (![bridge isControllerGenerationActive:generation]) return;
          id<CrossDeskRTCBridgeDelegate> delegate = bridge.delegate;
          if ([delegate respondsToSelector:@selector(rtcBridge:didReceiveFileBrowser:)])
            [delegate rtcBridge:bridge didReceiveFileBrowser:data];
        });
      });
  _fileTimer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, _rtcQueue);
  dispatch_source_set_event_handler(_fileTimer, ^{
    CrossDeskRTCBridge *bridge = owner;
    if ([bridge isControllerGenerationActive:generation] && bridge->_state->files) {
      if (bridge.viewOnly) bridge->_state->browser->Pause();
      auto& state = *bridge->_state;
      const auto heartbeat = state.keyboard_mapping.Heartbeat(state.game);
      if (state.controller_peer && !heartbeat.empty())
        MiniRtcSendReliableDataFrame(state.controller_peer, heartbeat.data(), heartbeat.size(), kKeyboardStream);
      bridge->_state->browser->Tick();
      bridge->_state->files->Pump();
    }
  });
  dispatch_source_set_timer(_fileTimer, dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC),
                            NSEC_PER_SEC, 100 * NSEC_PER_MSEC);
  dispatch_resume(_fileTimer);
}

- (void)reportFile:(uint32_t)fileID name:(NSString *)name progress:(double)progress
           sending:(BOOL)sending completedURL:(NSURL *)url generation:(uint64_t)generation {
  if (sending && (progress < 0 || progress >= 1) && _fileTimer) {
    dispatch_source_set_timer(_fileTimer, dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC),
                              NSEC_PER_SEC, 100 * NSEC_PER_MSEC);
  }
  DispatchMain(^{
    if (![self isControllerGenerationActive:generation]) return;
    id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
    if ([delegate respondsToSelector:@selector(rtcBridge:didUpdateFile:name:progress:sending:completedURL:)]) {
      [delegate rtcBridge:self didUpdateFile:fileID name:name progress:progress sending:sending completedURL:url];
    }
  });
}

- (void)browseFiles:(NSData *)request {
  const uint64_t generation = _activeControllerGeneration.load();
  if (!generation || self.viewOnly || !request.length) return;
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation] || self.viewOnly || !self->_state->browser) return;
    self->_state->browser->Command(std::string_view(static_cast<const char *>(request.bytes), request.length));
  });
}

- (uint32_t)sendFileAtURL:(NSURL *)fileURL {
  const uint64_t generation = _activeControllerGeneration.load();
  if (!fileURL.isFileURL || !generation || self.viewOnly) return 0;
  const uint32_t fileID = FileSession::NextFileId();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation]) return;
    NSString *name = fileURL.lastPathComponent ?: @"file";
    const char *path = fileURL.fileSystemRepresentation;
    if (!self.viewOnly && self->_state->files && path && name.UTF8String &&
        self->_state->files->Start(path, name.UTF8String, FileSession::Clock::now(), fileID)) {
      dispatch_source_set_timer(self->_fileTimer, DISPATCH_TIME_NOW, 10 * NSEC_PER_MSEC, NSEC_PER_MSEC);
    } else {
      [self reportFile:fileID name:name progress:-1 sending:YES completedURL:nil generation:generation];
    }
  });
  return fileID;
}

- (void)sendPrivacyCommand:(BOOL)enable
                      lock:(BOOL)lock
           blockLocalInput:(BOOL)blockLocalInput
                 requestID:(uint32_t)requestID {
  const uint64_t generation = _activeControllerGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation]) return;
    RemoteAction action{};
    action.type = ControlType::privacy_command;
    action.pc = {lock ? crossdesk::PrivacyCommandFlag::lock
                        : enable ? crossdesk::PrivacyCommandFlag::enable
                        : crossdesk::PrivacyCommandFlag::disable,
                 static_cast<bool>(blockLocalInput)};
    const auto message = action.to_json();
    const BOOL success = self->_state->controller_peer &&
        MiniRtcSendReliableDataFrame(self->_state->controller_peer, message.data(),
                              message.size(), kControlStream) == 0;
    DispatchMain(^{
      if (![self isControllerGenerationActive:generation]) return;
      id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
      if ([delegate respondsToSelector:@selector(rtcBridge:didSendPrivacyRequest:success:)])
        [delegate rtcBridge:self didSendPrivacyRequest:requestID success:success];
    });
  });
}

- (void)sendSecureAttentionSequence {
  const uint64_t generation = _activeControllerGeneration.load();
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation]) return;
    RemoteAction action{};
    action.type = ControlType::service_command;
    action.c.flag = ServiceCommandFlag::send_sas;
    const auto message = action.to_json();
    const BOOL success = self->_state->controller_peer &&
        MiniRtcSendReliableDataFrame(self->_state->controller_peer, message.data(), message.size(), kControlStream) == 0;
    DispatchMain(^{
      if (![self isControllerGenerationActive:generation]) return;
      id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
      if ([delegate respondsToSelector:@selector(rtcBridge:didSendSecureAttention:)]) {
        [delegate rtcBridge:self didSendSecureAttention:success];
      }
    });
  });
}

- (void)sendAction:(const RemoteAction &)input stream:(const char *)stream {
  // Bind the input to the view seen by the caller before hopping to the RTC queue.
  const uint64_t generation = _activeControllerGeneration.load();
  auto action = input;
  if (!_state->displays.Stamp(action)) return;
  const auto request = action.selection_request;
  const auto message = action.to_json();
  const std::string owned_stream(stream);
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation]) return;
    auto &state = *self->_state;
    if (owned_stream == kMouseStream) state.cursor.NoteInput();
    if (!state.controller_peer || message.empty() ||
        MiniRtcSendReliableDataFrame(state.controller_peer, message.data(), message.size(),
                                     owned_stream.c_str()) != 0) {
      state.displays.CancelSelection(request);
    }
  });
}

- (void)reportIdentityStorageStatus:(OSStatus)status {
  const BOOL has_error = status != errSecSuccess;
  if (has_error) {
    // Log only the OSStatus, never an account, credential or Keychain payload.
    NSLog(@"CrossDesk identity Keychain operation failed (%d)", (int)status);
  }
  DispatchMain(^{
    id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
    if ([delegate respondsToSelector:@selector(rtcBridge:didChangeIdentityStorageError:)]) {
      [delegate rtcBridge:self didChangeIdentityStorageError:has_error];
    }
  });
}

- (void)createIdentityPeer {
  if (_state->identity_peer || _state->signal_host.empty()) return;
  _state->identity_context.generation = _identityGeneration.fetch_add(1) + 1;
  MiniRtcParams params = MakeParams(*_state, _state->identity_with_password,
                             &_state->identity_context);
  NSString *cache = MobileCacheDirectory();
  _state->identity_peer = crossdesk::mobile_controller::CreateIdPeer(
      params, _state->signaling_proxy, _state->proxy_remote_session, cache.fileSystemRepresentation);
  MiniRtcSetDiagnosticDirectory(_state->identity_peer, CrossDeskRTCBridge.diagnosticDirectory.fileSystemRepresentation);
  MiniRtcSetAnnouncementCacheDirectory(_state->identity_peer,
      [cache stringByAppendingPathComponent:@"AnnouncementCatalog"].fileSystemRepresentation);
  if (!_state->identity_peer || MiniRtcInit(_state->identity_peer) != 0) {
    [self destroyIdentityPeer];
    [self handleSignalState:CrossDeskSignalStateFailed
                       role:PeerRole::Identity
                 generation:_identityGeneration.load()];
  }
}

- (void)createControllerPeer {
  const bool direct = _state->pending_remote_id.find(':') != std::string::npos;
  if (_state->controller_peer || _state->pending_remote_id.empty() ||
      (!direct && _state->identity_base.empty())) {
    return;
  }
  const uint64_t generation = _state->pending_controller_generation;
  if (generation == 0 || generation != _controllerGenerationCounter.load()) return;
  _state->cursor = {};
  _state->rendered_cursor.reset();
  _state->cursor_image = nil;
  _state->displays.Reset();
  _state->controller_context.generation = generation;
  _activeControllerGeneration.store(generation);
  _state->controller_login = "C-" + _state->identity_base;
  MiniRtcParams params = MakeParams(*_state, _state->controller_login,
                             &_state->controller_context);
  if (!direct && _state->force_relay) params.turn_mode = MiniRtcTurnForceUdpTcp;
  _state->controller_peer = direct ? MiniRtcCreatePeer(&params) : crossdesk::mobile_controller::CreateIdPeer(
      params, _state->signaling_proxy, _state->proxy_remote_session, MobileCacheDirectory().fileSystemRepresentation);
  MiniRtcSetDiagnosticDirectory(_state->controller_peer, CrossDeskRTCBridge.diagnosticDirectory.fileSystemRepresentation);
  if (!_state->controller_peer) {
    _activeControllerGeneration.store(0);
    [self handleConnectionState:CrossDeskConnectionStateFailed
                        remoteID:_state->pending_remote_id
                      generation:generation];
    return;
  }

  // This native iOS peer is controller-only and does not publish a local
  // display. Remote display receivers are created from the host's SDP.
  crossdesk::system_audio::Register(_state->controller_peer, kAudioStream);
  MiniRtcAddAudioStream(_state->controller_peer, crossdesk::kMicrophoneStream);
  MiniRtcAddDataStream(_state->controller_peer, kDataStream, false);
  MiniRtcAddDataStream(_state->controller_peer, kMouseStream, true);
  MiniRtcAddDataStream(_state->controller_peer, crossdesk::kCursorImageStream, true);
  MiniRtcAddDataStream(_state->controller_peer, kKeyboardStream, true);
  MiniRtcAddDataStream(_state->controller_peer, kControlStream, true);
  [self configureFilesForGeneration:generation];
  MiniRtcAddDataStream(_state->controller_peer, kFileStream, true);
  MiniRtcAddDataStream(_state->controller_peer, kFileFeedbackStream, true);
  MiniRtcAddDataStream(_state->controller_peer, kClipboardStream, true);

  if (direct) {
    __weak CrossDeskRTCBridge *owner = self;
    const auto endpoint = _state->pending_remote_id;
    dispatch_queue_t queue = _rtcQueue;
    auto notify = [owner, queue, endpoint, generation](MiniRtcConnectionStatus status,
                                                       const std::string &detail) {
      NSString *info = [NSString stringWithUTF8String:detail.c_str()];
      const std::string remote = endpoint;
      const uint64_t attempt = generation;
      __weak CrossDeskRTCBridge *bridge = owner;
      dispatch_async(queue, ^{
        [bridge handleConnectionState:static_cast<CrossDeskConnectionState>(status)
                             remoteID:remote
                           generation:attempt
                               detail:info];
      });
    };
    if (!_state->trust ||
        !_state->direct.Start(_state->controller_peer, endpoint, _state->pending_password,
                              _state->expected_host_key, _state->using_saved_password, notify))
      notify(MiniRtcConnectionFailed, {});
    _state->pending_password.clear();
    return;
  }
  if (MiniRtcInit(_state->controller_peer) != 0) {
    [self destroyControllerPeer];
    [self handleConnectionState:CrossDeskConnectionStateFailed
                        remoteID:_state->pending_remote_id
                      generation:generation];
    return;
  }
  const std::string join_id = _state->pending_remote_id + "@" +
                              _state->pending_password;
  MiniRtcJoinConnection(_state->controller_peer, join_id.c_str());

  // Joining authenticates with "remote-id@password", while leaving is routed
  // by the remote peer ID alone (the same contract used by the desktop app).
  _state->transmission_id = _state->pending_remote_id;
}

- (void)destroyIdentityPeer {
  _identityGeneration.fetch_add(1);
  _presenceGeneration.fetch_add(1);
  _state->presence_requests.clear();
  if (_state->identity_peer) {
    MiniRtcDestroyPeer(&_state->identity_peer);
  }
  _state->identity_ready = false;
}

- (void)destroyControllerPeer {
  _state->microphone.Stop();
  if (_state->controller_peer) {
    for (const auto& key : _state->keyboard_mapping.Held()) {
      const auto message = KeyJSON(key.key_value, false);
      MiniRtcSendReliableDataFrame(_state->controller_peer, message.data(), message.size(), kKeyboardStream);
    }
  }
  _state->keyboard_mapping.Reset();
  _state->GameEvent(crossdesk::mobile_controller::GameControl::reset);
  _state->game_pointer = {};
  _activeControllerGeneration.store(0);
  if (_state->controller_peer) {
    _state->direct.Stop();
    if (!_state->transmission_id.empty()) {
      MiniRtcLeaveConnection(_state->controller_peer,
                      _state->transmission_id.c_str());
    }
    MiniRtcDestroyPeer(&_state->controller_peer);
  }
  _state->controller_login.clear();
  _state->transmission_id.clear();
  if (_fileTimer) {
    dispatch_source_cancel(_fileTimer);
    _fileTimer = nil;
  }
  _state->browser.reset();
  _state->files.reset();
  [self resetVideoDeliveryForDisplay:0];
}

- (void)handleSignalState:(CrossDeskSignalState)state
                     role:(PeerRole)role
               generation:(uint64_t)generation {
  // Only the long-lived identity peer drives presence and the home indicator.
  if (role != PeerRole::Identity || generation != _identityGeneration.load()) {
    return;
  }
  const uint64_t signal_generation = _signalGeneration.fetch_add(1) + 1;
  _presenceGeneration.fetch_add(1);
  dispatch_async(_rtcQueue, ^{
    if (generation != self->_identityGeneration.load() ||
        signal_generation != self->_signalGeneration.load()) return;
    self->_state->presence_requests.clear();
    if (role == PeerRole::Identity) {
      self->_state->identity_ready = state == CrossDeskSignalStateConnected;
      if (self->_state->identity_ready && self->_state->identity_peer) {
        // The server records client_info on the persistent identity peer,
        // before any remote session starts and again after reconnecting.
        constexpr char client_info[] =
            "{\"type\":\"client_info\",\"version\":\"ios-native\","
            "\"platform\":\"ios\"}";
        MiniRtcSendSignalMessage(self->_state->identity_peer, client_info,
                          sizeof(client_info) - 1);
      }
      if (state == CrossDeskSignalStateFailed &&
          !self->_state->identity_with_password.empty() &&
          !self->_state->identity_recovery_attempted) {
        // The saved credential can become invalid after a server-side reset or
        // an interrupted password change. Retry once with an empty identity so
        // the signaling server provisions a new credential.
        self->_state->identity_recovery_attempted = true;
        NSString *host = [NSString stringWithUTF8String:
                                  self->_state->signal_host.c_str()];
        OSStatus status = RemoveIdentityCredential(
            IdentityCredentialAccount(host, self->_state->signal_port));
        [self reportIdentityStorageStatus:status];
        if (status != errSecSuccess) {
          [self destroyIdentityPeer];
          [self handleSignalState:CrossDeskSignalStateCredentialUnavailable
                             role:PeerRole::Identity
                       generation:self->_identityGeneration.load()];
          return;
        }
        [self destroyIdentityPeer];
        self->_state->identity_with_password.clear();
        self->_state->identity_base.clear();
        [self createIdentityPeer];
      }
      if (self->_state->identity_ready &&
          !self->_state->identity_base.empty() &&
          !self->_state->pending_remote_id.empty() &&
          !self->_state->controller_peer) {
        [self createControllerPeer];
      }
    }
    // The home-page signal indicator represents the long-lived identity peer.
    // A controller peer is created and destroyed for each session; forwarding
    // its shutdown would incorrectly make the server look disconnected.
    if (role == PeerRole::Identity) {
      DispatchMain(^{
        if (generation != self->_identityGeneration.load() ||
            signal_generation != self->_signalGeneration.load()) return;
        id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
        if ([delegate respondsToSelector:
                @selector(rtcBridge:didChangeSignalState:)]) {
          [delegate rtcBridge:self didChangeSignalState:state];
        }
      });
    }
  });
}

- (void)handleSignalMessage:(const char *)message
                       size:(size_t)size
                       role:(PeerRole)role
                 generation:(uint64_t)generation {
  // Twenty 8 KiB bodies may expand substantially when JSON-escaped.
  constexpr size_t kMaxSignalMessageSize = 1024 * 1024;
  if ((role == PeerRole::Identity && generation != _identityGeneration.load()) ||
      (role == PeerRole::Controller && ![self isControllerGenerationActive:generation]) ||
      !message || size == 0 ||
      size > kMaxSignalMessageSize) {
    return;
  }

  const uint64_t signal_generation = _signalGeneration.load();
  const uint64_t presence_generation = _presenceGeneration.load();

  NSData *payload = [NSData dataWithBytes:message length:size];
  id decoded = [NSJSONSerialization JSONObjectWithData:payload
                                                options:0
                                                  error:nil];
  if (![decoded isKindOfClass:NSDictionary.class]) return;
  NSDictionary *object = static_cast<NSDictionary *>(decoded);
  NSString *type = object[@"type"];
  if (![type isKindOfClass:NSString.class]) return;

  if (role == PeerRole::Controller) {
    NSString *remote = object[@"transmission_id"];
    NSString *status = nil;
    if ([type isEqualToString:@"join_delivery"]) status = object[@"status"];
    if ([type isEqualToString:@"user_join_transmission"] &&
        [object[@"error_code"] isEqual:@"REMOTE_UNRESPONSIVE"]) status = @"unresponsive";
    if ([remote isKindOfClass:NSString.class] && [status isKindOfClass:NSString.class]) {
      DispatchMain(^{
        if ([self isControllerGenerationActive:generation] &&
            [self.delegate respondsToSelector:@selector(rtcBridge:joinDelivery:remoteID:)])
          [self.delegate rtcBridge:self joinDelivery:status remoteID:remote];
      });
    }
    return;
  }

  if ([type isEqualToString:@"wake_device_result"]) {
    dispatch_async(_rtcQueue, ^{
      if (generation != self->_identityGeneration.load() ||
          signal_generation != self->_signalGeneration.load()) return;
      auto bytes = static_cast<const char *>(payload.bytes);
      self->_state->wake.Receive(std::string_view(bytes, payload.length));
    });
    return;
  }
  if ([type isEqualToString:@"announcements"] ||
      [type isEqualToString:@"announcements_changed"]) {
    DispatchMain(^{
      if (generation != self->_identityGeneration.load() ||
          signal_generation != self->_signalGeneration.load()) return;
      id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
      if ([delegate respondsToSelector:@selector(rtcBridge:didReceiveAnnouncementMessage:)]) {
        [delegate rtcBridge:self didReceiveAnnouncementMessage:payload];
      }
    });
    return;
  }

  NSMutableDictionary<NSString *, NSNumber *> *presence =
      [NSMutableDictionary dictionary];
  if ([type isEqualToString:@"presence"]) {
    NSArray *devices = object[@"devices"];
    if (![devices isKindOfClass:NSArray.class]) return;
    for (id value in devices) {
      if (![value isKindOfClass:NSDictionary.class]) continue;
      NSDictionary *device = static_cast<NSDictionary *>(value);
      NSString *remote_id = device[@"id"];
      NSNumber *online = device[@"online"];
      if ([remote_id isKindOfClass:NSString.class] && remote_id.length > 0 &&
          [online isKindOfClass:NSNumber.class]) {
        presence[remote_id] = @([online boolValue]);
      }
    }
  } else if ([type isEqualToString:@"presence_update"]) {
    NSString *remote_id = object[@"id"];
    NSNumber *online = object[@"online"];
    if ([remote_id isKindOfClass:NSString.class] && remote_id.length > 0 &&
        [online isKindOfClass:NSNumber.class]) {
      presence[remote_id] = @([online boolValue]);
    }
  } else {
    return;
  }
  NSDictionary<NSString *, NSNumber *> *result = [presence copy];
  const bool response = [type isEqualToString:@"presence"];
  dispatch_async(_rtcQueue, ^{
    if (generation != self->_identityGeneration.load() ||
        signal_generation != self->_signalGeneration.load() ||
        !self->_state->identity_ready) return;
    uint64_t delivery_generation = presence_generation;
    BOOL snapshot = NO;
    if (response) {
      if (self->_state->presence_requests.empty()) return;
      const auto request = self->_state->presence_requests.front();
      self->_state->presence_requests.pop_front();
      delivery_generation = request.generation;
      snapshot = request.subscription;
    }
    if (delivery_generation != self->_presenceGeneration.load()) return;
    DispatchMain(^{
      if (generation != self->_identityGeneration.load() ||
          signal_generation != self->_signalGeneration.load() ||
          delivery_generation != self->_presenceGeneration.load()) return;
      id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
      if ([delegate respondsToSelector:
              @selector(rtcBridge:didReceivePresence:snapshot:)]) {
        [delegate rtcBridge:self didReceivePresence:result snapshot:snapshot];
      }
    });
  });
}

- (void)handleProvisionedIdentity:(const std::string &)identity
                       generation:(uint64_t)generation {
  if (identity.empty()) return;
  const std::string identity_copy = identity;
  dispatch_async(_rtcQueue, ^{
    if (generation != self->_identityGeneration.load()) return;
    const std::string credential = ProvisionedIdentityCredential(
        identity_copy, self->_state->identity_with_password);
    self->_state->identity_with_password = credential;
    self->_state->identity_base = BaseIdentity(credential);
    NSString *host = [NSString stringWithUTF8String:
                                self->_state->signal_host.c_str()];
    NSString *account = IdentityCredentialAccount(host, self->_state->signal_port);
    NSString *value = [NSString stringWithUTF8String:credential.c_str()];
    OSStatus status = IsReusableIdentity(credential)
        ? SaveIdentityCredential(account, value)
        : RemoveIdentityCredential(account);
    [self reportIdentityStorageStatus:status];
    // Only the public device ID crosses into UI state; keep its password here.
    NSString *identifier = [NSString stringWithUTF8String:self->_state->identity_base.c_str()];
    DispatchMain(^{
      if (generation != self->_identityGeneration.load()) return;
      id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
      if ([delegate respondsToSelector:@selector(rtcBridge:didProvisionIdentity:)]) {
        [delegate rtcBridge:self didProvisionIdentity:identifier];
      }
    });
  });
}

- (void)handleConnectionState:(CrossDeskConnectionState)state
                      remoteID:(const std::string &)remoteID
                    generation:(uint64_t)generation {
  [self handleConnectionState:state remoteID:remoteID generation:generation detail:@""];
}
- (void)handleConnectionState:(CrossDeskConnectionState)state
                     remoteID:(const std::string &)remoteID
                   generation:(uint64_t)generation
                       detail:(NSString *)detail {
  if (![self isControllerGenerationCurrent:generation]) return;
  if (state != CrossDeskConnectionStateFailed &&
      ![self isControllerGenerationActive:generation]) return;
  const std::string remote_copy = remoteID;
  if (state == CrossDeskConnectionStateConnected) {
    dispatch_async(_rtcQueue, ^{
      if (![self isControllerGenerationActive:generation] ||
          !self->_state->controller_peer) {
        return;
      }
      const std::string controller_name =
          self->_state->identity_base.empty()
              ? "iPhone"
              : "iPhone-" + self->_state->identity_base;
      RemoteAction action{};
      action.type = ControlType::host_infomation;
      action.display_updates_version = 1;
      action.preferred_display_resolutions = self->_state->preferred_display_resolutions;
      action.i.platform = crossdesk::HostPlatform::IOS;
      action.i.supports_privacy_screen = true;
      action.i.supports_video_codec_status = true;
      action.i.supports_cursor_image = true;
      CopyCString(action.i.host_name, sizeof(action.i.host_name),
                  controller_name);
      action.i.host_name_size = std::strlen(action.i.host_name);
      NSString *appVersion = [[NSBundle mainBundle]
          objectForInfoDictionaryKey:@"CFBundleShortVersionString"];
      CopyCString(action.i.app_version, sizeof(action.i.app_version),
                  appVersion.UTF8String ?: "");
      action.i.display_list = nullptr;
      action.i.display_num = 0;
      action.i.left = nullptr;
      action.i.top = nullptr;
      action.i.right = nullptr;
      action.i.bottom = nullptr;
      const std::string host_info = DeviceTrustIdentity::Advertise(action.to_json());
      MiniRtcSendReliableDataFrame(self->_state->controller_peer, host_info.data(),
                            host_info.size(), kControlStream);
    });
  }
  DispatchMain(^{
    if (![self isControllerGenerationCurrent:generation]) return;
    if (state != CrossDeskConnectionStateFailed &&
        ![self isControllerGenerationActive:generation]) {
      return;
    }
    NSString *identifier = [NSString stringWithUTF8String:remote_copy.c_str()];
    id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
    if ([delegate respondsToSelector:@selector(rtcBridge:
                                         didChangeConnectionState:remoteID:detail:)]) {
      [delegate rtcBridge:self didChangeConnectionState:state remoteID:identifier detail:detail];
    }
  });
}

- (BOOL)isControllerGenerationActive:(uint64_t)generation {
  return generation != 0 &&
         _controllerGenerationCounter.load() == generation &&
         _activeControllerGeneration.load() == generation;
}

- (BOOL)isControllerGenerationCurrent:(uint64_t)generation {
  if (generation == 0 ||
      _controllerGenerationCounter.load() != generation) {
    return NO;
  }
  const uint64_t active = _activeControllerGeneration.load();
  return active == 0 || active == generation;
}

- (void)handleVideoFrame:(const MiniRtcVideoFrame *)frame
                sourceID:(const char *)sourceID
            sourceIDSize:(size_t)sourceIDSize
    controllerGeneration:(uint64_t)controllerGeneration {
  if (!frame || frame->width == 0 || frame->height == 0) return;
  uint64_t generation;
  int display;
  {
    std::lock_guard<std::mutex> lock(_pendingVideoMutex);
    if (![self isControllerGenerationActive:controllerGeneration]) return;
    generation = _videoDeliveryGeneration;
    display = _selectedDisplay.load();
  }
  if (sourceID && sourceIDSize > 0) {
    const std::string source(sourceID, sourceIDSize);
    if (source != _state->displays.Stream(display) || _state->displays.Active(display) != display) return;
  } else if (_state->displays.Live()) {
    return;
  }
  // Translate the transport's calibrated capture time once, while the peer is
  // alive. Carry it with the exact pixels through coalescing and UI submission.
  const NSTimeInterval now = NSProcessInfo.processInfo.systemUptime;
  const int64_t peer_now = MiniRtcGetSystemTimeMicros(_state->controller_peer);
  NSTimeInterval capture_uptime = 0;
  if (frame->captured_timestamp > 0 && peer_now > 0 &&
      frame->captured_timestamp <= static_cast<uint64_t>(peer_now) &&
      static_cast<uint64_t>(peer_now) - frame->captured_timestamp <= 5'000'000) {
    capture_uptime = now -
        (static_cast<uint64_t>(peer_now) - frame->captured_timestamp) / 1'000'000.0;
  }
  const MiniRtcNativeVideoFrame *native_frame = frame->native_frame;
  const bool has_native_pixel_buffer =
      native_frame &&
      native_frame->struct_size >=
          static_cast<uint32_t>(sizeof(MiniRtcNativeVideoFrame)) &&
      native_frame->type == MiniRtcNativeVideoFrameCVPixelBuffer &&
      native_frame->payload.cv_pixel_buffer;
  if (has_native_pixel_buffer) {
    CVPixelBufferRef pixel_buffer =
        static_cast<CVPixelBufferRef>(
            native_frame->payload.cv_pixel_buffer);
    [self enqueueVideoPixelBuffer:pixel_buffer
                            width:frame->width
                           height:frame->height
                    captureUptime:capture_uptime
               deliveryGeneration:generation];
    return;
  }

  if (!frame->data) return;
  const size_t y_size = static_cast<size_t>(frame->width) * frame->height;
  const size_t required_size = y_size + y_size / 2;
  if (frame->size < required_size) return;

  CVPixelBufferRef pixel_buffer = nullptr;
  CVReturn result = kCVReturnError;
  {
    std::lock_guard<std::mutex> lock(_videoPoolMutex);
    if (!_videoPool || _videoPoolWidth != frame->width ||
        _videoPoolHeight != frame->height) {
      if (_videoPool) CVPixelBufferPoolRelease(_videoPool);
      _videoPool = nullptr;
      _videoPoolWidth = frame->width;
      _videoPoolHeight = frame->height;
      NSDictionary *poolAttributes = @{
        (NSString *)kCVPixelBufferPoolMinimumBufferCountKey : @3,
      };
      NSDictionary *pixelAttributes = @{
        (NSString *)kCVPixelBufferWidthKey : @(frame->width),
        (NSString *)kCVPixelBufferHeightKey : @(frame->height),
        (NSString *)kCVPixelBufferPixelFormatTypeKey :
            @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
        (NSString *)kCVPixelBufferIOSurfacePropertiesKey : @{},
        (NSString *)kCVPixelBufferMetalCompatibilityKey : @YES,
      };
      CVPixelBufferPoolCreate(kCFAllocatorDefault,
                              (__bridge CFDictionaryRef)poolAttributes,
                              (__bridge CFDictionaryRef)pixelAttributes,
                              &_videoPool);
    }
    if (_videoPool) {
      result = CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault,
                                                   _videoPool, &pixel_buffer);
    }
  }
  if (result != kCVReturnSuccess || !pixel_buffer) return;

  CVPixelBufferLockBaseAddress(pixel_buffer, 0);
  const uint8_t *source_y = reinterpret_cast<const uint8_t *>(frame->data);
  const uint8_t *source_uv = source_y + y_size;
  uint8_t *destination_y = static_cast<uint8_t *>(
      CVPixelBufferGetBaseAddressOfPlane(pixel_buffer, 0));
  uint8_t *destination_uv = static_cast<uint8_t *>(
      CVPixelBufferGetBaseAddressOfPlane(pixel_buffer, 1));
  const size_t y_stride = CVPixelBufferGetBytesPerRowOfPlane(pixel_buffer, 0);
  const size_t uv_stride = CVPixelBufferGetBytesPerRowOfPlane(pixel_buffer, 1);
  for (size_t row = 0; row < frame->height; ++row) {
    std::memcpy(destination_y + row * y_stride,
                source_y + row * frame->width, frame->width);
  }
  for (size_t row = 0; row < frame->height / 2; ++row) {
    std::memcpy(destination_uv + row * uv_stride,
                source_uv + row * frame->width, frame->width);
  }
  CVPixelBufferUnlockBaseAddress(pixel_buffer, 0);
  CVBufferSetAttachment(pixel_buffer, kCVImageBufferYCbCrMatrixKey,
                        kCVImageBufferYCbCrMatrix_ITU_R_601_4,
                        kCVAttachmentMode_ShouldPropagate);

  const NSInteger frame_width = frame->width;
  const NSInteger frame_height = frame->height;
  if (_receivedVideoFrames.load() == 0) {
    uint8_t minimum_luma = std::numeric_limits<uint8_t>::max();
    uint8_t maximum_luma = std::numeric_limits<uint8_t>::min();
    uint64_t luma_total = 0;
    size_t luma_samples = 0;
    const size_t row_step = std::max<size_t>(1, frame->height / 96);
    const size_t column_step = std::max<size_t>(1, frame->width / 96);
    for (size_t row = 0; row < frame->height; row += row_step) {
      for (size_t column = 0; column < frame->width; column += column_step) {
        const uint8_t luma = source_y[row * frame->width + column];
        minimum_luma = std::min(minimum_luma, luma);
        maximum_luma = std::max(maximum_luma, luma);
        luma_total += luma;
        ++luma_samples;
      }
    }
    const double average_luma = luma_samples
                                    ? static_cast<double>(luma_total) /
                                          static_cast<double>(luma_samples)
                                    : 0.0;
    NSLog(@"CrossDesk first-frame luma min=%u max=%u average=%.1f",
          minimum_luma, maximum_luma, average_luma);
  }

  [self enqueueVideoPixelBuffer:pixel_buffer
                          width:frame_width
                         height:frame_height
                  captureUptime:capture_uptime
             deliveryGeneration:generation];
  CVPixelBufferRelease(pixel_buffer);
}

- (void)enqueueVideoPixelBuffer:(CVPixelBufferRef)pixelBuffer
                           width:(NSInteger)width
                          height:(NSInteger)height
                   captureUptime:(NSTimeInterval)captureUptime
              deliveryGeneration:(uint64_t)generation {
  if (!pixelBuffer) return;

  bool should_schedule = false;
  {
    std::lock_guard<std::mutex> lock(_pendingVideoMutex);
    if (generation != _videoDeliveryGeneration) return;
    CVPixelBufferRetain(pixelBuffer);
    if (_pendingVideoBuffer) {
      CVPixelBufferRelease(_pendingVideoBuffer);
    }
    _pendingVideoBuffer = pixelBuffer;
    _pendingVideoWidth = width;
    _pendingVideoHeight = height;
    _pendingVideoCaptureUptime = captureUptime;
    if (!_videoDeliveryScheduled) {
      _videoDeliveryScheduled = true;
      should_schedule = true;
    }
  }

  if (!should_schedule) return;
  dispatch_async(dispatch_get_main_queue(), ^{
    CVPixelBufferRef latest_buffer = nullptr;
    NSInteger latest_width = 0;
    NSInteger latest_height = 0;
    NSTimeInterval latest_capture_uptime = 0;
    {
      std::lock_guard<std::mutex> lock(self->_pendingVideoMutex);
      if (generation != self->_videoDeliveryGeneration) return;
      latest_buffer = self->_pendingVideoBuffer;
      latest_width = self->_pendingVideoWidth;
      latest_height = self->_pendingVideoHeight;
      latest_capture_uptime = self->_pendingVideoCaptureUptime;
      self->_pendingVideoBuffer = nullptr;
      self->_pendingVideoWidth = 0;
      self->_pendingVideoHeight = 0;
      self->_pendingVideoCaptureUptime = 0;
      self->_videoDeliveryScheduled = false;
    }

    if (!latest_buffer) return;
    const uint64_t frame_count = ++self->_receivedVideoFrames;
    if (frame_count == 1 || frame_count % 300 == 0) {
      NSLog(@"CrossDesk delivered latest frame %llu (%ld x %ld)",
            static_cast<unsigned long long>(frame_count), (long)latest_width,
            (long)latest_height);
    }
    id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
    if ([delegate respondsToSelector:
            @selector(rtcBridge:didReceivePixelBuffer:width:height:captureUptime:)]) {
      [delegate rtcBridge:self
          didReceivePixelBuffer:latest_buffer
                         width:latest_width
                        height:latest_height
                  captureUptime:latest_capture_uptime];
    }
    CVPixelBufferRelease(latest_buffer);
  });
}

- (void)resetVideoDeliveryForDisplay:(int)display {
  CVPixelBufferRef pending_buffer = nullptr;
  {
    std::lock_guard<std::mutex> lock(_pendingVideoMutex);
    ++_videoDeliveryGeneration;
    _selectedDisplay.store(display);
    _receivedVideoFrames.store(0);
    pending_buffer = _pendingVideoBuffer;
    _pendingVideoBuffer = nullptr;
    _pendingVideoWidth = 0;
    _pendingVideoHeight = 0;
    _pendingVideoCaptureUptime = 0;
    _videoDeliveryScheduled = false;
  }
  if (pending_buffer) CVPixelBufferRelease(pending_buffer);
}

- (void)handleAudio:(const char *)data size:(size_t)size generation:(uint64_t)generation {
  if (!data || !crossdesk::system_audio::ValidPcmSize(size)) return;
  const NSTimeInterval receivedAt = NSProcessInfo.processInfo.systemUptime;
  NSData *pcm = [NSData dataWithBytes:data length:size];
  dispatch_async(_audioQueue, ^{
    if ([self isControllerGenerationActive:generation]) self->_audioHandler(pcm, receivedAt);
  });
}

// Called on the RTC queue. A late image updates appearance without replaying
// a position that local input may already have advanced.
- (void)deliverCursor:(uint64_t)generation appearanceOnly:(BOOL)appearanceOnly {
  auto& cursor = _state->cursor;
  const auto shape = cursor.Shape();
  const auto bitmap = cursor.Bitmap(shape);
  if (bitmap != _state->rendered_cursor) {
    _state->rendered_cursor = bitmap;
    _state->cursor_image = bitmap ? CursorUIImage(*bitmap, cursor.DisplayScale(*bitmap)) : nil;
  } else if (appearanceOnly) return;
  UIImage *image = _state->cursor_image;
  const CGPoint hotspot = image ? CGPointMake(bitmap->hotspot_x / image.scale,
                                              bitmap->hotspot_y / image.scale) : CGPointZero;
  const auto state = cursor.State();
  DispatchMain(^{
    if (![self isControllerGenerationActive:generation]) return;
    id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
    if ([delegate respondsToSelector:@selector(rtcBridge:didReceiveCursorShape:bitmap:hotspot:
                          positionUpdate:positionValid:x:y:visualOffsetX:visualOffsetY:displayIndex:)]) {
      [delegate rtcBridge:self didReceiveCursorShape:static_cast<NSInteger>(shape)
          bitmap:image hotspot:hotspot positionUpdate:!appearanceOnly && state.position_update
          positionValid:state.position_valid x:state.x y:state.y
          visualOffsetX:state.visual_offset_x visualOffsetY:state.visual_offset_y
          displayIndex:state.display_id];
    }
  });
}

- (void)handleData:(const char *)data
              size:(size_t)size
          sourceID:(const char *)sourceID
      sourceIDSize:(size_t)sourceIDSize
            sender:(std::string_view)sender
        generation:(uint64_t)generation {
  if (!data || size == 0 || !sourceID) return;
  const std::string source(sourceID, sourceIDSize);
  if (source == kControlStream) {
    if (crossdesk::mobile_controller::MobileFileBrowser::MayHandle(std::string_view(data, size))) {
      const std::string packet(data, size);
      dispatch_async(_rtcQueue, ^{
        if (![self isControllerGenerationActive:generation] || !self->_state->browser) return;
        if (self.viewOnly) self->_state->browser->Pause();
        self->_state->browser->Handle(packet);
      });
      return;
    }
    if (crossdesk::mobile_controller::WindowsUnlock::MayHandle(std::string_view(data, size))) {
      const std::string challenge(data, size);
      dispatch_async(_rtcQueue, ^{
        if (![self isControllerGenerationActive:generation] || !self->_state->controller_peer ||
            !self->_state->trust) return;
        auto& state = *self->_state;
        auto response = state.windows_unlock.Handle(challenge, *state.trust,
            state.identity_base, "CrossDesk iOS", state.direct);
        if (!response.reply.empty())
          MiniRtcSendReliableDataFrame(state.controller_peer, response.reply.data(), response.reply.size(), kControlStream);
        if (response.event.empty()) return;
        NSString *event = [NSString stringWithUTF8String:response.event.c_str()];
        NSString *target = [NSString stringWithUTF8String:response.target.c_str()];
        const BOOL blank = response.allow_blank;
        DispatchMain(^{
          if (![self isControllerGenerationActive:generation]) return;
          id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
          if ([delegate respondsToSelector:@selector(rtcBridge:windowsUnlock:target:allowBlank:)])
            [delegate rtcBridge:self windowsUnlock:event target:target allowBlank:blank];
        });
      });
    }
    RemoteAction action{};
    if (!action.from_json(std::string(data, size))) return;
    if (action.type == ControlType::microphone_status) {
      _state->microphone.Reply(sender, action.microphone);
      return;
    }
    if (action.type == ControlType::video_codec_status) {
      NSString *encoder = [NSString stringWithUTF8String:action.vcs.encoder];
      NSString *method = [NSString stringWithUTF8String:action.vcs.capture_method];
      DispatchMain(^{
        if (![self isControllerGenerationActive:generation]) return;
        id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
        if ([delegate respondsToSelector:@selector(rtcBridge:didUpdateRemoteVideoEncoder:captureMethod:)])
          [delegate rtcBridge:self didUpdateRemoteVideoEncoder:encoder ?: @"" captureMethod:method ?: @""];
      });
      return;
    }
    if (action.type == ControlType::privacy_status) {
      const auto message = action.to_json();
      NSData *status = [NSData dataWithBytes:message.data() length:message.size()];
      DispatchMain(^{
        if (![self isControllerGenerationActive:generation]) return;
        id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
        if ([delegate respondsToSelector:@selector(rtcBridge:didReceivePrivacyStatus:)])
          [delegate rtcBridge:self didReceivePrivacyStatus:status];
      });
      return;
    }
    if (action.type == ControlType::text_focus) {
      const auto state = action.focus_state;
      if (state != crossdesk::TextFocusState::editable && state != crossdesk::TextFocusState::not_editable) return;
      const auto request = action.focus_request;
      const auto display = action.focus_display;
      DispatchMain(^{
        if (![self isControllerGenerationActive:generation] || self.viewOnly) return;
        id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
        if ([delegate respondsToSelector:@selector(rtcBridge:textFocusRequest:display:editable:)])
          [delegate rtcBridge:self textFocusRequest:request display:display
                     editable:state == crossdesk::TextFocusState::editable];
      });
      return;
    }
    if (action.type == ControlType::disconnect_lock_result) {
      [self notifyDisconnectLockResult:action.lock_request_id accepted:action.lock_accepted generation:generation];
      return;
    }
    if (action.type == ControlType::display_resolution_status ||
        action.type == ControlType::host_infomation) {
      const auto message = action.to_json();
      NSData *payload = [NSData dataWithBytes:message.data() length:message.size()];
      DispatchMain(^{
        if (![self isControllerGenerationActive:generation]) return;
        id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
        if ([delegate respondsToSelector:@selector(rtcBridge:didReceiveDisplayResolutions:)])
          [delegate rtcBridge:self didReceiveDisplayResolutions:payload];
      });
      if (action.type == ControlType::display_resolution_status) return;
    }
    if (action.type == ControlType::video_settings_status) {
      [self notifyVideoSettings:action.vs generation:generation];
      return;
    }
    if (action.type == ControlType::service_status) {
      const BOOL available = action.ss.available;
      NSString *stage = [NSString stringWithUTF8String:action.ss.interactive_stage];
      DispatchMain(^{
        if (![self isControllerGenerationActive:generation]) return;
        id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
        if ([delegate respondsToSelector:@selector(rtcBridge:didReceiveServiceAvailable:interactiveStage:)]) {
          [delegate rtcBridge:self didReceiveServiceAvailable:available interactiveStage:stage ?: @""];
        }
      });
      return;
    }
    if (action.type != ControlType::host_infomation) return;
    if (!_state->displays.Update(action)) {
      crossdesk::FreeRemoteAction(action);
      return;
    }
    const BOOL displayUpdates = action.display_revision != 0;
    const auto wake = crossdesk::mobile_controller::MobileWake::Offer(std::string_view(data, size));
    NSData *wakeOffer = wake.empty() ? nil : [NSData dataWithBytes:wake.data() length:wake.size()];
    const BOOL supports_video_settings = action.i.supports_video_settings;
    const NSInteger activeDisplay = action.fixed_display.value_or(action.active_display.value_or(-1));
    const BOOL displayFixed = action.fixed_display.has_value();
    const NSInteger captureEpoch = displayUpdates ? (activeDisplay < 0 ? 0 : NSInteger(action.view_epoch))
        : (action.capture_epoch ? NSInteger(*action.capture_epoch) : -1);
    const BOOL supports_high_frame_rate = action.i.supports_high_frame_rate;
    const BOOL supports_text_input = action.i.supports_text_input;
    const BOOL supports_focus = action.i.supports_text_focus;
    NSNumber *ime_keys = action.prefers_ime_keys ? @(*action.prefers_ime_keys) : nil;
    const BOOL supports_microphone = action.i.supports_microphone;
    const BOOL supports_pen = action.i.supports_native_pen;
    const BOOL supports_touch = action.i.supports_native_touch;
    const BOOL supports_relative_mouse = action.i.supports_relative_mouse;
    const BOOL supports_precise_wheel = action.i.supports_precise_wheel;
    const auto host_platform = action.i.platform;
    const bool wayland_pointer = action.i.uses_wayland_pointer;
    const bool file_browser = action.i.supports_file_browser;
    dispatch_async(_rtcQueue, ^{
      if (![self isControllerGenerationActive:generation]) return;
      if (self->_state->browser) self->_state->browser->SetSupported(file_browser);
      self->_state->game_pointer.relative = supports_relative_mouse;
      self->_state->cursor.platform = host_platform;
      self->_state->wayland_pointer = wayland_pointer;
    });
    NSString *platform = [NSString stringWithUTF8String:
        crossdesk::HostPlatformName(action.i.platform)];
    NSString *host_name = [[NSString alloc]
        initWithBytes:action.i.host_name
               length:action.i.host_name_size
             encoding:NSUTF8StringEncoding];
    NSNumber *lock_policy = action.lock_on_disconnect ? @(*action.lock_on_disconnect) : nil;
    const BOOL other_controllers = action.other_controllers_connected;
    NSString *app_version = crossdesk::IsValidAppVersion(action.i.app_version)
        ? [NSString stringWithUTF8String:action.i.app_version] : nil;
    NSMutableArray<NSString *> *display_names =
        [NSMutableArray arrayWithCapacity:action.i.display_num];
    NSMutableArray<NSValue *> *display_sizes =
        [NSMutableArray arrayWithCapacity:action.i.display_num];
    for (std::size_t index = 0; index < action.i.display_num; ++index) {
      NSString *name = action.i.display_list && action.i.display_list[index]
          ? [NSString stringWithUTF8String:action.i.display_list[index]]
          : nil;
      [display_names addObject:name ?: @""];
      const int width = action.i.left && action.i.right
          ? std::max(action.i.right[index] - action.i.left[index], 0)
          : 0;
      const int height = action.i.top && action.i.bottom
          ? std::max(action.i.bottom[index] - action.i.top[index], 0)
          : 0;
      [display_sizes addObject:[NSValue valueWithCGSize:CGSizeMake(width,
                                                                  height)]];
    }
    crossdesk::FreeRemoteAction(action);
    DispatchMain(^{
      if (![self isControllerGenerationActive:generation]) return;
      id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
      self->_supportsTextFocus = supports_focus;
      if (wakeOffer && [delegate respondsToSelector:@selector(rtcBridge:didReceiveWakeOffer:)])
        [delegate rtcBridge:self didReceiveWakeOffer:wakeOffer];
      if ([delegate respondsToSelector:
              @selector(rtcBridge:didReceiveHostName:appVersion:platform:displayNames:
                                  displaySizes:activeDisplay:displayFixed:captureEpoch:displayUpdates:
                                  supportsVideoSettings:supportsHighFrameRate:
                                  supportsTextInput:prefersImeKeys:supportsRelativeMouse:
                                  supportsPreciseWheel:supportsNativeTouch:supportsNativePen:supportsMicrophone:
                                  lockOnDisconnect:otherControllersConnected:)]) {
        [delegate rtcBridge:self
            didReceiveHostName:host_name ?: @""
                    appVersion:app_version ?: @""
                      platform:platform
                  displayNames:display_names
                  displaySizes:display_sizes
                 activeDisplay:activeDisplay
                  displayFixed:displayFixed
                  captureEpoch:captureEpoch
                displayUpdates:displayUpdates
         supportsVideoSettings:supports_video_settings
         supportsHighFrameRate:supports_high_frame_rate
             supportsTextInput:supports_text_input
                prefersImeKeys:ime_keys
         supportsRelativeMouse:supports_relative_mouse supportsPreciseWheel:supports_precise_wheel
           supportsNativeTouch:supports_touch
             supportsNativePen:supports_pen supportsMicrophone:supports_microphone
               lockOnDisconnect:lock_policy otherControllersConnected:other_controllers];
      }
    });
    return;
  }

  if (source == kMouseStream || source == crossdesk::kCursorImageStream) {
    if (size > crossdesk::kMaxCursorImageBase64 + 1024) return;
    RemoteAction action{};
    if (!action.from_json(std::string(data, size))) return;
    if (action.type == ControlType::cursor_image) {
      const auto image = std::move(action.cursor_bitmap);
      dispatch_async(_rtcQueue, ^{
        if (![self isControllerGenerationActive:generation]) return;
        self->_state->cursor.Store(image);
        [self deliverCursor:generation appearanceOnly:YES];
      });
    } else if (source == kMouseStream && action.type == ControlType::cursor_state) {
      const auto state = action.cs;
      dispatch_async(_rtcQueue, ^{
        if (![self isControllerGenerationActive:generation] || !self->_state->cursor.Observe(state)) return;
        [self deliverCursor:generation appearanceOnly:NO];
      });
    }
    crossdesk::FreeRemoteAction(action);
    return;
  }

  if (source == kClipboardStream) {
    if (size > kMaxClipboardBytes || std::memchr(data, '\0', size)) return;
    NSString *text = [[NSString alloc] initWithBytes:data
                                              length:size
                                            encoding:NSUTF8StringEncoding];
    if (!text) return;
    DispatchMain(^{
      if (![self isControllerGenerationActive:generation]) return;
      id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
      if ([delegate respondsToSelector:
              @selector(rtcBridge:didReceiveClipboardText:)]) {
        [delegate rtcBridge:self didReceiveClipboardText:text];
      }
    });
    return;
  }

  const bool feedback = source == kFileFeedbackStream;
  if (!feedback && source != kFileStream) return;
  const size_t limit = feedback ? sizeof(crossdesk::FileTransferAck)
      : sizeof(crossdesk::FileChunkHeader) + UINT16_MAX + crossdesk::kFileChunkSize;
  if (size > limit) return;
  NSData *packet = [NSData dataWithBytes:data length:size];
  dispatch_async(_rtcQueue, ^{
    if (![self isControllerGenerationActive:generation] || !self->_state->files) return;
    const char *bytes = static_cast<const char *>(packet.bytes);
    if (feedback) self->_state->files->Ack(bytes, packet.length);
    else self->_state->files->Receive(bytes, packet.length);
  });
}

- (void)handleStats:(const MiniRtcNetTrafficStats *)stats
               mode:(MiniRtcTraversalMode)mode
         generation:(uint64_t)generation {
  if (!stats) return;
  const auto traffic = [](const MiniRtcInboundStats &inbound,
                          const MiniRtcOutboundStats &outbound) {
    return CrossDeskTrafficStats{inbound.bitrate, outbound.bitrate,
                                 inbound.loss_rate};
  };
  CrossDeskNetworkStats snapshot{
      traffic(stats->video_inbound_stats, stats->video_outbound_stats),
      traffic(stats->audio_inbound_stats, stats->audio_outbound_stats),
      traffic(stats->data_inbound_stats, stats->data_outbound_stats),
      traffic(stats->total_inbound_stats, stats->total_outbound_stats),
      stats->rtt_ms, static_cast<BOOL>(stats->srtp_active),
      mode == MiniRtcTraversalP2P ? CrossDeskTraversalModeDirect
      : mode == MiniRtcTraversalRelay ? CrossDeskTraversalModeRelay
                                    : CrossDeskTraversalModeUnknown, {}};
  CopyCString(snapshot.relayProtocol, sizeof(snapshot.relayProtocol), stats->relay_protocol);
  NSString *decoder = [[NSString alloc]
      initWithBytes:stats->video_decoder
             length:strnlen(stats->video_decoder, sizeof(stats->video_decoder))
           encoding:NSUTF8StringEncoding];
  NSString *localEndpoint = [NSString stringWithUTF8String:stats->local_endpoint];
  NSString *remoteEndpoint = [NSString stringWithUTF8String:stats->remote_endpoint];
  DispatchMain(^{
    // Disconnect/reconnect can happen while this report waits on the UI queue.
    if (![self isControllerGenerationActive:generation]) return;
    id<CrossDeskRTCBridgeDelegate> delegate = self.delegate;
    if ([delegate respondsToSelector:
            @selector(rtcBridge:didUpdateNetworkStats:localDecoder:localEndpoint:remoteEndpoint:)]) {
      [delegate rtcBridge:self didUpdateNetworkStats:snapshot localDecoder:decoder ?: @""
            localEndpoint:localEndpoint remoteEndpoint:remoteEndpoint];
    }
  });
}

@end
