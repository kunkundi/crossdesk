package cn.crossdesk.mobile;

import android.view.InputDevice;
import android.view.KeyEvent;
import java.util.HashMap;
import java.util.HashSet;
import java.util.Map;
import java.util.Set;

/** Shared button ownership and cursor position for the video surface and mouse bar. */
final class RemoteMouseInput {
    interface Sender { void send(float x, float y, int flag, int wheel, boolean clickRelease); }
    interface RelativeMotion { void move(float dx, float dy); }
    private static final int SCAN_BTN_RIGHT = 0x111; // Linux BTN_RIGHT
    RelativeMotion relativeMotion;
    private final Sender sender;
    private float x = .5f, y = .5f;
    private boolean gestureLeft;
    private int virtualButtons;
    private int hardwareButtons;
    private final Set<Integer> backButtonDevices = new HashSet<>();
    // Remember where each hover press began, including presses that started in a black margin.
    private final Map<Integer, Boolean> hoverMiddleDevices = new HashMap<>();
    private long revision;
    Runnable didCancel, aimVirtualPointer;
    float viewportWidth, viewportHeight;

    RemoteMouseInput(Sender sender) { this.sender = sender; }
    boolean hasVirtualButton() { return virtualButtons != 0; }
    boolean hasPressedButton() { return buttons() != 0; }
    long revision() { return revision; }
    private int buttons() {
        return hardwareButtons | virtualButtons | (gestureLeft ? 1 : 0)
                | (!backButtonDevices.isEmpty() ? 2 : 0)
                | (hoverMiddleDevices.containsValue(true) ? 4 : 0);
    }
    static boolean isRightButtonBack(KeyEvent event, boolean mouseBackAsRightClick) {
        if (event.getKeyCode() != KeyEvent.KEYCODE_BACK) return false;
        int scanCode = event.getScanCode();
        if (scanCode == SCAN_BTN_RIGHT) return true;
        // Some TV firmware drops the scan code for both right and side buttons.
        return mouseBackAsRightClick && scanCode == 0 && event.isFromSource(InputDevice.SOURCE_MOUSE);
    }
    void backButtonDown(int device, int repeat) {
        if (repeat != 0) return;
        int previous = buttons();
        backButtonDevices.add(device);
        sendChanges(previous);
    }
    boolean backButtonUp(int device) {
        int previous = buttons();
        if (!backButtonDevices.remove(device)) return false;
        sendChanges(previous);
        return true;
    }
    void hoverMiddleDown(int device, boolean inside) {
        int previous = buttons();
        if (hoverMiddleDevices.putIfAbsent(device, inside) == null) sendChanges(previous);
    }
    void hoverMiddleUp(int device) {
        if (hoverMiddleDevices.isEmpty()) return;
        int previous = buttons();
        if (hoverMiddleDevices.remove(device) != null) sendChanges(previous);
    }
    void releaseHoverMiddleButtons() {
        int previous = buttons();
        hoverMiddleDevices.clear();
        sendChanges(previous);
    }
    private void sendChanges(int previous) { sendChanges(previous, false); }
    private void sendChanges(int previous, boolean clickRelease) {
        int current = buttons();
        for (int i = 0; i < 3; i++) {
            int bit = 1 << i;
            if (((previous ^ current) & bit) != 0) {
                int flag = 2 * i + ((current & bit) != 0 ? 1 : 2);
                sender.send(x, y, flag, 0, clickRelease && flag == 2);
            }
        }
    }
    void hardwareButtons(int mask) {
        int previous = buttons();
        hardwareButtons = mask & 7;
        sendChanges(previous);
    }
    void setPosition(float x, float y) {
        this.x = Math.max(0, Math.min(1, x)); this.y = Math.max(0, Math.min(1, y));
    }
    void move(float x, float y) {
        setPosition(x, y);
        send(0, 0);
    }
    void drag(float dx, float dy) {
        if (!hasVirtualButton() || viewportWidth <= 0 || viewportHeight <= 0) return;
        if (relativeMotion != null) relativeMotion.move(dx, dy);
        else move(x + dx / viewportWidth, y + dy / viewportHeight);
    }
    void gestureLeft(boolean down) { gestureLeft(down, false); }
    void gestureLeft(boolean down, boolean clickRelease) {
        if (down && hasVirtualButton()) return;
        if (gestureLeft == down) return;
        int previous = buttons();
        gestureLeft = down;
        sendChanges(previous, clickRelease);
    }
    void click(int down, int up) {
        if (hasVirtualButton() || (buttons() & (1 << ((down - 1) / 2))) != 0) return;
        send(down, 0);
        sender.send(x, y, up, 0, up == 2);
    }
    void virtualButton(int bit, boolean down) {
        setVirtualButtons(down ? virtualButtons | bit : virtualButtons & ~bit);
    }
    private void setVirtualButtons(int mask) {
        if (mask == virtualButtons) return;
        if ((mask & ~virtualButtons) != 0) {
            gestureLeft(false);
            revision++;
        }
        if (aimVirtualPointer != null) aimVirtualPointer.run();
        int previous = buttons();
        virtualButtons = mask;
        sendChanges(previous);
    }
    void scroll(int direction) {
        if (direction == 0) return;
        if (aimVirtualPointer != null) aimVirtualPointer.run();
        send(7, direction > 0 ? 1 : -1);
    }
    void wheel(int dx, int dy) {
        if (dx != 0) send(8, dx);
        if (dy != 0) send(7, dy);
    }
    enum WheelBackend {
        DEFAULT, X11, WAYLAND;

        // The Wayland portal's positive vertical axis scrolls down.
        int verticalSteps(int dy) { return this == WAYLAND ? -dy : dy; }
    }

    void wheelAt(float x, float y, int dx, int dy, WheelBackend backend) {
        if (dx == 0 && dy == 0) return;
        if (backend == WheelBackend.DEFAULT) {
            this.x = x;
            this.y = y;
        } else {
            // Linux injects the wheel at the system cursor. Both packets use the ordered mouse stream.
            move(x, y);
        }
        wheel(dx, dy, backend);
    }
    void wheel(int dx, int dy, WheelBackend backend) {
        // X11 button 6 scrolls left.
        wheel(backend == WheelBackend.X11 ? -dx : dx, backend.verticalSteps(dy));
    }
    void releaseAll() {
        int previous = buttons();
        backButtonDevices.clear();
        hoverMiddleDevices.clear();
        sendChanges(previous);
        hardwareButtons(0);
        gestureLeft(false);
        setVirtualButtons(0);
        revision++;
        if (didCancel != null) didCancel.run();
    }
    private void send(int flag, int wheel) { sender.send(x, y, flag, wheel, false); }
}
