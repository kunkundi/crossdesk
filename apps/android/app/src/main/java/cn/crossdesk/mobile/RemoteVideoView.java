package cn.crossdesk.mobile;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Insets;
import android.graphics.Rect;
import android.graphics.drawable.Drawable;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.PixelCopy;
import android.view.PointerIcon;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewConfiguration;
import android.view.WindowInsets;
import android.widget.FrameLayout;
import android.widget.Toast;

import cn.crossdesk.mobile.VirtualMousePreference.Mode;

import java.util.ArrayList;
import java.util.List;

@android.annotation.SuppressLint(
        "ViewConstructor") // Constructed only with a live session, never from XML.
final class RemoteVideoView extends FrameLayout implements SurfaceHolder.Callback {
    private final SurfaceView video;
    private int preferredFrameRate;
    private final Cursor cursor;
    final MouseStyle mouseStyle;
    GamePadView mappingOverlay;

    private void repaintPointer() {
        cursor.postInvalidateOnAnimation();
        if (gameMode && mappingOverlay != null) mappingOverlay.invalidate();
    }

    interface Session {
        boolean supportsNativeTouch();
        default boolean supportsNativePen() { return false; }
        default void pen(float[] point) {}
        boolean supportsRelativeMouse();
        default RemoteMouseInput.WheelBackend wheelBackend() { return RemoteMouseInput.WheelBackend.DEFAULT; }
        void pointer(float x, float y, int flag, int wheel);
        default void releaseCompatibilityClick(float x, float y) { pointer(x, y, 2, 0); }
        default void pointerRelative(int flag, float dx, float dy, int wheel) {}
        void surface(Surface surface);
        void touch(float[] points);
        // dev 分支的查看模式由真实会话提供；测试替身未实现时按可控制处理。
        default boolean isViewOnly() { return false; }
    }
    private final Session session;
    final RemoteMouseInput mouseInput;
    java.util.function.IntConsumer videoBottomChanged;
    Runnable remoteFocusChanged;
    interface DesktopMouseControls {
        boolean allowsMouseCapture();
        void desktopCaptureChanged(boolean captured);
        boolean handleCapturedMouse(float px, float py, MotionEvent event);
    }
    DesktopMouseControls desktopControls;
    private VirtualMouseBar virtualMouse;
    private Mode mouseBarMode = Mode.MANUAL;
    private boolean invertWheel;
    private float fixedTipX, fixedTipY;
    private boolean landscapeAtFit;
    private boolean nativeTouchMovedPointer;
    private float virtualX = Float.NaN, virtualY, barMinX, barMinY, barMaxX, barMaxY;
    private float manualBarX = Float.NaN, manualBarY = Float.NaN;

    private final Handler gestureHandler = new Handler(Looper.getMainLooper());
    private static final long MIN_CLICK_MS = 32;
    private long leftDownTime;
    private Runnable pendingClickRelease;
    private final Runnable holdFinger = this::beginHeldDrag;
    private MotionEvent fingerDown;
    private boolean fingerMoved, injectedMouseStroke;
    private final int dragSlop;
    private final float fingerTapRadius;
    private float fingerDownX, fingerDownY;
    private long lastTapTime = -1;
    private float lastTapX, lastTapY;
    private final RemoteViewport viewport = new RemoteViewport();
    private final RemoteViewport pictureInPictureViewport = new RemoteViewport();
    private boolean pictureInPicture;
    private boolean immersiveSession;
    private int frameWidth = 16, frameHeight = 9;
    private int frameDisplay = -1;
    private float x = .5f, y = .5f;
    // Match the host's echo suppression while older feedback is still in flight.
    private static final long CURSOR_ECHO_MS = 300;
    private long localPointerUntil;
    private final float scrollStepPx;
    private final TwoFingerScroll scroll;
    private final TwoFingerGesture twoFingerGesture;
    private final TwoFingerTap twoFingerTap;
    // 双指轻点抬起后要按落点补一次右键，位置在第二指按下时确定。
    private float rightClickX, rightClickY;
    private boolean dragging, mouseStrokeActive, multiFinger, relative, viewportPanActive;
    private float lastX,lastY,gestureX,gestureY;
    private float pinchSpan;
    private long touchRevision;
    private boolean suppressPointerGesture;
    private static final int NO_MOUSE = Integer.MIN_VALUE;
    private int hardwarePointerDevice = NO_MOUSE;
    private int hardwareDragDevice = NO_MOUSE;
    private boolean physicalMouse;
    private enum TrackpadPress {
        NONE, PENDING, DRAGGING, FINGER_PENDING, FINGER_SCROLL, CONTACTS, SYSTEM_SWIPE, WHEEL_ONLY;

        boolean isPending() { return this == PENDING || this == FINGER_PENDING; }
    }
    private TrackpadPress trackpadPress = TrackpadPress.NONE;
    private float trackpadDownX, trackpadDownY;
    private long trackpadScrollEndTime = -1;
    private MotionEvent pendingTrackpadMove;
    private final Runnable startTrackpadDrag = this::flushTrackpadMove;
    private final TwoFingerGesture trackpadGesture;
    private final TwoFingerScroll trackpadScroll;
    private float trackpadFocusX, trackpadFocusY;
    private int buttonsMissingFromState;
    private float wheelX, wheelY;
    private final boolean huaweiHonorInput;
    private boolean hardwarePointerPositioned;
    private final SynthesizedMouseWheel synthesizedWheel;
    private boolean synthesizedWheelInside;
    private boolean gameMode, nativeTouch;
    private boolean autoCaptureDesktopMouse;
    private boolean captureOnMove = true, mouseCaptureRequested, desktopCaptureHintShown;
    private float gameDeltaX, gameDeltaY;
    // Android can ignore a request without delivering a capture change.
    private final Runnable checkMouseCapture = () -> {
        if (mouseCaptureRequested && !hasPointerCapture()) {
            // Keep ordinary absolute input working without retrying on every hover.
            captureOnMove = false;
            if (!gameMode) {
                mouseCaptureRequested = false;
                return;
            }
            releaseMouse();
            Toast.makeText(getContext(), L10n.tr("无法捕获游戏鼠标"), Toast.LENGTH_SHORT).show();
        }
    };
    private int penPointer = -1, penDevice = NO_MOUSE;
    private boolean nativePenStroke;
    // Only a quick, nearly stationary pen tip can become a mouse click.
    private static final long PEN_TAP_MS = 180;
    private final float penTapRadius;
    private final List<float[]> pendingPen = new ArrayList<>();
    private final Runnable holdPen = this::startNativePen;
    private long penTapDeadline;
    private float penDownX, penDownY;
    private final java.util.Set<Integer> contacts = new java.util.HashSet<>();

    void positionMouseBar(VirtualMouseBar bar, float maxX, float maxY) {
        positionMouseBar(bar, 0, 0, maxX, maxY);
    }

    void positionMouseBar(VirtualMouseBar bar, float minX, float minY, float maxX, float maxY) {
        if (bar == null && virtualMouse == null) return;
        boolean visibilityChanged = bar != virtualMouse;
        maxX = Math.max(minX, maxX);
        maxY = Math.max(minY, maxY);
        if (visibilityChanged || minX != barMinX || minY != barMinY || maxX != barMaxX || maxY != barMaxY)
            twoFingerTap.cancel();
        barMinX = minX;
        barMinY = minY;
        virtualMouse = bar;
        if (visibilityChanged) refreshCursorVisibility();
        if (bar != null) bar.setPinned(mouseBarMode == Mode.PINNED);
        barMaxX = maxX;
        barMaxY = maxY;
        if (bar == null) {
            if (mouseBarMode == Mode.FOLLOW) viewport.endFixedPointerPan();
            viewport.clearMouseBarAdjustment();
            viewport.constrainOffset();
        }
        applyViewport();
    }

    private void setVirtualPointer(float targetX, float targetY) {
        virtualX = targetX;
        virtualY = targetY;
        applyViewport();
    }

    private void aimMouseBar() {
        if (virtualMouse != null && !Float.isNaN(virtualX)) {
            setHardwarePointerDevice(NO_MOUSE);
            // A camera swipe may have moved the host cursor without moving the virtual tip.
            if (gameMode || nativeTouchMovedPointer || x != virtualX || y != virtualY) mouseInput.move(virtualX, virtualY);
        }
    }

    void moveMouseBar(float dx, float dy) {
        if (virtualMouse == null || viewport.width() <= 0 || viewport.height() <= 0) return;
        setHardwarePointerDevice(NO_MOUSE);
        if (mouseBarMode == Mode.PINNED) {
            viewport.panDesktop(-dx, -dy, fixedTipX, fixedTipY);
        } else {
            virtualX = Math.max(0, Math.min(1, virtualX + dx / viewport.width()));
            virtualY = Math.max(0, Math.min(1, virtualY + dy / viewport.height()));
        }
        applyViewport();
        aimMouseBar();
    }

    void dragMouseGrip(float dx, float dy) {
        if (virtualMouse == null || mouseBarMode == Mode.PINNED || (dx == 0 && dy == 0)) return;
        if (mouseBarMode == Mode.FOLLOW) {
            moveMouseBar(dx, dy);
            return;
        }
        manualBarX = virtualMouse.getTranslationX() + dx;
        manualBarY = virtualMouse.getTranslationY() + dy;
        layoutMouseBarButtons(mouseBarMaxY(viewport));
    }

    boolean nativeTouchEnabled() { return nativeTouch; }
    void setNativeTouch(boolean enabled) {
        boolean active = enabled && session.supportsNativeTouch();
        if (active == nativeTouch) return;
        releaseMouse();
        nativeTouch = active;
        if (active) {
            viewport.clearMouseBarAdjustment();
            viewport.constrainOffset();
        }
        repaintPointer();
    }
    void cancelContacts() {
        if (contacts.isEmpty()) return;
        contacts.clear();
        session.touch(new float[0]);
    }
    boolean acceptsGameTaps() {
        return gameMode && !nativeTouch && !pictureInPicture && !session.isViewOnly() && session.supportsNativeTouch();
    }
    void sendGameTap(float px, float py) {
        if (!acceptsGameTaps() || !viewport.contains(px, py)) return;
        float x = viewport.normalizedX(px), y = viewport.normalizedY(py);
        viewport.recordPrimaryInput(y);
        if (remoteFocusChanged != null) remoteFocusChanged.run();
        nativeTouchMovedPointer = true;
        session.touch(new float[]{0, 0, x, y});
        session.touch(new float[]{0, 2, x, y});
    }
    boolean handleNativeTouch(MotionEvent event) {
        if (!nativeTouch || pictureInPicture || session.isViewOnly() || !session.supportsNativeTouch()) return false;
        finishPendingClick();
        int action = event.getActionMasked();
        if (action == MotionEvent.ACTION_CANCEL) { cancelContacts(); return true; }
        if (contacts.isEmpty() && action != MotionEvent.ACTION_DOWN && action != MotionEvent.ACTION_POINTER_DOWN) return true;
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
                    if (contacts.size() == 1) {
                        viewport.recordPrimaryInput(viewport.normalizedY(py));
                        if (remoteFocusChanged != null) remoteFocusChanged.run();
                    }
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
        if (size > 0) {
            // Touch can reposition the host cursor without a local mouse move.
            nativeTouchMovedPointer = true;
            session.touch(size == frame.length ? frame : java.util.Arrays.copyOf(frame, size));
        }
        return true;
    }

