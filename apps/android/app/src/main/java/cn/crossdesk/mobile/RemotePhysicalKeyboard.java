package cn.crossdesk.mobile;

import android.view.InputDevice;
import android.view.KeyEvent;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.function.IntPredicate;

/** Tracks Activity key dispatch independently of Android views, IME edits and screen shortcuts. */
final class RemotePhysicalKeyboard {
    interface Sender { void key(int code, boolean down); }

    private static final int TAB = 0x09, SHIFT = 0x10, CTRL = 0x11, ALT = 0x12, WIN = 0x5B;
    private static final int SCAN_ESC = 1; // Linux input-event-codes.h: KEY_ESC
    private final Sender sender;
    private final Map<Long, Press> presses = new HashMap<>();
    // Different keys/devices can own the same remote code. Keep first-down order for cleanup.
    private final Set<Integer> held = new LinkedHashSet<>();
    private boolean rightCtrlAsWin, altCapsAsAltTab;

    RemotePhysicalKeyboard(Sender sender) { this.sender = sender; }

    void setRightCtrlAsWin(boolean enabled) { rightCtrlAsWin = enabled; }
    void setAltCapsAsAltTab(boolean enabled) { altCapsAsAltTab = enabled; }

    boolean hasShortcutModifier() { return held.contains(CTRL) || held.contains(ALT) || held.contains(WIN); }
    boolean isHeld(int code) { return held.contains(code); }

    boolean down(KeyEvent event, boolean hardware, IntPredicate forwardNewPress) {
        int device = event.getDeviceId(), key = event.getKeyCode();
        long id = identity(device, key);
        if (event.getRepeatCount() != 0) {
            Press existing = presses.get(id);
            if (existing == null) return false;
            if (existing.repeatable) sender.key(existing.code, true);
            return true;
        }
        // Android can deliver a new first down after dropping the previous up.
        up(device, key);

        boolean capsAsTab = hardware && altCapsAsAltTab && key == KeyEvent.KEYCODE_CAPS_LOCK
                && (isPhysicalAlt(device, KeyEvent.KEYCODE_ALT_LEFT) || isPhysicalAlt(device, KeyEvent.KEYCODE_ALT_RIGHT));
        int code = KeyMap.windowsCode(key);
        if (capsAsTab) code = TAB;
        else if (hardware && rightCtrlAsWin && key == KeyEvent.KEYCODE_CTRL_RIGHT) code = WIN;
        else if (isEscBack(event)) code = 0x1B;
        if (code == 0 || !forwardNewPress.test(code)) return false;

        // Alt is already held remotely. Replace only Caps, and cycle once per press even if
        // Android repeats Caps (including after Alt goes up before Caps).
        presses.put(id, new Press(code, hardware, !capsAsTab && !modifier(code)));
        if (held.add(code)) sender.key(code, true);
        return true;
    }

    boolean up(int device, int key) {
        Press press = presses.remove(identity(device, key));
        if (press == null) return false;
        releaseIfUnowned(press.code);
        return true;
    }

    void releaseDevice(int device) {
        presses.keySet().removeIf(id -> (int) (id >> 32) == device);
        releaseUnowned();
    }

    void releaseAll() {
        presses.clear();
        releaseUnowned();
    }

    private void releaseUnowned() {
        List<Integer> codes = new ArrayList<>(held);
        for (int i = codes.size() - 1; i >= 0; i--) releaseIfUnowned(codes.get(i));
    }

    private void releaseIfUnowned(int code) {
        for (Press press : presses.values()) if (press.code == code) return;
        if (held.remove(code)) sender.key(code, false);
    }

    private boolean isPhysicalAlt(int device, int key) {
        Press press = presses.get(identity(device, key));
        return press != null && press.hardware && press.code == ALT;
    }

    // A compatibility layer can preserve the physical scan code but lose the device ID.
    static boolean isEscBack(KeyEvent event) {
        return event.getKeyCode() == KeyEvent.KEYCODE_BACK && event.getScanCode() == SCAN_ESC &&
                event.isFromSource(InputDevice.SOURCE_KEYBOARD) && (event.getFlags() & KeyEvent.FLAG_SOFT_KEYBOARD) == 0;
    }

    private static boolean modifier(int code) {
        return code == SHIFT || code == CTRL || code == ALT || code == WIN;
    }

    private static long identity(int device, int key) { return ((long) device << 32) | (key & 0xffffffffL); }

    private static final class Press {
        final int code;
        final boolean hardware, repeatable;
        Press(int code, boolean hardware, boolean repeatable) {
            this.code = code;
            this.hardware = hardware;
            this.repeatable = repeatable;
        }
    }
}
