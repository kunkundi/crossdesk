package cn.crossdesk.mobile;

import java.util.Arrays;
import org.junit.Test;
import static org.junit.Assert.assertEquals;

public class SessionCutoutTest {
    private static final SessionCutout LEFT = new SessionCutout(0, 180, 36, 220);

    private int dock(int x, int y, SessionCutout... holes) {
        return SessionCutout.orbTop(Arrays.asList(holes), x, y, 54, 54, 8, 338);
    }

    @Test public void keepsClearEdgesAndTheOppositeSide() {
        assertEquals(190, dock(0, 190));
        assertEquals(17, dock(0, 17, LEFT));
        assertEquals(190, dock(746, 190, LEFT));
    }

    @Test public void movesOnlyAsFarAsNeededOnEitherSide() {
        assertEquals(126, dock(0, 155, LEFT));
        assertEquals(220, dock(0, 190, LEFT));
        assertEquals(220, dock(746, 190, new SessionCutout(764, 180, 800, 220)));
        assertEquals(126, dock(0, 126, LEFT));
    }

    @Test public void handlesPortraitCornersAndMultipleCutouts() {
        assertEquals(42, dock(0, 17, new SessionCutout(25, 0, 65, 42)));
        assertEquals(17, dock(0, 17, new SessionCutout(180, 0, 220, 42)));
        assertEquals(126, dock(0, 184, LEFT, new SessionCutout(0, 235, 40, 285)));
    }

    @Test public void requestsSafeAreaFallbackWhenTheEdgeIsBlocked() {
        assertEquals(-1, dock(0, 184, new SessionCutout(0, 40, 40, 360)));
    }
}
