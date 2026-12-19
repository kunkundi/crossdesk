package cn.crossdesk.mobile;

import org.junit.Test;
import static org.junit.Assert.*;

/** Host-JVM tests for Camera2 YUV_420_888 -> packed NV12 conversion. */
public class Nv12ConverterTest {
    private static void checkConversion(int width, int height, int yPad, int chromaPad,
                                       int chromaPixelStride, int rotation, boolean mirror) {
        final int cw = width / 2, ch = height / 2;
        final int yRowStride = width + yPad;
        final int yPixelStride = 1;
        final byte[] y = new byte[yRowStride * height];
        for (int row = 0; row < height; row++)
            for (int col = 0; col < width; col++)
                y[row * yRowStride + col] = (byte) ((row * 37 + col * 11 + 5) & 0xff);

        final int chromaRowStride = cw * chromaPixelStride + chromaPad;
        final int chromaLength = (ch - 1) * chromaRowStride + (cw - 1) * chromaPixelStride + 1;
        final byte[] u = new byte[chromaLength];
        final byte[] v = new byte[chromaLength];
        for (int row = 0; row < ch; row++) {
            for (int col = 0; col < cw; col++) {
                final int index = row * chromaRowStride + col * chromaPixelStride;
                u[index] = (byte) (64 + (row * 13 + col * 7) % 64);
                v[index] = (byte) (128 + (row * 17 + col * 5) % 64);
            }
        }

        final boolean swap = rotation == 90 || rotation == 270;
        final int ow = swap ? height : width;
        final int oh = swap ? width : height;
        final int cows = ow / 2, cohs = oh / 2;
        final byte[] expected = new byte[width * height * 3 / 2];
        final int lumaBytes = width * height;
        for (int iy = 0; iy < height; iy++) {
            for (int ix = 0; ix < width; ix++) {
                int ox, oy;
                switch (rotation) {
                    case 90: ox = height - 1 - iy; oy = ix; break;
                    case 180: ox = width - 1 - ix; oy = height - 1 - iy; break;
                    case 270: ox = iy; oy = width - 1 - ix; break;
                    default: ox = ix; oy = iy; break;
                }
                if (mirror) ox = ow - 1 - ox;
                expected[oy * ow + ox] = y[iy * yRowStride + ix * yPixelStride];
            }
        }
        for (int ciy = 0; ciy < ch; ciy++) {
            for (int cix = 0; cix < cw; cix++) {
                int ox, oy;
                switch (rotation) {
                    case 90: ox = ch - 1 - ciy; oy = cix; break;
                    case 180: ox = cw - 1 - cix; oy = ch - 1 - ciy; break;
                    case 270: ox = ciy; oy = cw - 1 - cix; break;
                    default: ox = cix; oy = ciy; break;
                }
                if (mirror) ox = cows - 1 - ox;
                final int src = ciy * chromaRowStride + cix * chromaPixelStride;
                final int dst = lumaBytes + (oy * cows + ox) * 2;
                expected[dst] = u[src];
                expected[dst + 1] = v[src];
            }
        }

        final byte[] out = new byte[width * height * 3 / 2];
        assertTrue(Nv12Converter.convert(y, yRowStride, yPixelStride,
                u, chromaRowStride, chromaPixelStride,
                v, chromaRowStride, chromaPixelStride,
                width, height, rotation, mirror, out));
        assertArrayEquals("rotation=" + rotation + " mirror=" + mirror
                + " chromaPixelStride=" + chromaPixelStride, expected, out);
    }

    @Test public void rotatesAndMirrorsEveryOrientationWithPlanarAndInterleavedChroma() {
        for (int rotation : new int[]{0, 90, 180, 270}) {
            for (boolean mirror : new boolean[]{false, true}) {
                checkConversion(6, 4, 5, 3, 1, rotation, mirror);
                checkConversion(6, 4, 8, 4, 2, rotation, mirror);
                checkConversion(64, 48, 32, 16, 1, rotation, mirror);
                checkConversion(640, 480, 64, 32, 2, rotation, mirror);
            }
        }
    }

    @Test public void rotationForFollowsSensorAndDisplayOrientation() {
        assertEquals(90, Nv12Converter.rotationFor(90, 0, false));
        assertEquals(0, Nv12Converter.rotationFor(90, 90, false));
        assertEquals(180, Nv12Converter.rotationFor(90, 270, false));
        assertEquals(270, Nv12Converter.rotationFor(270, 0, true));
        assertEquals(0, Nv12Converter.rotationFor(270, 90, true));
        assertEquals(0, Nv12Converter.rotationFor(90, 270, true));
        assertEquals(90, Nv12Converter.rotationFor(270, 180, true));
    }

    @Test public void rotatedDimensionsSwapOnlyForQuarterTurns() {
        for (int rotation : new int[]{0, 90, 180, 270}) {
            boolean swap = rotation == 90 || rotation == 270;
            assertEquals(swap ? 4 : 6, Nv12Converter.rotatedWidth(6, 4, rotation));
            assertEquals(swap ? 6 : 4, Nv12Converter.rotatedHeight(6, 4, rotation));
        }
        assertTrue(Nv12Converter.validFrameSize(640, 480));
        assertTrue(Nv12Converter.validFrameSize(4096, 2704));
        assertFalse(Nv12Converter.validFrameSize(4096, 4096));
        assertFalse(Nv12Converter.validFrameSize(641, 480));
        assertFalse(Nv12Converter.validFrameSize(640, 481));
        assertFalse(Nv12Converter.validFrameSize(0, 480));
    }

    @Test public void rejectsInvalidInputsWithoutThrowing() {
        byte[] y = new byte[4 * 2];
        byte[] u = new byte[2];
        byte[] v = new byte[2];
        byte[] out = new byte[4 * 2 * 3 / 2];
        assertTrue(Nv12Converter.convert(y, 4, 1, u, 2, 1, v, 2, 1, 4, 2, 0, false, out));
        assertFalse("odd width", Nv12Converter.convert(y, 4, 1, u, 2, 1, v, 2, 1, 3, 2, 0, false, out));
        assertFalse("bad rotation", Nv12Converter.convert(y, 4, 1, u, 2, 1, v, 2, 1, 4, 2, 45, false, out));
        assertFalse("null plane", Nv12Converter.convert(null, 4, 1, u, 2, 1, v, 2, 1, 4, 2, 0, false, out));
        assertFalse("short output", Nv12Converter.convert(y, 4, 1, u, 2, 1, v, 2, 1, 4, 2, 0, false, new byte[11]));
        assertFalse("short luma plane", Nv12Converter.convert(new byte[7], 4, 1, u, 2, 1, v, 2, 1, 4, 2, 0, false, out));
        assertFalse("short chroma plane", Nv12Converter.convert(y, 4, 1, new byte[1], 2, 1, v, 2, 1, 4, 2, 0, false, out));
        assertFalse("zero row stride", Nv12Converter.convert(y, 0, 1, u, 2, 1, v, 2, 1, 4, 2, 0, false, out));
        assertFalse("zero pixel stride", Nv12Converter.convert(y, 4, 0, u, 2, 1, v, 2, 1, 4, 2, 0, false, out));
        // A padded interleaved UV plane (pixelStride 2) must contain the last V byte.
        byte[] tight = new byte[2 * 1 * 2 + 2]; // cw=2, ch=1, row stride 4 + trailing
        assertFalse("short interleaved v", Nv12Converter.convert(y, 4, 1, tight, 4, 2,
                new byte[2], 4, 2, 4, 2, 0, false, out));
    }
}
