package cn.crossdesk.mobile;

import org.junit.Test;

import java.util.ArrayList;
import java.util.List;

import static org.junit.Assert.assertEquals;

public class RemoteMouseInputTest {
    private record Event(float x, float y, int flag, int wheel) { }

    @Test public void fractionalScrollKeepsBothAxesAndUsesTheLastPointerPosition() {
        List<Event> events = new ArrayList<>();
        RemoteMouseInput input = new RemoteMouseInput(
                (x, y, flag, wheel) -> events.add(new Event(x, y, flag, wheel)));
        input.move(.25f, .75f);
        events.clear();

        input.hardwareScroll(.25f, -.25f);
        assertEquals(List.of(), events);
        input.hardwareScroll(.25f, -.25f);
        input.hardwareScroll(0, -.25f);
        input.hardwareScroll(1, -.75f);

        assertEquals(List.of(new Event(.25f, .75f, 8, 1), new Event(.25f, .75f, 7, -1),
                new Event(.25f, .75f, 8, 1), new Event(.25f, .75f, 7, -1)), events);
    }

    @Test public void releaseClearsTheRemainderAndInvalidDeltasDoNotPoisonIt() {
        List<Integer> ticks = new ArrayList<>();
        RemoteMouseInput input = new RemoteMouseInput((x, y, flag, wheel) -> ticks.add(wheel));
        input.hardwareScroll(0, .25f);
        input.releaseAll();
        input.hardwareScroll(0, .25f);
        input.hardwareScroll(Float.NaN, Float.POSITIVE_INFINITY);
        assertEquals(List.of(), ticks);

        input.hardwareScroll(0, .25f);
        input.hardwareScroll(0, -1);
        assertEquals(List.of(1, -1), ticks);
    }
}
