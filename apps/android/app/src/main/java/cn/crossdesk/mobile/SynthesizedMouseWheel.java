package cn.crossdesk.mobile;

import android.os.Build;
import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.View;

import java.util.function.Consumer;

/** Recognizes Huawei/Honor wheel strokes injected as single-contact touchscreen events. */
final class SynthesizedMouseWheel {
    static final int DEFAULT_STEP_DP = 64;
    private static final long PENDING_TIMEOUT_MS = 50L;
    private static final float TOLERANCE_PX = 1f;

    interface Listener {
        boolean atHardwarePointer(float downX, float downY);
        void onConfirmed(float downX, float downY);
        void onSteps(int steps);
    }

    private final View host;
    private final boolean enabled;
    private final float stepPx;
    private final Consumer<MotionEvent> replay;
    private final Listener listener;
    private MotionEvent pendingDown, pendingMove;
    private boolean active, replaying;
    private float anchorX, lastY, remainderPx, strokeStepPx;
    private long lastTime;
    private final Runnable flushPending = this::replayPendingTouch;

    SynthesizedMouseWheel(View host, boolean enabled, float stepPx, Consumer<MotionEvent> replay, Listener listener) {
        this.host = host;
        this.enabled = enabled;
        this.stepPx = Math.max(1f, stepPx);
        this.replay = replay;
        this.listener = listener;
    }

    static boolean isSupportedDevice() {
        return isSupportedBrand(Build.MANUFACTURER) || isSupportedBrand(Build.BRAND);
    }

    private static boolean isSupportedBrand(String name) {
        return "Huawei".equalsIgnoreCase(name) || "Honor".equalsIgnoreCase(name);
    }

    private static boolean isCandidate(MotionEvent event) {
        return event.getDeviceId() == 0
                && event.getPointerCount() == 1
                && event.getButtonState() == 0
                && event.getToolType(0) == MotionEvent.TOOL_TYPE_UNKNOWN
                && event.isFromSource(InputDevice.SOURCE_TOUCHSCREEN);
    }

    boolean isReplayingTouch() { return replaying; }

    void reset() {
        active = false;
        remainderPx = 0;
        discardPendingTouch();
    }

    private void discardPendingTouch() {
        host.removeCallbacks(flushPending);
        if (pendingDown != null) pendingDown.recycle();
        if (pendingMove != null) pendingMove.recycle();
        pendingDown = pendingMove = null;
    }

    boolean onTouchEvent(MotionEvent event) {
        if (!enabled || replaying) return false;
        int action = event.getActionMasked();
        if (action == MotionEvent.ACTION_DOWN) {
            reset();
            if (!isCandidate(event) || !Float.isFinite(event.getX()) || !Float.isFinite(event.getY())) return false;
            anchorX = event.getX();
            lastY = event.getY();
            lastTime = event.getEventTime();
            pendingDown = MotionEvent.obtain(event);
            host.postDelayed(flushPending, PENDING_TIMEOUT_MS);
            return true;
        }
        if (pendingDown == null && !active) return false;
        if (action == MotionEvent.ACTION_MOVE && isCandidate(event)) {
            if (handleMove(event)) return true;
        }
        if (pendingDown != null && action != MotionEvent.ACTION_CANCEL) {
            replayPendingTouch();
            return false;
        }
        reset();
        return action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL;
    }

    private boolean handleMove(MotionEvent event) {
        int history = event.getHistorySize();
        for (int i = 0; i <= history; i++) {
            boolean current = i == history;
            float x = current ? event.getX() : event.getHistoricalX(i);
            float y = current ? event.getY() : event.getHistoricalY(i);
            float dy = y - lastY;
            if (!Float.isFinite(x) || !Float.isFinite(dy) || Math.abs(x - anchorX) > TOLERANCE_PX) {
                if (!active) return false;
                reset();
                return true;
            }
            if (!active) {
                long time = current ? event.getEventTime() : event.getHistoricalEventTime(i);
                if (time < lastTime || time - lastTime > PENDING_TIMEOUT_MS) return false;
                if (pendingMove == null && i == 0) {
                    boolean halfStep = isHalfStep(dy);
                    // Other strides are ambiguous with accessibility drags. Only buffer them
                    // at the hardware cursor and require a second matching vertical move.
                    if (!halfStep && (Math.abs(dy) < stepPx / 4 || Math.abs(dy) > stepPx + TOLERANCE_PX
                            || listener == null || !listener.atHardwarePointer(anchorX, lastY))) return false;
                    lastTime = time;
                    lastY = y;
                    if (current) {
                        pendingMove = MotionEvent.obtain(event);
                        host.removeCallbacks(flushPending);
                        host.postDelayed(flushPending, PENDING_TIMEOUT_MS);
                    }
                    continue;
                }

                // Both samples can be in the history of a single MOVE.
                float downY = pendingDown.getY();
                float first = lastY - downY;
                if (isHalfStep(first)) {
                    if (!isHalfStep(dy)) return false;
                    strokeStepPx = stepPx;
                } else {
                    if (Math.abs(dy - first) > TOLERANCE_PX) return false;
                    strokeStepPx = Math.min(stepPx, 2 * Math.abs(first));
                }
                discardPendingTouch();
                active = true;
                if (listener != null) listener.onConfirmed(anchorX, downY);
                accumulate(first);
            }
            lastY = y;
            accumulate(dy);
        }
        return true;
    }

    private boolean isHalfStep(float dy) {
        return Math.abs(Math.abs(dy) - stepPx / 2) <= TOLERANCE_PX;
    }

    private void accumulate(float dy) {
        if (listener == null || dy == 0) return;
        if (Math.signum(dy) != Math.signum(remainderPx)) remainderPx = 0;
        remainderPx += dy;
        int steps = (int) ((remainderPx + Math.copySign(TOLERANCE_PX, remainderPx)) / strokeStepPx);
        if (steps == 0) return;
        remainderPx -= steps * strokeStepPx;
        if (Math.abs(remainderPx) <= TOLERANCE_PX) remainderPx = 0;
        listener.onSteps(steps);
    }

    private void replayPendingTouch() {
        if (pendingDown == null) return;
        MotionEvent down = pendingDown, move = pendingMove;
        pendingDown = pendingMove = null;
        host.removeCallbacks(flushPending);
        replaying = true;
        try {
            replay.accept(down);
            if (move != null) replay.accept(move);
        } finally {
            replaying = false;
            down.recycle();
            if (move != null) move.recycle();
        }
    }
}
