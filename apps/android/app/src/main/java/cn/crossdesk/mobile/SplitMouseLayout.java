package cn.crossdesk.mobile;

/** Geometry in the safe viewport. The shortcut strip and menu only draw over this layer. */
final class SplitMouseLayout {
    int size, wheelWidth, wheelHeight;
    float leftX, rightX, rowY, middleX, middleY, wheelX;

    static int mask(int selected, boolean shortcutLayer, boolean readOnly) {
        return shortcutLayer || readOnly ? 0 : selected & 15;
    }

    void measure(int width, int height, int edgeInset, float density) {
        // Use the same fixed right inset as the resting layout, even with the menu closed.
        float end = width - edgeInset;
        size =
                Math.min(
                        Math.max(
                                Math.round(43 * density),
                                Math.min(Math.round(62 * density), Math.round(height * .114f))),
                        Math.min(height / 4, (width - edgeInset) / 5));
        wheelWidth = Math.max(Math.round(36 * density), Math.round(size * .63f));
        wheelHeight =
                Math.min(
                        height / 2, Math.max(Math.round(105 * density), Math.round(height * .26f)));
        boolean compact = end < size * 6.4f;
        float center =
                Math.max(size * 1.3f, Math.min(width * .53f, end - size * (compact ? 1.3f : 3.8f)));
        leftX = center - size * .73f;
        rightX = center + size * .73f;
        rowY = height * (compact ? .82f : .74f);
        middleX = end - size * 1.77f;
        wheelX = end - size * .74f;
        middleY = height * (compact ? .36f : .5f);
    }
}
