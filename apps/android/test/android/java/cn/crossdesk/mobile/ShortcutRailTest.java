package cn.crossdesk.mobile;

import org.json.JSONObject;
import org.junit.Test;

public final class ShortcutRailTest {
    int count;

    void check(boolean ok) {
        if (!ok) throw new AssertionError("Rail check " + (count + 1));
        count++;
    }

    @Test
    public void preferencesAndTypingViewport() throws Exception {
        run();
    }

    void run() throws Exception {
        RailConfig a = RailConfig.read(null);
        check(!a.menuRight && a.nativeOrb && !a.orbLeft && a.orbPercent == -1);
        a.direct = false;
        a.backExit = true;
        a.mouse = 6;
        a.mouseRevision = 2;
        a.items.add(new RailConfig.Item("切窗口", 9, new int[] {18}));
        JSONObject old = new JSONObject(a.encode());
        for (String key :
                new String[] {"orbLeft", "orbPercent", "orbRevision", "nativeOrb", "menuRight"})
            old.remove(key);
        RailConfig b = RailConfig.read(old.toString());
        check(!b.menuRight && b.nativeOrb && b.orbPercent == -1 && b.orbRevision == 0);
        check(
                b.mouse == 6
                        && b.mouseRevision == 2
                        && !b.direct
                        && b.backExit
                        && b.items.get(4).key == 9);
        check(b.menuX(800, 70, 340, 8) == 8);
        b.nativeOrb = false;
        b.menuRight = true;
        b.setPlacement(true, 33);
        RailConfig c = RailConfig.read(b.encode());
        check(c.menuX(800, 70, 340, 8) == 382);
        check(!c.nativeOrb && c.orbLeft && c.orbPercent == 33 && c.orbRevision == 1 && c.menuRight);
        c.setPlacement(false, 130);
        check(c.orbPercent == 100 && !c.orbLeft && c.menuRight);
        c.setPlacement(true, -50);
        check(c.orbPercent == 0 && c.orbRevision == 3);
        check(!ScreenCycle.showHighlight(0, 0) && !ScreenCycle.showHighlight(-4, 4));
        check(ScreenCycle.showHighlight(9, 1) && ScreenCycle.direction(9, 1) == 0);
        check(ScreenCycle.showHighlight(1, -50) && ScreenCycle.direction(1, -50) == 1);
        check(ScreenCycle.highlightTop(888, 444) == 333);
        check(ScreenCycle.highlightTop(888, -4) == 0 && ScreenCycle.highlightTop(888, 944) == 666);
        check(!MappingTouchpad.enabled(false, false));
        check(MappingTouchpad.enabled(false, true));
        check(MappingTouchpad.enabled(true, false) && MappingTouchpad.enabled(true, true));
        RemoteViewport v = new RemoteViewport();
        v.fit(1000, 500, 2000, 1000);
        float top = v.top();
        v.setKeyboardInset(300, 18);
        v.revealTypingPointer(.84f);
        check(Math.abs(v.top() + v.height() * .84f - 182) < .01f);
        v.revealTypingPointer(.03f);
        check(Math.abs(v.top() + v.height() * .03f - 18) < .01f);
        v.setKeyboardInset(0, 18);
        check(v.top() == top);
        v.setFixedPicture(true);
        v.setKeyboardInset(300, 18);
        v.revealTypingPointer(.88f);
        check(v.top() == top);
        v.setFixedPicture(false);
        v.setKeyboardInset(0, 18);
        v.zoomBy(1.7f, 500, 250);
        float zoomTop = v.top();
        v.setKeyboardInset(180, 18);
        v.revealTypingPointer(.78f);
        check(Math.abs(v.top() + .78f * v.height() - 302) < .01f);
        v.setKeyboardInset(0, 18);
        check(Math.abs(zoomTop - v.top()) < .01f);
    }
}
