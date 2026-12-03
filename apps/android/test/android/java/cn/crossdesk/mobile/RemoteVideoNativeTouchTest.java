package cn.crossdesk.mobile;

import android.os.SystemClock;
import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.View;

import androidx.test.ext.junit.runners.AndroidJUnit4;
import androidx.test.platform.app.InstrumentationRegistry;

import org.junit.Test;
import org.junit.runner.RunWith;

import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.FutureTask;

import static android.view.MotionEvent.*;
import static org.junit.Assert.*;

/** Exercise the actual video input/viewport wiring without a JNI or remote session. */
@RunWith(AndroidJUnit4.class)
public class RemoteVideoNativeTouchTest {
    private static final float EPSILON = .001f;
    private static final int PRESS_SECOND = ACTION_POINTER_DOWN | (1 << ACTION_POINTER_INDEX_SHIFT);
    private static final int LIFT_SECOND = ACTION_POINTER_UP | (1 << ACTION_POINTER_INDEX_SHIFT);

    @Test public void defaultForwardsBothContactsImmediatelyWithoutMouseOrZoom() throws Exception {
        main(() -> {
            Fixture f = new Fixture();
            assertFalse(f.view.nativeTouchGesturesEnabled());
            f.screen(ACTION_DOWN, 0, 150, 100);
            f.assertContact(0, 0, 0, .3f, .2f);
            f.screen(PRESS_SECOND, 20, 150, 100, 250, 100);
            f.assertContact(1, 1, 0, .5f, .2f);
            f.screen(ACTION_MOVE, 30, 100, 125, 300, 125);
            assertArrayEquals(new float[]{0, 1, .2f, .25f, 1, 1, .6f, .25f}, f.contacts.get(2), EPSILON);
            f.screen(LIFT_SECOND, 40, 100, 125, 300, 125);
            f.screen(ACTION_UP, 50, 100, 125);
            f.assertContact(3, 1, 2, .6f, .25f);
            f.assertContact(4, 0, 2, .2f, .25f);
            assertEquals(5, f.contacts.size());
            assertTrue(f.pointers.isEmpty());
            assertEquals(1, f.surface.getScaleX(), EPSILON);
        });
    }

    @Test public void pinchOnlyChangesLocalViewThenNewPairScrollsOverZoomedRemotePixels() throws Exception {
        main(() -> {
            Fixture f = new Fixture();
            f.view.setNativeTouchGestures(true);
            f.screen(ACTION_DOWN, 0, 150, 200);
            f.screen(PRESS_SECOND, 20, 150, 200, 250, 200);
            f.screen(ACTION_MOVE, 30, 100, 200, 300, 200);
            f.screen(ACTION_MOVE, 40, 100, 300, 300, 300); // Still a pinch, not wheel.
            f.screen(LIFT_SECOND, 50, 100, 300, 300, 300);
            f.screen(ACTION_UP, 60, 100, 300);
            assertTrue(f.contacts.isEmpty());
            assertTrue(f.pointers.isEmpty());
            assertEquals(2, f.surface.getScaleX(), EPSILON);
            assertEquals(50, f.surface.getTranslationX(), EPSILON);
            assertEquals(150, f.surface.getTranslationY(), EPSILON);

            f.screen(ACTION_DOWN, 0, 250, 275);
            f.screen(PRESS_SECOND, 20, 250, 275, 350, 275);
            f.screen(ACTION_MOVE, 30, 250, 375, 350, 375);
            f.screen(ACTION_MOVE, 40, 150, 375, 450, 375); // Spread after wheel lock, no zoom.
            f.screen(LIFT_SECOND, 50, 150, 375, 450, 375);
            f.screen(ACTION_UP, 60, 150, 375);
            assertTrue(f.contacts.isEmpty());
            assertEquals(2, f.pointers.size());
            float step = 16 * f.view.getResources().getDisplayMetrics().density;
            f.assertPointer(0, .5f, .375f, 0, 0);
            f.assertPointer(1, .5f, .375f, 7, (int) (100 / step));
            assertEquals(2, f.surface.getScaleX(), EPSILON);
            assertEquals(50, f.surface.getTranslationX(), EPSILON);
            assertEquals(150, f.surface.getTranslationY(), EPSILON);

            f.pointers.clear();
            f.screen(ACTION_DOWN, 0, 250, 250);
            f.screen(PRESS_SECOND, 20, 250, 250, 350, 250);
            f.screen(ACTION_MOVE, 30, 150, 250, 250, 250);
            f.screen(LIFT_SECOND, 40, 150, 250, 250, 250);
            f.screen(ACTION_UP, 50, 150, 250);
            assertEquals(2, f.pointers.size());
            f.assertPointer(1, .5f, .35f, 8, (int) (100 / step));
            assertEquals(2, f.surface.getScaleX(), EPSILON);
        });
    }

