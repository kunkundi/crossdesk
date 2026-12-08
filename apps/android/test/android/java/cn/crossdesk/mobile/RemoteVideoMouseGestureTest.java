package cn.crossdesk.mobile;

import android.app.Dialog;
import android.os.SystemClock;
import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.PointerIcon;
import android.view.Surface;
import android.view.View;
import android.view.ViewGroup;
import android.widget.ScrollView;
import android.widget.TextView;

import androidx.test.core.app.ActivityScenario;
import androidx.test.ext.junit.runners.AndroidJUnit4;
import androidx.test.platform.app.InstrumentationRegistry;

import org.junit.Test;
import org.junit.runner.RunWith;

import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.FutureTask;
import java.util.concurrent.TimeUnit;

import static android.view.MotionEvent.*;
import static org.junit.Assert.*;

/** Exercise touchscreen routing with a real view and a recording session (no JNI). */
@RunWith(AndroidJUnit4.class)
public class RemoteVideoMouseGestureTest {
    private static final int SECOND_DOWN = ACTION_POINTER_DOWN | (1 << ACTION_POINTER_INDEX_SHIFT);
    private static final int SECOND_UP = ACTION_POINTER_UP | (1 << ACTION_POINTER_INDEX_SHIFT);
    private static final int THIRD_DOWN = ACTION_POINTER_DOWN | (2 << ACTION_POINTER_INDEX_SHIFT);
    private static final int THIRD_UP = ACTION_POINTER_UP | (2 << ACTION_POINTER_INDEX_SHIFT);
    private static final float EPS = .001f;

