package cn.crossdesk.mobile;

import androidx.test.ext.junit.runners.AndroidJUnit4;
import org.junit.Test;
import org.junit.runner.RunWith;
import static org.junit.Assert.*;

@RunWith(AndroidJUnit4.class)
public class TwoFingerTapTest {
    private TwoFingerTap start() {
        TwoFingerTap tap = new TwoFingerTap(10);
        tap.begin(7, 20, 30, 1000);
        tap.add(3, 80, 50, 22, 32, 1050);
        return tap;
    }

    @Test public void emitsOnlyAfterBothPointersLiftInEitherOrder() {
        for (boolean firstDownLiftsFirst : new boolean[]{true, false}) {
            TwoFingerTap tap = start();
            assertEquals(51, tap.centerX(), 0);
            assertEquals(41, tap.centerY(), 0);
            assertFalse(tap.lift(firstDownLiftsFirst ? 7 : 3,
                    firstDownLiftsFirst ? 22 : 80, firstDownLiftsFirst ? 32 : 50, 1100));
            assertTrue(tap.lift(firstDownLiftsFirst ? 3 : 7,
                    firstDownLiftsFirst ? 80 : 22, firstDownLiftsFirst ? 50 : 32, 1150));
            assertFalse(tap.lift(7, 22, 32, 1160));
        }
    }

    @Test public void singleFingerAndLateSecondFingerNeverTap() {
        TwoFingerTap tap = new TwoFingerTap(10);
        tap.begin(7, 20, 30, 1000);
        assertFalse(tap.lift(7, 20, 30, 1100));
        tap.begin(7, 20, 30, 1000);
        tap.add(3, 80, 50, 20, 30, 1151);
        assertFalse(tap.lift(7, 20, 30, 1160));
        assertFalse(tap.lift(3, 80, 50, 1170));
    }

    @Test public void longHoldExpiresIncludingAfterFirstLift() {
        TwoFingerTap tap = start();
        assertFalse(tap.lift(7, 22, 32, 1100));
        assertFalse(tap.lift(3, 80, 50, 1251));
        tap = start();
        assertFalse(tap.lift(7, 22, 32, 1300));
        assertFalse(tap.lift(3, 80, 50, 1310));
    }

    @Test public void movementOutAndBackCannotRestoreEligibility() {
        for (int id : new int[]{7, 3}) {
            TwoFingerTap tap = start();
            tap.move(id, id == 7 ? 31 : 91, id == 7 ? 30 : 50, 1070);
            tap.move(id, id == 7 ? 20 : 80, id == 7 ? 30 : 50, 1080);
            assertFalse(tap.lift(7, 20, 30, 1100));
            assertFalse(tap.lift(3, 80, 50, 1150));
        }
    }

    @Test public void movementBeforeSecondDownAndAfterFirstLiftCounts() {
        TwoFingerTap tap = new TwoFingerTap(10);
        tap.begin(7, 20, 30, 1000);
        tap.add(3, 80, 50, 31, 30, 1050);
        assertFalse(tap.lift(7, 31, 30, 1100));
        assertFalse(tap.lift(3, 80, 50, 1150));
        tap = start();
        assertFalse(tap.lift(7, 22, 32, 1100));
        tap.move(3, 80, 61, 1110);
        assertFalse(tap.lift(3, 80, 50, 1150));
    }

    @Test public void thirdFingerAndReplacementFingerCancelWholeSequence() {
        TwoFingerTap tap = start();
        tap.add(9, 50, 50, 22, 32, 1060);
        assertFalse(tap.lift(7, 22, 32, 1100));
        assertFalse(tap.lift(3, 80, 50, 1150));
        tap = start();
        assertFalse(tap.lift(3, 80, 50, 1100));
        tap.add(9, 50, 50, 22, 32, 1110);
        assertFalse(tap.lift(7, 22, 32, 1120));
        assertFalse(tap.lift(9, 50, 50, 1130));
    }

    @Test public void cancellationIsStickyUntilNextDown() {
        TwoFingerTap tap = start();
        tap.cancel();
        tap.add(8, 80, 50, 22, 32, 1070);
        assertFalse(tap.lift(7, 22, 32, 1100));
        assertFalse(tap.lift(3, 80, 50, 1150));
        tap.begin(12, 20, 30, 2000);
        tap.add(5, 80, 50, 20, 30, 2050);
        assertFalse(tap.lift(5, 80, 50, 2100));
        assertTrue(tap.lift(12, 20, 30, 2150));
    }

    @Test public void boundaryValuesAndRepeatedTapsAreAccepted() {
        TwoFingerTap tap = new TwoFingerTap(10);
        for (long started : new long[]{1000, 1300}) {
            tap.begin(7, 20, 30, started);
            tap.add(3, 80, 50, 20, 30, started + TwoFingerTap.DOWN_GAP_MS);
            assertFalse(tap.lift(3, 86, 58, started + 200));
            assertTrue(tap.lift(7, 26, 38, started + TwoFingerTap.DURATION_MS));
        }
    }
}
