package cn.crossdesk.mobile;

import android.content.Context;
import android.graphics.*;
import android.view.*;
import android.widget.FrameLayout;

/** One instance for persistent mouse controls, a separate modal instance for shortcuts. */
final class DeskRail extends FrameLayout {
    interface Listener {
        void action(RailConfig.Item item);

        void switchScreen(int direction);

        void mouse(int bit, boolean down);

        void drag(float dx, float dy);

        void wheel(int count);

        void dismiss();
    }

    private final Listener listener;
    private final DeskIcons icons = new DeskIcons();
    private final boolean expanded;
    private final View pager;
    private int page, capacity = 4, visibleCount;
    private float thumb = -1;
    private LinearGradient glow;
    private final Paint light = new Paint(Paint.ANTI_ALIAS_FLAG);

    private void follow(float y) {
        thumb = Math.max(0, Math.min(getHeight(), y));
        invalidate();
    }

    private void resetThumb() {
        thumb = -1;
        invalidate();
    }

    static int barWidth(int w, float d) {
        return Math.min(
                Math.max(Math.round(62 * d), Math.min(Math.round(102 * d), Math.round(w * .085f))),
                Math.max(1, w / 3));
    }

    private final float d;
    private final boolean readOnly;
    private final View[] actions, buttons;
    private final Wheel roller;
    private final SplitMouseLayout mouse = new SplitMouseLayout();
    private final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
    private int widthBar;

    DeskRail(
            Context context,
            boolean readOnly,
            Listener listener,
            boolean expanded,
            RailConfig config) {
        super(context);
        this.listener = listener;
        this.readOnly = readOnly;
        this.expanded = expanded;
        d = getResources().getDisplayMetrics().density;
        setWillNotDraw(!expanded);
        setMotionEventSplittingEnabled(true);
        if (expanded) {
            setOnClickListener(v -> listener.dismiss());
            setContentDescription("收起功能栏");
        }
        actions = new View[expanded ? config.items.size() : 0];
        for (int i = 0; i < actions.length; i++)
            addView(actions[i] = new ActionKey(context, config.items.get(i)));
        pager =
                new View(context) {
                    @Override
                    protected void onDraw(Canvas c) {
                        p.setStyle(Paint.Style.FILL);
                        p.setColor(0x2cffffff);
                        c.drawRoundRect(
                                dp(4),
                                dp(2),
                                getWidth() - dp(4),
                                getHeight() - dp(2),
                                dp(8),
                                dp(8),
                                p);
                        p.setTextSize(dp(12));
                        p.setTextAlign(Paint.Align.CENTER);
                        p.setColor(Color.WHITE);
                        c.drawText(
                                (page + 1) + " / " + pages() + "  ›",
                                getWidth() / 2f,
                                (getHeight() - p.ascent() - p.descent()) / 2,
                                p);
                    }
                };
        pager.setContentDescription("下一页快捷键");
        pager.setOnClickListener(
                v -> {
                    page = (page + 1) % pages();
                    requestLayout();
                    pager.invalidate();
                });
        addView(pager);
        int mask = SplitMouseLayout.mask(config.mouse, expanded, readOnly);
        buttons = new View[mask == 0 ? 0 : 3];
        for (int i = 0; i < buttons.length; i++) {
            addView(buttons[i] = new MouseKey(context, i));
            if ((mask & (1 << i)) == 0) buttons[i].setVisibility(GONE);
        }
        roller = (mask & 8) != 0 ? new Wheel(context) : null;
        if (roller != null) addView(roller);
    }

    private int pages() {
        return Math.max(1, (actions.length + capacity - 1) / capacity);
    }

    private int dp(float v) {
        return Math.round(v * d);
    }

    private static int exact(int n) {
        return MeasureSpec.makeMeasureSpec(Math.max(1, n), MeasureSpec.EXACTLY);
    }

