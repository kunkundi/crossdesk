package cn.crossdesk.mobile;

import org.junit.Test;
import static org.junit.Assert.*;

public class CameraShareStateTest {
    @Test public void defaultsOffAndRejectsDisallowedBegin() {
        CameraShareState state = new CameraShareState();
        assertEquals(CameraShareState.Phase.OFF, state.phase());
        assertFalse(state.pending());
        assertFalse(state.sharing());
        assertEquals(0, state.begin(false));
        assertFalse(state.pending());
    }

    @Test public void followsRequestCaptureShareAndTerminalEvents() {
        CameraShareState state = new CameraShareState();
        long first = state.begin(true);
        assertEquals(1, first);
        assertTrue(state.pending());
        assertFalse(state.sharing());
        assertEquals(CameraShareState.Phase.REQUESTING, state.phase());
        assertTrue(state.event(first, true, false));
        assertEquals(CameraShareState.Phase.WAITING_CAPTURE, state.phase());
        assertFalse(state.sharing());
        assertTrue(state.event(first, true, true));
        assertTrue(state.sharing());
        assertEquals(CameraShareState.Phase.SHARING, state.phase());
        // A repeated capture acknowledgement must not downgrade sharing.
        assertTrue(state.event(first, true, false));
        assertTrue(state.sharing());
        assertTrue(state.event(first, false, false));
        assertFalse(state.pending());
        assertFalse(state.sharing());
        assertEquals(CameraShareState.Phase.OFF, state.phase());
        assertEquals(0, state.request());
    }

    @Test public void ignoresStaleOrForeignRequestIds() {
        CameraShareState state = new CameraShareState();
        long first = state.begin(true);
        assertFalse(state.event(0, true, false));
        assertFalse(state.event(first + 1, true, false));
        assertEquals(CameraShareState.Phase.REQUESTING, state.phase());
        assertFalse(state.event(first + 1, false, false));
        assertTrue(state.pending());
        assertEquals(first, state.stop());
        assertEquals(0, state.stop());
        assertFalse(state.event(first, true, false));
        long second = state.begin(true);
        assertEquals(first + 1, second);
        assertFalse(state.event(first, true, true));
        assertFalse(state.sharing());
        assertTrue(state.event(second, true, true));
        assertTrue(state.sharing());
    }

    @Test public void stopOrTerminalClearsEveryLifecyclePath() {
        CameraShareState state = new CameraShareState();
        long request = state.begin(true);
        assertTrue(state.event(request, true, false));
        assertEquals(request, state.stop());
        assertEquals(CameraShareState.Phase.OFF, state.phase());
        assertFalse(state.pending());
        assertFalse(state.event(request, false, false));
        // Host busy/unavailable/timeout arrives as a terminal event.
        request = state.begin(true);
        assertTrue(state.event(request, false, false));
        assertFalse(state.pending());
        assertEquals(CameraShareState.Phase.OFF, state.phase());
        request = state.begin(true);
        assertTrue(state.event(request, true, true));
        assertTrue(state.event(request, false, false));
        assertFalse(state.sharing());
    }
}
