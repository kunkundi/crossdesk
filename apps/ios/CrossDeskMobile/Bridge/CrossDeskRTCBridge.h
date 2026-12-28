#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

typedef NS_ENUM(NSInteger, CrossDeskSignalState) {
  CrossDeskSignalStateConnecting = 0,
  CrossDeskSignalStateConnected,
  CrossDeskSignalStateFailed,
  CrossDeskSignalStateClosed,
  CrossDeskSignalStateReconnecting,
  CrossDeskSignalStateServerClosed,
  CrossDeskSignalStateTLSCertificateError,
  CrossDeskSignalStateCredentialUnavailable,
  CrossDeskSignalStateServerRestarting,
};

typedef NS_ENUM(NSInteger, CrossDeskConnectionState) {
  CrossDeskConnectionStateConnecting = 0,
  CrossDeskConnectionStateConnected,
  CrossDeskConnectionStateGathering,
  CrossDeskConnectionStateDisconnected,
  CrossDeskConnectionStateFailed,
  CrossDeskConnectionStateClosed,
  CrossDeskConnectionStateIncorrectPassword,
  CrossDeskConnectionStateNoSuchID,
  CrossDeskConnectionStateRemoteUnavailable,
  CrossDeskConnectionStateProxyRelayUnavailable,
};

typedef NS_ENUM(NSInteger, CrossDeskPointerAction) {
  CrossDeskPointerActionMove = 0,
  CrossDeskPointerActionLeftDown,
  CrossDeskPointerActionLeftUp,
  CrossDeskPointerActionRightDown,
  CrossDeskPointerActionRightUp,
  CrossDeskPointerActionMiddleDown,
  CrossDeskPointerActionMiddleUp,
};

typedef NS_ENUM(NSInteger, CrossDeskVideoAdaptationPolicy) {
  CrossDeskVideoAdaptationPolicyFrameRatePriority = 0,
  CrossDeskVideoAdaptationPolicyQualityPriority,
  CrossDeskVideoAdaptationPolicyBalanced,
};

@class CrossDeskRTCBridge;
@class UIImage;

typedef NS_ENUM(NSInteger, CrossDeskTraversalMode) {
  CrossDeskTraversalModeUnknown = 0,
  CrossDeskTraversalModeDirect,
  CrossDeskTraversalModeRelay,
};

typedef struct {
  uint32_t inboundBitrate;
  uint32_t outboundBitrate;
  float lossRate;
} CrossDeskTrafficStats;

/// Value snapshot: no MiniRTC callback-owned memory crosses the main queue.
typedef struct {
  CrossDeskTrafficStats video;
  CrossDeskTrafficStats audio;
  CrossDeskTrafficStats data;
  CrossDeskTrafficStats total;
  double rttMilliseconds;
  BOOL srtpActive;
  CrossDeskTraversalMode traversalMode;
  char relayProtocol[8];
} CrossDeskNetworkStats;