    @Override
    protected void onMeasure(int ws, int hs) {
        int w = MeasureSpec.getSize(ws), h = MeasureSpec.getSize(hs);
        setMeasuredDimension(w, h);
        int railWidth = barWidth(w, d);
        if (railWidth != widthBar) glow = null;
        widthBar = railWidth;
        capacity = Math.max(4, Math.min(6, h / dp(62)));
        if (actions.length > capacity) capacity = Math.max(3, Math.min(6, (h - dp(36)) / dp(55)));
        page = Math.min(page, pages() - 1);
        visibleCount = Math.min(capacity, actions.length - page * capacity);
        pager.setVisibility(pages() > 1 ? VISIBLE : GONE);
        int foot = pages() > 1 ? dp(36) : 0;
        pager.measure(exact(widthBar), exact(foot));
        for (int i = 0; i < actions.length; i++) {
            int index = i - page * capacity;
            actions[i].setVisibility(index >= 0 && index < visibleCount ? VISIBLE : GONE);
            actions[i].measure(exact(widthBar), exact((h - foot) / Math.max(1, visibleCount)));
        }
        if (buttons.length == 0) return;
        mouse.measure(w, h, widthBar, d);
        for (View v : buttons) v.measure(exact(mouse.size), exact(mouse.size));
        if (roller != null) roller.measure(exact(mouse.wheelWidth), exact(mouse.wheelHeight));
    }

    private void place(View v, float x, float y) {
        int l = Math.round(x - v.getMeasuredWidth() / 2f),
                t = Math.round(y - v.getMeasuredHeight() / 2f);
        v.layout(l, t, l + v.getMeasuredWidth(), t + v.getMeasuredHeight());
    }

    @Override
    protected void onLayout(boolean changed, int l, int t, int r, int b) {
        int w = r - l, h = b - t;
        int space = h - (pages() > 1 ? dp(36) : 0);
        for (int i = 0; i < visibleCount; i++)
            actions[page * capacity + i].layout(
                    w - widthBar, i * space / visibleCount, w, (i + 1) * space / visibleCount);
        pager.layout(w - widthBar, space, w, h);
        if (buttons.length == 0) return;
        place(buttons[0], mouse.leftX, mouse.rowY);
        place(buttons[1], mouse.rightX, mouse.rowY);
        place(buttons[2], mouse.middleX, mouse.middleY);
        if (roller != null) place(roller, mouse.wheelX, mouse.middleY);
    }

    @Override
    protected void onDraw(Canvas c) {
        if (!expanded) return;
        float h = getHeight(), left = getWidth() - widthBar;
        p.setStyle(Paint.Style.FILL);
        p.setColor(0xb0000000);
        c.drawRect(left, 0, getWidth(), h, p);
        if (thumb < 0) return;
        // The gesture highlight lives entirely inside the rail and moves behind its icons.
        float span = h * .25f, top = ScreenCycle.highlightTop(h, thumb);
        float start = left + widthBar * .052f, end = left + widthBar * .59f;
        if (glow == null) {
            glow =
                    new LinearGradient(
                            0,
                            0,
                            end - start,
                            0,
                            new int[] {0xa33775ed, 0x6c3266cb, 0x003768d8},
                            new float[] {0f, .37f, 1f},
                            Shader.TileMode.CLAMP);
        }
        int save = c.save();
        c.translate(start, top);
        light.setShader(glow);
        c.drawRoundRect(0, 0, end - start, span, widthBar * .05f, widthBar * .05f, light);
        light.setShader(null);
        light.setColor(0xff80afff);
        float stripe = widthBar * .054f;
        c.drawRoundRect(
                stripe * .31f,
                stripe * .5f,
                stripe * 1.31f,
                span - stripe * .5f,
                stripe / 2,
                stripe / 2,
                light);
        c.restoreToCount(save);
    }

    @Override
    protected void onDetachedFromWindow() {
        cancelPresses();
        super.onDetachedFromWindow();
    }

    void cancelPresses() {
        resetThumb();
        for (View v : buttons) ((MouseKey) v).end();
        if (roller != null) roller.end();
        for (View v : actions) {
            ((ActionKey) v).cancelled = true;
            v.setPressed(false);
        }
    }

    private final class ActionKey extends View {
        final int id;
        final RailConfig.Item item;
        float x0, y0;
        boolean sliding;
        boolean cancelled;

