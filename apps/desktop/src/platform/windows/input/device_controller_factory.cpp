#include "device_controller_factory.h"

#include "keyboard_capturer.h"
#include "mouse_controller.h"
#include "pen_controller.h"

namespace crossdesk {

DeviceController* DeviceControllerFactory::Create(Device device) {
  switch (device) {
    case Mouse:
      return new PlatformMouseController();
    case Keyboard:
      return new PlatformKeyboardCapturer();
    case PenInput:
      return PlatformPenController::Available() ? new PlatformPenController()
                                                : nullptr;
    default:
      return nullptr;
  }
}

}  // namespace crossdesk
