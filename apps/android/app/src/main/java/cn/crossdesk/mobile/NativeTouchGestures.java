package cn.crossdesk.mobile;

import android.os.Handler;
import android.view.MotionEvent;

import java.util.ArrayDeque;

/** Arbitrates a touch stroke on the UI thread, before sending any remote contacts. */
final class NativeTouchGestures {
    interface Output {
        boolean contains(float x, float y);
        /** The event is borrowed for the duration of the call. */
        void passthrough(MotionEvent event);
        void secondaryClick(float x, float y);
        /** Wheel at the original pair midpoint, even if fingers drift into the letterbox. */
        void scroll(float x, float y, int horizontal, int vertical);
        void zoom(float scale, float previousX, float previousY, float currentX, float currentY);
    }

    private static final long CHORD_MS = 90, TAP_MS = 250;
    private enum State { IDLE, PENDING, RAW, PAIR, PINCH, WHEEL, LAST_FINGER }

    private final Handler handler;
    private final float touchSlop, wheelStep;
    private final Output output;
    private final ArrayDeque<MotionEvent> pending = new ArrayDeque<>();
    private final Runnable flush = this::flushPending;
    private State state = State.IDLE;
    private long downTime, lastTime;
    private int firstId, secondId, remainingId;
    private float downX, downY, secondX, secondY, entryFirstX, entryFirstY;
    private boolean tapCandidate, horizontal;
    private double entryX, entryY, entrySpan, previousX, previousY, previousSpan;
    private double midpointTravel, wheelRemainder;
    private float tapX, tapY;

    NativeTouchGestures(Handler handler, float touchSlop, float wheelStep, Output output) {
        this.handler = handler;
        this.touchSlop = touchSlop;
        this.wheelStep = wheelStep;
        this.output = output;
    }

    void cancel() {
        state = State.IDLE;
        discardPending();
    }

