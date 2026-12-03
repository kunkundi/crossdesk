package cn.crossdesk.mobile;

import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.ViewConfiguration;

/** Converts a captured touchpad's surface coordinates into desktop pointer input. */
final class CapturedTouchpad {
    private static final float DP_PER_MM = 160f / 25.4f;
    private static final float DP_PER_SCROLL_TICK = 24;
    private final RemoteMouseInput.RelativeMotion motion;
    private final RemoteMouseInput buttons;
    private final float tapSlop;
    private int device = Integer.MIN_VALUE;
    private int count, firstId, secondId;
    private float lastX, lastY, scaleX = 1, scaleY = 1;
    private float travel, scrollX, scrollY;
    private boolean mayTap;

    CapturedTouchpad(RemoteMouseInput.RelativeMotion motion, RemoteMouseInput buttons, float tapSlop) {
        this.motion = motion;
        this.buttons = buttons;
        this.tapSlop = tapSlop;
    }

    void handle(MotionEvent event, CapturedMouse mouse) {
        int action = event.getActionMasked(), id = event.getDeviceId();
        if (id != device) {
            reset();
            device = id;
            InputDevice input = event.getDevice();
            scaleX = axisScale(input, MotionEvent.AXIS_X);
            scaleY = axisScale(input, MotionEvent.AXIS_Y);
        }
        switch (action) {
            case MotionEvent.ACTION_DOWN -> {
                count = 0;
                travel = 0;
                mayTap = event.getButtonState() == 0;
                readSample(event, -1);
            }
            case MotionEvent.ACTION_MOVE -> {
                for (int i = 0; i < event.getHistorySize(); i++) readSample(event, i);
                readSample(event, -1);
            }
            case MotionEvent.ACTION_POINTER_DOWN, MotionEvent.ACTION_POINTER_UP -> {
                count = 0;
                mayTap = false;
            }
            case MotionEvent.ACTION_BUTTON_PRESS, MotionEvent.ACTION_BUTTON_RELEASE -> {
                mayTap = false;
                mouse.applyButtons(id, action, event.getActionButton(), event.getButtonState());
            }
            case MotionEvent.ACTION_UP -> {
                if (mayTap && event.getEventTime() - event.getDownTime() <= ViewConfiguration.getDoubleTapTimeout()) {
                    buttons.click(1, 2);
                }
                mouse.releaseDevice(id);
                reset();
            }
            case MotionEvent.ACTION_CANCEL -> {
                mouse.releaseDevice(id);
                reset();
            }
            default -> { }
        }
    }

    private void readSample(MotionEvent event, int history) {
        int contacts = event.getPointerCount();
        if (contacts < 1 || contacts > 2) {
            count = 0;
            mayTap = false;
            return;
        }
        float x = 0, y = 0;
        for (int i = 0; i < contacts; i++) {
            x += history < 0 ? event.getX(i) : event.getHistoricalX(i, history);
            y += history < 0 ? event.getY(i) : event.getHistoricalY(i, history);
        }
        sample(contacts, event.getPointerId(0), contacts == 2 ? event.getPointerId(1) : -1,
                x * scaleX / contacts, y * scaleY / contacts);
    }

    void sample(int contacts, int first, int second, float x, float y) {
        if (!Float.isFinite(x) || !Float.isFinite(y)) return;
        if (count == contacts && firstId == first && secondId == second) {
            float dx = x - lastX, dy = y - lastY;
            if (contacts == 1) {
                travel += (float) Math.hypot(dx, dy);
                if (travel > tapSlop) mayTap = false;
                if (dx != 0 || dy != 0) motion.move(dx, dy);
            } else {
                scrollX += dx / DP_PER_SCROLL_TICK;
                scrollY -= dy / DP_PER_SCROLL_TICK;
                int horizontal = (int) scrollX, vertical = (int) scrollY;
                buttons.hardwareScroll(horizontal, vertical);
                scrollX -= horizontal;
                scrollY -= vertical;
            }
        } else {
            scrollX = scrollY = 0;
        }
        count = contacts;
        firstId = first;
        secondId = second;
        lastX = x;
        lastY = y;
    }

    void releaseDevice(int id) { if (device == id) reset(); }

    void reset() {
        device = Integer.MIN_VALUE;
        count = 0;
        mayTap = false;
    }

    private static float axisScale(InputDevice device, int axis) {
        InputDevice.MotionRange range = device == null ? null : device.getMotionRange(axis, InputDevice.SOURCE_TOUCHPAD);
        return range != null && range.getResolution() > 0 ? DP_PER_MM / range.getResolution() : 1;
    }
}
