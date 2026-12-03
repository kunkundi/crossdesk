package cn.crossdesk.mobile;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.Bitmap;
import android.graphics.Rect;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.view.PixelCopy;
import android.view.GestureDetector;
import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.PointerIcon;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewConfiguration;
import android.widget.FrameLayout;

@android.annotation.SuppressLint("ViewConstructor") // Constructed only with a live session, never from XML.
final class RemoteVideoView extends FrameLayout implements SurfaceHolder.Callback {
    private final SurfaceView video;
    private int preferredFrameRate;
    private final Cursor cursor;
    private final NativeSession session;
    final RemoteMouseInput mouseInput;
    private final CapturedMouse capturedMouse;
    private final CapturedTouchpad capturedTouchpad;
    private boolean captureRequested, captureActive, touchInProgress;
    Runnable captureAvailabilityChanged;
    java.util.function.IntConsumer videoBottomChanged;
    Runnable remoteFocusChanged;
    private VirtualMouseBar virtualMouse;
    private float virtualX = Float.NaN, virtualY, barMaxX, barMaxY;
    private boolean showHardwareCursor;

    private final GestureDetector gestures;
    private final int dragSlop;
    private final float pinchSlop;
    private final RemoteViewport viewport = new RemoteViewport();
    private final RemoteViewport pictureInPictureViewport = new RemoteViewport();
    private boolean pictureInPicture;
    private int frameWidth = 16, frameHeight = 9;
    private float x = .5f, y = .5f, scrollY;
    private boolean dragging, twoFinger, relative, pinching, viewportPanActive;
    private float lastX,lastY,twoFingerX,twoFingerY;
    private float pinchSpan;
    private long touchRevision;
    private boolean suppressPointerGesture;
    private static final int NO_MOUSE = Integer.MIN_VALUE;
    private int hardwareDragDevice = NO_MOUSE;
    private enum TrackpadPress { NONE, PENDING, DRAGGING }
    private TrackpadPress trackpadPress = TrackpadPress.NONE;
    private float trackpadDownX, trackpadDownY;
    private int buttonsMissingFromState;
    private float wheelX, wheelY;
    private boolean gameMode, nativeTouch;
    private final java.util.Set<Integer> contacts = new java.util.HashSet<>();

    void positionMouseBar(VirtualMouseBar bar, float maxX, float maxY) {
        if (bar == null && virtualMouse == null) return;
        virtualMouse = bar;
        barMaxX = Math.max(0, maxX);
        barMaxY = Math.max(0, maxY);
        if (bar == null) viewport.constrainOffset();
        applyViewport();
    }

    private void aimMouseBar() {
        if (virtualMouse != null && !Float.isNaN(virtualX)) {
            showHardwareCursor = false;
            if (x != virtualX || y != virtualY) mouseInput.move(virtualX, virtualY);
            cursor.invalidate();
        }
    }

    void moveMouseBar(float dx, float dy) {
        if (virtualMouse == null || viewport.width() <= 0 || viewport.height() <= 0) return;
        virtualX = Math.max(0, Math.min(1, virtualX + dx / viewport.width()));
        virtualY = Math.max(0, Math.min(1, virtualY + dy / viewport.height()));
        applyViewport();
        aimMouseBar();
    }