@protocol CrossDeskRTCBridgeDelegate <NSObject>
@optional
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge textFocusRequest:(uint32_t)request
          display:(NSInteger)display editable:(BOOL)editable;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge didReceiveWakeOffer:(NSData *)offer;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didChangeSignalState:(CrossDeskSignalState)state;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didChangeIdentityStorageError:(BOOL)hasError;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    joinDelivery:(NSString *)status remoteID:(NSString *)remoteID;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didChangeConnectionState:(CrossDeskConnectionState)state
                    remoteID:(NSString *)remoteID
                      detail:(NSString *)detail
    NS_SWIFT_NAME(rtcBridge(_:didChange:remoteID:detail:));
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didProvisionIdentity:(NSString *)identity;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didReceivePixelBuffer:(CVPixelBufferRef)pixelBuffer
                    width:(NSInteger)width
                   height:(NSInteger)height
            captureUptime:(NSTimeInterval)captureUptime;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didReceiveHostName:(NSString *)hostName
            appVersion:(NSString *)appVersion
              platform:(NSString *)platform
          displayNames:(NSArray<NSString *> *)displayNames
          displaySizes:(NSArray<NSValue *> *)displaySizes
         activeDisplay:(NSInteger)activeDisplay
          displayFixed:(BOOL)displayFixed
          captureEpoch:(NSInteger)captureEpoch
        displayUpdates:(BOOL)displayUpdates
 supportsVideoSettings:(BOOL)supportsVideoSettings
 supportsHighFrameRate:(BOOL)supportsHighFrameRate
     supportsTextInput:(BOOL)supportsTextInput
        prefersImeKeys:(nullable NSNumber *)prefersImeKeys
 supportsRelativeMouse:(BOOL)supportsRelativeMouse
  supportsPreciseWheel:(BOOL)supportsPreciseWheel
   supportsNativeTouch:(BOOL)supportsNativeTouch
     supportsNativePen:(BOOL)supportsNativePen
    supportsMicrophone:(BOOL)supportsMicrophone
      lockOnDisconnect:(nullable NSNumber *)lockOnDisconnect
 otherControllersConnected:(BOOL)otherControllersConnected;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge windowsUnlock:(NSString *)state
           target:(NSString *)target allowBlank:(BOOL)allowBlank;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge disconnectLockResult:(uint32_t)requestID accepted:(BOOL)accepted;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge microphoneRequest:(uint32_t)request
          sharing:(BOOL)sharing error:(NSString *)error;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didReceiveVideoSettingsQuality:(NSInteger)quality
                        frameRate:(NSInteger)frameRate
                       preference:(NSInteger)preference
                        requestID:(uint32_t)requestID
                         accepted:(BOOL)accepted;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didReceivePresence:(NSDictionary<NSString *, NSNumber *> *)presence
               snapshot:(BOOL)snapshot;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didReceiveDisplayResolutions:(NSData *)message;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didFailDisplayResolutionRequest:(uint32_t)requestID;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didReceiveAnnouncementMessage:(NSData *)message;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didFailAnnouncementRequest:(NSString *)requestID;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
      didReceiveCursorShape:(NSInteger)shape
                     bitmap:(nullable UIImage *)bitmap
                    hotspot:(CGPoint)hotspot
             positionUpdate:(BOOL)positionUpdate
              positionValid:(BOOL)positionValid
                          x:(float)x
                          y:(float)y
              visualOffsetX:(float)visualOffsetX
              visualOffsetY:(float)visualOffsetY
               displayIndex:(NSInteger)displayIndex;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didReceiveClipboardText:(NSString *)text;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didReceiveServiceAvailable:(BOOL)available
              interactiveStage:(NSString *)stage;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didSendSecureAttention:(BOOL)success;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didReceivePrivacyStatus:(NSData *)data;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didSendPrivacyRequest:(uint32_t)requestID success:(BOOL)success;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didReceiveFileBrowser:(NSData *)event;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didUpdateFile:(uint32_t)fileID
             name:(NSString *)name
         progress:(double)progress
          sending:(BOOL)sending
     completedURL:(nullable NSURL *)completedURL
    NS_SWIFT_NAME(rtcBridge(_:didUpdateFile:name:progress:sending:completedURL:));
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didUpdateNetworkStats:(CrossDeskNetworkStats)stats
             localDecoder:(NSString *)decoder
            localEndpoint:(NSString *)localEndpoint
           remoteEndpoint:(NSString *)remoteEndpoint
    NS_SWIFT_NAME(rtcBridge(_:didUpdateNetworkStats:localDecoder:localEndpoint:remoteEndpoint:));
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didUpdateRemoteVideoEncoder:(NSString *)encoder captureMethod:(NSString *)captureMethod;
@end

/// Objective-C++ boundary around the native MiniRTC C API.
///
/// All MiniRTC ownership and calls are serialized internally. Delegate methods
/// are delivered on the main queue so SwiftUI never touches callback threads.
@interface CrossDeskRTCBridge : NSObject
- (instancetype)init NS_UNAVAILABLE;
/// Delivers owned PCM on the player's serial queue, independently of UI delegates.
- (instancetype)initWithAudioQueue:(dispatch_queue_t)queue
                      audioHandler:(void (^)(NSData *pcm, NSTimeInterval receivedAt))handler;
@property(nonatomic) BOOL viewOnly;
@property(nonatomic, readonly) BOOL supportsTextFocus;
@property(atomic) BOOL windowsUnlockPending;
+ (NSString *)matchDisplayResolution:(NSString *)request NS_SWIFT_NAME(matchDisplayResolution(_:));
+ (NSString *)keyboardMapping:(NSString *)request NS_SWIFT_NAME(keyboardMapping(_:));
+ (NSString *)gameLayout:(NSString *)request NS_SWIFT_NAME(gameLayout(_:));
+ (NSString *)diagnosticReport:(NSString *)host port:(NSInteger)port lastFailure:(BOOL)failure
    NS_SWIFT_NAME(diagnosticReport(_:port:lastFailure:));
+ (NSString *)historyEndpoint:(NSString *)host port:(NSInteger)port NS_SWIFT_NAME(historyEndpoint(_:port:));
+ (BOOL)isDomainEndpoint:(NSString *)input NS_SWIFT_NAME(isDomainEndpoint(_:));
+ (nullable NSString *)normalizedProxy:(NSString *)input full:(BOOL)full NS_SWIFT_NAME(normalizedProxy(_:full:));
+ (nullable NSString *)directEndpoint:(NSString *)input NS_SWIFT_NAME(directEndpoint(_:));
+ (nullable NSDictionary<NSString *, NSString *> *)deviceTrustInfoForDeviceID:(NSString *)deviceID;

@property(nonatomic, weak, nullable) id<CrossDeskRTCBridgeDelegate> delegate;

// Uses the same release/patch ordering as the desktop controller.
+ (nullable NSString *)availableUpdateForAppVersion:(NSString *)appVersion
                                       releaseJSON:(NSData *)releaseJSON
    NS_SWIFT_NAME(availableUpdate(appVersion:releaseJSON:));