    void onTouch(MotionEvent event) {
        int action = event.getActionMasked();
        if (action == MotionEvent.ACTION_DOWN) {
            cancel();
            downTime = event.getEventTime();
            if (event.getPointerCount() == 1 && event.getActionIndex() == 0 && finger(event, 0)
                    && finite(event.getX(), event.getY()) && output.contains(event.getX(), event.getY())) {
                firstId = event.getPointerId(0);
                downX = event.getX();
                downY = event.getY();
                pending.add(MotionEvent.obtain(event));
                state = State.PENDING;
                if (!handler.postAtTime(flush, downTime + CHORD_MS)) flushPending();
                return;
            }
            state = State.RAW;
        }

        if (state == State.PENDING) {
            if (action == MotionEvent.ACTION_CANCEL) {
                cancel();
                return;
            }
            long elapsed = event.getEventTime() - downTime;
            if (elapsed >= 0 && elapsed < CHORD_MS) {
                if (action == MotionEvent.ACTION_MOVE && pendingMoveWithinSlop(event)) {
                    pending.add(MotionEvent.obtain(event));
                    return;
                }
                if (action == MotionEvent.ACTION_POINTER_DOWN && claimPair(event)) return;
            }
            flushPending();
        }

        if (state == State.RAW) {
            if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL) state = State.IDLE;
            output.passthrough(event);
        } else if (state != State.IDLE) {
            claimedTouch(event, action);
        }
    }

    private void discardPending() {
        handler.removeCallbacks(flush);
        while (!pending.isEmpty()) pending.removeFirst().recycle();
    }

    private void flushPending() {
        if (state != State.PENDING) return;
        handler.removeCallbacks(flush);
        state = State.RAW;
        while (state == State.RAW && !pending.isEmpty()) {
            MotionEvent event = pending.removeFirst();
            try {
                output.passthrough(event);
            } finally {
                event.recycle();
            }
        }
    }

    private boolean pendingMoveWithinSlop(MotionEvent event) {
        if (event.getPointerCount() != 1 || !finger(event, 0) || event.getPointerId(0) != firstId) return false;
        for (int h = 0; h < event.getHistorySize(); h++) {
            if (!withinSlop(event.getHistoricalX(0, h), event.getHistoricalY(0, h), downX, downY)) return false;
        }
        return withinSlop(event.getX(), event.getY(), downX, downY);
    }

    private boolean claimPair(MotionEvent event) {
        int second = event.getActionIndex();
        if (event.getPointerCount() != 2 || second > 1) return false;
        int first = 1 - second;
        if (!finger(event, first) || !finger(event, second) || event.getPointerId(first) != firstId
                || event.getPointerId(second) == firstId) return false;
        float ax = event.getX(first), ay = event.getY(first), bx = event.getX(second), by = event.getY(second);
        double span = distance(ax, ay, bx, by);
        // POINTER_DOWN can be the first report of movement by the original finger.
        if (!Double.isFinite(span) || span == 0 || !withinSlop(ax, ay, downX, downY)
                || !output.contains(ax, ay) || !output.contains(bx, by)) return false;

        secondId = event.getPointerId(second);
        entryFirstX = ax;
        entryFirstY = ay;
        secondX = bx;
        secondY = by;
        previousX = entryX = midpoint(ax, bx);
        previousY = entryY = midpoint(ay, by);
        previousSpan = entrySpan = span;
        midpointTravel = wheelRemainder = 0;
        tapCandidate = true;
        lastTime = event.getEventTime();
        state = State.PAIR;
        discardPending();
        return true;
    }

    private void claimedTouch(MotionEvent event, int action) {
        if (event.getEventTime() < lastTime || (event.getFlags() & MotionEvent.FLAG_CANCELED) != 0
                || (action != MotionEvent.ACTION_MOVE && action != MotionEvent.ACTION_POINTER_UP
                    && action != MotionEvent.ACTION_UP)) {
            state = State.IDLE;
            return;
        }
        lastTime = event.getEventTime();
        tapCandidate &= lastTime - downTime <= TAP_MS;
        if (state == State.LAST_FINGER) {
            finishTap(event, action);
            return;
        }

        int first = event.findPointerIndex(firstId), second = event.findPointerIndex(secondId);
        if (event.getPointerCount() != 2 || !finger(event, first) || !finger(event, second)
                || action == MotionEvent.ACTION_UP || event.getActionIndex() > 1) {
            state = State.IDLE;
            return;
        }
        if (action == MotionEvent.ACTION_MOVE) {
            for (int h = 0; state != State.IDLE && h < event.getHistorySize(); h++) {
                pairSample(event.getHistoricalX(first, h), event.getHistoricalY(first, h),
                           event.getHistoricalX(second, h), event.getHistoricalY(second, h), true);
            }
        }
        if (state == State.IDLE) return;
        float ax = event.getX(first), ay = event.getY(first), bx = event.getX(second), by = event.getY(second);
        pairSample(ax, ay, bx, by, action == MotionEvent.ACTION_MOVE);
        if (action == MotionEvent.ACTION_POINTER_UP && state != State.IDLE) {
            if (state == State.PAIR && tapCandidate) {
                remainingId = event.getPointerId(1 - event.getActionIndex());
                tapX = (float) midpoint(ax, bx);
                tapY = (float) midpoint(ay, by);
                state = State.LAST_FINGER;
            } else {
                state = State.IDLE;
            }
        }
    }

    private void finishTap(MotionEvent event, int action) {
        if (!tapCandidate || event.getPointerCount() != 1 || event.getActionIndex() != 0
                || !finger(event, 0) || event.getPointerId(0) != remainingId || action == MotionEvent.ACTION_POINTER_UP) {
            state = State.IDLE;
            return;
        }
        float startX = remainingId == firstId ? downX : secondX;
        float startY = remainingId == firstId ? downY : secondY;
        for (int h = 0; h < event.getHistorySize(); h++) {
            tapCandidate &= withinSlop(event.getHistoricalX(0, h), event.getHistoricalY(0, h), startX, startY);
        }
        tapCandidate &= withinSlop(event.getX(), event.getY(), startX, startY);
        if (!tapCandidate || action == MotionEvent.ACTION_UP) {
            state = State.IDLE;
            if (tapCandidate) output.secondaryClick(tapX, tapY);
        }
    }

    private void pairSample(float ax, float ay, float bx, float by, boolean moving) {
        double span = distance(ax, ay, bx, by);
        if (!Double.isFinite(span) || span == 0) {
            state = State.IDLE;
            return;
        }
        tapCandidate &= withinSlop(ax, ay, downX, downY) && withinSlop(bx, by, secondX, secondY);
        if (!moving) return; // Lift positions validate tap, but don't add zoom/wheel movement.

        double x = midpoint(ax, bx), y = midpoint(ay, by);
        double fromX = previousX, fromY = previousY, fromSpan = previousSpan;
        previousX = x;
        previousY = y;
        previousSpan = span;
        if (state == State.PAIR) {
            midpointTravel += distance(x, y, fromX, fromY);
            double dx = x - entryX, dy = y - entryY;
            double spanChange = Math.abs(span - entrySpan), translation = Math.hypot(dx, dy);
            horizontal = Math.abs(dx) > Math.abs(dy);
            double direction = horizontal ? dx : dy;
            double firstDelta = horizontal ? (double) ax - entryFirstX : (double) ay - entryFirstY;
            double secondDelta = horizontal ? (double) bx - secondX : (double) by - secondY;
            // Pinch must clear slop, 5% of the initial span, and 3/4 of cumulative center travel.
            // Pan requires both fingers in the dominant direction and 1.5x more translation than span change.
            if (spanChange > Math.max(Math.max(touchSlop, .05 * entrySpan), .75 * midpointTravel)) {
                state = State.PINCH;
            } else if (translation > touchSlop && translation > 1.5 * spanChange
                       && firstDelta * direction > 0 && secondDelta * direction > 0) {
                state = State.WHEEL;
            } else {
                return;
            }
            fromX = entryX;
            fromY = entryY;
            fromSpan = entrySpan;
        }
        if (state == State.PINCH) {
            float ratio = (float) (span / fromSpan);
            if (!Float.isFinite(ratio) || ratio <= 0) {
                state = State.IDLE;
            } else if (span != fromSpan || x != fromX || y != fromY) {
                output.zoom(ratio, (float) fromX, (float) fromY, (float) x, (float) y);
            }
        } else {
            // Natural wheel signs: finger-left is positive horizontal; finger-down is positive vertical.
            wheelRemainder += horizontal ? fromX - x : y - fromY;
            double steps = wheelRemainder / wheelStep;
            if (!Double.isFinite(steps) || Math.abs(steps) > Integer.MAX_VALUE) {
                state = State.IDLE;
                return;
            }
            int ticks = (int) steps;
            if (ticks != 0) {
                wheelRemainder -= (double) ticks * wheelStep;
                output.scroll((float) entryX, (float) entryY, horizontal ? ticks : 0, horizontal ? 0 : ticks);
            }
        }
    }

    private static boolean finger(MotionEvent event, int i) {
        return i >= 0 && event.getPointerId(i) >= 0 && event.getToolType(i) == MotionEvent.TOOL_TYPE_FINGER;
    }
    private boolean withinSlop(float x, float y, float originX, float originY) {
        return distance(x, y, originX, originY) <= touchSlop;
    }
    private static double distance(double x, double y, double originX, double originY) {
        return Math.hypot(x - originX, y - originY);
    }
    private static double midpoint(double a, double b) { return (a + b) * .5; }
    private static boolean finite(float x, float y) { return Float.isFinite(x) && Float.isFinite(y); }
}