    @Test public void externalWheelRoutesToRemoteAndLocalPanel() throws Exception {
        try (ActivityScenario<MainActivity> scenario = ActivityScenario.launch(MainActivity.class)) {
            CompletableFuture<Fixture> focused = new CompletableFuture<>();
            boolean[] localConsumed = {false};
            ScrollView[] localPanel = new ScrollView[1];
            scenario.onActivity(activity -> {
                dismissPrivacyConsent(activity);
                Fixture f = new Fixture();
                android.widget.FrameLayout root = new android.widget.FrameLayout(activity);
                root.setFocusableInTouchMode(true);
                float density = activity.getResources().getDisplayMetrics().density;

                android.widget.FrameLayout.LayoutParams videoLayout = new android.widget.FrameLayout.LayoutParams(
                        Math.round(260 * density), Math.round(260 * density));
                videoLayout.leftMargin = Math.round(32 * density);
                videoLayout.topMargin = Math.round(40 * density);
                root.addView(f.view, videoLayout);

                SessionControls controls = new SessionControls(activity, new MobileUi(activity), inset -> {},
                        new SessionControls.Actions() {
                            public void disconnect() {}
                            public void display() {}
                            public void clipboard() {}
                            public void key(int code) {}
                            public void chord(int code, int[] modifiers) {}
                            public void shortcut(int code) {}
                            public void text(String value) {}
                            public void mute() {}
                            public void mouse() {}
                            public void virtualMouse() {}
                            public boolean autoRotate() { return false; }
                            public void setAutoRotate(boolean enabled) {}
                            public void videoSettings(int field, int value) {}
                            public void retryVideoSettings() {}
                            public void sendFile() {}
                            public void saveFile() {}
                            public void secureAttention() {}
                        });
                controls.videoSize(1, 1);
                setField(activity, "page", "session");
                setField(activity, "video", f.view);
                setField(activity, "controls", controls);

                RemoteKeyboard keyboard = (RemoteKeyboard) getField(controls, "keyboard");
                RemoteShortcutPanel panel = (RemoteShortcutPanel) getField(keyboard, "shortcutPanel");
                panel.platform("windows");
                View panelView = panel.create();
                setField(keyboard, "opened", true);
                setField(keyboard, "computer", true);
                setField(keyboard, "shortcuts", true);
                android.widget.FrameLayout.LayoutParams panelLayout = new android.widget.FrameLayout.LayoutParams(
                        Math.round(280 * density), Math.round(180 * density),
                        android.view.Gravity.BOTTOM | android.view.Gravity.END);
                panelLayout.rightMargin = Math.round(20 * density);
                panelLayout.bottomMargin = Math.round(20 * density);
                root.addView(panelView, panelLayout);
                localPanel[0] = (ScrollView) getField(panel, "gridScroll");
                localPanel[0].getChildAt(0).setMinimumHeight(Math.round(320 * density));
                localPanel[0].setOnGenericMotionListener((view, event) -> {
                    localConsumed[0] = true;
                    return false;
                });

                activity.setContentView(root);
                root.requestFocus();
                View decor = activity.getWindow().getDecorView();
                decor.getViewTreeObserver().addOnWindowFocusChangeListener(hasFocus -> {
                    if (hasFocus) focused.complete(f);
                });
                if (activity.hasWindowFocus()) focused.complete(f);
            });
            Fixture f = focused.get(10, TimeUnit.SECONDS);
            scenario.onActivity(activity -> {
                f.view.videoSize(f.view.getWidth(), f.view.getHeight());
                int maxPanelScroll = localPanel[0].getChildAt(0).getHeight() - localPanel[0].getHeight();
                assertTrue("Shortcut list should exceed its visible height", maxPanelScroll > 1);
                localPanel[0].scrollTo(0, maxPanelScroll / 2);
                assertTrue(localPanel[0].canScrollVertically(-1) && localPanel[0].canScrollVertically(1));
                int[] videoLocation = new int[2];
                f.view.getLocationInWindow(videoLocation);
                assertTrue("Video test view must have a non-zero window offset",
                        videoLocation[0] > 0 && videoLocation[1] > 0);

                long now = SystemClock.uptimeMillis();
                PointerProperties touchpadProperties = new PointerProperties();
                touchpadProperties.id = 0;
                touchpadProperties.toolType = TOOL_TYPE_FINGER;
                PointerCoords touchpadCoords = new PointerCoords();
                touchpadCoords.x = -100;
                touchpadCoords.y = -100;
                touchpadCoords.setAxisValue(AXIS_VSCROLL, 1f);
                MotionEvent touchpadWheel = MotionEvent.obtain(now, now, ACTION_SCROLL, 1,
                        new PointerProperties[]{touchpadProperties}, new PointerCoords[]{touchpadCoords},
                        0, 0, 1, 1, 11, 0, InputDevice.SOURCE_TOUCHPAD, 0);
                try {
                    assertTrue(activity.dispatchGenericMotionEvent(touchpadWheel));
                } finally {
                    touchpadWheel.recycle();
                }
                assertEquals(1, f.actions().size());
                assertEquals(7, f.actions().get(0)[2], EPS);
                assertEquals(1, f.actions().get(0)[3], EPS);

                int[] panelLocation = new int[2];
                localPanel[0].getLocationInWindow(panelLocation);
                PointerProperties mouseProperties = new PointerProperties();
                mouseProperties.id = 0;
                mouseProperties.toolType = TOOL_TYPE_MOUSE;
                PointerCoords mouseCoords = new PointerCoords();
                mouseCoords.x = panelLocation[0] + localPanel[0].getWidth() / 2f;
                mouseCoords.y = panelLocation[1] + localPanel[0].getHeight() / 2f;
                mouseCoords.setAxisValue(AXIS_VSCROLL, -1f);
                int panelScrollY = localPanel[0].getScrollY();
                MotionEvent panelWheel = MotionEvent.obtain(now, now, ACTION_SCROLL, 1,
                        new PointerProperties[]{mouseProperties}, new PointerCoords[]{mouseCoords},
                        0, 0, 1, 1, 12, 0, InputDevice.SOURCE_MOUSE, 0);
                try {
                    activity.dispatchGenericMotionEvent(panelWheel);
                } finally {
                    panelWheel.recycle();
                }
                assertTrue("Wheel over the shortcut list should reach its local scroll view", localConsumed[0]);
                assertTrue("Wheel over the shortcut list should scroll the local panel",
                        localPanel[0].getScrollY() > panelScrollY);
                assertEquals("Local shortcut scrolling must not scroll the remote desktop", 1, f.actions().size());

                f.packets.clear();
                mouseCoords.x = videoLocation[0] + f.view.getWidth() * .72f;
                mouseCoords.y = videoLocation[1] + f.view.getHeight() * .28f;
                mouseCoords.setAxisValue(AXIS_VSCROLL, 1f);
                MotionEvent videoWheel = MotionEvent.obtain(now, now, ACTION_SCROLL, 1,
                        new PointerProperties[]{mouseProperties}, new PointerCoords[]{mouseCoords},
                        0, 0, 1, 1, 13, 0, InputDevice.SOURCE_MOUSE, 0);
                try {
                    assertTrue(activity.dispatchGenericMotionEvent(videoWheel));
                } finally {
                    videoWheel.recycle();
                }
                assertEquals(1, f.actions().size());
                assertEquals(.72f, f.actions().get(0)[0], EPS);
                assertEquals(.28f, f.actions().get(0)[1], EPS);
                assertEquals(7, f.actions().get(0)[2], EPS);
                assertEquals(1, f.actions().get(0)[3], EPS);
            });
        }
    }

