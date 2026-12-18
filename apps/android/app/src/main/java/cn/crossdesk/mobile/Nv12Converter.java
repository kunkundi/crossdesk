package cn.crossdesk.mobile;

/**
 * Pure-Java conversion from Camera2 YUV_420_888 planes to packed NV12: the Y
 * plane followed by interleaved U/V samples with no row padding. Clockwise
 * rotation (0/90/180/270) and an optional horizontal mirror of the final image
 * are applied in the same copy. No Android types are referenced so the
 * transform is unit-tested on a host JVM.
 */
final class Nv12Converter {
    static final int MAX_DIMENSION = 4096;
    static final int MAX_FRAME_BYTES = 16 * 1024 * 1024;

    private Nv12Converter() { }

    static boolean validFrameSize(int width, int height) {
        return width > 0 && height > 0 && (width & 1) == 0 && (height & 1) == 0
                && width <= MAX_DIMENSION && height <= MAX_DIMENSION
                && (long) width * height * 3 / 2 <= MAX_FRAME_BYTES;
    }

    static boolean validRotation(int rotation) {
        return rotation == 0 || rotation == 90 || rotation == 180 || rotation == 270;
    }

    /** Clockwise rotation applied to the raw buffer to get an upright image. */
    static int rotationFor(int sensorOrientation, int displayDegrees, boolean front) {
        int rotation = front ? sensorOrientation + displayDegrees
                : sensorOrientation - displayDegrees;
        rotation %= 360;
        if (rotation < 0) rotation += 360;
        return rotation;
    }

    static int rotatedWidth(int width, int height, int rotation) {
        return rotation == 90 || rotation == 270 ? height : width;
    }

    static int rotatedHeight(int width, int height, int rotation) {
        return rotation == 90 || rotation == 270 ? width : height;
    }

    /**
     * Converts one frame. Each plane array holds the bytes read from the
     * matching Image.Plane buffer; strides/pixel strides come from that plane.
     * Returns false without throwing when arguments or buffers are invalid.
     */
    static boolean convert(byte[] y, int yRowStride, int yPixelStride,
                           byte[] u, int uRowStride, int uPixelStride,
                           byte[] v, int vRowStride, int vPixelStride,
                           int width, int height, int rotation, boolean mirror, byte[] out) {
        if (y == null || u == null || v == null || out == null) return false;
        if (!validFrameSize(width, height) || !validRotation(rotation)) return false;
        final int lumaBytes = width * height;
        final int outBytes = lumaBytes * 3 / 2;
        if (out.length < outBytes) return false;
        if (yRowStride <= 0 || yPixelStride <= 0 || uRowStride <= 0 || uPixelStride <= 0
                || vRowStride <= 0 || vPixelStride <= 0) return false;
        final int chromaWidth = width / 2;
        final int chromaHeight = height / 2;
        if (!fits(y.length, width, height, yRowStride, yPixelStride)
                || !fits(u.length, chromaWidth, chromaHeight, uRowStride, uPixelStride)
                || !fits(v.length, chromaWidth, chromaHeight, vRowStride, vPixelStride)) {
            return false;
        }
        final boolean swap = rotation == 90 || rotation == 270;
        final int outWidth = swap ? height : width;
        for (int iy = 0; iy < height; iy++) {
            int outIndex = start(iy, height, width, outWidth, rotation, mirror);
            int inIndex = iy * yRowStride;
            for (int ix = 0; ix < width; ix++) {
                out[outIndex] = y[inIndex];
                inIndex += yPixelStride;
                outIndex += step(rotation, outWidth, mirror);
            }
        }
        // Interleaved U/V for the rotated (and mirrored) chroma grid.
        final int outChromaWidth = outWidth / 2;
        for (int ciy = 0; ciy < chromaHeight; ciy++) {
            int outChroma = start(ciy, chromaHeight, chromaWidth, outChromaWidth, rotation, mirror);
            int uIndex = ciy * uRowStride;
            int vIndex = ciy * vRowStride;
            for (int cix = 0; cix < chromaWidth; cix++) {
                final int target = lumaBytes + outChroma * 2;
                out[target] = u[uIndex];
                out[target + 1] = v[vIndex];
                uIndex += uPixelStride;
                vIndex += vPixelStride;
                outChroma += step(rotation, outChromaWidth, mirror);
            }
        }
        return true;
    }

    private static boolean fits(int length, int width, int height, int rowStride, int pixelStride) {
        long last = (long) (height - 1) * rowStride + (long) (width - 1) * pixelStride;
        return last >= 0 && last + 1 <= length;
    }

    // Output linear index (in pixels) for input (row, 0) after clockwise
    // rotation and optional horizontal mirror; rows/cols advance by step().
    private static int start(int row, int height, int width, int outWidth, int rotation,
                             boolean mirror) {
        switch (rotation) {
            case 90:
                return mirror ? row : height - 1 - row;
            case 180:
                return (height - 1 - row) * outWidth + (mirror ? 0 : width - 1);
            case 270:
                return (width - 1) * outWidth + (mirror ? height - 1 - row : row);
            default:
                return row * outWidth + (mirror ? outWidth - 1 : 0);
        }
    }

    private static int step(int rotation, int outWidth, boolean mirror) {
        switch (rotation) {
            case 90: return outWidth;
            case 270: return -outWidth;
            case 180: return mirror ? 1 : -1;
            default: return mirror ? -1 : 1;
        }
    }
}
