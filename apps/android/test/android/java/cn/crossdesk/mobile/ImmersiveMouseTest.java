package cn.crossdesk.mobile;

import android.view.InputDevice;
import android.view.MotionEvent;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import org.junit.Test;

import static org.junit.Assert.*;

public final class ImmersiveMouseTest {
    @Test public void captureSourceChangesDoNotOverrideManualOff() {
        ImmersiveMouseMode mode = new ImmersiveMouseMode();
        assertFalse(mode.enabled());
        mode.updateMousePresence(ImmersiveMouseMode.isMouseSource(InputDevice.SOURCE_MOUSE));
        assertTrue(mode.enabled());
        mode.updateMousePresence(ImmersiveMouseMode.isMouseSource(InputDevice.SOURCE_MOUSE_RELATIVE));
        assertTrue(mode.enabled());
        mode.updateMousePresence(false);
        assertFalse(mode.enabled());
        mode.updateMousePresence(true);
        assertTrue(mode.enabled());
        mode.setByUser(false);
        mode.updateMousePresence(false);
        mode.updateMousePresence(true);
        assertFalse(mode.enabled());
        assertTrue(ImmersiveMouseMode.isMouseSource(InputDevice.SOURCE_TOUCHPAD));
        assertTrue(ImmersiveMouseMode.isMouseSource(InputDevice.SOURCE_MOUSE | InputDevice.SOURCE_TOUCHPAD));
        assertFalse(ImmersiveMouseMode.isMouseSource(InputDevice.SOURCE_TOUCHSCREEN));
    }

    @Test public void pointerStopsAtVisibleEdgesWithoutPanning() {
        RemoteViewport viewport = new RemoteViewport();
        viewport.fit(1200, 800, 1600, 900);
        viewport.zoomBy(2, 600, 400);
        float offsetX = viewport.offsetX(), offsetY = viewport.offsetY();
        assertTrue(viewport.hasVisibleArea());
        assertEquals(.25f, viewport.capturedPointerX(.5f, -2000), .001f);
        assertEquals(.75f, viewport.capturedPointerX(.5f, 2000), .001f);
        assertEquals(offsetX, viewport.offsetX(), 0);
        assertEquals(offsetY, viewport.offsetY(), 0);
    }

    @Test public void movementCoalescingPreservesClicksAndScroll() {
        ArrayDeque<Runnable> executor = new ArrayDeque<>();
        List<String> events = new ArrayList<>();
        PointerMoveQueue queue = new PointerMoveQueue(executor::add,
                (x, y, flag, wheel) -> events.add("move " + x));
        queue.move(.1f, .5f);
        queue.move(.2f, .5f);
        queue.execute(() -> events.add("click"));
        queue.move(.3f, .5f);
        queue.execute(() -> events.add("scroll"));
        queue.move(.4f, .5f);
        while (!executor.isEmpty()) executor.remove().run();
        assertEquals(Arrays.asList("move 0.2", "click", "move 0.3", "scroll", "move 0.4"), events);
    }

    @Test public void movementOnButtonReportsIsAppliedOnce() {
        List<Float> deltas = new ArrayList<>();
        CapturedMouse mouse = new CapturedMouse((x, y) -> deltas.add(x),
                new RemoteMouseInput((x, y, flag, wheel) -> {}));
        mouse.applySample(1, 100, MotionEvent.ACTION_DOWN, 2, 0);
        mouse.applySample(1, 100, MotionEvent.ACTION_BUTTON_PRESS, 2, 0);
        mouse.applySample(1, 101, MotionEvent.ACTION_MOVE, 3, 0);
        mouse.applySample(1, 101, MotionEvent.ACTION_MOVE, 3, 0);
        assertEquals(Arrays.asList(2f, 3f, 3f), deltas);
    }

    @Test public void progressivelyReportedButtonsDoNotReleaseEachOther() {
        List<Integer> actions = new ArrayList<>();
        CapturedMouse mouse = new CapturedMouse((x, y) -> {},
                new RemoteMouseInput((x, y, flag, wheel) -> actions.add(flag)));
        int left = MotionEvent.BUTTON_PRIMARY, right = MotionEvent.BUTTON_SECONDARY;
        mouse.applyButtons(1, MotionEvent.ACTION_DOWN, 0, left | right);
        mouse.applyButtons(1, MotionEvent.ACTION_BUTTON_PRESS, left, left);
        mouse.applyButtons(1, MotionEvent.ACTION_BUTTON_PRESS, right, left | right);
        mouse.applyButtons(1, MotionEvent.ACTION_BUTTON_RELEASE, left, right);
        mouse.applyButtons(1, MotionEvent.ACTION_BUTTON_RELEASE, right, 0);
        mouse.applyButtons(1, MotionEvent.ACTION_UP, 0, 0);
        assertEquals(Arrays.asList(1, 3, 2, 4), actions);
    }
}