        ActionKey(Context c, RailConfig.Item item) {
            super(c);
            this.item = item;
            id = item.kind;
            setContentDescription(item.title);
            setFocusable(true);
            setOnClickListener(
                    v ->
                            post(
                                    () -> {
                                        if (isAttachedToWindow()
                                                && !cancelled
                                                && (!readOnly || id == 0)) listener.action(item);
                                    }));
            if (id == 0) setTooltipText("上下或左右滑动可切换显示器");
        }

        @Override
        public boolean onTouchEvent(MotionEvent e) {
            int a = e.getActionMasked();
            if (a == MotionEvent.ACTION_DOWN) {
                x0 = e.getRawX();
                y0 = e.getRawY();
                cancelled = sliding = false;
                resetThumb();
                setPressed(true);
                invalidate();
            } else if (a == MotionEvent.ACTION_MOVE && !cancelled) {
                if (!sliding
                        && ScreenCycle.showHighlight(
                                (e.getRawX() - x0) / d, (e.getRawY() - y0) / d)) {
                    sliding = true;
                    setPressed(false);
                    invalidate();
                }
                if (sliding) follow(getTop() + e.getY());
            } else if (a == MotionEvent.ACTION_CANCEL
                    || a == MotionEvent.ACTION_POINTER_DOWN
                    || (a == MotionEvent.ACTION_UP
                            && android.os.Build.VERSION.SDK_INT >= 33
                            && (e.getFlags() & MotionEvent.FLAG_CANCELED) != 0)) {
                cancelled = true;
                setPressed(false);
                invalidate();
                resetThumb();
            } else if (a == MotionEvent.ACTION_UP && !cancelled) {
                setPressed(false);
                invalidate();
                resetThumb();
                float dx = (e.getRawX() - x0) / d, dy = (e.getRawY() - y0) / d;
                int direction = ScreenCycle.direction(dx, dy);
                if (direction != 0) listener.switchScreen(direction);
                else if (!sliding && Math.hypot(dx, dy) < 13 && (!readOnly || id == 0))
                    performClick();
            }
            return true;
        }

        @Override
        protected void onDraw(Canvas c) {
            float w = getWidth(), h = getHeight();
            if (isPressed()) c.drawColor(0x3a539afa);
            int ink = readOnly && id > 0 ? 0x52ffffff : 0xd9ffffff;
            float font = Math.min(dp(13), Math.min(w / 5.8f, h * .154f));
            float size = Math.min(w * .36f, Math.min(h * .32f, dp(27)));
            float mid = h * .44f;
            icons.icon(c, id == 4 ? DeskIcons.KEYCAP : id, w / 2, mid, size, ink);
            p.setTextAlign(Paint.Align.CENTER);
            p.setColor(ink);
            p.setTextSize(font);
            float y = mid + size / 2 + font * 1.33f;
            if (id == 3) {
                c.drawText("展示所有", w / 2, y, p);
                c.drawText("窗口", w / 2, y + font * 1.17f, p);
            } else {
                if (p.measureText(item.title) > w - dp(6))
                    p.setTextSize(Math.max(dp(9), font * (w - dp(6)) / p.measureText(item.title)));
                String text = item.title;
                if (p.measureText(text) > w - dp(4)) {
                    int n = p.breakText(text, true, w - dp(4), null);
                    c.drawText(text.substring(0, n), w / 2, y, p);
                    text = text.substring(n);
                    y += font * 1.08f;
                    if (p.measureText(text) > w - dp(4))
                        text = text.substring(0, p.breakText(text, true, w - dp(14), null)) + "…";
                }
                c.drawText(text, w / 2, y, p);
            }
        }
    }

    private final class MouseKey extends View {
        final int id, bit;
        boolean down;
        float lastX, lastY;

        MouseKey(Context c, int i) {
            super(c);
            id = i;
            bit = 1 << i;
            setClickable(true);
            setContentDescription(new String[] {"鼠标左键", "鼠标右键", "鼠标中键"}[i]);
        }

        void end() {
            if (down) {
                down = false;
                listener.mouse(bit, false);
                invalidate();
            }
        }

