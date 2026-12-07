package cn.crossdesk.mobile;

import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.RectF;
import android.view.PointerIcon;

/** Map host logical units to local pixels, preserving the click hotspot. */
final class RemoteCursorBitmap {
    private final Bitmap pixels;
    private final int hotX, hotY;
    private final float scale;
    private final Paint paint = new Paint(Paint.FILTER_BITMAP_FLAG);
    private final RectF bounds = new RectF();
    private PointerIcon icon;
    private int iconWidth, iconHeight;

    RemoteCursorBitmap(int[] colors, int width, int height, int hotX, int hotY, float scale) {
        pixels = Bitmap.createBitmap(colors, width, height, Bitmap.Config.ARGB_8888);
        this.hotX = hotX;
        this.hotY = hotY;
        this.scale = scale;
    }

    private float pixelScale(float desktopFit, float density) {
        return RemoteCursorSizing.bitmapScale(desktopFit, scale, density, pixels.getWidth(), pixels.getHeight());
    }

    void draw(Canvas canvas, float x, float y, float desktopFit, float density) {
        float factor = pixelScale(desktopFit, density);
        paint.setFilterBitmap(factor != 1f);
        float left = x - hotX * factor, top = y - hotY * factor;
        bounds.set(left, top, left + pixels.getWidth() * factor, top + pixels.getHeight() * factor);
        canvas.drawBitmap(pixels, null, bounds, paint);
    }

    PointerIcon pointerIcon(float desktopFit, float density) {
        float factor = pixelScale(desktopFit, density);
        int w = Math.max(1, Math.round(pixels.getWidth() * factor));
        int h = Math.max(1, Math.round(pixels.getHeight() * factor));
        if (icon != null && w == iconWidth && h == iconHeight) return icon;
        Bitmap bitmap = Bitmap.createScaledBitmap(pixels, w, h, true);
        // The wire permits a hotspot on the trailing edge. Android requires
        // the native pointer hotspot to be strictly inside its bitmap.
        icon = PointerIcon.create(bitmap, Math.min(Math.nextDown((float) w), (float) hotX * w / pixels.getWidth()),
                Math.min(Math.nextDown((float) h), (float) hotY * h / pixels.getHeight()));
        iconWidth = w;
        iconHeight = h;
        return icon;
    }
}
