package cn.crossdesk.mobile;

/** 双指区分滚轮与捏合，三指及以上留给本地画面平移。 */
final class TwoFingerGesture {
    enum Mode { UNDECIDED, SCROLL, PINCH, PAN }

    private final float scrollSlop;
    private final float pinchSlop;
    private float startFocalX, startFocalY, startSpan;
    private Mode mode = Mode.UNDECIDED;

    TwoFingerGesture(float scrollSlop, float pinchSlop) {
        this.scrollSlop = scrollSlop;
        this.pinchSlop = pinchSlop;
    }

    void begin(int contacts, float focalX, float focalY, float span) {
        startFocalX = focalX;
        startFocalY = focalY;
        startSpan = span;
        // 三指平移与双指滚轮使用独立的触点组合，缩放比例不参与分类。
        mode = contacts >= 3 ? Mode.PAN : Mode.UNDECIDED;
    }

    Mode update(float focalX, float focalY, float span) {
        if (mode != Mode.UNDECIDED) return mode;

        float translation = (float) Math.hypot(focalX - startFocalX, focalY - startFocalY);
        float spacing = Math.abs(span - startSpan);
        boolean scrollCrossed = translation > scrollSlop;
        boolean pinchCrossed = spacing > pinchSlop;
        if (scrollCrossed && pinchCrossed) {
            // 同一帧都跨过阈值时，比较各自相对阈值的幅度。
            mode = translation / scrollSlop >= spacing / pinchSlop ? Mode.SCROLL : Mode.PINCH;
        } else if (scrollCrossed) {
            mode = Mode.SCROLL;
        } else if (pinchCrossed) {
            mode = Mode.PINCH;
        }
        return mode;
    }
}
