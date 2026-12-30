package cn.crossdesk.mobile;

/** Only fingers that started in free space enter this recognizer. All distances are dp. */
final class MappingPinch {
    interface Zoom {
        void apply(float factor, float fx, float fy, float dx, float dy);
    }

    int first = -1, second = -1;
    private float ax, ay, span, cx, cy;
    private boolean paired, zooming, scroll;

    void reset() {
        first = second = -1;
        paired = zooming = scroll = false;
    }

    boolean paired() {
        return paired;
    }

    boolean zooming() {
        return zooming;
    }

    void down(int id, float x, float y) {
        if (paired) return;
        if (first < 0) {
            first = id;
            ax = x;
            ay = y;
        } else if (first != id) {
            paired = true;
            second = id;
            span = distance(x - ax, y - ay);
            cx = (x + ax) * .5f;
            cy = (y + ay) * .5f;
        }
    }

    private static float distance(float x, float y) {
        return Math.max(1f, (float) Math.hypot(x, y));
    }

    void single(float x, float y) {
        if (!paired) {
            ax = x;
            ay = y;
        }
    }

    void move(float x, float y, float u, float v, Zoom target) {
        if (first < 0 || second < 0 || scroll) return;
        float next = distance(u - x, v - y), mx = (x + u) * .5f, my = (y + v) * .5f;
        float difference = Math.abs(next - span), drift = distance(mx - cx, my - cy);
        if (!zooming) {
            if (difference >= 7 && difference >= drift * .85f) zooming = true;
            else {
                if (drift >= 9 && difference < drift * .85f) scroll = true;
                return;
            }
        }
        target.apply(next / span, cx, cy, mx - cx, my - cy);
        span = next;
        cx = mx;
        cy = my;
    }

    boolean up(int id, boolean trackpad) {
        if (id != first && id != second) return false;
        boolean consume = zooming || (paired && !trackpad);
        if (id == first) first = -1;
        else second = -1;
        if (first < 0 && second < 0) reset();
        return consume;
    }
}
