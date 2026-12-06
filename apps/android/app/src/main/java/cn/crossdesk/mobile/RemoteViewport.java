package cn.crossdesk.mobile;

/** Geometry shared by the video Surface, cursor and remote pointer input. */
final class RemoteViewport {
    private static final float MAXIMUM_SCALE = 10;
    private static final float MINIMUM_VISIBLE_HEIGHT_FRACTION = .2f;
    private int baseWidth, baseHeight, baseLeft, baseTop, containerWidth, containerHeight;
    private boolean edgePanned;
    private boolean fixedPicture;
    private int keyboardInset;
    private float keyboardMargin, keyboardMouseOffset;
    private float lastInputY = Float.NaN, keyboardAnchorY = Float.NaN, pinchLift = Float.NaN;
    private float pointerInset;
    private float scale = 1, offsetX, offsetY;

    boolean fit(int width, int height, int videoWidth, int videoHeight) {
        if (width <= 0 || height <= 0 || videoWidth <= 0 || videoHeight <= 0) return false;
        boolean resized = containerWidth > 0 && !isFittedTo(width, height);
        if (resized) clearMouseBarAdjustment();
        containerWidth = width;
        containerHeight = height;
        double fitScale = Math.min((double) width / videoWidth, (double) height / videoHeight);
        baseWidth = Math.max(1, (int) (videoWidth * fitScale));
        baseHeight = Math.max(1, (int) (videoHeight * fitScale));
        // Match the integer positioning of Gravity.CENTER, including odd margins.
        baseLeft = (width - baseWidth) / 2;
        baseTop = (height - baseHeight) / 2;
        constrainOffset();
        return resized;
    }

    boolean isFittedTo(int width, int height) {
        return baseWidth > 0 && containerWidth == width && containerHeight == height;
    }

    int baseWidth() { return baseWidth; }
    int baseHeight() { return baseHeight; }
    float scale() { return scale; }
    float offsetX() { return offsetX; }
    float offsetY() { return offsetY + keyboardMouseOffset - keyboardLift(); }
    float width() { return baseWidth * scale; }
    float height() { return baseHeight * scale; }
    float left() { return baseLeft + baseWidth * (1 - scale) / 2 + offsetX; }
    private float basePictureTop() { return baseTop + baseHeight * (1 - scale) / 2 + offsetY; }
    float top() { return basePictureTop() + keyboardMouseOffset - keyboardLift(); }
    boolean isZoomed() { return scale > 1.001f; }
    int visibleHeight() { return Math.max(0, containerHeight - keyboardInset); }
    boolean fixedPicture() { return fixedPicture; }
    void setFixedPicture(boolean value) {
        fixedPicture = value;
        if (value) clearMouseBarAdjustment();
    }

    void recordPrimaryInput(float y) { lastInputY = y; }

    private float keyboardLift() {
        if (fixedPicture || keyboardInset <= 0) return 0;
        if (!Float.isNaN(pinchLift)) return pinchLift;
        if (Float.isNaN(keyboardAnchorY)) return 0;
        float keyboardTop = visibleHeight();
        float originalY = basePictureTop() + keyboardAnchorY * height();
        float y = originalY + keyboardMouseOffset;
        if (Math.max(originalY, y) < keyboardTop) return 0;
        return Math.max(0, y - Math.max(0, keyboardTop - keyboardMargin));
    }

    boolean contains(float x, float y) {
        return baseWidth > 0 && baseHeight > 0 &&
            x >= left() && x < left() + width() && y >= top() && y < top() + height();
    }

    float normalizedX(float x) { return clamp((x - left()) / Math.max(1, width()), 0, 1); }
    float normalizedY(float y) { return clamp((y - top()) / Math.max(1, height()), 0, 1); }

    // Move the hot spot into the new bounds while keeping the refitted desktop in place.
    float clampMouseBarX(float x, float maxX) {
        return normalizedX(clamp(left() + x * width(), 0, maxX));
    }

    float clampMouseBarY(float y, float maxY) {
        return normalizedY(clamp(top() + y * height(), 0, maxY));
    }

    // Translate the desktop just enough to keep the hot spot and its attached keys reachable.
    void fitMouseBar(float x, float y, float maxX, float maxY) {
        float px = left() + x * width(), py = basePictureTop() + y * height();
        offsetX += clamp(px, 0, maxX) - px;
        float adjustment = clamp(py, 0, maxY) - py;
        if (keyboardInset > 0) keyboardMouseOffset = adjustment;
        else offsetY += adjustment;
    }

    void clearMouseBarAdjustment() { keyboardMouseOffset = 0; }

    void zoomBy(float factor, float focusX, float focusY) {
        zoomBy(factor, focusX, focusY, 0, 0);
    }

    /** Keep the point under the old focus under the new one, then clamp once. */
    void zoomBy(float factor, float focusX, float focusY, float shiftX, float shiftY) {
        if (baseWidth == 0 || baseHeight == 0 || !Float.isFinite(factor) || factor <= 0) return;
        if (keyboardInset > 0 && Float.isNaN(pinchLift)) pinchLift = keyboardLift();
        float nextScale = clamp(scale * factor, 1, MAXIMUM_SCALE);
        // Returning to fit must clear cursor-edge panning too, including a
        // pinch that starts at 1x with an already shifted image.
        if (nextScale == 1) { resetTransform(); return; }
        float ratio = nextScale / scale;
        float focusFromCenterX = focusX - (baseLeft + baseWidth / 2f);
        float focusFromCenterY = focusY - (baseTop + baseHeight / 2f + keyboardMouseOffset - keyboardLift());
        offsetX = focusFromCenterX - (focusFromCenterX - offsetX) * ratio + shiftX;
        offsetY = focusFromCenterY - (focusFromCenterY - offsetY) * ratio + shiftY;
        scale = nextScale;
        constrainOffset();
    }

