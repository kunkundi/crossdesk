package cn.crossdesk.mobile;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;
import org.junit.Test;

import static org.junit.Assert.assertEquals;

public final class CapturedTouchpadTest {
    @Test public void liftingAndStartingAtAnotherPlacePreservesTheDesktopCursor() {
        List<Float> moves = new ArrayList<>();
        CapturedTouchpad touchpad = new CapturedTouchpad((dx, dy) -> moves.add(dx),
                new RemoteMouseInput((x, y, flag, wheel) -> {}), 8);
        touchpad.sample(1, 0, -1, 200, 150);
        touchpad.sample(1, 0, -1, 212, 142);
        touchpad.reset();
        // The device may reuse the contact ID at a distant point on the pad.
        touchpad.sample(1, 0, -1, 38, 500);
        touchpad.sample(1, 0, -1, 43, 495);
        assertEquals(Arrays.asList(12f, 5f), moves);
    }

    @Test public void switchingBetweenMotionAndScrollDoesNotMoveThePointer() {
        List<Float> moves = new ArrayList<>();
        List<Integer> wheelTicks = new ArrayList<>();
        CapturedTouchpad touchpad = new CapturedTouchpad((dx, dy) -> moves.add(dx),
                new RemoteMouseInput((x, y, flag, wheel) -> wheelTicks.add(wheel)), 8);
        touchpad.sample(1, 0, -1, 50, 60);
        touchpad.sample(2, 0, 1, 110, 300);
        touchpad.sample(2, 0, 1, 110, 325);
        touchpad.sample(1, 1, -1, 160, 340);
        touchpad.sample(1, 1, -1, 162, 340);
        assertEquals(Collections.singletonList(2f), moves);
        assertEquals(Collections.singletonList(-1), wheelTicks);
    }
}
