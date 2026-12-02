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

/// Native pen state flags; values match the pen_input wire message.
typedef NS_OPTIONS(uint32_t, CrossDeskPenFlags) {
  CrossDeskPenFlagInRange = 1u << 0,
  CrossDeskPenFlagInContact = 1u << 1,
  CrossDeskPenFlagBarrel = 1u << 2,
  CrossDeskPenFlagEraser = 1u << 3,
  CrossDeskPenFlagCanceled = 1u << 4,
};

/// One pen state. Coordinates are normalized to the remote display; unknown
/// optional measurements are negative. Angles are radians in view space.
typedef struct {
  float x;
  float y;
  float pressure;
  float altitude;
  float azimuth;
  float hoverDistance;
  uint32_t timeMicros;
  uint32_t flags;
  /// Barrel roll in radians, 0..2pi, increasing clockwise when looking down
  /// the barrel from the cap toward the tip (UITouch.rollAngle normalized);
  /// negative when unknown.
  float roll;
} CrossDeskPenSample;

typedef NS_ENUM(NSInteger, CrossDeskVideoAdaptationPolicy) {
  CrossDeskVideoAdaptationPolicyFrameRatePriority = 0,
  CrossDeskVideoAdaptationPolicyQualityPriority,
  CrossDeskVideoAdaptationPolicyBalanced,
};

@class CrossDeskRTCBridge;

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
} CrossDeskNetworkStats;

@protocol CrossDeskRTCBridgeDelegate <NSObject>
@optional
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
 supportsVideoSettings:(BOOL)supportsVideoSettings
 supportsHighFrameRate:(BOOL)supportsHighFrameRate
     supportsTextInput:(BOOL)supportsTextInput
 supportsRelativeMouse:(BOOL)supportsRelativeMouse
   supportsNativeTouch:(BOOL)supportsNativeTouch;
// Sent with every host information message; NO for hosts without native pen.
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didReceivePenInputSupport:(BOOL)supported;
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
    didReceiveCursorVisible:(BOOL)visible
                      shape:(NSInteger)shape
             positionUpdate:(BOOL)positionUpdate
              positionValid:(BOOL)positionValid
                          x:(float)x
                          y:(float)y
              visualOffsetX:(float)visualOffsetX
              visualOffsetY:(float)visualOffsetY
               displayIndex:(NSInteger)displayIndex
                   sequence:(uint32_t)sequence;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didReceiveAudioPCM:(NSData *)pcmData;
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
    didUpdateFileTransfer:(NSString *)fileName
                 progress:(double)progress
                  sending:(BOOL)sending;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didReceiveFileAtURL:(NSURL *)fileURL;
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didUpdateNetworkStats:(CrossDeskNetworkStats)stats
             localDecoder:(NSString *)decoder
            localEndpoint:(NSString *)localEndpoint
           remoteEndpoint:(NSString *)remoteEndpoint
    NS_SWIFT_NAME(rtcBridge(_:didUpdateNetworkStats:localDecoder:localEndpoint:remoteEndpoint:));
- (void)rtcBridge:(CrossDeskRTCBridge *)bridge
    didUpdateRemoteVideoEncoder:(NSString *)encoder;
@end

/// Objective-C++ boundary around the native MiniRTC C API.
///
/// All MiniRTC ownership and calls are serialized internally. Delegate methods
/// are delivered on the main queue so SwiftUI never touches callback threads.
@interface CrossDeskRTCBridge : NSObject
+ (NSString *)gameLayout:(NSString *)request NS_SWIFT_NAME(gameLayout(_:));
+ (NSString *)historyEndpoint:(NSString *)host port:(NSInteger)port NS_SWIFT_NAME(historyEndpoint(_:port:));
+ (BOOL)isDomainEndpoint:(NSString *)input NS_SWIFT_NAME(isDomainEndpoint(_:));
+ (nullable NSString *)directEndpoint:(NSString *)input NS_SWIFT_NAME(directEndpoint(_:));
+ (nullable NSDictionary<NSString *, NSString *> *)deviceTrustInfoForDeviceID:(NSString *)deviceID;