    void panBy(float dx, float dy) {
        if (dx == 0 && dy == 0) return;
        if (keyboardInset > 0) {
            float visibleOffset = offsetY();
            if (visibleOffset != offsetY) edgePanned = true;
            offsetY = visibleOffset;
            keyboardAnchorY = pinchLift = Float.NaN;
            clearMouseBarAdjustment();
        }
        offsetX += dx;
        offsetY += dy;
        constrainOffset();
    }

    boolean setKeyboardInset(int inset, float margin) {
        if (keyboardInset == inset && keyboardMargin == margin) return false;
        if (keyboardInset == 0 || inset == 0) {
            keyboardAnchorY = inset > 0 ? lastInputY : Float.NaN;
            pinchLift = Float.NaN;
            clearMouseBarAdjustment();
        }
        keyboardInset = inset;
        keyboardMargin = margin;
        constrainOffset();
        return true;
    }

    void panForPointer(float nextX, float nextY, float previousY, float dy, float inset) {
        if (fixedPicture || baseHeight == 0) return;
        float overflowY = pointerOverflow(top() + previousY * height(), dy,
            Math.max(0, top()), Math.min(containerHeight, top() + height()));
        float panX = 0, panY = -overflowY;
        int visibleHeight = Math.max(0, containerHeight - keyboardInset);
        if (visibleHeight == 0) return;
        if (isZoomed()) {
            pointerInset = inset;
            panX = followPointer(left() + nextX * width(), containerWidth, inset);
        }
        if (isZoomed() || keyboardInset > 0)
            panY += followPointer(top() + nextY * height() + panY, visibleHeight, inset);
        if (panX == 0 && panY == 0) return;
        edgePanned = true;
        panBy(panX, panY);
    }

    boolean panForAbsolutePointer(float x, float y, float inset) {
        int visibleHeight = containerHeight - keyboardInset;
        boolean zoomed = isZoomed();
        if (fixedPicture || (!zoomed && keyboardInset <= 0) || x < 0 || x >= containerWidth
                || y < 0 || y >= visibleHeight || !contains(x, y)) return false;
        // Reveal hidden content before mapping this surface position to the remote desktop.
        float panX = zoomed ? clamp(followPointer(x, containerWidth, inset),
                Math.min(0, containerWidth - left() - width()), Math.max(0, -left())) : 0;
        float panY = clamp(followPointer(y, visibleHeight, inset),
                Math.min(0, visibleHeight - top() - height()), Math.max(0, -top()));
        if (panX == 0 && panY == 0) return false;
        edgePanned = true;
        pointerInset = inset;
        panBy(panX, panY);
        return true;
    }

    // Keep room for the cursor glyph when its hotspot reaches a screen edge.
    private static float followPointer(float position, float length, float inset) {
        float margin = Math.min(inset, length / 2);
        return clamp(position, margin, length - margin) - position;
    }

    // Continuing outward at the vertical image edge can also pan the image at 1x.
    private static float pointerOverflow(float position, float delta, float low, float high) {
        if (delta > 0) return Math.min(delta, Math.max(0, position + delta - high));
        if (delta < 0) return Math.max(delta, Math.min(0, position + delta - low));
        return 0;
    }

    void finishGesture() {
        // Ordinary pointer gestures at 1x retain edge panning. Only a zoom
        // snapping back to its minimum restores the complete centered image.
        if (scale > 1 && !isZoomed()) resetTransform();
        if (!Float.isNaN(pinchLift)) {
            pinchLift = Float.NaN;
            keyboardAnchorY = lastInputY;
        }
    }

    private void resetTransform() { scale = 1; offsetX = offsetY = 0; edgePanned = false; }
    void reset() {
        lastInputY = keyboardAnchorY = pinchLift = Float.NaN;
        clearMouseBarAdjustment();
        resetTransform();
    }

    void constrainOffset() {
        float maximumX = baseWidth * (scale - 1) / 2;
        if (edgePanned && isZoomed()) maximumX += pointerInset;
        float minimumY = -baseHeight * (scale - 1) / 2;
        float maximumY = -minimumY;
        if (edgePanned) {
            // Reserve 20% of the unobscured height regardless of zoom. If the
            // whole image is shorter than that, keep its full height visible.
            int availableHeight = Float.isNaN(keyboardAnchorY) ? Math.max(0, containerHeight - keyboardInset) : containerHeight;
            float visibleHeight = Math.min(height(), availableHeight * MINIMUM_VISIBLE_HEIGHT_FRACTION);
            float centerY = baseTop + baseHeight / 2f;
            minimumY = visibleHeight - centerY - height() / 2;
            maximumY = availableHeight - visibleHeight - centerY + height() / 2;
        }
        offsetX = clamp(offsetX, -maximumX, maximumX);
        offsetY = clamp(offsetY, minimumY, maximumY);
    }

    private static float clamp(float value, float minimum, float maximum) {
        return Math.max(minimum, Math.min(maximum, value));
    }
}
