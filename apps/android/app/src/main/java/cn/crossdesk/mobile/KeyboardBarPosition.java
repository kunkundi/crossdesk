package cn.crossdesk.mobile;

/** Persisted order: bottom (legacy default), top, left, right. */
final class KeyboardBarPosition {
    static final int BOTTOM = 0, TOP = 1, LEFT = 2, RIGHT = 3;
    static int valid(int position) { return position >= BOTTOM && position <= RIGHT ? position : BOTTOM; }
    static boolean side(int position) { return position == LEFT || position == RIGHT; }
    static int sideHeight(int height, int padding, int keyboard, int ime) {
        return Math.max(0, height - padding - keyboard - ime);
    }
    static int bottomInset(int position, int keyboardInset, int barHeight) {
        return keyboardInset + (valid(position) == BOTTOM ? barHeight : 0);
    }
}
