package cn.crossdesk.mobile;

import java.util.List;

/** Camera bounds in session coordinates, including a small clearance. */
record SessionCutout(int left, int top, int right, int bottom) {
    // Keep the requested edge. If the orb overlaps a camera, the nearest
    // free position must touch the top or bottom of one of the cutouts.
    static int orbTop(List<SessionCutout> cutouts, int x, int y, int width, int height,
                      int minTop, int maxTop) {
        if (fits(cutouts, x, y, width, height)) return y;
        int best = -1;
        for (SessionCutout cutout : cutouts) {
            for (int candidate : new int[]{cutout.top - height, cutout.bottom}) {
                if (candidate < minTop || candidate > maxTop) continue;
                if (best >= 0 && Math.abs(candidate - y) >= Math.abs(best - y)) continue;
                if (fits(cutouts, x, candidate, width, height)) best = candidate;
            }
        }
        return best; // No vertical space. Fall back to the safe area.
    }

    private static boolean fits(List<SessionCutout> cutouts, int x, int y, int width, int height) {
        for (SessionCutout cutout : cutouts) {
            if (x < cutout.right && x + width > cutout.left &&
                    y < cutout.bottom && y + height > cutout.top) return false;
        }
        return true;
    }
}
