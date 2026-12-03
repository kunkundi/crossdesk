package cn.crossdesk.mobile;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;
import org.junit.Test;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertTrue;

public final class CapturedTouchpadTest {
    private final List<Float> moves = new ArrayList<>();
    private final List<Integer> flags = new ArrayList<>();
    private final List<Integer> wheelTicks = new ArrayList<>();
    private final CapturedTouchpad touchpad = new CapturedTouchpad((dx, dy) -> moves.add(dx),
            new RemoteMouseInput((x, y, flag, wheel) -> {
                flags.add(flag);
                if (wheel != 0) wheelTicks.add(wheel);
            }));

    @Test public void liftingAndStartingAtAnotherPlacePreservesTheDesktopCursor() {
        single(200, 150);
        single(212, 142);
        touchpad.reset();
        // The device may reuse the contact ID at a distant point on the pad.
        single(38, 500);
        single(43, 495);
        assertEquals(Arrays.asList(24f, 10f), moves);
    }

    @Test public void switchingBetweenMotionAndScrollDoesNotMoveThePointer() {
        touchpad.begin(2000, 0);
        single(50, 60);
        touchpad.sample(0, 50, 60, 1, 170, 90);
        touchpad.sample(0, 50, 85, 1, 170, 115);
        touchpad.sample(1, 170, 115, -1, 0, 0);
        touchpad.sample(1, 172, 115, -1, 0, 0);
        touchpad.finish(2150);
        assertEquals(Collections.singletonList(4f), moves);
        assertEquals(Collections.singletonList(-1), wheelTicks);
        assertEquals(Collections.singletonList(7), flags);
    }

    @Test public void oneFingerTapUsesTheObservedTimeAndToleratesJitter() {
        touchpad.begin(52_000, 0);
        single(200, 150);
        for (int i = 0; i < 10; i++) {
            single(205, 150);
            single(200, 150);
        }
        touchpad.finish(52_090);
        assertEquals(Arrays.asList(1, 2), flags);
    }

    @Test public void twoFingerTapSendsOnlyRightClickAfterBothFingersLift() {
        touchpad.begin(3000, 0);
        single(220, 180);
        touchpad.sample(0, 220, 180, 1, 250, 170);
        touchpad.sample(0, 222, 181, 1, 253, 171);
        touchpad.sample(1, 253, 171, -1, 0, 0);
        assertTrue(flags.isEmpty());
        touchpad.finish(3110);
        assertEquals(Arrays.asList(3, 4), flags);
        assertTrue(moves.isEmpty());
    }

    @Test public void physicalClickAndLongTouchDoNotGenerateSyntheticClicks() {
        touchpad.begin(4000, 0);
        single(220, 180);
        touchpad.cancelTap();
        touchpad.finish(4110);
        touchpad.begin(5000, 0);
        single(220, 180);
        touchpad.finish(5350);
        assertTrue(flags.isEmpty());
    }

    @Test public void oppositeFingerMovementCannotLookLikeAStationaryRightTap() {
        touchpad.begin(6000, 0);
        single(220, 180);
        touchpad.sample(0, 220, 180, 1, 250, 170);
        touchpad.sample(0, 200, 180, 1, 270, 170);
        touchpad.finish(6120);
        assertTrue(flags.isEmpty());
    }

    private void single(float x, float y) {
        touchpad.sample(0, x, y, -1, 0, 0);
    }
}