    private static void dismissPrivacyConsent(MainActivity activity) {
        Dialog dialog = (Dialog) getField(activity, "privacyDialog");
        if (dialog == null || !dialog.isShowing()) return;
        TextView decline = findText(dialog.getWindow().getDecorView(), L10n.tr("暂不同意"));
        assertNotNull("First-run privacy consent should offer a decline action", decline);
        decline.performClick();
    }

    private static TextView findText(View view, String text) {
        if (view instanceof TextView && ((TextView) view).getText().toString().equals(text)) return (TextView) view;
        if (view instanceof ViewGroup) {
            ViewGroup parent = (ViewGroup) view;
            for (int i = 0; i < parent.getChildCount(); i++) {
                TextView found = findText(parent.getChildAt(i), text);
                if (found != null) return found;
            }
        }
        return null;
    }

    private static Object getField(Object target, String name) {
        try {
            var field = target.getClass().getDeclaredField(name);
            field.setAccessible(true);
            return field.get(target);
        } catch (ReflectiveOperationException error) {
            throw new AssertionError(error);
        }
    }

    private static void setField(Object target, String name, Object value) {
        try {
            var field = target.getClass().getDeclaredField(name);
            field.setAccessible(true);
            field.set(target, value);
        } catch (ReflectiveOperationException error) {
            throw new AssertionError(error);
        }
    }

    @Test public void remoteDefaultHardwareCursorDoesNotRestoreThePlatformArrow() throws Exception {
        try (ActivityScenario<MainActivity> scenario = ActivityScenario.launch(MainActivity.class)) {
            CompletableFuture<Fixture> focused = new CompletableFuture<>();
            Dialog[] window = new Dialog[1];
            scenario.onActivity(activity -> {
                Fixture f = new Fixture();
                window[0] = new Dialog(activity);
                window[0].setContentView(f.view);
                f.view.getViewTreeObserver().addOnWindowFocusChangeListener(hasFocus -> {
                    if (hasFocus) focused.complete(f);
                });
                window[0].show();
                int fill = ViewGroup.LayoutParams.MATCH_PARENT;
                window[0].getWindow().setLayout(fill, fill);
            });
            try {
                Fixture f = focused.get(10, TimeUnit.SECONDS);
                main(() -> {
                    f.view.videoSize(f.view.getWidth(), f.view.getHeight() / 2);
                    PointerIcon systemArrow = PointerIcon.getSystemIcon(f.view.getContext(), PointerIcon.TYPE_ARROW);
                    assertNull(f.cursor.getPointerIcon());
                    PointerIcon remoteArrow = f.resolveMouseIcon(.5f, .5f);
                    assertNotNull(remoteArrow);
                    assertFalse(systemArrow.equals(remoteArrow));
                    assertEquals(systemArrow, f.resolveMouseIcon(.5f, .1f));
                    f.view.setHardwarePointerDevice(0);
                    assertEquals(remoteArrow, f.cursor.getPointerIcon());
                });
            } finally {
                main(window[0]::dismiss);
            }
        }
    }

    @Test public void hardwareCursorTracksRemoteTextAndHiddenStates() throws Exception {
        main(() -> {
            Fixture f = new Fixture();
            f.view.setHardwarePointerDevice(0);
            PointerIcon remoteArrow = f.cursor.getPointerIcon();
            f.view.setCursor(7, null); // RemoteCursorShape::text
            PointerIcon textCursor = f.cursor.getPointerIcon();
            assertNotNull(textCursor);
            assertFalse(remoteArrow.equals(textCursor));
            f.view.setCursor(1, null); // RemoteCursorShape::none
            assertEquals(PointerIcon.getSystemIcon(f.view.getContext(), PointerIcon.TYPE_NULL),
                    f.cursor.getPointerIcon());
            assertFalse(f.view.hasWindowFocus());
            assertEquals(PointerIcon.getSystemIcon(f.view.getContext(), PointerIcon.TYPE_ARROW),
                    f.resolveMouseIcon(.5f, .5f));
        });
    }