@property(nonatomic, weak, nullable) id<CrossDeskRTCBridgeDelegate> delegate;

// Uses the same release/patch ordering as the desktop controller.
+ (nullable NSString *)availableUpdateForAppVersion:(NSString *)appVersion
                                       releaseJSON:(NSData *)releaseJSON
    NS_SWIFT_NAME(availableUpdate(appVersion:releaseJSON:));

- (void)configureWithSignalHost:(NSString *)host
                     signalPort:(NSInteger)signalPort;
- (void)setVideoAdaptationPolicy:(CrossDeskVideoAdaptationPolicy)policy;
- (void)sendVideoSettingsWithQuality:(NSInteger)quality
                          frameRate:(NSInteger)frameRate
                         preference:(NSInteger)preference
                          requestID:(uint32_t)requestID
    NS_SWIFT_NAME(sendVideoSettings(quality:frameRate:preference:requestID:));
- (void)sendDisplayResolution:(NSInteger)displayID
                  displayKey:(NSString *)displayKey
                       width:(NSInteger)width
                      height:(NSInteger)height
                   requestID:(uint32_t)requestID
    NS_SWIFT_NAME(sendDisplayResolution(displayID:displayKey:width:height:requestID:));
- (void)requestPresenceForRemoteIDs:(NSArray<NSString *> *)remoteIDs
                         subscribe:(BOOL)subscribe
    NS_SWIFT_NAME(requestPresence(remoteIDs:subscribe:));
- (void)invalidatePresence;
- (void)sendAnnouncementRequest:(NSData *)request requestID:(NSString *)requestID
    NS_SWIFT_NAME(sendAnnouncementRequest(_:requestID:));

- (void)connectToRemoteID:(NSString *)remoteID
                 password:(NSString *)password
              expectedKey:(NSString *)expectedKey
                    saved:(BOOL)saved
       displayResolutions:(NSData *)displayResolutions;
- (void)disconnect;
// Close both session and signaling peers, including automatic reconnection.
- (void)verifySignaling;
- (void)stopNetworking;
- (void)requestKeyFrame;

- (void)gameControl:(NSInteger)control x:(float)x y:(float)y binding:(NSInteger)binding
           pointerX:(float)pointerX pointerY:(float)pointerY
    NS_SWIFT_NAME(gameControl(_:x:y:binding:pointerX:pointerY:));
- (void)sendTouchContacts:(NSArray<NSArray<NSNumber *> *> *)contacts display:(NSInteger)display
    NS_SWIFT_NAME(sendTouch(contacts:display:));
- (void)sendPointerAtX:(float)x
                     y:(float)y
                action:(CrossDeskPointerAction)action
    NS_SWIFT_NAME(sendPointer(x:y:action:));
/// Sends one ordered batch of at most 32 pen states. Ignored unless the host
/// advertised native pen input on the current connection.
- (void)sendPenSamples:(const CrossDeskPenSample *)samples
                 count:(NSInteger)count
    NS_SWIFT_NAME(sendPen(samples:count:));
- (void)sendScrollX:(float)x y:(float)y deltaX:(NSInteger)deltaX
              deltaY:(NSInteger)deltaY;
- (void)sendWindowsKeyCode:(NSUInteger)keyCode isDown:(BOOL)isDown;
- (void)sendKeyChord:(NSUInteger)keyCode modifiers:(NSArray<NSNumber *> *)modifiers;
- (void)sendText:(NSString *)text;
- (void)sendCommittedText:(NSString *)text;
- (void)switchToDisplay:(NSInteger)displayIndex;
- (void)setAudioEnabled:(BOOL)enabled;
- (void)sendClipboardText:(NSString *)text;
- (void)sendFileAtURL:(NSURL *)fileURL;
- (void)sendSecureAttentionSequence;
- (void)sendPrivacyCommand:(BOOL)enable
                      lock:(BOOL)lock
           blockLocalInput:(BOOL)blockLocalInput
                 requestID:(uint32_t)requestID;

@end

NS_ASSUME_NONNULL_END
