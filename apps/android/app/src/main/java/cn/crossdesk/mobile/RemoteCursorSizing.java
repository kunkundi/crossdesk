package cn.crossdesk.mobile;

/** Maps remote logical cursor units to visible, bounded local pixels. */
final class RemoteCursorSizing {
    private static final float MIN_EDGE_DP = 20f;
    private static final float MAX_EDGE_PX = 512f;

    private RemoteCursorSizing() {}

    static float desktopFit(float viewportWidth, float viewportHeight, long desktopWidth,
                            long desktopHeight, int frameWidth, int frameHeight) {
        boolean hasDisplay = desktopWidth > 0 && desktopHeight > 0;
        long width = hasDisplay ? desktopWidth : frameWidth;
        long height = hasDisplay ? desktopHeight : frameHeight;
        if (width <= 0 || height <= 0) return 0f;
        return Math.min(viewportWidth / width, viewportHeight / height);
    }

    static float bitmapScale(float desktopFit, float sourceScale, float density, int width, int height) {
        float edge = Math.max(1, Math.max(width, height));
        float localDensity = Float.isFinite(density) && density > 0 ? density : 1f;
        float hostScale = Float.isFinite(sourceScale) && sourceScale > 0 ? sourceScale : 1f;
        float minimum = Math.min(MAX_EDGE_PX, Math.max(1f, MIN_EDGE_DP * localDensity));
        float desired = Float.isFinite(desktopFit) && desktopFit > 0 ? desktopFit / hostScale : 0f;
        // Preserve the fitted/zoomed desktop ratio unless readability or allocation bounds require otherwise.
        return Math.max(minimum / edge, Math.min(MAX_EDGE_PX / edge, desired));
    }
}