    boolean nativeTouchEnabled() { return nativeTouch; }
    void setNativeTouch(boolean enabled) {
        boolean active = enabled && session.supportsNativeTouch();
        if (active == nativeTouch) return;
        releaseMouse();
        nativeTouch = active;
        showHardwareCursor = false;
        cursor.invalidate();
    }
    private void cancelContacts() {
        if (contacts.isEmpty()) return;
        contacts.clear();
        session.touch(new float[0]);
    }
    private void nativeTouch(MotionEvent event) {
        int action = event.getActionMasked();
        if (action == MotionEvent.ACTION_CANCEL) { cancelContacts(); return; }
        float[] frame = new float[4 * Math.min(event.getPointerCount(), 10)];
        int size = 0;
        for (int i = 0; i < event.getPointerCount(); i++) {
            if (event.getToolType(i) != MotionEvent.TOOL_TYPE_FINGER) continue;
            int id = event.getPointerId(i);
            float px = event.getX(i), py = event.getY(i);
            int phase = 1;
            if (action != MotionEvent.ACTION_MOVE) {
                if (i != event.getActionIndex()) continue;
                if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_POINTER_DOWN) {
                    if (!viewport.contains(px, py) || contacts.size() >= 10 || !contacts.add(id)) continue;
                    if (contacts.size() == 1 && remoteFocusChanged != null) remoteFocusChanged.run();
                    phase = 0;
                } else if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_POINTER_UP) {
                    phase = 2;
                } else continue;
            }
            if (!contacts.contains(id)) continue;
            frame[size++] = id;
            frame[size++] = phase;
            frame[size++] = viewport.normalizedX(px);
            frame[size++] = viewport.normalizedY(py);
            if (phase == 2) contacts.remove(id);
        }
        if (size > 0) session.touch(size == frame.length ? frame : java.util.Arrays.copyOf(frame, size));
    }
    void refreshCursorVisibility() {
        boolean hide = pictureInPicture || (gameMode && session.supportsRelativeMouse());
        cursor.setVisibility(hide ? GONE : VISIBLE);
    }
    void setGameMode(boolean active) {
        releaseMouse();
        gameMode = active;
        refreshCursorVisibility();
    }
    void setRelative(boolean value) { releaseMouse(); relative=value; }
    void setFixedPicture(boolean value) { viewport.setFixedPicture(value); }
    void setPictureInPicture(boolean value) {
        if(pictureInPicture==value)return;
        releaseMouse();pictureInPicture=value;refreshCursorVisibility();fit();
    }
    Rect pictureInPictureBounds() {
        Rect bounds=new Rect();video.getGlobalVisibleRect(bounds);return bounds;
    }
    void releaseMouse() {
        stopImmersiveMouse();
        clearHardwarePress();
        wheelX = wheelY = 0;
        cancelContacts();
        mouseInput.releaseAll();
        dragging = false;
        touchInProgress = false;
        suppressPointerGesture = true;
    }

    private final Runnable captureTimeout = this::stopIfCaptureFailed;

    private void stopIfCaptureFailed() {
        if (captureRequested && !cursor.hasPointerCapture()) stopImmersiveMouse();
    }

    boolean isUsingPointerCapture() { return captureRequested; }

    void setImmersiveMouse(boolean enabled) {
        if (!enabled) {
            stopImmersiveMouse();
            return;
        }
        if (captureRequested || touchInProgress || gameMode || pictureInPicture ||
                !hasWindowFocus() || !isShown() || !video.getHolder().getSurface().isValid()) return;
        cursor.setFocusableInTouchMode(true);
        if (!cursor.requestFocus()) {
            cursor.setFocusable(false);
            return;
        }
        mouseInput.hardwareButtons(0);
        clearHardwarePress();
        wheelX = wheelY = 0;
        captureRequested = true;
        cursor.requestPointerCapture();
        cursor.postDelayed(captureTimeout, 700);
    }

    private void stopImmersiveMouse() {
        if (!captureRequested) return;
        captureRequested = false;
        captureActive = false;
        cursor.removeCallbacks(captureTimeout);
        session.finishPointerMoves();
        capturedMouse.reset();
        capturedTouchpad.reset();
        cursor.releasePointerCapture();
        cursor.setPointerIcon(null);
        cursor.setFocusable(false);
        cursor.invalidate();
    }
    private boolean suppressPointerGesture() {
        return suppressPointerGesture || mouseInput.hasVirtualButton() || touchRevision != mouseInput.revision();
    }
    RemoteVideoView(Context context, NativeSession session) {
        super(context); this.session = session;
        mouseInput = new RemoteMouseInput(this::sendMouse);
        capturedMouse = new CapturedMouse(this::moveCapturedPointer, mouseInput);
        capturedTouchpad = new CapturedTouchpad(this::moveCapturedPointer, mouseInput,
                ViewConfiguration.get(context).getScaledTouchSlop() / getResources().getDisplayMetrics().density);
        mouseInput.relativeMotion = this::moveRelative;
        setBackgroundColor(Color.BLACK);
        video = new SurfaceView(context); video.getHolder().addCallback(this);
        addView(video, new LayoutParams(1, 1, android.view.Gravity.CENTER));
        mouseInput.aimVirtualPointer = this::aimMouseBar;
        cursor = new Cursor(context);
        // Keep input in container coordinates so transforms never move its hit area.
        addView(cursor, new LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT));
        gestures = new GestureDetector(context, new GestureDetector.SimpleOnGestureListener() {
            @Override public boolean onDown(MotionEvent e) {
                // Moving the bar can pan the video. Resolve an absolute tap once,
                // when the detector distinguishes it from a drag or long press.
                if (!relative && virtualMouse != null && !mouseInput.hasVirtualButton()) {
                    return viewport.contains(e.getX(), e.getY());
                }
                return point(e);
            }
            @Override public boolean onSingleTapUp(MotionEvent e) {
                if (!twoFinger && !suppressPointerGesture() && point(e)) cursor.performClick(); return true;
            }
            @Override public void onLongPress(MotionEvent e) { if (!twoFinger && !dragging && !suppressPointerGesture() && point(e)) click(3, 4); }
            @Override public boolean onScroll(MotionEvent first, MotionEvent current, float dx, float dy) {
                if (twoFinger) return true;
                if (!usesRelativeMotion(current) && !dragging && !suppressPointerGesture()) {
                    if (!point(first)) return true;
                    mouseInput.gestureLeft(true); dragging = true;
                }
                point(current);
                return true;
            }
        });
        // Let the remote desktop detect double-clicks; the default listener consumes the second tap.
        gestures.setOnDoubleTapListener(null);
        // Detect a change in finger spacing even when the fingers start close together.
        dragSlop = ViewConfiguration.get(context).getScaledTouchSlop();
        pinchSlop = dragSlop * .5f;
        cursor.setOnGenericMotionListener((v, event) -> {
            if (isMouse(event)) return captureActive || hardwareMouse(event);
            if (!point(event)) return true;
            if (event.getActionMasked() == MotionEvent.ACTION_SCROLL) {
                float delta = event.getAxisValue(MotionEvent.AXIS_VSCROLL);
                if (delta != 0) session.pointer(x, y, 7, delta > 0 ? 1 : -1);
            }
            return true;
        });
        setContentDescription(L10n.tr("远程桌面：轻触点击，拖动移动，长按右键，双指捏合缩放，放大后双指拖动画面，原始比例下双指上下滑动滚动"));
    }
    void videoSize(int width, int height) {
        if (width <= 0 || height <= 0) return;
        frameWidth = width; frameHeight = height; fit();
    }
    void resetViewport() { releaseMouse(); viewport.reset(); applyViewport(); }
    void setKeyboardInset(int inset) {
        if (viewport.setKeyboardInset(inset)) applyViewport();
    }
    static Rect previewCrop(int width,int height){
        int w=width,h=height;
        if((long)width*RemotePreviewStore.HEIGHT>(long)height*RemotePreviewStore.WIDTH)w=Math.max(1,height*RemotePreviewStore.WIDTH/RemotePreviewStore.HEIGHT);
        else h=Math.max(1,width*RemotePreviewStore.HEIGHT/RemotePreviewStore.WIDTH);
        return new Rect((width-w)/2,(height-h)/2,(width+w)/2,(height+h)/2);
    }
    void capturePreview(java.util.function.Consumer<Bitmap> completion){
        // Copy only the decoded-video Surface, excluding cursor, controls, keyboard and black margins.
        if(!isAttachedToWindow()||!video.getHolder().getSurface().isValid()){completion.accept(null);return;}
        Bitmap image=Bitmap.createBitmap(RemotePreviewStore.WIDTH,RemotePreviewStore.HEIGHT,Bitmap.Config.ARGB_8888);
        try{
            PixelCopy.request(video.getHolder().getSurface(),previewCrop(frameWidth,frameHeight),image,result->{
                if(result==PixelCopy.SUCCESS)completion.accept(image);else{image.recycle();completion.accept(null);}
            },new Handler(Looper.getMainLooper()));
        }catch(IllegalArgumentException error){image.recycle();completion.accept(null);}
    }
    private void fit() {
        if (getWidth() == 0 || getHeight() == 0) return;
        RemoteViewport active=pictureInPicture?pictureInPictureViewport:viewport;
        active.fit(getWidth(), getHeight(), frameWidth, frameHeight);
        video.setLayoutParams(new LayoutParams(active.baseWidth(),active.baseHeight(),android.view.Gravity.CENTER));
        applyViewport();
    }
    private void applyViewport() {
        // Transform the existing Surface without enlarging its decoder buffers.
        RemoteViewport active=pictureInPicture?pictureInPictureViewport:viewport;
        if (virtualMouse != null && !pictureInPicture && active.width() > 0) {
            float lift = virtualMouse.pointerLift;
            float tipMaxY = Math.max(0, barMaxY - lift);
            if (Float.isNaN(virtualX)) {
                float density = getResources().getDisplayMetrics().density;
                virtualX = active.normalizedX(barMaxX - 8 * density);
                virtualY = active.normalizedY(tipMaxY - 16 * density);
            }
            if (!active.fixedPicture()) active.fitMouseBar(virtualX, virtualY, barMaxX, tipMaxY);
            float barX = active.left() + virtualX * active.width();
            float tipY = active.top() + virtualY * active.height();
            float barY = tipY + lift;
            if (active.fixedPicture()) {
                // Dock the keys above the pointer when they no longer fit below it.
                // Only the bar is constrained. The remote hotspot can reach every pixel.
                float above = tipY - lift - virtualMouse.getLayoutParams().height;
                if (barY > barMaxY && above >= 0) barY = above;
                barX = Math.max(0, Math.min(barMaxX, barX));
                barY = Math.max(0, Math.min(barMaxY, barY));
            }
            virtualMouse.setTranslationX(barX);
            virtualMouse.setTranslationY(barY);
        }
        video.setScaleX(active.scale()); video.setScaleY(active.scale());
        video.setTranslationX(active.offsetX()); video.setTranslationY(active.offsetY());
        mouseInput.viewportWidth = active.width(); mouseInput.viewportHeight = active.height();
        if (captureActive && !touchInProgress) moveCapturedPointer(0, 0);
        if (videoBottomChanged != null) videoBottomChanged.accept(Math.round(active.top() + active.height()));
        cursor.invalidate();
    }
    private void sendMouse(float x, float y, int flag, int wheel) {
        this.x = x; this.y = y;
        if((flag==1||flag==3||flag==5)&&remoteFocusChanged!=null)remoteFocusChanged.run();
        if (captureActive && flag == 0) session.pointerLatest(x, y);
        else session.pointer(x,y,flag,wheel);
        cursor.postInvalidateOnAnimation();
    }
    @Override protected void onSizeChanged(int w,int h,int oldw,int oldh) {
        cancelContacts();
        post(this::fit);
    }
    private void moveRelative(float dx, float dy) {
        if (pictureInPicture || viewport.width() <= 0 || viewport.height() <= 0) return;
        if (!Float.isFinite(dx) || !Float.isFinite(dy) || (dx == 0 && dy == 0)) return;
        if (virtualMouse != null) { moveMouseBar(dx, dy); return; }
        if (captureActive) { moveCapturedPointer(dx, dy, 1); return; }
        float nextX = Math.max(0, Math.min(1, x + dx / viewport.width()));
        float nextY = Math.max(0, Math.min(1, y + dy / viewport.height()));
        viewport.panForPointer(nextX, nextY, y, dy, 18 * getResources().getDisplayMetrics().density);
        applyViewport();
        mouseInput.move(nextX, nextY);
    }
    private boolean usesRelativeMotion(MotionEvent event) {
        return relative && !isMouse(event);
    }
    private void moveCapturedPointer(float dx, float dy) {
        moveCapturedPointer(dx, dy, getResources().getDisplayMetrics().density);
    }
    private void moveCapturedPointer(float dx, float dy, float scale) {
        if (!viewport.hasVisibleArea()) return;
        float nextX = viewport.capturedPointerX(x, dx * scale);
        float nextY = viewport.capturedPointerY(y, dy * scale);
        if (nextX != x || nextY != y) mouseInput.move(nextX, nextY);
    }
    private boolean point(MotionEvent e) {
        if (gameMode) return false;
        boolean hardware = isMouse(e);
        boolean touchpad = usesRelativeMotion(e) || (!hardware && mouseInput.hasVirtualButton());
        float px=e.getX(),py=e.getY();
        if (!touchpad && !viewport.contains(px,py)) return false;
        showHardwareCursor = hardware;
        if(touchpad){
            if(e.getActionMasked()==MotionEvent.ACTION_MOVE){
                moveRelative(px-lastX,py-lastY);
                lastX=px;lastY=py;
                return true;
            }
        }else{
            int action = e.getActionMasked();
            if (!captureActive && (action == MotionEvent.ACTION_MOVE || action == MotionEvent.ACTION_HOVER_MOVE) &&
                    (px != lastX || py != lastY) &&
                    viewport.panForAbsolutePointer(px, py, 18 * getResources().getDisplayMetrics().density)) {
                applyViewport();
            }
            float targetX = viewport.normalizedX(px);
            float targetY = viewport.normalizedY(py);
            if (virtualMouse != null && !hardware) {
                virtualX = targetX;
                virtualY = targetY;
                applyViewport();
            } else {
                x = targetX;
                y = targetY;
            }
        }
        lastX=px;lastY=py;
        if (virtualMouse != null && !hardware) { aimMouseBar(); return true; }
        mouseInput.move(x,y); cursor.invalidate();
        return true;
    }
    private void click(int down, int up) { mouseInput.click(down,up); }
    private boolean isMouse(MotionEvent event) {
        return event.getToolType(0) == MotionEvent.TOOL_TYPE_MOUSE ||
            event.isFromSource(android.view.InputDevice.SOURCE_MOUSE);
    }

    void inputDeviceRemoved(int id) {
        capturedMouse.releaseDevice(id);
        capturedTouchpad.releaseDevice(id);
        if (hardwareDragDevice == id) {
            mouseInput.hardwareButtons(0);
            clearHardwarePress();
        }
    }

    private void clearHardwarePress() {
        hardwareDragDevice = NO_MOUSE;
        trackpadPress = TrackpadPress.NONE;
        buttonsMissingFromState = 0;
    }

    private void pressTrackpadPrimary() {
        float startX = viewport.normalizedX(trackpadDownX);
        float startY = viewport.normalizedY(trackpadDownY);
        if (x != startX || y != startY) mouseInput.move(startX, startY);
        mouseInput.hardwareButtons(MotionEvent.BUTTON_PRIMARY);
    }

    private boolean hardwareMouse(MotionEvent event) {
        if (pictureInPicture || gameMode || !hasWindowFocus()) return false;
        int action = event.getActionMasked();
        int device = event.getDeviceId();
        if (action == MotionEvent.ACTION_CANCEL || action == MotionEvent.ACTION_UP) {
            if (hardwareDragDevice == device) {
                if (action == MotionEvent.ACTION_UP) {
                    if (trackpadPress == TrackpadPress.PENDING) pressTrackpadPrimary();
                    point(event);
                }
                mouseInput.hardwareButtons(0);
                clearHardwarePress();
            }
            return true;
        }
        if (action == MotionEvent.ACTION_MOVE && hardwareDragDevice == device &&
                trackpadPress != TrackpadPress.NONE && event.getButtonState() == 0) {
            if (trackpadPress == TrackpadPress.PENDING) {
                if (Math.hypot(event.getX() - trackpadDownX, event.getY() - trackpadDownY) <= dragSlop) return true;
                pressTrackpadPrimary();
                trackpadPress = TrackpadPress.DRAGGING;
            }
            point(event);
            return true;
        }
        boolean inside = point(event);
        if (action == MotionEvent.ACTION_SCROLL && inside) {
            wheelX += event.getAxisValue(MotionEvent.AXIS_HSCROLL);
            wheelY += event.getAxisValue(MotionEvent.AXIS_VSCROLL);
            int dx = (int) wheelX, dy = (int) wheelY;
            mouseInput.hardwareScroll(dx, dy);
            wheelX -= dx;
            wheelY -= dy;
        } else if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_BUTTON_PRESS ||
                   action == MotionEvent.ACTION_MOVE || action == MotionEvent.ACTION_BUTTON_RELEASE) {
            if (inside && (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_BUTTON_PRESS)) {
                if (hardwareDragDevice != device) {
                    mouseInput.hardwareButtons(0);
                    clearHardwarePress();
                }
                hardwareDragDevice = device;
                // A buttonless DOWN can precede either a tap or an explicit secondary press.
                if (action == MotionEvent.ACTION_DOWN && event.getButtonState() == 0) {
                    trackpadDownX = event.getX();
                    trackpadDownY = event.getY();
                    trackpadPress = TrackpadPress.PENDING;
                    return true;
                }
            }
            if (hardwareDragDevice == device) {
                trackpadPress = TrackpadPress.NONE;
                int buttons = event.getButtonState();
                if (action == MotionEvent.ACTION_BUTTON_PRESS) {
                    buttonsMissingFromState |= event.getActionButton() & ~buttons;
                } else if (action == MotionEvent.ACTION_BUTTON_RELEASE) {
                    buttonsMissingFromState &= ~event.getActionButton();
                    buttons &= ~event.getActionButton();
                }
                buttons |= buttonsMissingFromState;
                buttons &= MotionEvent.BUTTON_PRIMARY | MotionEvent.BUTTON_SECONDARY | MotionEvent.BUTTON_TERTIARY;
                mouseInput.hardwareButtons(buttons);
                if (buttons == 0) clearHardwarePress();
            }
        }
        return true;
    }
    private boolean touch(MotionEvent e) {
        if (isMouse(e)) return captureActive || hardwareMouse(e);
        int action = e.getActionMasked();
        if (action == MotionEvent.ACTION_DOWN) touchInProgress = true;
        if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL) {
            touchInProgress = false;
            if (captureAvailabilityChanged != null) cursor.post(captureAvailabilityChanged);
        }
        if (!pictureInPicture && !gameMode && nativeTouchEnabled() && session.supportsNativeTouch()
                && e.getToolType(0) == MotionEvent.TOOL_TYPE_FINGER) {
            if (showHardwareCursor) {
                showHardwareCursor = false;
                cursor.invalidate();
            }
            nativeTouch(e);
            return true;
        }
        if (action == MotionEvent.ACTION_DOWN) {
            twoFinger = pinching = viewportPanActive = false;
            touchRevision = mouseInput.revision();
            suppressPointerGesture = mouseInput.hasVirtualButton();
        }
        if (action == MotionEvent.ACTION_POINTER_DOWN) {
            if (dragging) { mouseInput.gestureLeft(false); dragging = false; }
            twoFinger = true;
            MotionEvent cancel = MotionEvent.obtain(e); cancel.setAction(MotionEvent.ACTION_CANCEL);
            gestures.onTouchEvent(cancel); cancel.recycle();
        }
        if (twoFinger && e.getPointerCount() >= 2 && (action == MotionEvent.ACTION_MOVE ||
                action == MotionEvent.ACTION_POINTER_DOWN || action == MotionEvent.ACTION_POINTER_UP)) {
            updateTwoFingers(e);
        } else if (!twoFinger) {
            gestures.onTouchEvent(e);
        }
        if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL) {
            if (dragging) mouseInput.gestureLeft(false);
            dragging = false;
            viewport.finishGesture(); applyViewport();
            viewportPanActive = false;
        }
        return true;
    }
    private void updateTwoFingers(MotionEvent event) {
        int action = event.getActionMasked();
        int lifted = action == MotionEvent.ACTION_POINTER_UP ? event.getActionIndex() : -1;
        int count = event.getPointerCount() - (lifted >= 0 ? 1 : 0);
        float focusX = 0, focusY = 0;
        for (int i = 0; i < event.getPointerCount(); i++) {
            if (i == lifted) continue;
            focusX += event.getX(i);
            focusY += event.getY(i);
        }
        focusX /= count;
        focusY /= count;
        float radiusSum = 0;
        for (int i = 0; i < event.getPointerCount(); i++) {
            if (i == lifted) continue;
            radiusSum += (float) Math.hypot(event.getX(i) - focusX, event.getY(i) - focusY);
        }
        float span = Math.max(pinchSlop, 2 * radiusSum / count);
        boolean canMoveViewport = !mouseInput.hasVirtualButton() && viewport.width() > 0;
        if (action == MotionEvent.ACTION_MOVE && canMoveViewport) {
            moveTwoFingers(focusX, focusY, span);
        } else {
            // A change of contacts establishes a new baseline without moving the image.
            pinchSpan = span;
            pinching = pinching && count >= 2 && canMoveViewport;
            viewportPanActive = viewport.isZoomed() && viewport.contains(focusX, focusY);
            scrollY = focusY;
        }
        twoFingerX = focusX;
        twoFingerY = focusY;
    }
    private void moveTwoFingers(float focusX, float focusY, float span) {
        // Accumulate small span changes until the pinch threshold is crossed.
        if (Math.abs(span - pinchSpan) >= pinchSlop) pinching = true;
        float tipX = viewport.left() + virtualX * viewport.width();
        float tipY = viewport.top() + virtualY * viewport.height();
        if (pinching) {
            viewport.zoomBy(span / pinchSpan, twoFingerX, twoFingerY);
            pinchSpan = span;
        }
        if (pinching || viewport.isZoomed()) {
            // Pinches can start in the letterbox. A pan alone starts over the image.
            if (pinching || viewportPanActive || viewport.contains(focusX, focusY)) {
                viewportPanActive = true;
                viewport.panBy(focusX - twoFingerX, focusY - twoFingerY);
                if (virtualMouse != null) {
                    virtualX = viewport.normalizedX(tipX);
                    virtualY = viewport.normalizedY(tipY);
                }
                applyViewport();
            }
        } else if (viewport.contains(focusX, focusY)) {
            float delta = focusY - scrollY;
            if (Math.abs(delta) > 16 * getResources().getDisplayMetrics().density) {
                session.pointer(x, y, 7, delta > 0 ? 1 : -1);
                scrollY = focusY;
            }
        }
    }
    @Override public boolean performClick() { super.performClick(); return true; }
    void setStreamFrameRate(int fps) {
        int preferred = fps > 60 ? fps : 0;
        if (preferred == preferredFrameRate) return;
        preferredFrameRate = preferred;
        applySurfaceFrameRate(video.getHolder().getSurface());
    }
    private void applySurfaceFrameRate(Surface surface) {
        if (Build.VERSION.SDK_INT >= 30 && surface.isValid())
            surface.setFrameRate(preferredFrameRate, Surface.FRAME_RATE_COMPATIBILITY_DEFAULT);
    }
    @Override public void surfaceCreated(SurfaceHolder holder) {
        Surface surface = holder.getSurface();
        if (preferredFrameRate != 0) applySurfaceFrameRate(surface);
        session.surface(surface);
        if (captureAvailabilityChanged != null) cursor.post(captureAvailabilityChanged);
    }
    @Override public void surfaceChanged(SurfaceHolder holder,int format,int width,int height) { }
    @Override public void surfaceDestroyed(SurfaceHolder holder) { releaseMouse(); session.surface(null); }
    @Override protected void onDetachedFromWindow() { releaseMouse(); super.onDetachedFromWindow(); }
    private final class Cursor extends View {
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Path arrow = new Path();
        private final float arrowWidth = 12, arrowHeight = 15;
        Cursor(Context context) {
            super(context); setClickable(true); setContentDescription(L10n.tr("远程桌面触控区域"));
            // Match the iOS RemoteCursorArrowShape in density-independent units.
            arrow.moveTo(arrowWidth*.08f,arrowHeight*.04f);
            arrow.lineTo(arrowWidth*.08f,arrowHeight*.78f);
            arrow.lineTo(arrowWidth*.34f,arrowHeight*.60f);
            arrow.lineTo(arrowWidth*.55f,arrowHeight*.94f);
            arrow.lineTo(arrowWidth*.73f,arrowHeight*.84f);
            arrow.lineTo(arrowWidth*.52f,arrowHeight*.51f);
            arrow.lineTo(arrowWidth*.88f,arrowHeight*.49f);
            arrow.close();
        }
        // GestureDetector calls performClick only after resolving tap vs drag/long press.
        @android.annotation.SuppressLint("ClickableViewAccessibility")
        @Override public boolean onTouchEvent(MotionEvent event) { return touch(event); }
        @Override public boolean onCapturedPointerEvent(MotionEvent event) {
            if (!captureActive) return true;
            if (!showHardwareCursor) {
                showHardwareCursor = true;
                invalidate();
            }
            if (event.isFromSource(InputDevice.SOURCE_TOUCHPAD)) {
                capturedTouchpad.handle(event, capturedMouse);
            } else if (event.isFromSource(InputDevice.SOURCE_MOUSE_RELATIVE)) {
                capturedMouse.handle(event);
            }
            return true;
        }
        @Override public void onPointerCaptureChange(boolean captured) {
            super.onPointerCaptureChange(captured);
            if (captured) {
                if (!captureRequested) {
                    releasePointerCapture();
                } else {
                    removeCallbacks(captureTimeout);
                    captureActive = true;
                    setPointerIcon(PointerIcon.getSystemIcon(getContext(), PointerIcon.TYPE_NULL));
                    showHardwareCursor = true;
                    moveCapturedPointer(0, 0);
                    invalidate();
                }
            } else if (captureActive) stopImmersiveMouse();
        }
        @Override public boolean performClick() { super.performClick(); aimMouseBar(); click(1, 2); return true; }
        @Override protected void onDraw(Canvas canvas) {
            if (nativeTouch && !gameMode && !showHardwareCursor) return;
            if (!captureActive && virtualMouse != null && !Float.isNaN(virtualX)) {
                virtualMouse.drawPointer(canvas, viewport.left() + virtualX * viewport.width(),
                    viewport.top() + virtualY * viewport.height());
                if (!showHardwareCursor) return;
            }
            int saved=canvas.save();
            canvas.translate(viewport.left()+x*viewport.width(),viewport.top()+y*viewport.height());
            float density=getResources().getDisplayMetrics().density;canvas.scale(density,density);
            // Anchor the arrow tip to the same normalized coordinate sent to the desktop.
            canvas.translate(-arrowWidth*.08f,-arrowHeight*.04f);
            paint.setStyle(Paint.Style.STROKE);paint.setStrokeWidth(1.75f);paint.setColor(Color.BLACK);canvas.drawPath(arrow,paint);
            paint.setStyle(Paint.Style.FILL);paint.setColor(Color.WHITE);canvas.drawPath(arrow,paint);
            canvas.restoreToCount(saved);
        }
    }
}
