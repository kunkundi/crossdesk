package cn.crossdesk.mobile;

/**
 * Screen-space dp, restricted to fingers which began outside mapped buttons. A second contact
 * changes the entire gesture to scroll/right-click until all fingers lift.
 */
final class MappingTouchpad {
    static boolean enabled(boolean configured, boolean typing) {
        return configured || typing;
    }

    interface Target {
        void motion(float dx, float dy);

        void click(boolean right);

        void drag(boolean pressed);

        void scroll(int steps);

        void schedule(Runnable task, int ms);

        void remove(Runnable task);
    }

    private final Target target;
    private final float slop;
    private int first = -1, second = -1;
    private float ax, ay, bx, by, originX, originY, bStartX, bStartY, remainder, lastCommon;
    private long start;
    private boolean moved, paired, dragging, ignore, scrolling;
    private final Runnable hold = this::hold;
    int holdMs = 380;
    boolean tap = true, longPress = true, reverse = false;

    MappingTouchpad(Target t, float threshold) {
        target = t;
        slop = Math.max(2, threshold);
    }

    boolean owns(int id) {
        return id >= 0 && (id == first || id == second);
    }

    boolean busy() {
        return first != -1 || second != -1;
    }

    private void hold() {
        if (!busy() || ignore || paired || moved || dragging || !longPress) return;
        dragging = true;
        target.drag(true);
    }

    void down(int id, float x, float y, long now) {
        if (owns(id)) return;
        if (!busy()) {
            first = id;
            ax = originX = x;
            ay = originY = y;
            start = now;
            if (longPress) target.schedule(hold, holdMs);
        } else if (!paired) {
            target.remove(hold);
            paired = true;
            second = id;
            bx = bStartX = x;
            by = bStartY = y;
            if (dragging) {
                target.drag(false);
                dragging = false;
                ignore = true;
            }
            if (moved || now - start > 270) moved = true;
            originX = ax;
            originY = ay;
        } else {
            target.remove(hold);
            ignore = true;
        }
    }

    void move(int id, float x, float y) {
        if (!owns(id) || ignore) return;
        if (paired) {
            if (first < 0 || second < 0) return;
            if (id == first) {
                ax = x;
                ay = y;
            } else {
                bx = x;
                by = y;
            }
            if (Math.hypot(ax - originX, ay - originY) > slop
                    || Math.hypot(bx - bStartX, by - bStartY) > slop) moved = true;
            // Commit the shared component only. Contacts in an Android event are
            // processed in sequence, so averaging here can turn a pinch into a wheel pulse.
            float a = ay - originY, b = by - bStartY;
            float common = a * b > 0 ? Math.copySign(Math.min(Math.abs(a), Math.abs(b)), a) : 0;
            remainder += common - lastCommon;
            lastCommon = common;
            if (!scrolling && Math.abs(remainder) >= slop) scrolling = moved = true;
            if (scrolling) {
                int count = (int) (remainder / 12f);
                if (count != 0) {
                    remainder -= count * 12;
                    int clamped = Math.max(-12, Math.min(12, count));
                    target.scroll(reverse ? clamped : -clamped);
                }
            }
        } else {
            if (!moved && !dragging && Math.hypot(x - originX, y - originY) <= slop) return;
            target.remove(hold);
            moved = true;
            float dx = x - ax, dy = y - ay;
            ax = x;
            ay = y;
            if (dx != 0 || dy != 0) target.motion(dx, dy);
        }
    }

    boolean up(int id, float x, float y, long now, boolean cancelled) {
        if (!owns(id)) return false;
        target.remove(hold);
        if (cancelled) ignore = true;
        if (!ignore) move(id, x, y);
        if (id == first) first = -1;
        else second = -1;
        if (!busy()) {
            boolean send =
                    tap && !ignore && !dragging && !moved && now - start <= (paired ? 420 : 340);
            boolean right = paired;
            cancel();
            if (send) target.click(right);
        }
        return true;
    }

    void cancel() {
        target.remove(hold);
        if (dragging) target.drag(false);
        first = second = -1;
        remainder = lastCommon = 0;
        dragging = ignore = moved = paired = scrolling = false;
    }
}
