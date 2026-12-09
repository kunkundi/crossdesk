package cn.crossdesk.mobile;

import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.View;

import java.util.function.Consumer;

/**
 * 识别并还原华为/荣耀平板 {@code MouseWheelSynthesizer} 注入的假触摸滚轮流
 * （{@code deviceId == 0 && TOOL_TYPE_UNKNOWN && SOURCE_TOUCHSCREEN}）。
 *
 * <p>首包 {@code ACTION_DOWN} 先缓冲，仅在 50 ms 内紧跟半步（32 dp）或整步（64 dp）的纯垂直位移时
 * 才确认为合成滚轮并复用 {@code addHardwareWheel} 转发；否则回放给原触摸通道，保证无障碍点击与拖拽不受影响。
 */
final class SynthesizedMouseWheel {
    static final int DEFAULT_STEP_DP = 64;
    static final long PENDING_TIMEOUT_MS = 50L;
    private static final float TOLERANCE_PX = 1f;

    interface Listener {
        void onConfirmed(float downX, float downY);
        void onDelta(float notches);
    }

    private final View host;
    private final float stepPx, tolerancePx;
    private final Consumer<MotionEvent> replay;
    private final Listener listener;
    private MotionEvent pendingDown;
    private boolean active, replaying;
    private float anchorX, anchorY, lastY;
    private long downTime;
    private final Runnable flushPending = () -> {
        if (pendingDown != null) replayPendingDown();
    };

    SynthesizedMouseWheel(View host, float stepPx, Consumer<MotionEvent> replay, Listener listener) {
        this.host = host;
        this.stepPx = Math.max(1f, stepPx);
        this.tolerancePx = Math.min(TOLERANCE_PX, this.stepPx * 0.1f);
        this.replay = replay;
        this.listener = listener;
    }

    static boolean isCandidate(MotionEvent event) {
        return event.getDeviceId() == 0
                && event.getPointerCount() == 1
                && event.getToolType(0) == MotionEvent.TOOL_TYPE_UNKNOWN
                && event.isFromSource(InputDevice.SOURCE_TOUCHSCREEN);
    }

    void reset() {
        host.removeCallbacks(flushPending);
        active = false;
        discardPendingDown();
    }

    boolean onTouchEvent(MotionEvent event) {
        if (replaying) return false;
        int action = event.getActionMasked();
        if (action == MotionEvent.ACTION_DOWN) {
            reset();
            if (!isCandidate(event) || !Float.isFinite(event.getX()) || !Float.isFinite(event.getY())) return false;
            anchorX = event.getX();
            anchorY = lastY = event.getY();
            downTime = event.getEventTime();
            pendingDown = MotionEvent.obtain(event);
            host.postDelayed(flushPending, PENDING_TIMEOUT_MS);
            return true;
        }
        if (pendingDown != null) {
            if (action == MotionEvent.ACTION_MOVE && isCandidate(event)) {
                float dx = event.getX() - anchorX;
                float dy = event.getY() - lastY;
                float absDy = Math.abs(dy);
                float halfStep = stepPx * 0.5f;
                boolean matchesStep = Math.abs(absDy - halfStep) <= tolerancePx
                        || Math.abs(absDy - stepPx) <= tolerancePx;
                long dt = event.getEventTime() - downTime;
                if (Float.isFinite(dx) && Float.isFinite(dy) && Math.abs(dx) <= TOLERANCE_PX
                        && dt >= 0 && dt <= PENDING_TIMEOUT_MS && matchesStep) {
                    host.removeCallbacks(flushPending);
                    discardPendingDown();
                    active = true;
                    lastY = event.getY();
                    if (listener != null) {
                        listener.onConfirmed(anchorX, anchorY);
                        emitDelta(dy);
                    }
                    return true;
                }
            }
            if (action == MotionEvent.ACTION_CANCEL) {
                reset();
                return true;
            }
            replayPendingDown();
            return false;
        }
        if (!active) return false;
        if (action == MotionEvent.ACTION_MOVE && isCandidate(event)) {
            float x = event.getX(), y = event.getY();
            if (!Float.isFinite(x) || !Float.isFinite(y) || Math.abs(x - anchorX) > TOLERANCE_PX) {
                reset();
                return true;
            }
            float dy = y - lastY;
            lastY = y;
            if (listener != null && dy != 0) emitDelta(dy);
            return true;
        }
        reset();
        return action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL;
    }

    private void emitDelta(float dy) {
        float delta = Math.round(2f * dy / stepPx) / 2f;
        if (delta != 0) listener.onDelta(delta);
    }

    private void discardPendingDown() {
        if (pendingDown != null) {
            pendingDown.recycle();
            pendingDown = null;
        }
    }

    private void replayPendingDown() {
        host.removeCallbacks(flushPending);
        MotionEvent down = pendingDown;
        pendingDown = null;
        if (down == null) return;
        replaying = true;
        try {
            replay.accept(down);
        } finally {
            replaying = false;
            down.recycle();
        }
    }
}
