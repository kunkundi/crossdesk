package cn.crossdesk.mobile;

/** Popup coordinates in safe-area dp. Dragged centers are stored in thousandths. */
final class FolderPanel {
    final int count, cols, rows;
    final float width, height, cw, ch, x, y;

    private static float clamp(float v, float max) {
        return Math.max(0, Math.min(max, v));
    }

    FolderPanel(
            int count,
            float w,
            float h,
            float ax,
            float ay,
            float radius,
            int scale,
            int px,
            int py) {
        this.count = count;
        cols = count == 1 ? 1 : count <= 6 ? 2 : count <= 9 ? 3 : 4;
        rows = (count + cols - 1) / cols;
        float right = w - ax - radius - 6,
                left = ax - radius - 6,
                bottom = h - ay - radius - 6,
                top = ay - radius - 6;
        float wide = Math.max(right, left), high = Math.max(top, bottom);
        float ratio =
                Math.min(scale / 100f, Math.min((w - 4) / (cols * 80), (h - 4) / (rows * 50)));
        if (wide < 80 * cols * ratio && high < 50 * rows * ratio)
            ratio = Math.min(ratio, Math.max(wide / (cols * 80), high / (rows * 50)));
        ratio = Math.max(.01f, ratio);
        cw = 80 * ratio;
        ch = 50 * ratio;
        width = cw * cols;
        height = ch * rows;
        float x0 = ax - width / 2, y0 = ay - height / 2;
        if (px >= 0 && py >= 0) {
            x0 = px * w / 1000 - width / 2;
            y0 = py * h / 1000 - height / 2;
        } else if (wide >= width - .01f) x0 = right >= left ? w - right : left - width;
        else y0 = bottom >= top ? h - bottom : top - height;
        x0 = clamp(x0, w - width);
        y0 = clamp(y0, h - height);
        // Keep the close/drag handle clear of child keys even after rotation.
        if (x0 < ax + radius
                && x0 + width > ax - radius
                && y0 < ay + radius
                && y0 + height > ay - radius) {
            float best = Float.MAX_VALUE, nx = x0, ny = y0;
            if (left >= width - .01f) {
                best = Math.abs(left - width - x0);
                nx = left - width;
            }
            if (right >= width - .01f && Math.abs(w - right - x0) < best) {
                best = Math.abs(w - right - x0);
                nx = w - right;
            }
            if (top >= height - .01f && Math.abs(top - height - y0) < best) {
                best = Math.abs(top - height - y0);
                nx = x0;
                ny = top - height;
            }
            if (bottom >= height - .01f && Math.abs(h - bottom - y0) < best) {
                nx = x0;
                ny = h - bottom;
            }
            x0 = nx;
            y0 = ny;
        }
        x = clamp(x0, w - width);
        y = clamp(y0, h - height);
    }

    int hit(float u, float v) {
        if (u < x || v < y || u >= x + width || v >= y + height) return -1;
        int i = (int) ((u - x) / cw) + (int) ((v - y) / ch) * cols;
        return i < count ? i : -1;
    }
}
