package cn.crossdesk.mobile;

/** 双指区分滚轮与捏合，三指及以上留给本地画面平移。 */
final class TwoFingerGesture {
    enum Mode { UNDECIDED, SCROLL, PINCH, PAN }

    // 两指都得有可辨认的同向位移，不能把近乎静止手指的抖动当成跟拖。
    private static final float CO_TRAVEL_SLOP_FRACTION = .2f;
    private static final float CO_TRAVEL_MOVE_FRACTION = .125f;
    private static final float CO_TRAVEL_MIN_COSINE = .8f;
    // 同向证据不足时，指距变化须明显大于质心位移才锁定捏合。
    private static final float PINCH_SPAN_RATIO = 1.25f;
    // When one finger has barely started, wait for a larger span change before
    // deciding this is a one-finger-anchored pinch rather than staggered scrolling.
    private static final float ANCHORED_PINCH_SLOP_MULTIPLIER = 2f;

    private final float scrollSlop;
    private final float pinchSlop;
    private float startX0, startY0, startX1, startY1, startSpan;
    private Mode mode = Mode.UNDECIDED;

    TwoFingerGesture(float scrollSlop, float pinchSlop) {
        this.scrollSlop = scrollSlop;
        this.pinchSlop = pinchSlop;
    }

    void begin(int contacts, float x0, float y0, float x1, float y1) {
        startX0 = x0;
        startY0 = y0;
        startX1 = x1;
        startY1 = y1;
        startSpan = length(x1 - x0, y1 - y0);
        // 三指平移与双指滚轮使用独立的触点组合，缩放比例不参与分类。
        mode = contacts >= 3 ? Mode.PAN : Mode.UNDECIDED;
    }

    Mode update(float x0, float y0, float x1, float y1) {
        if (mode != Mode.UNDECIDED) return mode;

        float dx0 = x0 - startX0, dy0 = y0 - startY0;
        float dx1 = x1 - startX1, dy1 = y1 - startY1;
        float translation = .5f * length(dx0 + dx1, dy0 + dy1);
        float spacing = Math.abs(length(x1 - x0, y1 - y0) - startSpan);
        float move0 = length(dx0, dy0), move1 = length(dx1, dy1);
        float slower = Math.min(move0, move1), faster = Math.max(move0, move1);
        float dot = dx0 * dx1 + dy0 * dy1;
        boolean bothMoving = slower >= Math.max(scrollSlop * CO_TRAVEL_SLOP_FRACTION,
                faster * CO_TRAVEL_MOVE_FRACTION);
        boolean movingTogether = bothMoving && dot >= CO_TRAVEL_MIN_COSINE * move0 * move1;
        float requiredSpanChange = bothMoving ? pinchSlop : pinchSlop * ANCHORED_PINCH_SLOP_MULTIPLIER;

        if (movingTogether) {
            // 两指跟拖但起步快慢不一时，也会先改变指距；等质心跨阈值而非误锁捏合。
            if (translation > scrollSlop) mode = Mode.SCROLL;
        } else if (spacing > requiredSpanChange && spacing >= translation * PINCH_SPAN_RATIO) {
            mode = Mode.PINCH;
        } else if (bothMoving && translation > scrollSlop && spacing <= translation) {
            mode = Mode.SCROLL;
        }
        return mode;
    }

    private static float length(float x, float y) {
        return (float) Math.hypot(x, y);
    }
}
