package cn.crossdesk.mobile;

import androidx.test.ext.junit.runners.AndroidJUnit4;
import org.junit.Test;
import org.junit.runner.RunWith;
import static org.junit.Assert.*;

/** 双指手势分类、滚动累积与方向锁定的回归检查。 */
@RunWith(AndroidJUnit4.class)
public class TwoFingerScrollTest {
    @Test public void twoFingerTranslationLocksScrollDespiteLaterSpacingChanges() {
        TwoFingerGesture gesture = new TwoFingerGesture(14, 18);
        gesture.begin(2,0, 0, 100);
        assertEquals(TwoFingerGesture.Mode.UNDECIDED, gesture.update(0, 8, 100));
        assertEquals(TwoFingerGesture.Mode.SCROLL, gesture.update(0, 15, 100));
        assertEquals(TwoFingerGesture.Mode.SCROLL, gesture.update(0, 30, 130));
        assertEquals(TwoFingerGesture.Mode.SCROLL, gesture.update(0, 45, 70));
    }

    @Test public void clearSpacingChangeLocksPinchAndNeverScrolls() {
        TwoFingerGesture gesture = new TwoFingerGesture(14, 18);
        gesture.begin(2,0, 0, 100);
        assertEquals(TwoFingerGesture.Mode.UNDECIDED, gesture.update(0, 0, 110));
        assertEquals(TwoFingerGesture.Mode.PINCH, gesture.update(0, 0, 120));
        assertEquals(TwoFingerGesture.Mode.PINCH, gesture.update(0, 100, 140));
    }

    @Test public void movementBelowBothThresholdsStaysUndecided() {
        TwoFingerGesture gesture = new TwoFingerGesture(14, 18);
        gesture.begin(2,0, 0, 100);
        assertEquals(TwoFingerGesture.Mode.UNDECIDED, gesture.update(0, 8, 112));
    }

    @Test public void newContactsResetThePreviousGestureBaseline() {
        TwoFingerGesture gesture = new TwoFingerGesture(14, 18);
        gesture.begin(2,0, 0, 100);
        assertEquals(TwoFingerGesture.Mode.SCROLL, gesture.update(0, 20, 100));
        gesture.begin(2,200, 300, 80);
        assertEquals(TwoFingerGesture.Mode.UNDECIDED, gesture.update(200, 308, 92));
    }

    @Test public void translationWinsWhenItExceedsItsThresholdByMore() {
        TwoFingerGesture gesture = new TwoFingerGesture(14, 18);
        gesture.begin(2,0, 0, 100);
        assertEquals(TwoFingerGesture.Mode.SCROLL, gesture.update(0, 17, 120));
    }

    @Test public void pinchWinsWhenItExceedsItsThresholdByMore() {
        TwoFingerGesture gesture = new TwoFingerGesture(14, 18);
        gesture.begin(2,0, 0, 100);
        assertEquals(TwoFingerGesture.Mode.PINCH, gesture.update(0, 20, 160));
    }

    @Test public void addingAndRemovingThirdFingerKeepsPanningSeparateFromWheelAndPinch() {
        TwoFingerGesture gesture = new TwoFingerGesture(14, 18);
        gesture.begin(2, 0, 0, 100);
        assertEquals(TwoFingerGesture.Mode.SCROLL, gesture.update(0, 40, 100));
        gesture.begin(3, 80, 50, 1);
        assertEquals(TwoFingerGesture.Mode.PAN, gesture.update(80, 82, 1));
        gesture.begin(2, 20, 80, 100);
        assertEquals(TwoFingerGesture.Mode.UNDECIDED, gesture.update(20, 85, 106));
        assertEquals(TwoFingerGesture.Mode.SCROLL, gesture.update(20, 112, 106));
    }

    @Test public void wholeNotchesAreEmittedAndTheRemainderIsKept() {
        TwoFingerScroll scroll = new TwoFingerScroll(32);
        scroll.add(0, 20);
        assertEquals(0, scroll.takeVertical());
        scroll.add(0, 20); // 40 → 一格，余 8
        assertEquals(1, scroll.takeVertical());
        assertEquals(0, scroll.takeVertical());
        scroll.add(0, 24); // 8 + 24 → 一格
        assertEquals(1, scroll.takeVertical());
    }

    @Test public void fingerDownScrollsUpAndFingerLeftScrollsRight() {
        TwoFingerScroll vertical = new TwoFingerScroll(32);
        vertical.add(0, 40);
        assertEquals(1, vertical.takeVertical());
        TwoFingerScroll horizontal = new TwoFingerScroll(32);
        horizontal.add(40, 0);
        assertEquals(1, horizontal.takeHorizontal());
    }

    @Test public void firstDominantDirectionLocksTheAxisForTheGesture() {
        TwoFingerScroll scroll = new TwoFingerScroll(32);
        scroll.add(0, 12); // 锁定纵向
        scroll.add(0, 20);
        assertEquals(1, scroll.takeVertical());
        scroll.add(100, 0); // 已锁纵向，横向位移被忽略
        assertEquals(0, scroll.takeHorizontal());
        assertEquals(0, scroll.takeVertical());
    }

    @Test public void resetClearsAccumulationAndAxis() {
        TwoFingerScroll scroll = new TwoFingerScroll(32);
        scroll.add(40, 0);
        scroll.reset();
        assertEquals(0, scroll.takeHorizontal());
        scroll.add(0, 40);
        assertEquals(1, scroll.takeVertical());
    }

    @Test public void upwardFingerEmitsNegativeNotches() {
        TwoFingerScroll scroll = new TwoFingerScroll(32);
        scroll.add(0, -40);
        assertEquals(-1, scroll.takeVertical());
    }

    @Test public void tinyMovementBelowTheAxisThresholdDoesNotScroll() {
        TwoFingerScroll scroll = new TwoFingerScroll(32);
        scroll.add(0, 7); // 小于 8dp 的方向判定阈值
        assertEquals(0, scroll.takeVertical());
    }
}
