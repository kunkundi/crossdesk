package cn.crossdesk.mobile;

import android.annotation.SuppressLint;
import android.graphics.Color;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.PorterDuff;
import android.graphics.PorterDuffXfermode;
import android.graphics.Rect;
import android.graphics.RectF;
import android.os.Build;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;

/** Touch ownership continues outside the original key bounds. */
@SuppressLint("ViewConstructor")
final class VirtualMouseBar extends LinearLayout {
    static final int WIDTH_DP = 140, HEIGHT_DP = 68, PINNED_HEIGHT_DP = 48;
    static final int PINNED_HOTSPOT_INSET_DP = 16;
    private static final int FILL_ALPHA = Math.round(255 * .55f);
    private static final int ACTIVE_ALPHA = Math.round(255 * .85f);
    private static final int MIDDLE_HOLD_MS = 350;
    private static final int WHEEL_STEP_DP = 10;
    private static final int[] BUTTONS = {
        MotionEvent.BUTTON_PRIMARY, MotionEvent.BUTTON_TERTIARY, MotionEvent.BUTTON_SECONDARY
    };
    final FrameLayout dragHandle;
    final int pointerLift;
    private final RemoteMouseInput input;
    private final MobileUi ui;
    private final TextView[] keys = new TextView[3];
    private final int ink;
    private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Path[] faces = {new Path(), new Path(), new Path()};
    private int gripPointer = MotionEvent.INVALID_POINTER_ID;
    private int generation;
    private enum WheelMode { IDLE, PENDING, SCROLL, DRAG }
    private WheelMode wheelMode = WheelMode.IDLE;
    private float wheelStartX, wheelRemainder;
    private final Runnable middleHold = this::beginMiddleDrag;

