#include "features/devices/microphone_capture.h"

#import <AVFoundation/AVFoundation.h>

namespace crossdesk {

MicrophoneCapture::Permission MicrophoneCapture::CheckPermission(bool request) {
  switch ([AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio]) {
    case AVAuthorizationStatusAuthorized:
      return Permission::granted;
    case AVAuthorizationStatusNotDetermined:
      if (request) {
        if (![NSBundle.mainBundle objectForInfoDictionaryKey:@"NSMicrophoneUsageDescription"]) {
          error_ = "The application bundle is missing its microphone usage description.";
          return Permission::denied;
        }
        // Poll the OS status in Drain. The completion block never references
        // this session, which can be closed while the system prompt is open.
        [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio
                                completionHandler:^(BOOL) {}];
      }
      return Permission::pending;
    default:
      error_ = "Allow CrossDesk to use the microphone in System Settings > Privacy & Security > Microphone.";
      return Permission::denied;
  }
}

}  // namespace crossdesk
