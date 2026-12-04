package cn.crossdesk.mobile;

/**
 * 双指平移转鼠标滚轮的状态机。
 *
 * <p>方向为自然滚动（内容跟手）：手指左移 → 横向 +1，手指下移 → 纵向 +1，
 * 与 Windows 滚轮正方向一致。累计距离达到整格才发送，同一时刻只使用一个轴；
 * 连续而明确的转向可换轴。停手即停，不做惯性。
 */
final class TwoFingerScroll {
    private enum Axis { UNKNOWN, HORIZONTAL, VERTICAL }
    private static final float AXIS_LOCK_FRACTION = .25f;
    private static final float TURN_DOMINANCE_RATIO = 1.5f;

    private final float notch;
    private Axis axis = Axis.UNKNOWN;
    private float initialX, initialY;
    private float activeDistance, turnDistance;

    TwoFingerScroll(float notch) { this.notch = Math.max(1, notch); }

    void reset() {
        initialX = initialY = activeDistance = turnDistance = 0;
        axis = Axis.UNKNOWN;
    }

    /** dx 以手指左移为正，dy 以手指下移为正。 */
    void add(float dx, float dy) {
        if (axis == Axis.UNKNOWN) {
            initialX += dx;
            initialY += dy;
            if (Math.max(Math.abs(initialX), Math.abs(initialY)) >= notch * AXIS_LOCK_FRACTION) {
                axis = Math.abs(initialX) >= Math.abs(initialY) ? Axis.HORIZONTAL : Axis.VERTICAL;
                activeDistance = axis == Axis.HORIZONTAL ? initialX : initialY;
            }
            return;
        }
        if (dx == 0 && dy == 0) return;

        float along = axis == Axis.HORIZONTAL ? dx : dy;
        float across = axis == Axis.HORIZONTAL ? dy : dx;
        if (Math.abs(across) > TURN_DOMINANCE_RATIO * Math.abs(along)) {
            // 只保留连续且同号的强旁轴位移；反向抖动不参与累计。
            if ((turnDistance < 0) != (across < 0)) turnDistance = 0;
            turnDistance += across;
            if (Math.abs(turnDistance) >= notch) {
                axis = axis == Axis.HORIZONTAL ? Axis.VERTICAL : Axis.HORIZONTAL;
                activeDistance = turnDistance; // 丢弃原轴余量，不把早先的旁轴噪声带过来。
                turnDistance = 0;
            }
        } else {
            turnDistance = 0;
            activeDistance += along;
        }
    }

    /** 取走已攒够的横向整格；未锁定横向时返回 0。 */
    int takeHorizontal() { return take(Axis.HORIZONTAL); }

    /** 取走已攒够的纵向整格；未锁定纵向时返回 0。 */
    int takeVertical() { return take(Axis.VERTICAL); }

    private int take(Axis requested) {
        if (axis != requested) return 0;
        int steps = (int) (activeDistance / notch);
        activeDistance -= steps * notch;
        return steps;
    }
}