    @Test public void allFourDirectionsAtFitAndZoomInBothMouseModes() throws Exception {
        main(() -> {
            for (boolean relative : new boolean[]{false, true}) {
                Fixture f = new Fixture();
                f.view.setRelative(relative);
                for (boolean zoom : new boolean[]{false, true}) {
                    if (zoom) f.pinch();
                    float scale = zoom ? 2 : 1;
                    assertEquals(scale, f.surface.getScaleX(), EPS);
                    for (int i = 0; i < 4; i++) {
                        float dx = i == 0 ? -65 : i == 1 ? 65 : 0;
                        float dy = i == 2 ? -65 : i == 3 ? 65 : 0;
                        f.packets.clear();
                        f.start();
                        f.send(ACTION_MOVE, 250 + dx, 300 + dy, 350 + dx, 300 + dy);
                        f.end(250 + dx, 300 + dy, 350 + dx, 300 + dy);
                        List<float[]> actions = f.actions();
                        assertEquals(1, actions.size());
                        assertEquals(i < 2 ? 8 : 7, actions.get(0)[2], EPS);
                        assertEquals(i == 0 || i == 3 ? 4 : -4, actions.get(0)[3], EPS);
                        assertEquals(scale, f.surface.getScaleX(), EPS);
                    }
                }
            }
        });
    }

    @Test public void unevenParallelStartDoesNotZoomAndPointerIndicesCanReorder() throws Exception {
        main(() -> {
            Fixture f = new Fixture();
            f.start();
            f.send(ACTION_MOVE, 253, 300, 372, 300); // Centroid moves 12.5 dp, spacing grows 19 dp.
            assertTrue(f.actions().isEmpty());
            assertEquals(1, f.surface.getScaleX(), EPS);
            f.sendWithIds(ACTION_MOVE, new int[]{1, 0}, 432, 300, 313, 300);
            f.end(313, 300, 432, 300);
            List<float[]> actions = f.actions();
            assertEquals(1, actions.size());
            assertEquals(8, actions.get(0)[2], EPS);
            assertEquals(-4, actions.get(0)[3], EPS);
            assertEquals(1, f.surface.getScaleX(), EPS);
        });
    }

    @Test public void oneFingerAnchoredPinchFollowsMovingCenterWithoutScrolling() throws Exception {
        main(() -> {
            Fixture f = new Fixture();
            f.start();
            f.send(ACTION_MOVE, 250, 300, 450, 300);
            f.end(250, 300, 450, 300);
            assertTrue(f.actions().isEmpty());
            assertEquals(2, f.surface.getScaleX(), EPS);
            // Old center at 300 dp moves to 350 dp; the fixed left finger stays on its content.
            assertEquals(50, f.surface.getTranslationX() / f.density, .5f);
            assertEquals(0, f.surface.getTranslationY(), .5f);
        });
    }

    @Test public void absoluteWheelTargetsVisibleVirtualMouseAfterZoomWithoutExtraMove() throws Exception {
        main(() -> {
            Fixture f = new Fixture();
            f.view.setRelative(false);
            MobileUi ui = new MobileUi(f.view.getContext());
            VirtualMouseBar bar = new VirtualMouseBar(ui, f.view.mouseInput);
            // dev 分支的 app 在 applyViewport 中读取 bar 高度；真机由 addView 提供参数，测试需补齐。
            bar.setLayoutParams(new android.widget.FrameLayout.LayoutParams(
                    ui.dp(VirtualMouseBar.WIDTH_DP), ui.dp(VirtualMouseBar.HEIGHT_DP)));
            f.view.positionMouseBar(bar, 570 * f.density, 565 * f.density);
            f.view.moveMouseBar(-210 * f.density, -245 * f.density);
            float[] old = f.packets.get(f.packets.size() - 1);
            f.pinch();
            f.start();
            f.packets.clear();
            f.send(ACTION_MOVE, 250, 365, 350, 365);
            f.end(250, 365, 350, 365);
            assertEquals(1, f.packets.size());
            float[] sent = f.packets.get(0);
            assertArrayEquals(new float[]{.25f + old[0] / 2, .25f + old[1] / 2, 7, 4}, sent, EPS);
        });
    }

