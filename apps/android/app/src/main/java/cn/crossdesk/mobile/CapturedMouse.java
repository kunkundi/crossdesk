package cn.crossdesk.mobile;

import android.os.Build;
import android.view.MotionEvent;

/** Translates captured mouse events using the desktop's shared pointer buttons. */
final class CapturedMouse {
    private final RemoteMouseInput.RelativeMotion motion;
    private final RemoteMouseInput buttons;
    private Integer device;
    private int pressed;
    private int lastSampleDevice;
    private long lastSampleTime = Long.MIN_VALUE;
    private int lastSamplePhase;
    private float lastSampleX, lastSampleY;
    private float wheelX, wheelY;

    CapturedMouse(RemoteMouseInput.RelativeMotion motion, RemoteMouseInput buttons) {
        this.motion = motion;
        this.buttons = buttons;
    }

    boolean handle(MotionEvent event) {
        switch (event.getActionMasked()) {
            case MotionEvent.ACTION_MOVE, MotionEvent.ACTION_HOVER_MOVE -> {
                for (int i = 0; i < event.getHistorySize(); i++) {
                    long time = Build.VERSION.SDK_INT >= 34
                            ? event.getHistoricalEventTimeNanos(i) : event.getHistoricalEventTime(i);
                    applySample(event.getDeviceId(), time, event.getActionMasked(),
                            event.getHistoricalX(i), event.getHistoricalY(i));
                }
                applySample(event.getDeviceId(), eventTime(event), event.getActionMasked(), event.getX(), event.getY());
            }
            case MotionEvent.ACTION_DOWN, MotionEvent.ACTION_BUTTON_PRESS,
                    MotionEvent.ACTION_BUTTON_RELEASE, MotionEvent.ACTION_UP -> {
                int id = event.getDeviceId();
                if (device != null && device != id) return true;
                applySample(id, eventTime(event), event.getActionMasked(), event.getX(), event.getY());
                applyButtons(id, event.getActionMasked(), event.getActionButton(), event.getButtonState());
            }
            case MotionEvent.ACTION_SCROLL -> {
                wheelX += event.getAxisValue(MotionEvent.AXIS_HSCROLL);
                wheelY += event.getAxisValue(MotionEvent.AXIS_VSCROLL);
                int dx = (int) wheelX, dy = (int) wheelY;
                buttons.hardwareScroll(dx, dy);
                wheelX -= dx;
                wheelY -= dy;
            }
            case MotionEvent.ACTION_CANCEL -> releaseDevice(event.getDeviceId());
            default -> { }
        }
        return true;
    }

    private static long eventTime(MotionEvent event) {
        return Build.VERSION.SDK_INT >= 34 ? event.getEventTimeNanos() : event.getEventTime();
    }

    void applyButtons(int id, int action, int changed, int state) {
        if (device != null && device != id) return;
        // ACTION_DOWN can already include every button from the report. The
        // subsequent BUTTON_PRESS masks may only include a subset of them.
        pressed = switch (action) {
            case MotionEvent.ACTION_BUTTON_PRESS -> pressed | changed;
            case MotionEvent.ACTION_BUTTON_RELEASE -> pressed & ~changed;
            default -> state;
        };
        pressed &= MotionEvent.BUTTON_PRIMARY | MotionEvent.BUTTON_SECONDARY | MotionEvent.BUTTON_TERTIARY;
        buttons.hardwareButtons(pressed);
        device = pressed == 0 ? null : id;
    }

    void applySample(int id, long time, int action, float dx, float dy) {
        if (dx == 0 && dy == 0) return;
        // A mouse report sends button releases, one main event, then button presses.
        int phase = switch (action) {
            case MotionEvent.ACTION_BUTTON_RELEASE -> 0;
            case MotionEvent.ACTION_BUTTON_PRESS -> 2;
            default -> 1;
        };
        boolean duplicate = time == lastSampleTime && id == lastSampleDevice &&
                dx == lastSampleX && dy == lastSampleY &&
                (phase > lastSamplePhase || (phase == lastSamplePhase && phase != 1));
        lastSampleTime = time;
        lastSampleDevice = id;
        lastSamplePhase = phase;
        lastSampleX = dx;
        lastSampleY = dy;
        if (!duplicate && Float.isFinite(dx) && Float.isFinite(dy)) motion.move(dx, dy);
    }

    void releaseDevice(int id) { if (device != null && device == id) reset(); }

    void reset() {
        if (device != null) buttons.hardwareButtons(0);
        device = null;
        pressed = 0;
        lastSampleTime = Long.MIN_VALUE;
        wheelX = wheelY = 0;
    }
}