- (void)configureWithSignalHost:(NSString *)host
                     signalPort:(NSInteger)signalPort
                          proxy:(NSString *)proxy full:(BOOL)full;
- (void)setVideoAdaptationPolicy:(CrossDeskVideoAdaptationPolicy)policy;
- (void)sendVideoSettingsWithQuality:(NSInteger)quality
                          frameRate:(NSInteger)frameRate
                         preference:(NSInteger)preference
                          requestID:(uint32_t)requestID
    NS_SWIFT_NAME(sendVideoSettings(quality:frameRate:preference:requestID:));
- (void)requestDisconnectLock:(uint32_t)requestID;
- (void)sendDisplayResolution:(NSInteger)displayID
                  displayKey:(NSString *)displayKey
                       width:(NSInteger)width
                      height:(NSInteger)height
                   requestID:(uint32_t)requestID
               virtualFollow:(BOOL)virtualFollow
               viewportScale:(NSInteger)viewportScale
                scalePercent:(NSInteger)scalePercent
    NS_SWIFT_NAME(sendDisplayResolution(displayID:displayKey:width:height:requestID:virtualFollow:viewportScale:scalePercent:));
- (void)requestPresenceForRemoteIDs:(NSArray<NSString *> *)remoteIDs
                         subscribe:(BOOL)subscribe
    NS_SWIFT_NAME(requestPresence(remoteIDs:subscribe:));
- (void)invalidatePresence;
- (void)wake:(NSData *)command completion:(void (^)(NSData *))completion
    NS_SWIFT_NAME(wake(_:completion:));
- (void)sendAnnouncementRequest:(NSData *)request requestID:(NSString *)requestID
    NS_SWIFT_NAME(sendAnnouncementRequest(_:requestID:));

- (void)connectToRemoteID:(NSString *)remoteID
                 password:(NSString *)password
              expectedKey:(NSString *)expectedKey
                    saved:(BOOL)saved
            windowsUnlock:(BOOL)windowsUnlock
               forceRelay:(BOOL)forceRelay
       displayResolutions:(NSData *)displayResolutions;
- (void)submitWindowsUnlock:(NSString *)target password:(NSString *)password blank:(BOOL)blank
                 completion:(void (^)(BOOL))completion;
- (void)disconnect;
- (void)verifySignalingAfterBackground:(BOOL)afterBackground
    NS_SWIFT_NAME(verifySignaling(afterBackground:));
// Close both session and signaling peers, including automatic reconnection.
- (void)stopNetworking;
- (void)requestKeyFrame;

- (void)gameControl:(NSInteger)control x:(float)x y:(float)y binding:(NSInteger)binding
           pointerX:(float)pointerX pointerY:(float)pointerY
    NS_SWIFT_NAME(gameControl(_:x:y:binding:pointerX:pointerY:));
- (void)sendTouchContacts:(NSArray<NSArray<NSNumber *> *> *)contacts display:(NSInteger)display
             focusRequest:(uint32_t)request
    NS_SWIFT_NAME(sendTouch(contacts:display:focusRequest:));
- (void)sendPointerAtX:(float)x
                     y:(float)y
                action:(CrossDeskPointerAction)action
          focusRequest:(uint32_t)request
    NS_SWIFT_NAME(sendPointer(x:y:action:focusRequest:));
- (void)sendScrollX:(float)x y:(float)y vertical:(BOOL)vertical
             amount:(NSInteger)amount precise:(BOOL)precise;
- (void)sendWindowsKeyCode:(NSUInteger)keyCode isDown:(BOOL)isDown
                   profile:(NSString *)profile swap:(BOOL)swap;
- (void)sendKeyChord:(NSUInteger)keyCode modifiers:(NSArray<NSNumber *> *)modifiers;
- (void)sendText:(NSString *)text;
- (void)sendCommittedText:(NSString *)text;
- (void)switchToDisplay:(NSInteger)displayIndex;
- (void)submittedDisplay:(NSInteger)displayIndex epoch:(NSInteger)epoch;
- (void)followDisplay:(NSInteger)displayIndex NS_SWIFT_NAME(followDisplay(_:));
+ (BOOL)activatePlaybackAudio;
- (void)setMicrophoneRequest:(uint32_t)request windows:(BOOL)windows;
- (void)setAudioEnabled:(BOOL)enabled;
- (void)sendClipboardText:(NSString *)text completion:(void (^)(BOOL success))completion;
- (void)browseFiles:(NSData *)request NS_SWIFT_NAME(browseFiles(_:));
- (uint32_t)sendFileAtURL:(NSURL *)fileURL NS_SWIFT_NAME(sendFile(at:));
- (void)sendSecureAttentionSequence;
- (void)sendPrivacyCommand:(BOOL)enable
                      lock:(BOOL)lock
           blockLocalInput:(BOOL)blockLocalInput
                 requestID:(uint32_t)requestID;

@end

NS_ASSUME_NONNULL_END