    @Test public void shortScrollAndDeliberateTurnSendOneAxisAtATime() throws Exception {
        main(() -> {
            Fixture f = new Fixture();
            f.start();
            f.send(ACTION_MOVE, 250, 330, 350, 330);
            f.send(ACTION_MOVE, 260, 330, 360, 330);
            f.send(ACTION_MOVE, 278, 330, 378, 330);
            f.end(278, 330, 378, 330);
            List<float[]> actions = f.actions();
            assertEquals(2, actions.size());
            assertArrayEquals(new float[]{7, 1}, new float[]{actions.get(0)[2], actions.get(0)[3]}, EPS);
            assertArrayEquals(new float[]{8, -1}, new float[]{actions.get(1)[2], actions.get(1)[3]}, EPS);
            assertEquals(1, f.surface.getScaleX(), EPS);
        });
    }

    @Test public void addingThirdFingerPansLocallyThenRemainingPairRebases() throws Exception {
        main(() -> {
            Fixture f = new Fixture();
            f.pinch();
            f.start();
            f.send(THIRD_DOWN, 250, 300, 350, 300, 300, 340);
            f.send(ACTION_MOVE, 290, 300, 390, 300, 340, 340);
            assertEquals(40, f.surface.getTranslationX() / f.density, .5f);
            assertTrue(f.actions().isEmpty());
            f.send(THIRD_UP, 290, 300, 390, 300, 340, 340);
            f.send(ACTION_MOVE, 290, 340, 390, 340);
            f.end(290, 340, 390, 340);
            List<float[]> actions = f.actions();
            assertEquals(1, actions.size());
            assertEquals(7, actions.get(0)[2], EPS);
            assertEquals(2, actions.get(0)[3], EPS);
            assertEquals(2, f.surface.getScaleX(), EPS);
        });
    }

    @Test public void releaseAndCancelDiscardPendingScrollUntilFreshDown() throws Exception {
        main(() -> {
            Fixture f = new Fixture();
            f.start();
            f.send(ACTION_MOVE, 250, 315, 350, 315);
            f.view.setRelative(true);
            f.send(ACTION_MOVE, 250, 400, 350, 400);
            f.send(ACTION_CANCEL, 250, 400, 350, 400);
            assertTrue(f.actions().isEmpty());
            f.start();
            f.send(ACTION_MOVE, 250, 315, 350, 315);
            f.send(ACTION_CANCEL, 250, 315, 350, 315);
            f.start();
            f.send(ACTION_MOVE, 250, 320, 350, 320);
            f.end(250, 320, 350, 320);
            assertEquals(1, f.actions().size());
            assertEquals(1, f.actions().get(0)[3], EPS);
        });
    }

    @Test public void absoluteWheelWithoutTheBarUsesTheCurrentPointerAfterZoom() throws Exception {
        main(() -> {
            Fixture f = new Fixture();
            f.view.setRelative(false);
            f.pinch();
            f.start();
            f.packets.clear();
            // 没有虚拟鼠标时，滚轮沿用按下位置映射的当前指针，而不是双指中心。
            f.send(ACTION_MOVE, 250, 365, 350, 365);
            f.end(250, 365, 350, 365);
            List<float[]> actions = f.actions();
            assertEquals(1, actions.size());
            assertArrayEquals(new float[]{550 / 1200f, 600 / 1200f, 7, 4}, actions.get(0), EPS);
        });
    }

    @Test public void relativeWheelAfterZoomStaysOnTheCurrentCursor() throws Exception {
        main(() -> {
            Fixture f = new Fixture();
            f.view.setRelative(true);
            f.pinch();
            assertEquals(2, f.surface.getScaleX(), EPS);
            f.view.mouseInput.move(.7f, .8f);
            f.start();
            f.packets.clear();
            // 双指中心落在 (.5, .608)，相对模式必须继续使用光标 (.7, .8)。
            f.send(ACTION_MOVE, 250, 365, 350, 365);
            f.end(250, 365, 350, 365);
            List<float[]> actions = f.actions();
            assertEquals(1, actions.size());
            assertArrayEquals(new float[]{.7f, .8f, 7, 4}, actions.get(0), EPS);
            assertEquals(2, f.surface.getScaleX(), EPS);
        });
    }

    @Test public void releaseMouseDiscardsPendingScrollAndIgnoresLateEvents() throws Exception {
        main(() -> {
            Fixture f = new Fixture();
            f.start();
            f.send(ACTION_MOVE, 250, 315, 350, 315);
            f.view.releaseMouse();
            f.packets.clear();
            f.send(ACTION_MOVE, 250, 500, 350, 500);
            f.send(ACTION_CANCEL, 250, 500, 350, 500);
            // 释放后到下一次按下之间，任何残留事件都不能再动光标或发滚轮。
            assertTrue(f.packets.isEmpty());
            assertTrue(f.actions().isEmpty());
            f.start();
            f.send(ACTION_MOVE, 250, 316, 350, 316);
            f.end(250, 316, 350, 316);
            assertEquals(1, f.actions().size());
            assertEquals(1, f.actions().get(0)[3], EPS);
        });
    }

