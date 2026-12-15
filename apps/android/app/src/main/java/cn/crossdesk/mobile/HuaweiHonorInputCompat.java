package cn.crossdesk.mobile;

import android.os.Build;
import android.view.InputDevice;
import android.view.MotionEvent;

/** Mouse events synthesized by the Android runtime on Huawei and Honor devices. */
final class HuaweiHonorInputCompat {
    private static final int MIDDLE_BUTTON = 0x100;

    private HuaweiHonorInputCompat() {}

    static boolean isSupportedDevice() {
        return isSupportedBrand(Build.MANUFACTURER) || isSupportedBrand(Build.BRAND);
    }

    private static boolean isSupportedBrand(String name) {
        return "Huawei".equalsIgnoreCase(name) || "Honor".equalsIgnoreCase(name);
    }

    static void updateHoverButton(RemoteMouseInput input, MotionEvent event, boolean inside) {
        if (!event.isFromSource(InputDevice.SOURCE_MOUSE) ||
                event.getToolType(0) != MotionEvent.TOOL_TYPE_MOUSE) return;
        if ((event.getButtonState() & MIDDLE_BUTTON) != 0) {
            input.hoverMiddleDown(event.getDeviceId(), inside);
        } else {
            input.hoverMiddleUp(event.getDeviceId());
        }
    }

    static boolean endsHoverPress(MotionEvent event) {
        int action = event.getActionMasked();
        return action == MotionEvent.ACTION_HOVER_EXIT || action == MotionEvent.ACTION_CANCEL
                || action == MotionEvent.ACTION_UP
                || (action == MotionEvent.ACTION_BUTTON_RELEASE && event.getActionButton() == MIDDLE_BUTTON);
    }
}