    @Test public void touchpadSourceStaysRawAndMouseSourcesBypassAnActiveShortcut() throws Exception {
        main(() -> {
            Fixture f = new Fixture();
            f.view.setNativeTouchGestures(true);
            f.send(InputDevice.SOURCE_TOUCHPAD, TOOL_TYPE_FINGER, ACTION_DOWN, 0, 100, 150);
            f.assertContact(0, 0, 0, .2f, .3f);
            f.send(InputDevice.SOURCE_TOUCHPAD, TOOL_TYPE_FINGER, PRESS_SECOND, 20, 100, 150, 200, 150);
            f.assertContact(1, 1, 0, .4f, .3f);
            f.send(InputDevice.SOURCE_TOUCHPAD, TOOL_TYPE_FINGER, ACTION_CANCEL, 40, 100, 150, 200, 150);
            assertArrayEquals(new float[0], f.contacts.get(2), EPSILON);
            f.contacts.clear();
            assertTrue(f.pointers.isEmpty());

            f.screen(ACTION_DOWN, 0, 150, 200);
            // An unfocused view declines hardware events. Neither a normal mouse
            // nor a touchpad reported as a mouse starts/interrupts the pending chord.
            assertFalse(f.send(InputDevice.SOURCE_MOUSE, TOOL_TYPE_MOUSE, ACTION_DOWN, 10, 90, 200));
            assertFalse(f.send(InputDevice.SOURCE_MOUSE, TOOL_TYPE_FINGER, ACTION_DOWN, 15, 90, 200));
            f.screen(PRESS_SECOND, 20, 150, 200, 250, 200);
            f.screen(LIFT_SECOND, 30, 150, 200, 250, 200);
            assertTrue(f.pointers.isEmpty());
            f.screen(ACTION_UP, 40, 150, 200);
            assertTrue(f.contacts.isEmpty());
            assertEquals(3, f.pointers.size());
            f.assertPointer(1, .4f, .4f, 3, 0);
            f.assertPointer(2, .4f, .4f, 4, 0);
        });
    }

    @Test public void toggleCancelsOnlyItsStrokeWithoutReleasingHardwareButtons() throws Exception {
        main(() -> {
            Fixture f = new Fixture();
            f.view.mouseInput.hardwareButtons(BUTTON_PRIMARY);
            f.view.setNativeTouchGestures(true);
            f.screen(ACTION_DOWN, 0, 150, 200);
            assertTrue(f.contacts.isEmpty());
            f.view.setNativeTouchGestures(false);
            f.screen(PRESS_SECOND, 20, 150, 200, 250, 200);
            f.screen(LIFT_SECOND, 30, 150, 200, 250, 200);
            f.screen(ACTION_UP, 40, 150, 200);
            assertTrue(f.contacts.isEmpty());
            assertEquals(1, f.pointers.size());
            f.assertPointer(0, .5f, .5f, 1, 0);
            f.view.mouseInput.hardwareButtons(0);
            f.assertPointer(1, .5f, .5f, 2, 0);

            f.screen(ACTION_DOWN, 0, 150, 200);
            f.assertContact(0, 0, 0, .3f, .4f);
            f.view.setNativeTouchGestures(true);
            f.screen(PRESS_SECOND, 20, 150, 200, 250, 200);
            f.assertContact(1, 1, 0, .5f, .4f);
            f.screen(ACTION_CANCEL, 30, 150, 200, 250, 200);
            assertArrayEquals(new float[0], f.contacts.get(2), EPSILON);
            assertEquals(2, f.pointers.size());
        });
    }

    private static void main(Runnable test) throws Exception {
        FutureTask<Void> task = new FutureTask<>(test, null);
        InstrumentationRegistry.getInstrumentation().runOnMainSync(task);
        task.get();
    }

    private static final class Fixture implements RemoteVideoView.Session {
        final List<float[]> contacts = new ArrayList<>(), pointers = new ArrayList<>();
        final RemoteVideoView view;
        final View surface, cursor;
        long downTime = SystemClock.uptimeMillis();

        Fixture() {
            view = new RemoteVideoView(InstrumentationRegistry.getInstrumentation().getTargetContext(), this);
            int spec = View.MeasureSpec.makeMeasureSpec(500, View.MeasureSpec.EXACTLY);
            view.measure(spec, spec);
            view.layout(0, 0, 500, 500);
            view.videoSize(500, 500);
            surface = view.getChildAt(0);
            cursor = view.getChildAt(1);
            view.setNativeTouch(true);
        }

        void screen(int action, long time, float... xy) {
            if (action == ACTION_DOWN) downTime = SystemClock.uptimeMillis();
            assertTrue(send(InputDevice.SOURCE_TOUCHSCREEN, TOOL_TYPE_FINGER, action, time, xy));
        }
        boolean send(int source, int tool, int action, long time, float... xy) {
            int count = xy.length / 2;
            PointerProperties[] properties = new PointerProperties[count];
            PointerCoords[] coords = new PointerCoords[count];
            for (int i = 0; i < count; i++) {
                properties[i] = new PointerProperties();
                properties[i].id = i;
                properties[i].toolType = tool;
                coords[i] = new PointerCoords();
                coords[i].x = xy[2 * i];
                coords[i].y = xy[2 * i + 1];
            }
            MotionEvent event = MotionEvent.obtain(downTime, downTime + time, action, count,
                    properties, coords, 0, 0, 1, 1, 0, 0, source, 0);
            try { return cursor.onTouchEvent(event); }
            finally { event.recycle(); }
        }
        void assertContact(int index, int id, int phase, float x, float y) {
            assertArrayEquals(new float[]{id, phase, x, y}, contacts.get(index), EPSILON);
        }
        void assertPointer(int index, float x, float y, int flag, int wheel) {
            assertArrayEquals(new float[]{x, y, flag, wheel}, pointers.get(index), EPSILON);
        }
        @Override public boolean supportsNativeTouch() { return true; }
        @Override public boolean supportsRelativeMouse() { return true; }
        @Override public void surface(Surface surface) { }
        @Override public void touch(float[] points) { contacts.add(points); }
        @Override public void pointer(float x, float y, int flag, int wheel) {
            pointers.add(new float[]{x, y, flag, wheel});
        }
    }
}
