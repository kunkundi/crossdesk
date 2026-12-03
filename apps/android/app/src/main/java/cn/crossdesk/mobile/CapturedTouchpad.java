package cn.crossdesk.mobile;

import android.view.InputDevice;
import android.view.MotionEvent;

/** Converts a captured touchpad's surface coordinates into desktop pointer input. */
final class CapturedTouchpad {
    private static final float DP_PER_MM = 160f / 25.4f;
    private static final float DP_PER_SCROLL_TICK = 24;
    private static final float TAP_SLOP_DP = 2f * DP_PER_MM;
    private static final long TAP_TIMEOUT_MS = 300;
    private static final float CURSOR_GAIN = 2f;
    private final RemoteMouseInput.RelativeMotion motion;
    private final RemoteMouseInput buttons;
    private int device = Integer.MIN_VALUE;
    private int count, firstId, secondId;
    private float lastX, lastY, scaleX = 1, scaleY = 1;
    private float firstStartX, firstStartY, secondStartX, secondStartY;
    private float scrollX, scrollY;
    private long startedAt;
    private int tapFingers;
    private boolean mayTap;

    CapturedTouchpad(RemoteMouseInput.RelativeMotion motion, RemoteMouseInput buttons) {
        this.motion = motion;
        this.buttons = buttons;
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
                begin(event.getEventTime(), event.getButtonState());
                readSample(event, -1, -1);
            }
            case MotionEvent.ACTION_MOVE -> {
                for (int i = 0; i < event.getHistorySize(); i++) readSample(event, i, -1);
                readSample(event, -1, -1);
            }
            case MotionEvent.ACTION_POINTER_DOWN -> {
                readSample(event, -1, -1);
            }
            case MotionEvent.ACTION_POINTER_UP -> {
                if ((event.getFlags() & MotionEvent.FLAG_CANCELED) != 0) cancelTap();
                readSample(event, -1, event.getActionIndex());
            }
            case MotionEvent.ACTION_BUTTON_PRESS, MotionEvent.ACTION_BUTTON_RELEASE -> {
                cancelTap();
                mouse.applyButtons(id, action, event.getActionButton(), event.getButtonState());
            }
            case MotionEvent.ACTION_UP -> {
                if ((event.getFlags() & MotionEvent.FLAG_CANCELED) != 0) cancelTap();
                finish(event.getEventTime());
                mouse.releaseDevice(id);
            }
            case MotionEvent.ACTION_CANCEL -> {
                mouse.releaseDevice(id);
                reset();
            }
            default -> { }
        }
    }

    void begin(long time, int buttonState) {
        // Captured Android touchpads can report a zero MotionEvent down time.
        startedAt = time;
        count = tapFingers = 0;
        mayTap = buttonState == 0;
    }

    void cancelTap() { mayTap = false; }

    void finish(long time) {
        if (mayTap && time >= startedAt && time - startedAt <= TAP_TIMEOUT_MS) {
            if (tapFingers == 1) buttons.click(1, 2);
            if (tapFingers == 2) buttons.click(3, 4);
        }
        reset();
    }

    private void readSample(MotionEvent event, int history, int liftedIndex) {
        int contacts = event.getPointerCount() - (liftedIndex >= 0 ? 1 : 0);
        if (contacts < 1 || contacts > 2) {
            count = 0;
            cancelTap();
            return;
        }
        int first = liftedIndex == 0 ? 1 : 0;
        int second = liftedIndex == 1 ? 2 : first + 1;
        if (contacts == 2 && event.getPointerId(first) > event.getPointerId(second)) {
            int index = first;
            first = second;
            second = index;
        }
        sample(event.getPointerId(first), readX(event, first, history), readY(event, first, history),
                contacts == 2 ? event.getPointerId(second) : -1,
                contacts == 2 ? readX(event, second, history) : 0,
                contacts == 2 ? readY(event, second, history) : 0);
    }

    private float readX(MotionEvent event, int index, int history) {
        return (history < 0 ? event.getX(index) : event.getHistoricalX(index, history)) * scaleX;
    }

    private float readY(MotionEvent event, int index, int history) {
        return (history < 0 ? event.getY(index) : event.getHistoricalY(index, history)) * scaleY;
    }

    void sample(int first, float firstX, float firstY, int second, float secondX, float secondY) {
        int contacts = second == -1 ? 1 : 2;
        float x = (firstX + secondX) / contacts;
        float y = (firstY + secondY) / contacts;
        if (!Float.isFinite(x) || !Float.isFinite(y)) return;
        tapFingers = Math.max(contacts, tapFingers);
        if (count == contacts && firstId == first && secondId == second) {
            float dx = x - lastX, dy = y - lastY;
            if (mayTap && (pastTapSlop(firstX - firstStartX, firstY - firstStartY) ||
                    pastTapSlop(secondX - secondStartX, secondY - secondStartY))) cancelTap();
            if (contacts == 1) {
                if (dx != 0 || dy != 0) motion.move(dx * CURSOR_GAIN, dy * CURSOR_GAIN);
            } else {
                scrollX += dx / DP_PER_SCROLL_TICK;
                scrollY -= dy / DP_PER_SCROLL_TICK;
                int horizontal = (int) scrollX, vertical = (int) scrollY;
                buttons.hardwareScroll(horizontal, vertical);
                scrollX -= horizontal;
                scrollY -= vertical;
            }
        } else {
            firstStartX = firstX;
            firstStartY = firstY;
            secondStartX = secondX;
            secondStartY = secondY;
            scrollX = scrollY = 0;
        }
        count = contacts;
        firstId = first;
        secondId = second;
        lastX = x;
        lastY = y;
    }

    private static boolean pastTapSlop(float dx, float dy) {
        return dx * dx + dy * dy > TAP_SLOP_DP * TAP_SLOP_DP;
    }

    void releaseDevice(int id) { if (device == id) reset(); }

    void reset() {
        device = Integer.MIN_VALUE;
        count = tapFingers = 0;
        cancelTap();
    }

    private static float axisScale(InputDevice device, int axis) {
        InputDevice.MotionRange range = device == null ? null : device.getMotionRange(axis, InputDevice.SOURCE_TOUCHPAD);
        return range != null && range.getResolution() > 0 ? DP_PER_MM / range.getResolution() : 1;
    }
}
