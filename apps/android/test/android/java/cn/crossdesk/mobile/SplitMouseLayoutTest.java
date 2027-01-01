package cn.crossdesk.mobile;

import org.junit.Test;

public final class SplitMouseLayoutTest {
    private static void check(boolean ok) {
        if (!ok) throw new AssertionError("Overlay changed persistent controls");
    }

    private static void verifyLayout(SplitMouseLayout layout, boolean compact) {
        if (compact) {
            check(layout.size == 51 && layout.wheelWidth == 36 && layout.wheelHeight == 166);
            check(Math.round(layout.leftX) == 132 && Math.round(layout.rightX) == 207);
            check(Math.round(layout.rowY) == 525 && Math.round(layout.middleY) == 230);
            check(Math.round(layout.middleX) == 168 && Math.round(layout.wheelX) == 220);
        } else {
            check(layout.size == 46 && layout.wheelWidth == 36 && layout.wheelHeight == 105);
            check(Math.round(layout.leftX) == 443 && Math.round(layout.rightX) == 511);
            check(Math.round(layout.rowY) == 296 && Math.round(layout.middleY) == 200);
            check(Math.round(layout.middleX) == 743 && Math.round(layout.wheelX) == 790);
        }
    }

    @Test
    public void menuOverlaysPersistentControls() throws Exception {
        SplitMouseLayout layout = new SplitMouseLayout();

        for (int selection = 0; selection < 16; selection++) {
            for (int flags = 0; flags < 8; flags++) {
                RailConfig saved = new RailConfig();
                saved.mouse = selection;
                saved.menuRight = (flags & 1) != 0;
                saved.direct = (flags & 2) != 0;
                boolean compact = (flags & 4) != 0;
                int width = compact ? 320 : 900,
                        height = compact ? 640 : 400,
                        inset = compact ? 62 : 76;
                RailConfig config = RailConfig.read(saved.encode());
                check(SplitMouseLayout.mask(config.mouse, false, false) == selection);
                layout.measure(width, height, inset, 1);
                verifyLayout(layout, compact);
                // Expanded shortcuts must never supply extra mouse controls.
                check(SplitMouseLayout.mask(config.mouse, true, false) == 0);
                check(SplitMouseLayout.mask(config.mouse, true, true) == 0);
                check(SplitMouseLayout.mask(config.mouse, false, true) == 0);
                int panel = compact ? 220 : 340;
                int x = config.menuX(width, inset, panel, 8);
                check(x == (saved.menuRight ? width - inset - panel - 8 : 8));
                if (saved.menuRight) check(x < layout.middleX && x + panel > layout.wheelX);
                layout.measure(width, height, inset, 1);
                verifyLayout(layout, compact);
                check(SplitMouseLayout.mask(config.mouse, false, false) == selection);
            }
        }
    }
}