        @Override
        public boolean onTouchEvent(MotionEvent e) {
            switch (e.getActionMasked()) {
                case MotionEvent.ACTION_DOWN:
                    lastX = e.getRawX();
                    lastY = e.getRawY();
                    down = true;
                    listener.mouse(bit, true);
                    invalidate();
                    break;
                case MotionEvent.ACTION_MOVE:
                    if (down) {
                        listener.drag(e.getRawX() - lastX, e.getRawY() - lastY);
                        lastX = e.getRawX();
                        lastY = e.getRawY();
                    }
                    break;
                case MotionEvent.ACTION_UP:
                case MotionEvent.ACTION_CANCEL:
                case MotionEvent.ACTION_POINTER_DOWN:
                    end();
                    break;
            }
            return true;
        }

        @Override
        protected void onDraw(Canvas c) {
            icons.auxiliary(c, getWidth() / 2f, getHeight() / 2f, getWidth(), id, down);
        }
    }

    private final class Wheel extends View {
        float origin, last, offset, rest;
        boolean active, moved;

        Wheel(Context c) {
            super(c);
            setClickable(true);
            setContentDescription("上下滚动，轻点两端单步滚动");
        }

        void end() {
            offset = 0;
            active = false;
            rest = 0;
            invalidate();
        }

        @Override
        public boolean onTouchEvent(MotionEvent e) {
            switch (e.getActionMasked()) {
                case MotionEvent.ACTION_DOWN:
                    active = true;
                    origin = last = e.getY();
                    rest = 0;
                    moved = false;
                    break;
                case MotionEvent.ACTION_MOVE:
                    if (!active) break;
                    float cur = e.getY(), span = getHeight() * .33f;
                    offset = Math.max(-span, Math.min(span, cur - origin));
                    moved |= Math.abs(cur - origin) > dp(5);
                    rest += last - cur;
                    last = cur;
                    int n = (int) (rest / dp(10));
                    if (n != 0) {
                        listener.wheel(Math.max(-8, Math.min(8, n)));
                        rest -= n * dp(10);
                    }
                    invalidate();
                    break;
                case MotionEvent.ACTION_UP:
                    if (active
                            && !moved
                            && Math.abs(origin - getHeight() * .5f) > dp(5)
                            && !(android.os.Build.VERSION.SDK_INT >= 33
                                    && (e.getFlags() & MotionEvent.FLAG_CANCELED) != 0))
                        listener.wheel(origin < getHeight() * .5f ? 1 : -1);
                    end();
                    break;
                case MotionEvent.ACTION_POINTER_DOWN:
                case MotionEvent.ACTION_CANCEL:
                    end();
                    break;
            }
            return true;
        }

        private final Path arrow = new Path();

        @Override
        protected void onDraw(Canvas c) {
            int save = c.save();
            float w = Math.min(getWidth() * .92f, getHeight() * .247f), h = getHeight();
            c.translate(getWidth() / 2f, h / 2f);
            p.setColor(0x50000000);
            p.setStyle(Paint.Style.FILL);
            c.drawRoundRect(-w / 2, -h / 2, w / 2, h / 2, w * .25f, w * .25f, p);
            c.translate(0, offset);
            c.scale(w / 40, w / 40);
            p.setColor(0xf4eceef5);
            c.drawRoundRect(-19, -27, 19, 27, 9, 9, p);
            p.setStyle(Paint.Style.STROKE);
            p.setColor(0xff101422);
            p.setStrokeWidth(1.7f);
            c.drawRoundRect(-19, -27, 19, 27, 9, 9, p);
            p.setColor(0xff407ff6);
            p.setStyle(Paint.Style.FILL);
            c.drawCircle(0, 0, 5, p);
            for (int i = 0; i < 2; i++) {
                arrow.rewind();
                arrow.moveTo(0, -19);
                arrow.lineTo(-7, -10);
                arrow.lineTo(7, -10);
                arrow.close();
                c.drawPath(arrow, p);
                c.rotate(180);
            }
            c.restoreToCount(save);
        }
    }
}