    boolean knownPointer, pointerHidden;

    void setCursor(int shape, RemoteCursorBitmap bitmap) {
        knownPointer = true;
        pointerHidden = shape == 1;
        cursor.setAppearance(shape, bitmap);
        if (gameMode && mappingOverlay != null) mappingOverlay.invalidate();
    }

    void setHostCursor(int display, float x, float y) {
        // Re-aim the next synthesized wheel if the host moved away from our last mouse position.
        if (hardwarePointerPositioned && (display != frameDisplay ||
                Math.abs(this.x - x) * frameWidth > 1 || Math.abs(this.y - y) * frameHeight > 1)) {
            hardwarePointerPositioned = false;
        }
        boolean changed = cursor.hostDisplay != display || cursor.hostX != x || cursor.hostY != y;
        cursor.hostDisplay = display;
        cursor.hostX = x;
        cursor.hostY = y;
        if (session.isViewOnly()) {
            if (changed) repaintPointer();
        } else if (changed || this.x != x || this.y != y) {
            syncHostCursor();
        }
    }
    private void syncHostCursor() {
        if (cursor.hostDisplay < 0 || cursor.hostDisplay != frameDisplay || session.isViewOnly() ||
                (gameMode ? (!mouseStyle.show && !mappedTrackpad()) || pointerHidden ||
                    (mappingOverlay!=null && mappingOverlay.busyPointer()) : nativeTouch) ||
                pointerPinned() || hardwarePointerDevice != NO_MOUSE ||
                mouseStrokeActive || penPointer >= 0 || mouseInput.hasPressedButton() ||
                SystemClock.uptimeMillis() < localPointerUntil) return;
        // Keep the next relative motion and button press at the same hotspot
        // as the overlay, without sending a move back to the host.
        x = virtualX = cursor.hostX;
        y = virtualY = cursor.hostY;
        mouseInput.setPosition(x, y);
        nativeTouchMovedPointer = false;
        if (virtualMouse != null && mouseBarMode == Mode.FOLLOW) applyViewport();
        else repaintPointer();
    }
    void refreshCursorVisibility() {
        if (mouseCaptureRequested && !canCaptureMouse()) releaseMouse();
        // Mapping draws one pointer above all mapped keys, including when the host hides its glyph.
        boolean hide = pictureInPicture || (gameMode && mappingOverlay!=null);
        cursor.setVisibility(hide ? GONE : VISIBLE);
        cursor.updateHardwareIcon();
        repaintPointer();
    }
    void setGameMode(boolean active) {
        releaseMouse();
        if (active) setHardwarePointerDevice(NO_MOUSE);
        gameMode = active;
        if(active){mouseStyle.reload();syncHostCursor();}
        captureOnMove = true;
        refreshCursorVisibility();
    }
    void setRelative(boolean value) { releaseMouse(); relative=value; }
    void setFixedMousePointer(boolean value) {
        setMouseBarMode(value ? Mode.PINNED : Mode.MANUAL);
    }
    void setMouseBarMode(Mode mode) {
        if (mouseBarMode == mode) return;
        releaseMouse();
        mouseBarMode = mode;
        boolean pinned = mode == Mode.PINNED;
        if (virtualMouse != null) {
            int oldHeight = virtualMouse.getLayoutParams().height;
            virtualMouse.setPinned(pinned);
            barMaxY = Math.max(0, barMaxY + oldHeight - virtualMouse.getLayoutParams().height);
        }
        viewport.clearMouseBarAdjustment();
        boolean recentered = viewport.endFixedPointerPan();
        // A stale off-screen tip would pan the zoomed picture again when the bar reopens.
        if (recentered && virtualMouse == null) virtualX = virtualY = Float.NaN;
        applyViewport(recentered);
        if (recentered && !pinned && !gameMode && !nativeTouch && hardwarePointerDevice == NO_MOUSE) {
            // Relative taps use the last sent position once the mouse bar is hidden.
            float nextX = virtualMouse != null ? virtualX : viewport.clampMouseBarX(x, getWidth() - 1);
            float nextY = virtualMouse != null ? virtualY : viewport.clampMouseBarY(y, viewport.visibleHeight() - 1);
            if (nextX != x || nextY != y) mouseInput.move(nextX, nextY);
        }
    }
    boolean pointerPinned() { return mouseBarMode == Mode.PINNED && virtualMouse != null; }
    int mouseBarHeightDp() { return mouseBarMode == Mode.PINNED ? VirtualMouseBar.PINNED_HEIGHT_DP :
                VirtualMouseBar.HEIGHT_DP; }
    private boolean relativeTouch() { return relative || pointerPinned(); }
    void setFixedPicture(boolean value) {
        twoFingerTap.cancel();
        viewport.setFixedPicture(value);
        applyViewport();
    }
    void setPictureInPicture(boolean value) {
        if(pictureInPicture==value)return;
        releaseMouse();pictureInPicture=value;
        updateGestureExclusion();
        refreshCursorVisibility();fit();
    }
    Rect pictureInPictureBounds() {
        Rect bounds=new Rect();video.getGlobalVisibleRect(bounds);return bounds;
    }
    void releaseMouse() {
        finishPendingClick();
        // Release buttons on the same route that sent the press.
        mouseInput.releaseAll();
        if (mouseCaptureRequested) {
            mouseCaptureRequested = false;
            removeCallbacks(checkMouseCapture);
            releasePointerCapture();
            if (gameMode) setHardwarePointerDevice(NO_MOUSE);
            else {
                if (desktopControls != null) desktopControls.desktopCaptureChanged(false);
                repaintPointer();
            }
        }
        gameDeltaX = gameDeltaY = 0;
        endFinger();
        cancelPen();
        twoFingerTap.cancel();
        lastTapTime = -1;
        clearHardwarePress();
        wheelX = wheelY = 0;
        hardwarePointerPositioned = false;
        synthesizedWheel.reset();
        synthesizedWheelInside = false;
        cancelContacts();
        if (multiFinger) { viewport.finishGesture(); applyViewport(); }
        dragging = mouseStrokeActive = multiFinger = viewportPanActive = false;
        scroll.reset();
        suppressPointerGesture = true;
    }
    private boolean suppressPointerGesture() {
        return suppressPointerGesture || mouseInput.hasVirtualButton() || touchRevision != mouseInput.revision();
    }
    RemoteVideoView(Context context, NativeSession session) {
        this(context, new Session() {
            @Override public boolean supportsNativeTouch() { return session.supportsNativeTouch(); }
            @Override public boolean supportsNativePen() { return session.supportsNativePen(); }
            @Override public void pen(float[] point) { session.touch(point, true); }
            @Override public boolean supportsRelativeMouse() { return session.supportsRelativeMouse(); }
            @Override public RemoteMouseInput.WheelBackend wheelBackend() { return session.wheelBackend(); }
            @Override public void pointer(float x, float y, int flag, int wheel) { session.pointer(x, y, flag, wheel, false); }
            @Override public void releaseCompatibilityClick(float x, float y) { session.pointer(x, y, 2, 0, true); }
            @Override public void pointerRelative(int flag, float dx, float dy, int wheel) {
                session.pointerRelative(flag, dx, dy, wheel);
            }
            @Override public void surface(Surface surface) { session.surface(surface); }
            @Override public void touch(float[] points) { session.touch(points, false); }
            @Override public boolean isViewOnly() { return session.isViewOnly(); }
        }, HuaweiHonorInputCompat.isSupportedDevice());
    }
    RemoteVideoView(Context context, Session session, boolean huaweiHonorInput) {
        super(context); this.session = session;
        mouseStyle=new MouseStyle(context);
        this.huaweiHonorInput = huaweiHonorInput;
        float density = getResources().getDisplayMetrics().density;
        fingerTapRadius = 10 * density;
        penTapRadius = 2 * density;
        scrollStepPx = 16 * density;
        scroll = new TwoFingerScroll(scrollStepPx);
        synthesizedWheel = new SynthesizedMouseWheel(
                this, huaweiHonorInput,
                Math.round(SynthesizedMouseWheel.DEFAULT_STEP_DP * density),
                this::touch,
                new SynthesizedMouseWheel.Listener() {
                    @Override public boolean atHardwarePointer(float downX, float downY) {
                        return hardwarePointerDevice != NO_MOUSE && acceptsHardwareMouse() &&
                                (hardwareDragDevice == NO_MOUSE || trackpadPress.isPending()) &&
                                !mouseInput.hasVirtualButton() && viewport.contains(downX, downY) &&
                                Math.abs(downX - (viewport.left() + x * viewport.width())) <= 1 &&
                                Math.abs(downY - (viewport.top() + y * viewport.height())) <= 1;
                    }
                    @Override public void onConfirmed(float downX, float downY) {
                        lastTapTime = -1;
                        if (trackpadPress.isPending()) clearHardwarePress();
                        synthesizedWheelInside = acceptsHardwareMouse() && viewport.contains(downX, downY);
                        if (synthesizedWheelInside && hardwarePointerDevice == NO_MOUSE) {
                            x = viewport.normalizedX(downX);
                            y = viewport.normalizedY(downY);
                        }
                    }
                    @Override public void onSteps(int steps) {
                        if (!synthesizedWheelInside || !acceptsHardwareMouse()) return;
                        RemoteMouseInput.WheelBackend backend = session.wheelBackend();
                        // Moves and wheel packets share an ordered stream. Avoid moving the cursor again.
                        if (hardwarePointerPositioned && !nativeTouchMovedPointer && session.supportsRelativeMouse()) {
                            session.pointerRelative(7, 0, 0, applyWheelInversion(backend.verticalSteps(steps)));
                        } else {
                            mouseInput.wheelAt(x, y, 0, steps, backend);
                        }
                    }
                });
        twoFingerGesture = new TwoFingerGesture(14 * density, 18 * density);
        trackpadGesture = new TwoFingerGesture(14 * density, 18 * density);
        trackpadScroll = new TwoFingerScroll(scrollStepPx);
        // 轻点位移小于滚轮门槛，初值需与滚动、捏合一起在真机校准。
        twoFingerTap = new TwoFingerTap(10 * density);
        mouseInput = new RemoteMouseInput(this::sendMouse);
        mouseInput.relativeMotion = this::moveRelative;
        setBackgroundColor(Color.BLACK);
        video = new SurfaceView(context); video.getHolder().addCallback(this);
        addView(video, new LayoutParams(1, 1, android.view.Gravity.CENTER));
        mouseInput.aimVirtualPointer = this::aimMouseBar;
        cursor = new Cursor(context);
        // Keep input in container coordinates so transforms never move its hit area.
        addView(cursor, new LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT));
        dragSlop = ViewConfiguration.get(context).getScaledTouchSlop();
        cursor.setOnGenericMotionListener((v, event) -> {
            if (isPen(event, 0)) {
                int action = event.getActionMasked();
                if (penPointer < 0 && pendingClickRelease == null && !session.isViewOnly() && !pictureInPicture && !gameMode &&
                        (action == MotionEvent.ACTION_HOVER_ENTER || action == MotionEvent.ACTION_HOVER_MOVE) &&
                        viewport.contains(event.getX(), event.getY())) {
                    if (mouseCaptureRequested) releaseMouse();
                    setHardwarePointerDevice(event.getDeviceId());
                    mouseInput.move(viewport.normalizedX(event.getX()), viewport.normalizedY(event.getY()));
                }
                return true;
            }
            if (isRawTouchpadScroll(event)) return false; // Let the session window handle focused input.
            if (isMouse(event)) return hardwareMouse(event);
            if (!point(event)) return true;
            if (event.getActionMasked() == MotionEvent.ACTION_SCROLL) {
                float delta = event.getAxisValue(MotionEvent.AXIS_VSCROLL);
                if (delta != 0) sendMouse(x, y, 7, delta > 0 ? 1 : -1, false);
            }
            return true;
        });
        setContentDescription(L10n.tr("单指轻点左击，滑动移动光标，长按后拖动。双指轻点右击，滑动滚动，捏合缩放。放大后三指平移画面。"));
    }
    void videoSize(int width, int height) { videoSize(width, height, 0); }
    void videoSize(int width, int height, int display) {
        if (width <= 0 || height <= 0) return;
        boolean displayChanged = display != frameDisplay;
        if (displayChanged || width != frameWidth || height != frameHeight) hardwarePointerPositioned = false;
        frameDisplay = display;
        if (width != frameWidth || height != frameHeight) lastTapTime = -1;
        frameWidth = width; frameHeight = height; fit();
        // Cursor feedback can arrive before the first decoded frame.
        if (displayChanged) syncHostCursor();
    }
    void resetViewport() { frameDisplay = -1; releaseMouse(); viewport.reset(); applyViewport(); }
    void setKeyboardInset(int inset) {
        if (viewport.setKeyboardInset(inset, 18 * getResources().getDisplayMetrics().density)) {
            if(keyboardTrackpad && virtualMouse==null)viewport.revealTypingPointer(y);
            twoFingerTap.cancel();
            applyViewport();
        }
    }
    static Rect previewCrop(int width,int height){
        int w=width,h=height;
        if((long)width*RemotePreviewStore.HEIGHT>(long)height*RemotePreviewStore.WIDTH)w=Math.max(1,height*RemotePreviewStore.WIDTH/RemotePreviewStore.HEIGHT);
        else h=Math.max(1,width*RemotePreviewStore.HEIGHT/RemotePreviewStore.WIDTH);
        return new Rect((width-w)/2,(height-h)/2,(width+w)/2,(height+h)/2);
    }
    void capturePreview(java.util.function.Consumer<Bitmap> completion){
        copyVideo(previewCrop(frameWidth,frameHeight), RemotePreviewStore.WIDTH, RemotePreviewStore.HEIGHT, completion);
    }
    void checkResizeFrame(RemoteDisplayResolutions.Request request, java.util.function.Consumer<Boolean> completion) {
        RemoteDisplayResolutions.Mode target = request.mode;
        // Adaptive encoding can scale the image and round each dimension to an even size.
        if (frameDisplay != request.displayId || Math.abs((long) frameWidth * target.height -
                (long) frameHeight * target.width) > 2L * Math.max(target.width, target.height)) {
            completion.accept(false);
            return;
        }
        copyVideo(null, 24, 16, image -> {
            if (image == null) { completion.accept(false); return; }
            int[] pixels = new int[24 * 16];
            image.getPixels(pixels, 0, 24, 0, 0, 24, 16);
            image.recycle();
            for (int pixel : pixels) {
                if (Color.red(pixel) > 8 || Color.green(pixel) > 8 || Color.blue(pixel) > 8) {
                    completion.accept(true);
                    return;
                }
            }
            completion.accept(false);
        });
    }
    private void copyVideo(Rect crop, int width, int height, java.util.function.Consumer<Bitmap> completion) {
        // Copy only the decoded-video Surface, excluding cursor, controls, keyboard and black margins.
        if(!isAttachedToWindow()||!video.getHolder().getSurface().isValid()){completion.accept(null);return;}
        Bitmap image=Bitmap.createBitmap(width,height,Bitmap.Config.ARGB_8888);
        try{
            PixelCopy.request(video.getHolder().getSurface(),crop,image,result->{
                if(result==PixelCopy.SUCCESS)completion.accept(image);else{image.recycle();completion.accept(null);}
            },new Handler(Looper.getMainLooper()));
        }catch(IllegalArgumentException error){image.recycle();completion.accept(null);}
    }
    private void fit() {
        twoFingerTap.cancel();
        if (getWidth() == 0 || getHeight() == 0) return;
        RemoteViewport active=pictureInPicture?pictureInPictureViewport:viewport;
        boolean resized = active.fit(getWidth(), getHeight(), frameWidth, frameHeight);
        video.setLayoutParams(new LayoutParams(active.baseWidth(),active.baseHeight(),android.view.Gravity.CENTER));
        applyViewport(resized);
    }
    private void applyViewport() { applyViewport(false); }

    private void applyViewport(boolean clampPointer) {
        // Transform the existing Surface without enlarging its decoder buffers.
        RemoteViewport active=pictureInPicture?pictureInPictureViewport:viewport;
        // The controls can lay out before the video has refitted to the new size.
        if (!active.isFittedTo(getWidth(), getHeight())) return;
        if (!pictureInPicture) {
            boolean fittedLandscape = getWidth() > getHeight() && active.scale() == 1;
            if (fittedLandscape && !landscapeAtFit && mouseBarMode == Mode.PINNED) active.resetTransform();
            landscapeAtFit = fittedLandscape;
        }
        if (virtualMouse != null && !pictureInPicture && !desktopMouseCaptured() && active.width() > 0) {
            float maxY = mouseBarMaxY(active);
            float density = getResources().getDisplayMetrics().density;
            if (mouseBarMode == Mode.PINNED) {
                float inset = VirtualMouseBar.PINNED_HOTSPOT_INSET_DP * density;
                float barX = Math.max(barMinX, Math.min(barMaxX, active.fittedRight() - Math.min(inset, active.baseWidth() / 2f) - inset));
                float lift = virtualMouse.pointerLift;
                float fittedTipY = active.fittedBottom() - Math.min(lift, active.baseHeight() / 2f);
                float barY = Math.max(barMinY, Math.min(Math.min(maxY, getHeight() * .8f - virtualMouse.getLayoutParams().height), fittedTipY + lift));
                fixedTipX = barX + inset;
                fixedTipY = Math.max(0, barY - lift);
                virtualX = active.normalizedX(fixedTipX);
                virtualY = active.normalizedY(fixedTipY);
                virtualMouse.setTranslationX(barX);
                virtualMouse.setTranslationY(barY);
            } else {
                if (Float.isNaN(virtualX)) {
                    float tipMaxY = Math.max(0, maxY - virtualMouse.pointerLift);
                    virtualX = active.normalizedX(barMaxX - 8 * density);
                    virtualY = active.normalizedY(tipMaxY - 16 * density);
                }
                if (mouseBarMode == Mode.FOLLOW) {
                    float inset = VirtualMouseBar.PINNED_HOTSPOT_INSET_DP * density;
                    float lift = virtualMouse.pointerLift;
                    float projectedX = active.left() + virtualX * active.width();
                    float projectedY = active.top() + virtualY * active.height();
                    float tipX = Math.max(barMinX + inset, Math.min(barMaxX + inset, projectedX));
                    float tipY = Math.max(Math.max(1, barMinY - lift), Math.min(maxY - lift, Math.max(inset, projectedY)));
                    // Only the excess motion pans the desktop. Keep the original remote target.
                    active.panDesktop(tipX - projectedX, tipY - projectedY, tipX, tipY);
                    virtualMouse.setTranslationX(tipX - inset);
                    virtualMouse.setTranslationY(tipY + lift);
                } else {
                    float maxPointerX = getWidth() - 1;
                    float maxPointerY = nativeTouch ? Math.max(0, active.visibleHeight() - 1)
                            : maxY + virtualMouse.getLayoutParams().height;
                    if (nativeTouch || clampPointer || hardwarePointerDevice != NO_MOUSE) {
                        virtualX = active.clampMouseBarX(virtualX, maxPointerX);
                        virtualY = active.clampMouseBarY(virtualY, maxPointerY);
                    } else {
                        active.fitMouseBar(virtualX, virtualY, maxPointerX, maxPointerY);
                    }
                    layoutMouseBarButtons(maxY);
                }
            }
        }
        video.setScaleX(active.scale()); video.setScaleY(active.scale());
        video.setTranslationX(active.offsetX()); video.setTranslationY(active.offsetY());
        mouseInput.viewportWidth = active.width(); mouseInput.viewportHeight = active.height();
        if (videoBottomChanged != null) videoBottomChanged.accept(Math.round(active.top() + active.height()));
        repaintPointer();
    }
    private float mouseBarMaxY(RemoteViewport active) {
        float gap = 6 * getResources().getDisplayMetrics().density;
        return Math.max(0, Math.min(barMaxY, active.visibleHeight() - virtualMouse.getLayoutParams().height - gap));
    }
    private void layoutMouseBarButtons(float maxY) {
        float barX = Float.isNaN(manualBarX) ? barMaxX : manualBarX;
        float barY = Float.isNaN(manualBarY) ? maxY : manualBarY;
        virtualMouse.setTranslationX(Math.max(barMinX, Math.min(barMaxX, barX)));
        virtualMouse.setTranslationY(Math.max(barMinY, Math.min(maxY, barY)));
    }
    void setInvertWheel(boolean value) { invertWheel = value; }
    private int applyWheelInversion(int steps) { return invertWheel ? -steps : steps; }

    private void finishPendingClick() {
        if (pendingClickRelease == null) return;
        gestureHandler.removeCallbacks(pendingClickRelease);
        pendingClickRelease.run();
    }

    void drawMappedPointer(Canvas canvas, boolean pressed) {
        if (!gameMode
                || pictureInPicture
                || session.isViewOnly()
                || !mouseStyle.show
                || viewport.width() <= 0
                || viewport.height() <= 0) return;
        boolean bar = virtualMouse != null && !Float.isNaN(virtualX);
        float px = viewport.left() + (bar ? virtualX : x) * viewport.width();
        float py = viewport.top() + (bar ? virtualY : y) * viewport.height();
        if (!mappedTrackpad() && pointerHidden && !bar) {
            px = viewport.left() + viewport.width() * .5f;
            py = viewport.top() + viewport.height() * .5f;
        }
        px = Math.max(1, Math.min(getWidth() - 2, px));
        py = Math.max(1, Math.min(getHeight() - 2, py));
        if (mouseStyle.shape == 3 && !pointerHidden) cursor.drawPointer(canvas, px, py);
        else mouseStyle.pointer(canvas, px, py, pressed || mouseInput.hasPressedButton());
    }

    void resetMappedZoom() {
        viewport.resetTransform();
        applyViewport();
    }

    void finishMappedZoom() {
        viewport.finishGesture();
        applyViewport();
    }

    void mappedZoom(float factor, float fx, float fy, float dx, float dy) {
        if (!gameMode
                || pictureInPicture
                || session.isViewOnly()
                || !mouseStyle.pinch
                || viewport.width() <= 0
                || viewport.height() <= 0) return;
        float tipX = viewport.left() + virtualX * viewport.width(),
                tipY = viewport.top() + virtualY * viewport.height();
        viewport.zoomBy(factor, fx, fy, dx, dy);
        if (virtualMouse != null
                && mouseBarMode != Mode.PINNED
                && Float.isFinite(tipX)
                && Float.isFinite(tipY)) {
            virtualX = viewport.normalizedX(tipX);
            virtualY = viewport.normalizedY(tipY);
        }
        applyViewport();
    }

    private boolean keyboardTrackpad;

    boolean mappedTrackpad() {
        return MappingTouchpad.enabled(mouseStyle.trackpad, keyboardTrackpad);
    }

    void keyboardTrackpad(boolean enabled) {
        if (keyboardTrackpad == enabled) return;
        releaseMouse();
        keyboardTrackpad = enabled;
        if (!enabled) viewport.clearMouseBarAdjustment();
        refreshCursorVisibility();
    }

    void mappedMotion(float dx, float dy) {
        if (!gameMode || !mappedTrackpad() || pictureInPicture || session.isViewOnly()) return;
        if (mouseCaptureRequested) releaseMouse();
        setHardwarePointerDevice(NO_MOUSE);
        moveRelative(dx, dy);
    }

    void aimMappedPointer() {
        if (!gameMode || !mappedTrackpad() || pictureInPicture || session.isViewOnly()) return;
        if (virtualMouse != null) aimMouseBar();
        else mouseInput.move(x, y);
    }

    void mappedWheel(int steps) {
        if (mappedTrackpad()) aimMappedPointer();
        mouseInput.wheel(0, steps, session.wheelBackend());
    }

    private void sendMouse(float x, float y, int flag, int wheel, boolean clickRelease) {
        // Never move a held button to the next tap or release a later stroke.
        finishPendingClick();
        if (flag == 7) wheel = applyWheelInversion(wheel);
        // Captured motion goes through sendCapturedMotion. A move here is from the
        // virtual bar and still needs to position the tip while capture is active.
        if (gameMode && !mappedTrackpad() && (virtualMouse == null || (mouseCaptureRequested && flag != 0))) {
            if (flag != 0) session.pointerRelative(flag, 0, 0, wheel);
            return;
        }
        if (flag == 0) nativeTouchMovedPointer = false;
        localPointerUntil = SystemClock.uptimeMillis() + CURSOR_ECHO_MS;
        if (flag != 0) lastTapTime = -1;
        this.x = x; this.y = y;
        if(gameMode && mappedTrackpad() && virtualMouse==null){virtualX=x;virtualY=y;}
        if (flag == 1) viewport.recordPrimaryInput(y);
        if((flag==1||flag==3||flag==5)&&remoteFocusChanged!=null)remoteFocusChanged.run();
        // Leave physical mouse buttons and accessibility-injected taps alone.
        if (clickRelease && (penPointer >= 0 ||
                (fingerDown != null && fingerDown.getToolType(0) == MotionEvent.TOOL_TYPE_FINGER))) {
            // Space the edges for older hosts too. New Windows hosts also
            // enforce the interval if both packets arrive together.
            pendingClickRelease = () -> {
                pendingClickRelease = null;
                session.releaseCompatibilityClick(x, y);
            };
            long deadline = leftDownTime + MIN_CLICK_MS;
            if (SystemClock.uptimeMillis() >= deadline) finishPendingClick();
            else gestureHandler.postAtTime(pendingClickRelease, deadline);
        } else {
            session.pointer(x,y,flag,wheel);
            if (flag == 1) leftDownTime = SystemClock.uptimeMillis();
        }
        repaintPointer();
    }
    void setAutoCaptureDesktopMouse(boolean enabled) { autoCaptureDesktopMouse = enabled; }
    void setImmersiveSession(boolean enabled) {
        immersiveSession = enabled;
        if (!enabled && !gameMode && mouseCaptureRequested) releaseMouse();
        updateGestureExclusion();
    }

    private boolean systemBackExit;

    void setSystemBackExit(boolean enabled) {
        systemBackExit = enabled;
        updateGestureExclusion();
    }

    void updateGestureExclusion() {
        updateGestureExclusion(getRootWindowInsets());
    }

    @Override public WindowInsets onApplyWindowInsets(WindowInsets insets) {
        updateGestureExclusion(insets);
        return super.onApplyWindowInsets(insets);
    }

    @SuppressWarnings(
            "deprecation") // Android 10 exposes system gesture insets via the legacy getter.
    private void updateGestureExclusion(WindowInsets insets) {
        if (Build.VERSION.SDK_INT < 29) return;
        List<Rect> edges = new ArrayList<>(2);
        int width = getWidth();
        int height = getHeight();
        if (!systemBackExit && immersiveSession && !pictureInPicture && !session.isViewOnly()
                && insets != null && width > 0 && height > 0) {
            Insets gestures = Build.VERSION.SDK_INT >= 30
                    ? insets.getInsets(WindowInsets.Type.systemGestures()) : insets.getSystemGestureInsets();
            int left = gestures.left;
            int right = gestures.right;
            if (left == 0 && right == 0) {
                // Keep edge drags working on tablets that do not report their back gesture insets.
                left = right = Math.min(width / 2, Math.round(24 * getResources().getDisplayMetrics().density));
            }
            if (left > 0) edges.add(new Rect(0, 0, Math.min(left, width), height));
            if (right > 0) edges.add(new Rect(Math.max(0, width - right), 0, width, height));
        }
        setSystemGestureExclusionRects(edges);
    }

    @Override protected void onSizeChanged(int w,int h,int oldw,int oldh) {
        super.onSizeChanged(w, h, oldw, oldh);
        twoFingerTap.cancel();
        updateGestureExclusion();
        cancelPen();
        cancelContacts();
        post(this::fit);
    }
    private void moveRelative(float dx, float dy) {
        if (pictureInPicture || viewport.width() <= 0 || viewport.height() <= 0) return;
        if (!Float.isFinite(dx) || !Float.isFinite(dy) || (dx == 0 && dy == 0)) return;
        boolean captured = desktopMouseCaptured();
        if (virtualMouse != null && !captured) { moveMouseBar(dx, dy); return; }
        float nextX = Math.max(0, Math.min(1, x + dx / viewport.width()));
        float nextY = Math.max(0, Math.min(1, y + dy / viewport.height()));
        viewport.panForPointer(nextX, nextY, 18 * getResources().getDisplayMetrics().density);
        if(keyboardTrackpad)viewport.revealTypingPointer(nextY);
        if (captured || keyboardTrackpad) {
            // A fixed or partially visible desktop must never lose the captured hotspot.
            nextX = viewport.clampMouseBarX(nextX, getWidth());
            nextY = viewport.clampMouseBarY(nextY, viewport.visibleHeight());
        }
        if (!captured || viewport.isZoomed()) applyViewport();
        mouseInput.move(nextX, nextY);
    }
    private boolean usesRelativeMotion(MotionEvent event) {
        return relativeTouch() && !isMouse(event);
    }
    private boolean point(MotionEvent e) {
        return point(e, false, e.getActionMasked(), e.getX(), e.getY());
    }
    private boolean point(MotionEvent e, boolean tap, int action, float px, float py) {
        if (gameMode || action == MotionEvent.ACTION_HOVER_EXIT) return false;
        boolean hardware = isMouse(e);
        boolean touchpad = usesRelativeMotion(e) || (!hardware && mouseInput.hasVirtualButton());
        if (!touchpad && !viewport.contains(px,py) && !(dragging && !hardware)) return false;
        setHardwarePointerDevice(hardware ? e.getDeviceId() : NO_MOUSE);
        if(touchpad){
            if(action==MotionEvent.ACTION_MOVE || action==MotionEvent.ACTION_UP && (dragging || fingerMoved || mouseInput.hasVirtualButton())){
                if (pointerPinned()) moveMouseBar(lastX - px, lastY - py);
                else moveRelative(px-lastX,py-lastY);
                lastX=px;lastY=py;
                return true;
            }
        }else{
            if ((action == MotionEvent.ACTION_MOVE || action == MotionEvent.ACTION_HOVER_MOVE) &&
                    (px != lastX || py != lastY) && !pointerPinned() &&
                    viewport.panForAbsolutePointer(px, py, 18 * getResources().getDisplayMetrics().density) &&
                    (hardware || virtualMouse == null)) {
                applyViewport();
            }
            float targetX = viewport.normalizedX(px);
            float targetY = viewport.normalizedY(py);
            // Measure finger drift on the phone, then reuse the exact remote click coordinates.
            if (tap && e.getToolType(0) == MotionEvent.TOOL_TYPE_FINGER && lastTapTime >= 0 &&
                    e.getEventTime() >= lastTapTime && e.getEventTime() - lastTapTime <= 300 &&
                    Math.hypot((targetX - lastTapX) * viewport.width(),
                            (targetY - lastTapY) * viewport.height()) <= fingerTapRadius) {
                targetX = lastTapX;
                targetY = lastTapY;
            }
            if (virtualMouse != null && !hardware) {
                setVirtualPointer(targetX, targetY);
            } else {
                x = targetX;
                y = targetY;
            }
        }
        lastX=px;lastY=py;
        if (virtualMouse != null && !hardware) { aimMouseBar(); return true; }
        mouseInput.move(x,y); repaintPointer();
        hardwarePointerPositioned = huaweiHonorInput && hardware && frameDisplay >= 0;
        return true;
    }
    private void click(int down, int up) { mouseInput.click(down,up); }
    static boolean isMouse(MotionEvent event) {
        return event.getToolType(0) == MotionEvent.TOOL_TYPE_MOUSE ||
            event.isFromSource(InputDevice.SOURCE_MOUSE);
    }

    private static boolean isRawTouchpadScroll(MotionEvent event) {
        return event.getActionMasked() == MotionEvent.ACTION_SCROLL &&
                event.isFromSource(InputDevice.SOURCE_TOUCHPAD) && !event.isFromSource(InputDevice.SOURCE_CLASS_POINTER);
    }

    boolean forwardRawTouchpadScroll(MotionEvent event) {
        return isRawTouchpadScroll(event) && hardwareMouse(event);
    }

    void setHardwarePointerDevice(int device) {
        if (hardwarePointerDevice == device) return;
        hardwarePointerDevice = device;
        physicalMouse = false;
        hardwarePointerPositioned = false;
        cursor.updateHardwareIcon();
        wheelX = wheelY = 0;
        if (device == NO_MOUSE && !gameMode && virtualMouse != null && mouseBarMode != Mode.PINNED && viewport.width() > 0) {
            // Resume at the last remote mouse position and keep the follow panel in view.
            virtualX = x;
            virtualY = y;
            if (mouseBarMode == Mode.FOLLOW) applyViewport();
        }
        repaintPointer();
    }

    void inputDeviceRemoved(int id) {
        if (mouseCaptureRequested && hardwarePointerDevice == id) releaseMouse();
        if (penDevice == id) cancelPen();
        mouseInput.backButtonUp(id);
        mouseInput.hoverMiddleUp(id);
        if (hardwarePointerDevice == id) setHardwarePointerDevice(NO_MOUSE);
        if (hardwareDragDevice == id) {
            mouseInput.hardwareButtons(0);
            clearHardwarePress();
        }
    }

    private void clearHardwarePress() {
        discardTrackpadMove();
        trackpadScrollEndTime = -1;
        if (trackpadPress == TrackpadPress.SYSTEM_SWIPE) wheelX = wheelY = 0;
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

    private void discardTrackpadMove() {
        if (pendingTrackpadMove == null) return;
        removeCallbacks(startTrackpadDrag);
        pendingTrackpadMove.recycle();
        pendingTrackpadMove = null;
    }

    private void flushTrackpadMove() {
        if (pendingTrackpadMove == null) return;
        if (trackpadPress == TrackpadPress.PENDING && acceptsHardwareMouse()) {
            pressTrackpadPrimary();
            trackpadPress = TrackpadPress.DRAGGING;
            point(pendingTrackpadMove);
        }
        discardTrackpadMove();
    }

    private void addHardwareWheel(float dx, float dy) {
        if (!Float.isFinite(dx) || !Float.isFinite(dy)) return;
        wheelX += dx;
        wheelY += dy;
        int stepsX = (int) wheelX, stepsY = (int) wheelY;
        if (gameMode) mouseInput.wheel(stepsX, stepsY, session.wheelBackend());
        else mouseInput.wheelAt(x, y, stepsX, stepsY, session.wheelBackend());
        wheelX -= stepsX;
        wheelY -= stepsY;
    }

    private void beginTrackpadScroll(TrackpadPress mode) {
        discardTrackpadMove();
        if (trackpadPress == TrackpadPress.DRAGGING) mouseInput.hardwareButtons(0);
        // Keep fractional ACTION_SCROLL deltas across successive buttonless strokes.
        if (mode == TrackpadPress.SYSTEM_SWIPE || trackpadPress == TrackpadPress.SYSTEM_SWIPE) wheelX = wheelY = 0;
        trackpadPress = mode;
    }

    private void beginTrackpadScroll(TrackpadPress mode, float focusX, float focusY) {
        beginTrackpadScroll(mode);
        trackpadScroll.reset();
        trackpadFocusX = focusX;
        trackpadFocusY = focusY;
    }

    // Some touchpads expose both contacts as SOURCE_MOUSE without a gesture classification.
    // Use their translation only for the wheel, keeping the target at the original pointer.
    private void scrollTrackpadContacts(MotionEvent event) {
        int first = event.getPointerId(0) < event.getPointerId(1) ? 0 : 1;
        int second = 1 - first;
        float x0 = event.getX(first), y0 = event.getY(first);
        float x1 = event.getX(second), y1 = event.getY(second);
        float focusX = (x0 + x1) / 2, focusY = (y0 + y1) / 2;
        if (trackpadPress != TrackpadPress.CONTACTS || event.getActionMasked() != MotionEvent.ACTION_MOVE) {
            beginTrackpadScroll(TrackpadPress.CONTACTS, focusX, focusY);
            trackpadGesture.begin(2, x0, y0, x1, y1);
        } else if (trackpadGesture.update(x0, y0, x1, y1) == TwoFingerGesture.Mode.SCROLL) {
            scrollTrackpadTo(focusX, focusY);
        }
    }

    private void scrollTrackpadTo(float focusX, float focusY) {
        trackpadScroll.add(trackpadFocusX - focusX, focusY - trackpadFocusY);
        trackpadFocusX = focusX;
        trackpadFocusY = focusY;
        mouseInput.wheelAt(x, y, trackpadScroll.takeHorizontal(), trackpadScroll.takeVertical(),
                session.wheelBackend());
    }

    private boolean withinTrackpadSlop(MotionEvent event) {
        return Math.hypot(event.getX() - trackpadDownX, event.getY() - trackpadDownY) <= dragSlop;
    }

    private void scrollTrackpadFinger(MotionEvent event) {
        if (trackpadPress == TrackpadPress.FINGER_PENDING) {
            if (!HuaweiHonorInputCompat.isTouchpadFinger(event)) {
                trackpadPress = TrackpadPress.PENDING;
                return;
            }
            if (withinTrackpadSlop(event)) return;
            beginTrackpadScroll(TrackpadPress.FINGER_SCROLL, trackpadDownX, trackpadDownY);
        }
        scrollTrackpadTo(event.getX(), event.getY());
    }

    private void scrollClassifiedSwipe(MotionEvent event) {
        if (Build.VERSION.SDK_INT < 34) return;
        float dx = event.getAxisValue(MotionEvent.AXIS_GESTURE_SCROLL_X_DISTANCE);
        float dy = event.getAxisValue(MotionEvent.AXIS_GESTURE_SCROLL_Y_DISTANCE);
        for (int i = 0; i < event.getHistorySize(); i++) {
            dx += event.getHistoricalAxisValue(MotionEvent.AXIS_GESTURE_SCROLL_X_DISTANCE, i);
            dy += event.getHistoricalAxisValue(MotionEvent.AXIS_GESTURE_SCROLL_Y_DISTANCE, i);
        }
        // Android scroll distances are viewport pixels; positive wheel Y scrolls up.
        addHardwareWheel(dx / scrollStepPx, -dy / scrollStepPx);
    }

    private boolean handleTouchpadSwipe(MotionEvent event) {
        int action = event.getActionMasked(), device = event.getDeviceId();
        boolean classified = Build.VERSION.SDK_INT >= 34 &&
                event.getClassification() == MotionEvent.CLASSIFICATION_TWO_FINGER_SWIPE;
        if (action == MotionEvent.ACTION_DOWN) {
            if ((!classified && event.getPointerCount() < 2) || event.getButtonState() != 0) return false;
            mouseInput.hardwareButtons(0);
            clearHardwarePress();
            if (!viewport.contains(event.getX(), event.getY())) return true;
            hardwareDragDevice = device;
            setHardwarePointerDevice(device);
            hardwarePointerPositioned = false;
            x = viewport.normalizedX(event.getX());
            y = viewport.normalizedY(event.getY());
        } else {
            if (action != MotionEvent.ACTION_MOVE && action != MotionEvent.ACTION_POINTER_DOWN &&
                    action != MotionEvent.ACTION_POINTER_UP && action != MotionEvent.ACTION_UP &&
                    action != MotionEvent.ACTION_CANCEL) return false;
            if (hardwareDragDevice != device) return classified || event.getPointerCount() > 1;
            if (trackpadPress == TrackpadPress.NONE || event.getButtonState() != 0) return false;
            if (!classified && event.getPointerCount() == 1 &&
                    (action == MotionEvent.ACTION_MOVE || action == MotionEvent.ACTION_UP) &&
                    (trackpadPress == TrackpadPress.FINGER_PENDING || trackpadPress == TrackpadPress.FINGER_SCROLL)) {
                scrollTrackpadFinger(event);
                if (action == MotionEvent.ACTION_MOVE && trackpadPress != TrackpadPress.PENDING) return true;
            }
            if (!classified && event.getPointerCount() < 2 &&
                    (trackpadPress.isPending() || trackpadPress == TrackpadPress.DRAGGING)) return false;
        }
        if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL) {
            boolean scrolled = action == MotionEvent.ACTION_UP && trackpadPress == TrackpadPress.FINGER_SCROLL;
            mouseInput.hardwareButtons(0);
            clearHardwarePress();
            if (scrolled) trackpadScrollEndTime = event.getEventTime();
        } else if (trackpadPress == TrackpadPress.WHEEL_ONLY) {
            // The device supplies ACTION_SCROLL, or the contacts have already separated.
            return true;
        } else if (classified || trackpadPress == TrackpadPress.SYSTEM_SWIPE) {
            if (trackpadPress != TrackpadPress.SYSTEM_SWIPE) beginTrackpadScroll(TrackpadPress.SYSTEM_SWIPE);
            if (action == MotionEvent.ACTION_MOVE) scrollClassifiedSwipe(event);
        } else if (event.getPointerCount() == 2 && action != MotionEvent.ACTION_POINTER_UP) {
            scrollTrackpadContacts(event);
        } else {
            // Consume the remaining finger until UP without moving or clicking the pointer.
            beginTrackpadScroll(TrackpadPress.WHEEL_ONLY);
        }
        return true;
    }

    private boolean acceptsHardwareMouse() {
        return hasWindowFocus() && !session.isViewOnly() && !pictureInPicture && !gameMode;
    }

    private boolean canCaptureMouse() {
        if (pictureInPicture || session.isViewOnly() || !isShown() || !hasWindowFocus()) return false;
        if (gameMode) return !keyboardTrackpad && session.supportsRelativeMouse();
        return immersiveSession && frameDisplay >= 0 && physicalMouse &&
                !mouseStrokeActive && penPointer < 0 && contacts.isEmpty() &&
                (desktopControls == null || desktopControls.allowsMouseCapture());
    }

    boolean mouseCaptured() {
        return mouseCaptureRequested && hasPointerCapture();
    }

    boolean desktopMouseCaptured() {
        return !gameMode && mouseCaptured();
    }

    void visibleDesktopBounds(Rect bounds) {
        bounds.set(Math.round(viewport.left()), Math.round(viewport.top()),
                Math.round(viewport.left() + viewport.width()), Math.round(viewport.top() + viewport.height()));
        if (!bounds.intersect(0, 0, getWidth(), viewport.visibleHeight())) bounds.setEmpty();
    }

    private float capturedX() {
        return Math.min(getWidth() - 1, viewport.left() + Math.min(viewport.width() - 1, x * viewport.width()));
    }

    private float capturedY() {
        return Math.min(viewport.visibleHeight() - 1, viewport.top() + Math.min(viewport.height() - 1, y * viewport.height()));
    }

    boolean releaseMouseCapture() {
        if (!mouseCaptureRequested) return false;
        captureOnMove = false;
        releaseMouse();
        return true;
    }

    boolean toggleMouseCapture() {
        if (releaseMouseCapture()) return true;
        if (!canCaptureMouse() || (!gameMode && (hardwareDragDevice != NO_MOUSE || mouseInput.hasPressedButton())))
            return false;
        setFocusableInTouchMode(true);
        if (!requestFocus()) return false;
        captureOnMove = !gameMode;
        if (gameMode) mouseInput.releaseAll();
        mouseCaptureRequested = true;
        requestPointerCapture();
        postDelayed(checkMouseCapture, 1000);
        return true;
    }

    // Leave touchpad taps, scrolling and vendor-specific finger strokes on their normal path.
    private static boolean isPhysicalMouse(MotionEvent event) {
        if (!event.isFromSource(InputDevice.SOURCE_MOUSE) ||
                event.getToolType(0) != MotionEvent.TOOL_TYPE_MOUSE) return false;
        InputDevice device = event.getDevice();
        return device == null || !device.supportsSource(InputDevice.SOURCE_TOUCHPAD);
    }

    // The game overlay shares the video view's coordinates. After a deliberate
    // release, hovering must leave the pointer free to reach the local controls.
    boolean gameMouseEvent(MotionEvent event) {
        if (!gameMode || !isMouse(event) || !session.supportsRelativeMouse()) return false;
        int action = event.getActionMasked();
        if (!mouseCaptureRequested && (action == MotionEvent.ACTION_DOWN ||
                (captureOnMove && action == MotionEvent.ACTION_HOVER_MOVE)) &&
                viewport.contains(event.getX(), event.getY())) {
            if (toggleMouseCapture()) setHardwarePointerDevice(event.getDeviceId());
        }
        return true;
    }

    @Override public void onPointerCaptureChange(boolean captured) {
        super.onPointerCaptureChange(captured);
        removeCallbacks(checkMouseCapture);
        if (!captured) {
            if (mouseCaptureRequested) releaseMouse();
        } else if (!mouseCaptureRequested || !canCaptureMouse() || !isFocused()) {
            // A pending request can be granted after a menu opened or the session ended.
            if (mouseCaptureRequested) releaseMouse();
            else releasePointerCapture();
        } else {
            if (!gameMode) {
                if (viewport.endFixedPointerPan()) applyViewport();
                if (desktopControls != null) desktopControls.desktopCaptureChanged(true);
                repaintPointer();
            }
            if (gameMode || !desktopCaptureHintShown) {
                Toast.makeText(
                                getContext(),
                                L10n.tr("按 Ctrl+Alt+Enter 或轻点悬浮球释放鼠标"),
                                Toast.LENGTH_SHORT)
                        .show();
                if (!gameMode) desktopCaptureHintShown = true;
            }
        }
    }

    @Override protected void onFocusChanged(boolean focused, int direction, Rect previous) {
        super.onFocusChanged(focused, direction, previous);
        if (!focused && mouseCaptureRequested) releaseMouse();
    }

    private void sendCapturedMotion(MotionEvent event) {
        // Captured mouse X/Y are deltas. Older touchpads report absolute
        // positions there, so only read their dedicated relative axes.
        boolean mouse = event.isFromSource(InputDevice.SOURCE_MOUSE_RELATIVE);
        int axisX = mouse ? MotionEvent.AXIS_X : MotionEvent.AXIS_RELATIVE_X;
        int axisY = mouse ? MotionEvent.AXIS_Y : MotionEvent.AXIS_RELATIVE_Y;
        float dx = event.getAxisValue(axisX), dy = event.getAxisValue(axisY);
        for (int i = 0; i < event.getHistorySize(); i++) {
            dx += event.getHistoricalAxisValue(axisX, i);
            dy += event.getHistoricalAxisValue(axisY, i);
        }
        if (!Float.isFinite(dx) || !Float.isFinite(dy)) return;
        if (!gameMode || mappedTrackpad()) {
            // The OS supplies deltas, but desktop hosts still receive absolute coordinates.
            moveRelative(dx, dy);
            return;
        }
        // Hosts inject whole pixels. Carry fractions across batches.
        dx += gameDeltaX;
        dy += gameDeltaY;
        gameDeltaX = dx % 1;
        gameDeltaY = dy % 1;
        if ((int) dx != 0 || (int) dy != 0) session.pointerRelative(0, (int) dx, (int) dy, 0);
    }

    @Override public boolean onCapturedPointerEvent(MotionEvent event) {
        if (!mouseCaptured()) return false;
        int action = event.getActionMasked();
        if (action == MotionEvent.ACTION_CANCEL || !canCaptureMouse()) {
            releaseMouse();
            return true;
        }
        if (!gameMode && event.isFromSource(InputDevice.SOURCE_TOUCHPAD)) {
            releaseMouseCapture();
            return true;
        }
        int device = event.getDeviceId();
        if (hardwarePointerDevice != device) {
            mouseInput.hardwareButtons(0);
            clearHardwarePress();
            setHardwarePointerDevice(device);
            physicalMouse = !gameMode;
            gameDeltaX = gameDeltaY = 0;
        }
        if (action == MotionEvent.ACTION_MOVE) sendCapturedMotion(event);
        if (!gameMode && desktopControls != null && !mouseInput.hasPressedButton() &&
                desktopControls.handleCapturedMouse(capturedX(), capturedY(), event)) return true;
        if (action == MotionEvent.ACTION_SCROLL) {
            addHardwareWheel(event.getAxisValue(MotionEvent.AXIS_HSCROLL),
                    event.getAxisValue(MotionEvent.AXIS_VSCROLL));
        } else if (action == MotionEvent.ACTION_UP) {
            mouseInput.hardwareButtons(0);
            clearHardwarePress();
        } else if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_BUTTON_PRESS ||
                action == MotionEvent.ACTION_BUTTON_RELEASE) {
            hardwareDragDevice = device;
            updateHardwareButtons(event);
        }
        return true;
    }

    private boolean hardwareMouse(MotionEvent event) {
        lastTapTime = -1;
        if (!acceptsHardwareMouse()) return false;
        int action = event.getActionMasked();
        int device = event.getDeviceId();
        if (huaweiHonorInput && HuaweiHonorInputCompat.endsHoverPress(event)) mouseInput.hoverMiddleUp(device);
        if (trackpadScrollEndTime >= 0) {
            // The pad restores its cursor at UP. We kept the remote pointer at the anchor.
            boolean restored = action == MotionEvent.ACTION_HOVER_MOVE && device == hardwarePointerDevice &&
                    event.getEventTime() == trackpadScrollEndTime && HuaweiHonorInputCompat.isTouchpadFinger(event) &&
                    Math.abs(event.getX() - trackpadDownX) <= 1 && Math.abs(event.getY() - trackpadDownY) <= 1;
            trackpadScrollEndTime = -1;
            if (restored) return true;
        }
        if (handleTouchpadSwipe(event)) return true;
        if (action == MotionEvent.ACTION_CANCEL || action == MotionEvent.ACTION_UP) {
            if (hardwareDragDevice == device) {
                if (action == MotionEvent.ACTION_UP) {
                    flushTrackpadMove();
                    if (trackpadPress.isPending()) pressTrackpadPrimary();
                    point(event);
                }
                mouseInput.hardwareButtons(0);
                clearHardwarePress();
            }
            return true;
        }
        if (action == MotionEvent.ACTION_MOVE && hardwareDragDevice == device && event.getButtonState() == 0 &&
                (trackpadPress == TrackpadPress.PENDING || trackpadPress == TrackpadPress.DRAGGING)) {
            if (trackpadPress == TrackpadPress.PENDING && pendingTrackpadMove == null) {
                if (withinTrackpadSlop(event)) return true;
                // A second contact or wheel event may follow the first move in the same frame.
                pendingTrackpadMove = MotionEvent.obtainNoHistory(event);
                postOnAnimation(startTrackpadDrag);
                return true;
            }
            flushTrackpadMove();
            point(event);
            return true;
        }
        if (action == MotionEvent.ACTION_SCROLL) {
            float dx = event.getAxisValue(MotionEvent.AXIS_HSCROLL);
            float dy = event.getAxisValue(MotionEvent.AXIS_VSCROLL);
            if (!Float.isFinite(dx) || !Float.isFinite(dy) || (dx == 0 && dy == 0)) return true;
            if (hardwareDragDevice == device && trackpadPress != TrackpadPress.NONE &&
                    trackpadPress != TrackpadPress.WHEEL_ONLY) beginTrackpadScroll(TrackpadPress.WHEEL_ONLY);
            boolean rawTouchpad = isRawTouchpadScroll(event);
            if (!rawTouchpad && !viewport.contains(event.getX(), event.getY())) return true;

            // Wheel coordinates can drift. Use them only to establish the first target.
            if (hardwarePointerDevice != device) {
                // Raw touchpad coordinates are in device space, independent of the screen.
                if (!rawTouchpad) {
                    x = viewport.normalizedX(event.getX());
                    y = viewport.normalizedY(event.getY());
                }
                setHardwarePointerDevice(device);
            }
            addHardwareWheel(dx, dy);
            return true;
        }
        boolean inside = point(event);
        if (huaweiHonorInput && action == MotionEvent.ACTION_HOVER_MOVE) {
            // Move before changing the button so a held middle button can drag to the release point.
            HuaweiHonorInputCompat.updateHoverButton(mouseInput, event, inside);
        }
        if (inside && (action == MotionEvent.ACTION_HOVER_ENTER || action == MotionEvent.ACTION_HOVER_MOVE ||
                action == MotionEvent.ACTION_DOWN)) {
            // Capture bypasses Android's pointer speed and acceleration. Keep the
            // shortcut available even when automatic desktop capture is off.
            physicalMouse = isPhysicalMouse(event);
            if (physicalMouse && autoCaptureDesktopMouse && !mouseCaptureRequested) {
                // Send the click normally before recapturing on the next hover.
                if (action == MotionEvent.ACTION_DOWN) captureOnMove = true;
                else if (captureOnMove && event.getButtonState() == 0) toggleMouseCapture();
            }
        }
        if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_BUTTON_PRESS ||
            action == MotionEvent.ACTION_MOVE || action == MotionEvent.ACTION_BUTTON_RELEASE) {
            if (inside && (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_BUTTON_PRESS)) {
                if (hardwareDragDevice != device) {
                    mouseInput.hardwareButtons(0);
                    clearHardwarePress();
                }
                hardwareDragDevice = device;
                // A buttonless DOWN can precede either a tap or an explicit secondary press.
                if (action == MotionEvent.ACTION_DOWN && event.getButtonState() == 0) {
                    discardTrackpadMove();
                    trackpadDownX = event.getX();
                    trackpadDownY = event.getY();
                    trackpadPress = huaweiHonorInput && HuaweiHonorInputCompat.isTouchpadFinger(event)
                            ? TrackpadPress.FINGER_PENDING : TrackpadPress.PENDING;
                    return true;
                }
            }
            if (hardwareDragDevice == device) {
                discardTrackpadMove();
                trackpadPress = TrackpadPress.NONE;
                updateHardwareButtons(event);
            }
        }
        return true;
    }
    private void updateHardwareButtons(MotionEvent event) {
        int buttons = event.getButtonState();
        if (event.getActionMasked() == MotionEvent.ACTION_BUTTON_PRESS) {
            buttonsMissingFromState |= event.getActionButton() & ~buttons;
        } else if (event.getActionMasked() == MotionEvent.ACTION_BUTTON_RELEASE) {
            buttonsMissingFromState &= ~event.getActionButton();
            buttons &= ~event.getActionButton();
        }
        buttons |= buttonsMissingFromState;
        buttons &= MotionEvent.BUTTON_PRIMARY | MotionEvent.BUTTON_SECONDARY | MotionEvent.BUTTON_TERTIARY;
        mouseInput.hardwareButtons(buttons);
        if (buttons == 0) clearHardwarePress();
    }
    private static boolean isPen(MotionEvent event, int index) {
        int tool = event.getToolType(index);
        return tool == MotionEvent.TOOL_TYPE_STYLUS || tool == MotionEvent.TOOL_TYPE_ERASER;
    }

    private void cancelPen() {
        if (penPointer < 0) return;
        if (!pendingPen.isEmpty()) clearPendingPen();
        else if (nativePenStroke) session.touch(new float[0]);
        else mouseInput.gestureLeft(false);
        penPointer = -1;
        penDevice = NO_MOUSE;
    }

    private void clearPendingPen() {
        gestureHandler.removeCallbacks(holdPen);
        pendingPen.clear();
    }

    private void startNativePen() {
        if (pendingPen.isEmpty()) return;
        if (session.isViewOnly() || !session.supportsNativePen()) {
            cancelPen();
            return;
        }
        viewport.recordPrimaryInput(pendingPen.get(0)[3]);
        if (remoteFocusChanged != null) remoteFocusChanged.run();
        // Replay the original coordinates, pressure and tilt in sample order.
        for (float[] sample : pendingPen) session.pen(sample);
        clearPendingPen();
    }

    private void penSample(MotionEvent event, int index, int history, int phase) {
        boolean current = history < 0;
        float rawX = current ? event.getX(index) : event.getHistoricalX(index, history);
        float rawY = current ? event.getY(index) : event.getHistoricalY(index, history);
        float px = viewport.normalizedX(rawX), py = viewport.normalizedY(rawY);
        if (!nativePenStroke) {
            mouseInput.move(px, py);
            if (phase != 1) mouseInput.gestureLeft(phase == 0, phase == 2);
            return;
        }
        float pressure = current ? event.getPressure(index) : event.getHistoricalPressure(index, history);
        double tilt = current ? event.getAxisValue(MotionEvent.AXIS_TILT, index) :
                event.getHistoricalAxisValue(MotionEvent.AXIS_TILT, index, history);
        double orientation = current ? event.getOrientation(index) : event.getHistoricalOrientation(index, history);
        double height = Math.cos(tilt), radius = Math.sin(tilt);
        int tiltX = (int)Math.round(Math.toDegrees(Math.atan2(radius * Math.sin(orientation), height)));
        int tiltY = (int)Math.round(Math.toDegrees(Math.atan2(-radius * Math.cos(orientation), height)));
        int flags = (event.getButtonState() & MotionEvent.BUTTON_STYLUS_PRIMARY) != 0 ? 1 : 0;
        if (event.getToolType(index) == MotionEvent.TOOL_TYPE_ERASER) flags |= 2;
        float[] sample = {0, phase, px, py, phase == 2 ? 0 : Math.max(0, Math.min(1, pressure)),
                Math.max(-90, Math.min(90, tiltX)), Math.max(-90, Math.min(90, tiltY)), flags};
        if (phase != 0 && pendingPen.isEmpty()) {
            session.pen(sample);
            return;
        }

        long time = current ? event.getEventTime() : event.getHistoricalEventTime(history);
        if (phase == 0) {
            penDownX = rawX;
            penDownY = rawY;
            penTapDeadline = time + PEN_TAP_MS;
        }
        boolean moved = Math.hypot(rawX - penDownX, rawY - penDownY) > penTapRadius;
        if (phase == 2 && moved) {
            // Windows can reuse the last contact position on pen up. Keep a
            // short stroke whose first significant movement arrived on lift.
            float[] end = pendingPen.get(pendingPen.size() - 1).clone();
            end[1] = 1;
            end[2] = px;
            end[3] = py;
            pendingPen.add(end);
        }
        pendingPen.add(sample);
        if (moved || time >= penTapDeadline || flags != 0 ||
                (event.getButtonState() & MotionEvent.BUTTON_STYLUS_SECONDARY) != 0) {
            startNativePen();
        } else if (phase == 0) {
            gestureHandler.postAtTime(holdPen, penTapDeadline);
        } else if (phase == 2) {
            // Commit just one route. A native down could already have clicked.
            float[] down = pendingPen.get(0);
            clearPendingPen();
            mouseInput.move(down[2], down[3]);
            mouseInput.click(1, 2);
        }
    }

    private boolean handlePen(MotionEvent event) {
        int action = event.getActionMasked();
        int changed = event.getActionIndex();
        if (penPointer < 0) {
            if (!isPen(event, changed)) return false;
            if ((action != MotionEvent.ACTION_DOWN && action != MotionEvent.ACTION_POINTER_DOWN) ||
                    session.isViewOnly() || pictureInPicture || gameMode ||
                    !viewport.contains(event.getX(changed), event.getY(changed))) return true;
            // Discard pending finger taps, long presses and native contacts when the pen takes over.
            if (mouseStrokeActive || !contacts.isEmpty()) {
                MotionEvent cancel = MotionEvent.obtain(event);
                cancel.setAction(MotionEvent.ACTION_CANCEL);
                super.dispatchTouchEvent(cancel);
                cancel.recycle();
            }
            releaseMouse();
            penPointer = event.getPointerId(changed);
            penDevice = event.getDeviceId();
            setHardwarePointerDevice(penDevice);
            nativePenStroke = session.supportsNativePen();
            penSample(event, changed, -1, 0);
            return true;
        }
        if (event.getDeviceId() != penDevice) return true;
        int index = event.findPointerIndex(penPointer);
        if (action == MotionEvent.ACTION_CANCEL || session.isViewOnly() ||
                (nativePenStroke && !session.supportsNativePen())) {
            cancelPen();
        } else if (index >= 0 && action == MotionEvent.ACTION_MOVE) {
            for (int h = 0; h < event.getHistorySize(); h++) penSample(event, index, h, 1);
            penSample(event, index, -1, 1);
        } else if (index == changed && (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_POINTER_UP)) {
            if (Build.VERSION.SDK_INT >= 33 && (event.getFlags() & MotionEvent.FLAG_CANCELED) != 0) cancelPen();
            else {
                for (int h = 0; h < event.getHistorySize(); h++) penSample(event, index, h, 1);
                penSample(event, index, -1, 2);
                penPointer = -1;
                penDevice = NO_MOUSE;
            }
        }
        return true;
    }

    @Override public boolean dispatchTouchEvent(MotionEvent event) {
        // The video and cursor share one input surface. Read stylus axes before
        // ViewGroup transforms the event for a child and can discard orientation.
        if (penPointer >= 0 || isPen(event, event.getActionIndex())) {
            if (!onFilterTouchEventForSecurity(event)) return false;
            if (handlePen(event)) return true;
        }
        return super.dispatchTouchEvent(event);
    }

    private void endFinger() {
        gestureHandler.removeCallbacks(holdFinger);
        if (fingerDown != null) fingerDown.recycle();
        fingerDown = null;
    }

    private void beginHeldDrag() {
        if (fingerDown == null || multiFinger || fingerMoved || suppressPointerGesture() ||
                pictureInPicture || session.isViewOnly() || !point(fingerDown)) return;
        twoFingerTap.cancel();
        mouseInput.gestureLeft(true);
        dragging = true;
        lastTapTime = -1;
    }

    private void singleFinger(MotionEvent event) {
        int action = event.getActionMasked();
        if (action == MotionEvent.ACTION_DOWN) {
            endFinger();
            fingerMoved = false;
            injectedMouseStroke = synthesizedWheel.isReplayingTouch();
            lastX = fingerDownX;
            lastY = fingerDownY;
            if (!relativeTouch() && !mouseInput.hasVirtualButton() && !viewport.contains(lastX, lastY)) return;
            fingerDown = MotionEvent.obtain(event);
            if (!suppressPointerGesture() && !gameMode && !pictureInPicture) {
                long delay = Math.max(450, ViewConfiguration.getLongPressTimeout());
                gestureHandler.postAtTime(holdFinger, event.getDownTime() + delay);
            }
            return;
        }
        if (fingerDown == null || action == MotionEvent.ACTION_CANCEL ||
                (Build.VERSION.SDK_INT >= 33 && (event.getFlags() & MotionEvent.FLAG_CANCELED) != 0)) return;
        for (int h = 0; h < event.getHistorySize(); h++) {
            fingerSample(event, MotionEvent.ACTION_MOVE, event.getHistoricalX(h), event.getHistoricalY(h));
        }
        fingerSample(event, action, event.getX(), event.getY());
        if (!dragging && !fingerMoved && !mouseInput.hasVirtualButton() &&
                action == MotionEvent.ACTION_UP && !suppressPointerGesture() &&
                point(event, true, action, fingerDownX, fingerDownY)) {
            cursor.performClick();
            if (!relativeTouch() && event.getToolType(0) == MotionEvent.TOOL_TYPE_FINGER) {
                lastTapTime = event.getEventTime();
                lastTapX = x;
                lastTapY = y;
            }
        }
    }

    private void fingerSample(MotionEvent event, int action, float px, float py) {
        if (!fingerMoved && Math.hypot(px - fingerDownX, py - fingerDownY) > fingerTapRadius) {
            fingerMoved = true;
            gestureHandler.removeCallbacks(holdFinger);
            twoFingerTap.cancel();
            lastTapTime = -1;
            // The vendor mouse-wheel adapter replays accessibility mouse drags through this surface.
            if (injectedMouseStroke && !dragging && !relativeTouch() && !suppressPointerGesture() && point(fingerDown)) {
                mouseInput.gestureLeft(true);
                dragging = true;
            }
        }
        if ((dragging || fingerMoved || mouseInput.hasVirtualButton()) && (px != lastX || py != lastY)) {
            point(event, false, action, px, py);
        }
    }

    private boolean touch(MotionEvent e) {
        if (isMouse(e)) return hardwareMouse(e);
        if (synthesizedWheel.onTouchEvent(e)) return true;
        int action = e.getActionMasked();
        if (action == MotionEvent.ACTION_CANCEL ||
                e.getToolType(0) != MotionEvent.TOOL_TYPE_FINGER ||
                (action == MotionEvent.ACTION_DOWN && !viewport.contains(e.getX(), e.getY()))) {
            lastTapTime = -1;
        }
        if (action == MotionEvent.ACTION_DOWN) {
            if (mouseCaptureRequested && !gameMode) releaseMouse();
            setHardwarePointerDevice(NO_MOUSE);
        }
        if (!gameMode && e.getToolType(0) == MotionEvent.TOOL_TYPE_FINGER && handleNativeTouch(e)) {
            return true;
        }
        if (action == MotionEvent.ACTION_DOWN) {
            mouseStrokeActive = true;
            fingerDownX = e.getX();
            fingerDownY = e.getY();
            multiFinger = viewportPanActive = false;
            scroll.reset();
            touchRevision = mouseInput.revision();
            suppressPointerGesture = mouseInput.hasVirtualButton();
            twoFingerTap.begin(e.getPointerId(0), e.getX(), e.getY(), e.getEventTime());
        } else if (!mouseStrokeActive) {
            // A focus or mode change can release input before Android finishes the stroke.
            return true;
        }
        // 这些模式不转发右键；轻点越界或手势被判为滚动、缩放时也会自行取消。
        if (pictureInPicture || gameMode || session.isViewOnly() || suppressPointerGesture()) twoFingerTap.cancel();
        updateTwoFingerTap(e);
        if (action == MotionEvent.ACTION_POINTER_DOWN && !multiFinger) {
            endFinger();
            lastTapTime = -1;
            if (dragging) {
                mouseInput.gestureLeft(false);
                dragging = mouseStrokeActive = false;
                return true;
            }
            multiFinger = true;
        }
        if (multiFinger && e.getPointerCount() >= 2 && (action == MotionEvent.ACTION_MOVE ||
                action == MotionEvent.ACTION_POINTER_DOWN || action == MotionEvent.ACTION_POINTER_UP)) {
            if (!suppressPointerGesture()) updateMultiFingerGesture(e);
        } else if (!multiFinger && !session.isViewOnly()) {
            singleFinger(e);
        }
        if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL) {
            endFinger();
            if (dragging) mouseInput.gestureLeft(false);
            dragging = mouseStrokeActive = multiFinger = viewportPanActive = false;
            scroll.reset();
            viewport.finishGesture(); applyViewport();
        }
        return true;
    }
    private void updateTwoFingerTap(MotionEvent event) {
        int action = event.getActionMasked();
        if (!twoFingerTap.isEligible()) return;
        if (action == MotionEvent.ACTION_CANCEL || (Build.VERSION.SDK_INT >= 33 &&
                (event.getFlags() & MotionEvent.FLAG_CANCELED) != 0)) {
            twoFingerTap.cancel();
            return;
        }
        // Check each contact, including batched samples that crossed the video edge and came back.
        for (int i = 0; i < event.getPointerCount(); i++) {
            if (event.getToolType(i) != MotionEvent.TOOL_TYPE_FINGER ||
                    (!relativeTouch() && !viewport.contains(event.getX(i), event.getY(i)))) {
                twoFingerTap.cancel();
                return;
            }
            for (int h = 0; h < event.getHistorySize(); h++) {
                float px = event.getHistoricalX(i, h), py = event.getHistoricalY(i, h);
                if (!relativeTouch() && !viewport.contains(px, py)) {
                    twoFingerTap.cancel();
                    return;
                }
                twoFingerTap.move(event.getPointerId(i), px, py, event.getHistoricalEventTime(h));
            }
        }
        if (action == MotionEvent.ACTION_POINTER_DOWN) {
            if (dragging || event.getPointerCount() != 2) {
                twoFingerTap.cancel();
                return;
            }
            int added = event.getActionIndex(), first = 1 - added;
            twoFingerTap.add(event.getPointerId(added), event.getX(added), event.getY(added),
                    event.getX(first), event.getY(first), event.getEventTime());
            if (!twoFingerTap.isEligible()) return;
            float centerX = twoFingerTap.centerX(), centerY = twoFingerTap.centerY();
            if (!relativeTouch() && !viewport.contains(centerX, centerY)) twoFingerTap.cancel();
            rightClickX = viewport.normalizedX(centerX);
            rightClickY = viewport.normalizedY(centerY);
            return;
        }
        for (int i = 0; i < event.getPointerCount(); i++) {
            twoFingerTap.move(event.getPointerId(i), event.getX(i), event.getY(i), event.getEventTime());
        }
        if (action == MotionEvent.ACTION_POINTER_UP || action == MotionEvent.ACTION_UP) {
            int lifted = event.getActionIndex();
            if (twoFingerTap.lift(event.getPointerId(lifted), event.getX(lifted),
                    event.getY(lifted), event.getEventTime())) {
                setHardwarePointerDevice(NO_MOUSE);
                if (!relativeTouch()) {
                    if (virtualMouse != null) setVirtualPointer(rightClickX, rightClickY);
                    else mouseInput.move(rightClickX, rightClickY);
                }
                if (virtualMouse != null) aimMouseBar();
                click(3, 4);
            }
        }
    }
    private void updateMultiFingerGesture(MotionEvent event) {
        int action = event.getActionMasked();
        int lifted = action == MotionEvent.ACTION_POINTER_UP ? event.getActionIndex() : -1;
        int count = event.getPointerCount() - (lifted >= 0 ? 1 : 0);
        // Do not turn the remaining finger into a click or carry wheel residue to a new pair.
        if (count < 2) {
            scroll.reset();
            viewport.finishGesture();
            applyViewport();
            return;
        }
        float focusX = 0, focusY = 0;
        int first = -1, second = -1;
        for (int i = 0; i < event.getPointerCount(); i++) {
            if (i == lifted) continue;
            focusX += event.getX(i);
            focusY += event.getY(i);
            if (first < 0) first = i;
            else if (second < 0) second = i;
        }
        focusX /= count;
        focusY /= count;
        // Android can reorder pointer indices between events. Use stable IDs for the pair.
        if (event.getPointerId(first) > event.getPointerId(second)) {
            int swap = first;
            first = second;
            second = swap;
        }
        float x0 = event.getX(first), y0 = event.getY(first);
        float x1 = event.getX(second), y1 = event.getY(second);
        float span = count == 2 ? Math.max(1f, (float) Math.hypot(x1 - x0, y1 - y0)) : 1f;
        if (action == MotionEvent.ACTION_MOVE && viewport.width() > 0) {
            moveMultiFingerGesture(twoFingerGesture.update(x0, y0, x1, y1), focusX, focusY, span);
        } else {
            // Changes to the contact set rebase both classification and any pending scroll.
            twoFingerGesture.begin(count, x0, y0, x1, y1);
            pinchSpan = span;
            viewportPanActive = false;
            scroll.reset();
            gestureX = focusX;
            gestureY = focusY;
        }
    }
    private void moveMultiFingerGesture(TwoFingerGesture.Mode mode, float focusX, float focusY, float span) {
        // 首次判定时保留此前的净位移，避免滚轮第一格额外延迟。
        if (mode == TwoFingerGesture.Mode.UNDECIDED) return;
        // 已判定为滚动或缩放，本次触摸不能再补右键。
        twoFingerTap.cancel();

        float previousFocalX = gestureX, previousFocalY = gestureY;
        float moveX = focusX - gestureX, moveY = focusY - gestureY;
        gestureX = focusX;
        gestureY = focusY;
        boolean inside = viewport.contains(focusX, focusY);

        if (mode == TwoFingerGesture.Mode.SCROLL && session.isViewOnly()) mode = TwoFingerGesture.Mode.PAN;
        if (mode == TwoFingerGesture.Mode.SCROLL) {
            if (inside) {
                scroll.add(-moveX, moveY);
                int dx = scroll.takeHorizontal();
                int dy = scroll.takeVertical();
                // Local panning remaps the visible pointer in both mouse modes.
                boolean useBar = virtualMouse != null && !Float.isNaN(virtualX);
                float wheelX = relativeTouch() ? x : viewport.normalizedX(fingerDownX);
                float wheelY = relativeTouch() ? y : viewport.normalizedY(fingerDownY);
                mouseInput.wheelAt(useBar ? virtualX : wheelX, useBar ? virtualY : wheelY,
                        dx, dy, session.wheelBackend());
            }
            return;
        }

        // 捏合可以从黑边开始，平移需从放大的画面上起步。
        if (mode == TwoFingerGesture.Mode.PAN && (!viewport.canManuallyPan() ||
                (viewport.isZoomed() && !viewportPanActive && !inside))) return;
        float tipX = viewport.left() + virtualX * viewport.width();
        float tipY = viewport.top() + virtualY * viewport.height();
        if (mode == TwoFingerGesture.Mode.PINCH) {
            viewport.zoomBy(span / pinchSpan, previousFocalX, previousFocalY, moveX, moveY);
            pinchSpan = span;
        } else {
            viewportPanActive = true;
            viewport.panBy(moveX, moveY);
        }
        if (virtualMouse != null && mouseBarMode != Mode.PINNED) {
            virtualX = viewport.normalizedX(tipX);
            virtualY = viewport.normalizedY(tipY);
        }
        applyViewport();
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
    }
    @Override public void surfaceChanged(SurfaceHolder holder,int format,int width,int height) { }
    @Override public void surfaceDestroyed(SurfaceHolder holder) { releaseMouse(); session.surface(null); }
    @Override public void onWindowFocusChanged(boolean hasWindowFocus) {
        super.onWindowFocusChanged(hasWindowFocus);
        if (!hasWindowFocus) {
            if (mouseCaptureRequested) releaseMouse();
            mouseInput.releaseHoverMiddleButtons();
            hardwarePointerPositioned = false;
            synthesizedWheel.reset();
            synthesizedWheelInside = false;
        }
    }
    @Override protected void onDetachedFromWindow() { releaseMouse(); super.onDetachedFromWindow(); }
    private final class Cursor extends View {
        private final Drawable glyph;
        private final int glyphSize;
        private final float density;
        private final android.util.SparseArray<PointerIcon> icons = new android.util.SparseArray<>();
        private int shape;
        private RemoteCursorBitmap bitmap;
        private int hostDisplay = -1;
        private float hostX, hostY;

        Cursor(Context context) {
            super(context); setClickable(true); setContentDescription(L10n.tr("远程桌面触控区域"));
            setDefaultFocusHighlightEnabled(false);
            glyph = context.getDrawable(R.drawable.remote_cursor_shapes).mutate();
            density = getResources().getDisplayMetrics().density;
            // The arrow paints 21.5 of the vector viewport's 48 units.
            glyphSize = Math.round(15 * density * 48 / 21.5f);
        }
        void setAppearance(int value, RemoteCursorBitmap image) {
            if (shape == value && bitmap == image) return;
            shape = value;
            bitmap = image;
            glyph.setLevel(shape);
            updateHardwareIcon();
            invalidate();
        }
        void updateHardwareIcon() {
            if (hardwarePointerDevice == NO_MOUSE || session.isViewOnly()) {
                setPointerIcon(null);
                return;
            }
            // Keep the remote default arrow in hardware-pointer mode. Passing null
            // here lets Android restore its platform cursor (black on Samsung).
            setPointerIcon(remotePointerIcon());
        }
        private PointerIcon remotePointerIcon() {
            if (bitmap != null && shape != 1) return bitmap.pointerIcon(density);
            PointerIcon icon = icons.get(shape);
            if (icon != null) return icon;
            if (shape == 1) {
                icon = PointerIcon.getSystemIcon(getContext(), PointerIcon.TYPE_NULL);
            } else {
                Bitmap pixels = Bitmap.createBitmap(glyphSize, glyphSize, Bitmap.Config.ARGB_8888);
                glyph.setBounds(0, 0, glyphSize, glyphSize);
                glyph.draw(new Canvas(pixels));
                icon = PointerIcon.create(pixels, glyphSize / 2f, glyphSize / 2f);
            }
            icons.put(shape, icon);
            return icon;
        }
        @Override public PointerIcon onResolvePointerIcon(MotionEvent event, int index) {
            boolean mouse = isMouse(event);
            if (!viewport.contains(event.getX(index), event.getY(index)) || (mouse && !acceptsHardwareMouse())) {
                return PointerIcon.getSystemIcon(getContext(), PointerIcon.TYPE_ARROW);
            }
            return mouse ? remotePointerIcon() : super.onResolvePointerIcon(event, index);
        }
        // Accessibility activation and a resolved touchscreen tap share the click path.
        @android.annotation.SuppressLint("ClickableViewAccessibility")
        @Override public boolean onTouchEvent(MotionEvent event) { return touch(event); }
        @Override public boolean performClick() {
            if (session.isViewOnly() || pictureInPicture || gameMode) return false;
            super.performClick();
            aimMouseBar();
            click(1, 2);
            return true;
        }
        @Override protected void onDraw(Canvas canvas) {
            if (shape == 1) return;
            if (session.isViewOnly()) {
                if (hostDisplay < 0 || hostDisplay != frameDisplay) return;
                int saved = canvas.save();
                canvas.clipRect(viewport.left(), viewport.top(), viewport.left() + viewport.width(),
                        viewport.top() + viewport.height());
                drawPointer(canvas, viewport.left() + hostX * viewport.width(),
                        viewport.top() + hostY * viewport.height());
                canvas.restoreToCount(saved);
                return;
            }
            if (desktopMouseCaptured()) {
                drawPointer(canvas, capturedX(), capturedY());
                return;
            }
            if (hardwarePointerDevice != NO_MOUSE) return;
            boolean bar = virtualMouse != null && !Float.isNaN(virtualX);
            if (!bar && nativeTouch && !gameMode) return;
            float px = pointerPinned() ? fixedTipX : viewport.left() + (bar ? virtualX : x) * viewport.width();
            float py = pointerPinned() ? fixedTipY : viewport.top() + (bar ? virtualY : y) * viewport.height();
            drawPointer(canvas, px, py);
        }
        private void drawPointer(Canvas canvas, float px, float py) {
            if (mouseStyle.shape != 3 && !session.isViewOnly()) {
                mouseStyle.pointer(canvas, px, py, mouseInput.hasPressedButton());
                return;
            }
            int transform = canvas.save();
            float factor = mouseStyle.scale / 100f;
            canvas.scale(factor, factor, px, py);
            drawHostPointer(canvas, px, py);
            canvas.restoreToCount(transform);
        }

        private void drawHostPointer(Canvas canvas, float px, float py) {
            if (bitmap != null) {
                bitmap.draw(canvas, px, py, density);
                return;
            }
            int saved = canvas.save();
            canvas.translate(px - glyphSize / 2f, py - glyphSize / 2f);
            glyph.setBounds(0, 0, glyphSize, glyphSize);
            glyph.draw(canvas);
            canvas.restoreToCount(saved);
        }
    }
}
