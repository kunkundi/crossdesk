package cn.crossdesk.mobile;

import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.RectF;
import android.view.PointerIcon;

/** Local display units and the click hotspot both derive from the host DPI. */
final class RemoteCursorBitmap {
    private final Bitmap pixels;
    private final int hotX, hotY;
    private final float scale;
    private final Paint paint = new Paint(Paint.FILTER_BITMAP_FLAG);
    private final RectF bounds = new RectF();
    private PointerIcon icon;
    private float iconDensity;

    RemoteCursorBitmap(int[] colors, int width, int height, int hotX, int hotY, float scale) {
        pixels = Bitmap.createBitmap(colors, width, height, Bitmap.Config.ARGB_8888);
        this.hotX = hotX;
        this.hotY = hotY;
        this.scale = scale;
    }

    void draw(Canvas canvas, float x, float y, float density) {
        float factor = density / scale;
        float left = x - hotX * factor, top = y - hotY * factor;
        bounds.set(left, top, left + pixels.getWidth() * factor, top + pixels.getHeight() * factor);
        canvas.drawBitmap(pixels, null, bounds, paint);
    }

    PointerIcon pointerIcon(float density) {
        if (icon != null && iconDensity == density) return icon;
        float factor = Math.min(density / scale, 512f / Math.max(pixels.getWidth(), pixels.getHeight()));
        int w = Math.max(1, Math.round(pixels.getWidth() * factor));
        int h = Math.max(1, Math.round(pixels.getHeight() * factor));
        Bitmap bitmap = Bitmap.createScaledBitmap(pixels, w, h, true);
        // The wire permits a hotspot on the trailing edge. Android requires
        // the native pointer hotspot to be strictly inside its bitmap.
        icon = PointerIcon.create(bitmap, Math.min(Math.nextDown((float) w), (float) hotX * w / pixels.getWidth()),
                Math.min(Math.nextDown((float) h), (float) hotY * h / pixels.getHeight()));
        iconDensity = density;
        return icon;
    }
}