    @Test public void nativeTouchStillSendsRawContactsInsteadOfMousePackets() throws Exception {
        main(() -> {
            Fixture f = new Fixture();
            f.view.setNativeTouch(true);
            f.start();
            f.send(ACTION_MOVE, 250, 370, 350, 370);
            f.end(250, 370, 350, 370);
            assertEquals(5, f.contacts.size());
            assertArrayEquals(new float[]{0, 1, 250f / 600, 370f / 600,
                    1, 1, 350f / 600, 370f / 600}, f.contacts.get(2), EPS);
            assertTrue(f.packets.isEmpty());
            assertEquals(1, f.surface.getScaleX(), EPS);
        });
    }

    private static void main(Runnable work) throws Exception {
        FutureTask<Void> task = new FutureTask<>(work, null);
        InstrumentationRegistry.getInstrumentation().runOnMainSync(task);
        task.get();
    }

    private static final class Fixture implements RemoteVideoView.Session {
        final RemoteVideoView view;
        final View surface, cursor;
        final float density;
        final List<float[]> packets = new ArrayList<>(), contacts = new ArrayList<>();
        long down, elapsed;

        Fixture() {
            view = new RemoteVideoView(InstrumentationRegistry.getInstrumentation().getTargetContext(), this);
            density = view.getResources().getDisplayMetrics().density;
            int px = Math.round(600 * density);
            int spec = View.MeasureSpec.makeMeasureSpec(px, View.MeasureSpec.EXACTLY);
            view.measure(spec, spec);
            view.layout(0, 0, px, px);
            view.videoSize(px, px);
            surface = view.getChildAt(0);
            cursor = view.getChildAt(1);
        }

        PointerIcon resolveMouseIcon(float fractionX, float fractionY) {
            MotionEvent event = MotionEvent.obtain(SystemClock.uptimeMillis(), SystemClock.uptimeMillis(),
                    ACTION_HOVER_MOVE, view.getWidth() * fractionX, view.getHeight() * fractionY, 0);
            event.setSource(InputDevice.SOURCE_MOUSE);
            try { return view.onResolvePointerIcon(event, 0); }
            finally { event.recycle(); }
        }

        void start() { send(ACTION_DOWN, 250, 300); send(SECOND_DOWN, 250, 300, 350, 300); }
        void end(float x0, float y0, float x1, float y1) { send(SECOND_UP, x0, y0, x1, y1); send(ACTION_UP, x0, y0); }
        void pinch() { start(); send(ACTION_MOVE, 200, 300, 400, 300); end(200, 300, 400, 300); }

        List<float[]> actions() {
            List<float[]> out = new ArrayList<>();
            for (float[] packet : packets) if (packet[2] != 0) out.add(packet);
            return out;
        }

        void send(int action, float... coords) { sendWithIds(action, new int[]{0, 1, 2}, coords); }

        void sendWithIds(int action, int[] ids, float... xy) {
            if (action == ACTION_DOWN) { down = SystemClock.uptimeMillis(); elapsed = 0; }
            int count = xy.length / 2;
            PointerProperties[] props = new PointerProperties[count];
            PointerCoords[] points = new PointerCoords[count];
            for (int i = 0; i < count; i++) {
                props[i] = new PointerProperties();
                props[i].id = ids[i];
                props[i].toolType = TOOL_TYPE_FINGER;
                points[i] = new PointerCoords();
                points[i].x = density * xy[2 * i];
                points[i].y = density * xy[2 * i + 1];
                points[i].pressure = 1;
            }
            MotionEvent event = MotionEvent.obtain(down, down + elapsed, action, count, props, points,
                    0, 0, 1, 1, 0, 0, InputDevice.SOURCE_TOUCHSCREEN, 0);
            elapsed += 10;
            try { assertTrue(cursor.onTouchEvent(event)); }
            finally { event.recycle(); }
        }

        @Override public boolean supportsNativeTouch() { return true; }
        @Override public boolean supportsRelativeMouse() { return true; }
        @Override public void pointer(float x, float y, int flag, int wheel) { packets.add(new float[]{x, y, flag, wheel}); }
        @Override public void touch(float[] points) { contacts.add(points); }
        @Override public void surface(Surface surface) { }
    }
}
