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
    private float scale = 1, offsetX, offsetY;
    private boolean freelyPanned;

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
    int fittedRight() { return baseLeft + baseWidth; }
    int fittedBottom() { return baseTop + baseHeight; }
    float scale() { return scale; }
    float offsetX() { return offsetX; }
    float offsetY() { return offsetY + keyboardMouseOffset - keyboardLift(); }
    float width() { return baseWidth * scale; }
    float height() { return baseHeight * scale; }
    float left() { return baseLeft + baseWidth * (1 - scale) / 2 + offsetX(); }
    private float basePictureTop() { return baseTop + baseHeight * (1 - scale) / 2 + offsetY; }
    float top() { return basePictureTop() + keyboardMouseOffset - keyboardLift(); }
    boolean isZoomed() { return scale > 1.001f; }
    boolean canManuallyPan() { return isZoomed() || keyboardInset > 0 && fittedBottom() > visibleHeight(); }
    int visibleHeight() { return Math.max(0, containerHeight - keyboardInset); }
    private boolean canPanForPointer() { return isZoomed() && !fixedPicture; }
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
        if (originalY < keyboardTop) return 0;
        return Math.max(0, originalY - Math.max(0, keyboardTop - keyboardMargin));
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

    // Pan the zoomed desktop just enough to keep the virtual pointer visible.
    void fitMouseBar(float x, float y, float maxX, float maxY) {
        if (!canPanForPointer()) return;
        float startY = basePictureTop() - keyboardLift();
        float px = left() + x * width(), py = startY + y * height();
        offsetX += boundedPan(clamp(px, 0, maxX) - px, left(), width(), containerWidth);
        float adjustment = boundedPan(clamp(py, 0, maxY) - py, startY, height(), containerHeight);
        if (keyboardInset > 0) keyboardMouseOffset = adjustment;
        else offsetY += adjustment;
    }

    void panDesktop(float dx, float dy, float tipX, float tipY) {
        float moveX = clamp(dx, Math.min(0, tipX - left() - width()), Math.max(0, tipX - left()));
        float moveY = clamp(dy, Math.min(0, tipY - top() - height()), Math.max(0, tipY - top()));
        if (moveX == 0 && moveY == 0) return;
        freelyPanned = true;
        panBy(moveX, moveY);
    }

    boolean endFixedPointerPan() {
        if (!freelyPanned) return false;
        resetPan();
        return true;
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
            if (isZoomed() && visibleOffset != offsetY) edgePanned = true;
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

    // A keyboard may cover half of an unzoomed desktop. Lift only the picture,
    // leaving the cursor in host coordinates, and undo the lift on IME dismissal.
    void revealTypingPointer(float normalizedY) {
        if (fixedPicture
                || keyboardInset <= 0
                || visibleHeight() <= 0
                || height() <= 0
                || !Float.isFinite(normalizedY)) return;
        float y = top() + normalizedY * height();
        float visible = visibleHeight();
        float margin = Math.min(visible / 3, keyboardMargin);
        keyboardMouseOffset += clamp(y, margin, visible - margin) - y;
    }

    void panForPointer(float nextX, float nextY, float inset) {
        if (!canPanForPointer() || baseHeight == 0) return;
        int visibleHeight = visibleHeight();
        if (visibleHeight == 0) return;
        panTowardPointer(left() + nextX * width(), top() + nextY * height(), visibleHeight, inset);
    }

    boolean panForAbsolutePointer(float x, float y, float inset) {
        int visibleHeight = containerHeight - keyboardInset;
        if (!canPanForPointer() || x < 0 || x >= containerWidth
                || y < 0 || y >= visibleHeight || !contains(x, y)) return false;
        return panTowardPointer(x, y, visibleHeight, inset);
    }

    private boolean panTowardPointer(float x, float y, int visibleHeight, float inset) {
        float panX = boundedPan(followPointer(x, containerWidth, inset), left(), width(), containerWidth);
        float panY = boundedPan(followPointer(y, visibleHeight, inset), top(), height(), containerHeight);
        if (panX == 0 && panY == 0) return false;
        panBy(panX, panY);
        return true;
    }

    // Keep room for the cursor glyph when its hotspot reaches a screen edge.
    private static float followPointer(float position, float length, float inset) {
        float margin = Math.min(inset, length / 2);
        return clamp(position, margin, length - margin) - position;
    }

    // Move only as far as the image extends beyond that side of the video surface.
    private static float boundedPan(float delta, float start, float size, float surfaceSize) {
        return clamp(delta, Math.min(0, surfaceSize - (start + size)), Math.max(0, -start));
    }

    void finishGesture() {
        if (scale > 1 && !isZoomed()) resetTransform();
        if (!Float.isNaN(pinchLift)) {
            pinchLift = Float.NaN;
            keyboardAnchorY = lastInputY;
        }
    }

    void resetTransform() {
        scale = 1;
        resetPan();
    }

    private void resetPan() {
        offsetX = offsetY = 0;
        edgePanned = freelyPanned = false;
        clearMouseBarAdjustment();
    }
    void reset() {
        lastInputY = keyboardAnchorY = pinchLift = Float.NaN;
        resetTransform();
    }

    void constrainOffset() {
        if (freelyPanned) {
            float limitX = (containerWidth + width()) / 2 - 1;
            float limitY = (containerHeight + height()) / 2 - 1;
            offsetX = clamp(offsetX, -limitX, limitX);
            offsetY = clamp(offsetY, -limitY, limitY);
            return;
        }
        float maximumX = baseWidth * (scale - 1) / 2;
        float minimumY = -baseHeight * (scale - 1) / 2;
        float maximumY = -minimumY;
        if (!isZoomed() && keyboardInset > 0) {
            minimumY = Math.min(0, visibleHeight() - fittedBottom());
            maximumY = 0;
        } else if (edgePanned) {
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
