package cn.crossdesk.mobile;

import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.view.PointerIcon;
import androidx.test.ext.junit.runners.AndroidJUnit4;
import org.junit.Test;
import org.junit.runner.RunWith;

import java.util.Arrays;
import static org.junit.Assert.*;

@RunWith(AndroidJUnit4.class)
public class RemoteCursorSizingTest {
    private static final float EPS = .0001f;

    @Test public void fitted4kAnd8kCursorsStayReadableOnHighDensityPhones() {
        float fit4k = RemoteCursorSizing.desktopFit(1080, 607.5f, 3840, 2160, 1920, 1080);
        float fit8k = RemoteCursorSizing.desktopFit(1080, 607.5f, 7680, 4320, 1920, 1080);
        assertEquals(9f, 32 * fit4k, EPS); // Previous 4K size in physical pixels.
        assertEquals(60f, 32 * RemoteCursorSizing.bitmapScale(fit4k, 1, 3, 32, 32), EPS);
        assertEquals(60f, 32 * RemoteCursorSizing.bitmapScale(fit8k, 1, 3, 32, 32), EPS);
        assertEquals(40f, 32 * RemoteCursorSizing.bitmapScale(fit4k, 1, 2, 32, 32), EPS);
    }

    @Test public void zoomDoesNotChangeCursorSize() {
        RemoteViewport viewport = new RemoteViewport();
        viewport.fit(960, 540, 3840, 2160);
        assertEquals(20f, cursorEdge(viewport), EPS);
        viewport.zoomBy(4, 480, 270);
        assertEquals(20f, cursorEdge(viewport), EPS);
        viewport.zoomBy(2, 480, 270);
        assertEquals(20f, cursorEdge(viewport), EPS);
        viewport.zoomBy(.125f, 480, 270);
        assertEquals(20f, cursorEdge(viewport), EPS);
        assertEquals(60f, cursorEdge(viewport, 3), EPS);
    }

    private static float cursorEdge(RemoteViewport viewport) {
        return cursorEdge(viewport, 1);
    }

    private static float cursorEdge(RemoteViewport viewport, float density) {
        // Cursor size uses the unzoomed fit, not the current zoomed viewport.
        float fit = RemoteCursorSizing.desktopFit(viewport.baseWidth(), viewport.baseHeight(),
                3840, 2160, 1920, 1080);
        return 32 * RemoteCursorSizing.bitmapScale(fit, 1, density, 32, 32);
    }

    @Test public void sourceDpiAndAspectRatioArePreservedAndAllocationIsBounded() {
        assertEquals(.5f, RemoteCursorSizing.bitmapScale(1, 2, 1, 64, 32), EPS);
        assertEquals(1.5f, RemoteCursorSizing.bitmapScale(3, 2, 1, 64, 32), EPS);
        assertEquals(2f, RemoteCursorSizing.bitmapScale(100, 1, 3, 256, 128), EPS);
        assertEquals(1.25f, RemoteCursorSizing.bitmapScale(0, 1, 2, 32, 16), EPS);
        assertEquals(1.25f, RemoteCursorSizing.bitmapScale(Float.NaN, 0, 2, 32, 16), EPS);
        assertEquals(.5f, RemoteCursorSizing.desktopFit(960, 540, 0, 0, 1920, 1080), EPS);
        assertEquals(0f, RemoteCursorSizing.desktopFit(960, 540, 0, 0, 0, 0), EPS);
    }

    @Test public void bitmapAndHotspotScaleTogetherAndNativeIconIsCached() {
        int[] colors = new int[16 * 8];
        Arrays.fill(colors, Color.WHITE);
        RemoteCursorBitmap cursor = new RemoteCursorBitmap(colors, 16, 8, 4, 2, 1);
        Bitmap target = Bitmap.createBitmap(160, 160, Bitmap.Config.ARGB_8888);
        cursor.draw(new Canvas(target), 100, 100, .25f, 2);
        // Minimum width 40px, height 20px; hotspot (10,5) remains at (100,100).
        assertEquals(Color.WHITE, target.getPixel(90, 95));
        assertEquals(Color.WHITE, target.getPixel(129, 114));
        assertEquals(Color.TRANSPARENT, target.getPixel(89, 100));
        assertEquals(Color.TRANSPARENT, target.getPixel(130, 100));
        assertEquals(Color.TRANSPARENT, target.getPixel(100, 115));
        PointerIcon icon = cursor.pointerIcon(.25f, 2);
        assertSame(icon, cursor.pointerIcon(.5f, 2));
        assertNotSame(icon, cursor.pointerIcon(3f, 2));
    }
}