    VirtualMouseBar(MobileUi ui, RemoteMouseInput input) {
        super(ui.context); this.ui = ui; this.input = input;
        pointerLift = ui.dp(24);
        setOrientation(VERTICAL);
        ink = ui.dark ? Color.WHITE : 0xFF303640;
        setWillNotDraw(false);
        setMotionEventSplittingEnabled(true);
        paint.setXfermode(new PorterDuffXfermode(PorterDuff.Mode.SRC));
        dragHandle = new FrameLayout(ui.context) {
            @Override public boolean dispatchTouchEvent(MotionEvent event) {
                boolean handled = super.dispatchTouchEvent(event);
                int action = event.getActionMasked();
                if (action == MotionEvent.ACTION_DOWN && handled) {
                    gripPointer = event.getPointerId(0);
                    VirtualMouseBar.this.invalidate();
                } else if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL ||
                        (action == MotionEvent.ACTION_POINTER_UP && event.getPointerId(event.getActionIndex()) == gripPointer)) {
                    gripPointer = MotionEvent.INVALID_POINTER_ID;
                    VirtualMouseBar.this.invalidate();
                }
                return handled;
            }
        };
        dragHandle.setContentDescription(L10n.tr("拖动虚拟鼠标"));
        View grip = new View(ui.context);
        grip.setBackground(ui.background(ink, 2));
        dragHandle.addView(grip, new FrameLayout.LayoutParams(ui.dp(28), ui.dp(3), Gravity.CENTER));
        addView(dragHandle, new LayoutParams(LayoutParams.MATCH_PARENT, ui.dp(20)));
        LinearLayout row = ui.row();
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(ui.dp(4), 0, ui.dp(4), 0);
        row.setMotionEventSplittingEnabled(true);
        addView(row, new LayoutParams(LayoutParams.MATCH_PARENT, ui.dp(PINNED_HEIGHT_DP)));
        keys[0] = key(L10n.tr("鼠标左键，按住并拖动，松开结束拖拽"), 0);
        keys[1] = key(L10n.tr("鼠标滚轮") + " " + L10n.tr("轻点可单击中键，上下滑动可滚动，长按后可拖动"), 1);
        keys[2] = key(L10n.tr("鼠标右键，按住并拖动，松开结束拖拽"), 2);
        for (TextView key : keys) row.addView(key, new LayoutParams(0, ui.dp(44), 1));
        input.didCancel = this::resetTouches;
        setContentDescription(L10n.tr("虚拟鼠标"));
    }

    @Override protected void onLayout(boolean changed, int l, int t, int r, int b) {
        super.onLayout(changed, l, t, r, b);
        Rect bounds = new Rect();
        RectF face = new RectF();
        for (int i = 0; i < keys.length; i++) {
            keys[i].getDrawingRect(bounds);
            offsetDescendantRectToMyCoords(keys[i], bounds);
            // Only the visible face narrows. All three targets stay 44 × 44 dp.
            face.set(bounds);
            face.inset(ui.dp(i == 1 ? 13 : 1), ui.dp(i == 1 ? 7 : 2));
            float left = ui.dp(i == 0 ? 14 : 6), right = ui.dp(i == 2 ? 14 : 6);
            faces[i].rewind();
            faces[i].addRoundRect(face, new float[]{left, left, right, right, right, right, left, left}, Path.Direction.CW);
        }
        invalidate();
    }

    @Override protected void onDraw(Canvas canvas) {
        super.onDraw(canvas);
        int panelAlpha = gripPointer == MotionEvent.INVALID_POINTER_ID ? FILL_ALPHA : ACTIVE_ALPHA;
        // Isolate SRC so each face replaces the panel fill without erasing the video.
        int layer = canvas.saveLayer(0, 0, getWidth(), getHeight(), null);
        if (dragHandle.getVisibility() == VISIBLE) {
            paint.setStyle(Paint.Style.FILL);
            paint.setColor(ui.surface);
            paint.setAlpha(panelAlpha);
            canvas.drawRoundRect(0, 0, getWidth(), getHeight(), ui.dp(18), ui.dp(18), paint);
            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(ui.dp(.5f));
            paint.setColor(ui.dark ? ui.line : 0xFFD4DAE2);
            paint.setAlpha(panelAlpha);
            float inset = paint.getStrokeWidth() / 2f, radius = ui.dp(18) - inset;
            canvas.drawRoundRect(inset, inset, getWidth() - inset, getHeight() - inset, radius, radius, paint);
        }
        paint.setStyle(Paint.Style.FILL);
        for (int i = 0; i < keys.length; i++) {
            boolean pressed = keys[i].isPressed();
            int fill = i == 1 ? ui.surface : ui.dark ? 0xFF727272 : 0xFFC2C2C2;
            paint.setColor(pressed ? ui.primaryFill : fill);
            paint.setAlpha(pressed ? ACTIVE_ALPHA : panelAlpha);
            canvas.drawPath(faces[i], paint);
        }
        canvas.restoreToCount(layer);
    }

    void setPinned(boolean pinned) {
        if (pinned) gripPointer = MotionEvent.INVALID_POINTER_ID;
        dragHandle.setVisibility(pinned ? GONE : VISIBLE);
        android.view.ViewGroup.LayoutParams params = getLayoutParams();
        int height = ui.dp(pinned ? PINNED_HEIGHT_DP : HEIGHT_DP);
        if (params != null && params.height != height) {
            params.height = height;
            setLayoutParams(params);
        }
    }

    private void startWheel(float x) {
        wheelStartX = x;
        wheelRemainder = 0;
        wheelMode = WheelMode.PENDING;
        postDelayed(middleHold, MIDDLE_HOLD_MS);
    }

    private void beginMiddleDrag() {
        if (wheelMode != WheelMode.PENDING) return;
        wheelMode = WheelMode.DRAG;
        input.virtualButton(MotionEvent.BUTTON_TERTIARY, true);
    }

    private void moveWheel(float x, float dy) {
        ((WheelKey)keys[1]).advance(dy);
        wheelRemainder += dy;
        float step = ui.dp(WHEEL_STEP_DP);
        // A swipe stays a swipe even if the finger returns to the starting point.
        if (wheelMode == WheelMode.PENDING && (Math.abs(wheelRemainder) >= step || Math.abs(x - wheelStartX) >= step)) {
            removeCallbacks(middleHold);
            wheelMode = WheelMode.SCROLL;
        }
        int ticks = (int)(wheelRemainder / step);
        // Positive protocol wheel values scroll up; finger-down scrolls down.
        for (int i = 0; i < Math.min(Math.abs(ticks), 32); i++) input.scroll(ticks > 0 ? -1 : 1);
        wheelRemainder -= ticks * step;
    }

    private void resetWheel() {
        removeCallbacks(middleHold);
        wheelMode = WheelMode.IDLE;
    }

    @SuppressLint("ClickableViewAccessibility") // Touch sends real down/up; performClick serves accessibility only.
    private TextView key(String description, int index) {
        int bit = BUTTONS[index];
        TextView key = index == 1 ? new WheelKey(ui) : new TextView(ui.context);
        key.setGravity(android.view.Gravity.CENTER);
        key.setContentDescription(description);
        key.setClickable(true); key.setFocusable(true);
        key.setTextColor(ink);
        key.setOnClickListener(v -> {
            if (key.isPressed()) return;
            input.virtualButton(bit, true);
            input.virtualButton(bit, false);
        });
        if (index == 1) {
            key.setAccessibilityDelegate(new View.AccessibilityDelegate() {
                @Override public void onInitializeAccessibilityNodeInfo(View host, android.view.accessibility.AccessibilityNodeInfo info) {
                    super.onInitializeAccessibilityNodeInfo(host, info);
                    info.setScrollable(true);
                    info.addAction(android.view.accessibility.AccessibilityNodeInfo.AccessibilityAction.ACTION_SCROLL_FORWARD);
                    info.addAction(android.view.accessibility.AccessibilityNodeInfo.AccessibilityAction.ACTION_SCROLL_BACKWARD);
                }
                @Override public boolean performAccessibilityAction(View host, int action, android.os.Bundle args) {
                    if (action == android.view.accessibility.AccessibilityNodeInfo.ACTION_SCROLL_FORWARD || action == android.view.accessibility.AccessibilityNodeInfo.ACTION_SCROLL_BACKWARD) {
                        int direction = action == android.view.accessibility.AccessibilityNodeInfo.ACTION_SCROLL_FORWARD ? -1 : 1;
                        ((WheelKey)key).advance(-direction * ui.dp(WHEEL_STEP_DP));
                        input.scroll(direction); return true;
                    }
                    return super.performAccessibilityAction(host, action, args);
                }
            });
        }
        key.setOnTouchListener(new View.OnTouchListener() {
            int pointer = -1, startedGeneration;
            float lastX, lastY;
            @Override public boolean onTouch(View v, MotionEvent event) {
                int action = event.getActionMasked();
                if (action == MotionEvent.ACTION_DOWN) {
                    pointer = event.getPointerId(0); startedGeneration = generation;
                    lastX = event.getRawX(); lastY = event.getRawY();
                    highlight(key, true);
                    if (index == 1) startWheel(lastX);
                    else input.virtualButton(bit, true);
                    return true;
                }
                if (startedGeneration != generation || pointer == -1) return true;
                boolean up = action == MotionEvent.ACTION_UP ||
                        (action == MotionEvent.ACTION_POINTER_UP && event.getPointerId(event.getActionIndex()) == pointer);
                boolean cancelled = action == MotionEvent.ACTION_CANCEL ||
                        (up && Build.VERSION.SDK_INT >= 33 && (event.getFlags() & MotionEvent.FLAG_CANCELED) != 0);
                if (action == MotionEvent.ACTION_MOVE || (up && !cancelled && index == 1)) {
                    int p = event.findPointerIndex(pointer);
                    if (p < 0) return true;
                    // Use screen coordinates even if another finger moves the bar.
                    float x = event.getRawX() + (event.getX(p) - event.getX());
                    float y = event.getRawY() + (event.getY(p) - event.getY());
                    float dx = x - lastX, dy = y - lastY;
                    lastX = x; lastY = y;
                    if (index == 1 && wheelMode != WheelMode.DRAG) moveWheel(x, dy);
                    else if (dx != 0 || dy != 0) input.drag(dx, dy);
                }
                if (up || cancelled) {
                    if (index == 1) {
                        if (!cancelled && wheelMode == WheelMode.PENDING) input.virtualButton(bit, true);
                        resetWheel();
                    }
                    input.virtualButton(bit, false);
                    pointer = -1; highlight(key, false);
                }
                return true;
            }
        });
        return key;
    }
    private void highlight(TextView key, boolean pressed) {
        key.setPressed(pressed);
        key.setTextColor(pressed ? Color.WHITE : ink);
        invalidate();
    }
    void cancelInput() {
        input.releaseAll();
    }
    private void resetTouches() {
        generation++;
        resetWheel();
        gripPointer = MotionEvent.INVALID_POINTER_ID;
        for (TextView key : keys) if (key != null) highlight(key, false);
    }
    /** Flat, uniformly colored treads follow the finger, wrapping every 5 dp. */
    private static final class WheelKey extends TextView {
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Path clip = new Path();
        private final float density;
        private float phase = 2;
        WheelKey(MobileUi ui) {
            super(ui.context); density = getResources().getDisplayMetrics().density;
            clip.addRoundRect(new RectF(0,0,12,24),2,2,Path.Direction.CW);
        }
        void advance(float distance) {
            phase = (phase + distance / density * .65f) % 5;
            invalidate();
        }
        @Override protected void onDraw(Canvas canvas) {
            super.onDraw(canvas);
            canvas.save();
            canvas.translate((getWidth()-12*density)/2f, (getHeight()-24*density)/2f);
            canvas.scale(density,density);
            canvas.clipPath(clip);
            paint.setColor(getCurrentTextColor());
            for (int i=-1;i<=6;i++) {
                float y=i*5+phase;
                canvas.drawRect(0,y,12,y+1.5f,paint);
            }
            canvas.restore();
        }
    }
    @Override protected void onDetachedFromWindow() { cancelInput(); super.onDetachedFromWindow(); }
    @Override public void onWindowFocusChanged(boolean focused) { super.onWindowFocusChanged(focused); if (!focused) cancelInput(); }
}
