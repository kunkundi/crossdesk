package cn.crossdesk.mobile;

import android.view.InputDevice;

/** Main-thread state for one remote connection, independent of the session UI. */
final class ImmersiveMouseMode {
    private boolean mousePresent, enabled, manuallyDisabled;

    static boolean isMouseSource(int sources) {
        // Android can switch the device's advertised source when capture starts.
        return (sources & InputDevice.SOURCE_TOUCHPAD) != InputDevice.SOURCE_TOUCHPAD &&
                ((sources & InputDevice.SOURCE_MOUSE) == InputDevice.SOURCE_MOUSE ||
                 (sources & InputDevice.SOURCE_MOUSE_RELATIVE) == InputDevice.SOURCE_MOUSE_RELATIVE);
    }

    boolean enabled() { return enabled; }
    boolean mousePresent() { return mousePresent; }

    boolean updateMousePresence(boolean present) {
        if (mousePresent == present) return false;
        mousePresent = present;
        boolean next = present && !manuallyDisabled;
        if (enabled == next) return false;
        enabled = next;
        return true;
    }

    void setByUser(boolean value) {
        if (value) {
            manuallyDisabled = false;
            enabled = mousePresent;
        } else disableUntilEnabled();
    }

    void disableUntilEnabled() {
        manuallyDisabled = true;
        enabled = false;
    }
}
