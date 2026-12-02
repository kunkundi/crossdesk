package cn.crossdesk.mobile;

/**
 * 双指平移转鼠标滚轮的状态机。
 *
 * <p>方向为自然滚动（内容跟手）：手指左移 → 横向 +1，手指下移 → 纵向 +1，
 * 与 Windows 滚轮正方向一致。累计距离达到整格才发送，并锁定手势的主方向，
 * 避免斜滑时横竖同时滚动。停手即停，不做惯性。
 */
final class TwoFingerScroll {
    private static final int AXIS_UNKNOWN = 0, AXIS_HORIZONTAL = 1, AXIS_VERTICAL = 2;
    // 方向判定阈值占一格的比例；太小会抖动，太大会明显延迟。
    private static final float AXIS_LOCK_FRACTION = .25f;

    private final float notch;
    private float accumX, accumY;
    private int axis = AXIS_UNKNOWN;

    TwoFingerScroll(float notch) { this.notch = Math.max(1, notch); }

    void reset() {
        accumX = accumY = 0;
        axis = AXIS_UNKNOWN;
    }

    /** dx 以手指左移为正，dy 以手指下移为正。 */
    void add(float dx, float dy) {
        accumX += dx;
        accumY += dy;
        if (axis == AXIS_UNKNOWN &&
                Math.max(Math.abs(accumX), Math.abs(accumY)) >= notch * AXIS_LOCK_FRACTION) {
            axis = Math.abs(accumX) >= Math.abs(accumY) ? AXIS_HORIZONTAL : AXIS_VERTICAL;
        }
    }

    /** 取走已攒够的横向整格；未锁定横向时返回 0。 */
    int takeHorizontal() {
        if (axis != AXIS_HORIZONTAL) return 0;
        int steps = (int) (accumX / notch);
        accumX -= steps * notch;
        return steps;
    }

    /** 取走已攒够的纵向整格；未锁定纵向时返回 0。 */
    int takeVertical() {
        if (axis != AXIS_VERTICAL) return 0;
        int steps = (int) (accumY / notch);
        accumY -= steps * notch;
        return steps;
    }
}
