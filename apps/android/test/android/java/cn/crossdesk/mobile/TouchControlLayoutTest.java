package cn.crossdesk.mobile;

import org.json.*;
import org.junit.Test;

import java.util.*;

public final class TouchControlLayoutTest implements MappingTouchpad.Target {
    int checks, events;

    void check(boolean ok) {
        if (!ok) throw new AssertionError("failed check " + (checks + 1));
        checks++;
    }

    public void motion(float x, float y) {
        events++;
    }

    public void click(boolean right) {
        events++;
    }

    public void drag(boolean down) {
        events++;
    }

    public void scroll(int n) {
        events++;
    }

    public void schedule(Runnable t, int delay) {}

    public void remove(Runnable t) {}

    @Test
    public void layoutAndGestureBoundaries() throws Exception {
        test();
    }

    void test() throws Exception {
        RailConfig config = RailConfig.read(null);
        check(config.direct && !config.backExit && config.items.size() == 4);
        config.direct = false;
        config.backExit = true;
        config.mouse = 9;
        config.items.add(new RailConfig.Item("复制", 67, new int[] {17}));
        Collections.swap(config.items, 0, 4);
        RailConfig saved = RailConfig.read(config.encode());
        check(!saved.direct && saved.backExit && saved.mouse == 9 && saved.items.size() == 5);
        check(saved.items.get(4).kind == 0);
        RailConfig.Item first = saved.items.get(0);
        check(first.title.equals("复制") && first.key == 67 && first.mods[0] == 17);
        check(RailConfig.read("bad").items.size() == 4);
        check(RailConfig.read("{items:[]}").contains(0));
        check(!RailConfig.valid(46, new int[] {17, 18}));
        check(!RailConfig.valid(3, new int[] {17}));
        check(!RailConfig.valid(67, new int[] {17, 17}));
        check(RailConfig.valid(9, new int[] {91}));
        MapConfig.Profile p = new MapConfig.Profile();
        p.scale = 150;
        p.stickName = "移动";
        MapConfig b = new MapConfig(65);
        b.mode = KeyRunner.FOLDER;
        b.name = "常组";
        b.aliases.add("全选");
        b.popupX = 745;
        b.popupY = 512;
        b.steps.set(0, new int[] {17, 65});
        p.buttons.add(b);
        MapConfig keyboard = new MapConfig(32);
        keyboard.name = "键盘";
        keyboard.keyboard = true;
        p.buttons.add(keyboard);
        Set<Integer> valid = Set.of(65, 17, 32);
        MapConfig.Profile copy = MapConfig.Profile.read(p.json(), valid);
        check(copy.scale == 150 && copy.stickName.equals("移动"));
        MapConfig c = copy.buttons.get(0);
        check(c.name.equals("常组") && c.alias(0).equals("全选") && c.popupX == 745 && c.popupY == 512);
        check(copy.buttons.get(1).keyboard && copy.buttons.get(1).name.equals("键盘"));
        JSONObject old = p.json();
        old.remove("scale");
        old.remove("stickName");
        JSONObject orig = old.getJSONArray("items").getJSONObject(0);
        for (String field : new String[] {"aliases", "popupX", "popupY", "keyboard"})
            orig.remove(field);
        MapConfig.Profile legacy = MapConfig.Profile.read(old, valid);
        check(
                legacy.scale == 100
                        && legacy.stickName.isEmpty()
                        && legacy.buttons.get(0).popupX < 0
                        && legacy.buttons.get(0).alias(0).isEmpty());
        boolean rejected = false;
        try {
            MapConfig.Profile.read(old.put("scale", 500), valid);
        } catch (JSONException ex) {
            rejected = true;
        }
        check(rejected);
        MappingPinch pinch = new MappingPinch();
        MappingTouchpad pad = new MappingTouchpad(this, 5);
        RemoteViewport vp = new RemoteViewport();
        vp.fit(800, 400, 1600, 800);
        MappingPinch.Zoom zoom =
                (factor, x, y, dx, dy) -> {
                    pad.cancel();
                    vp.zoomBy(factor, x, y, dx, dy);
                };
        pinch.down(3, 300, 200);
        pad.down(3, 300, 200, 0);
        pinch.down(8, 500, 200);
        pad.down(8, 500, 200, 35);
        pinch.move(299, 200, 501, 200, zoom);
        check(!pinch.zooming() && !vp.isZoomed());
        pinch.move(200, 200, 600, 200, zoom);
        pad.move(3, 200, 200);
        pad.move(8, 600, 200);
        check(pinch.zooming() && vp.scale() == 2f && vp.normalizedX(400) == .5f && !pad.busy());
        check(!pinch.up(6, true));
        check(pinch.up(3, true) && pinch.paired());
        check(pinch.up(8, true) && !pinch.paired() && events == 0);
        pinch.down(3, 200, 200);
        pinch.down(8, 600, 200);
        pinch.move(300, 200, 500, 200, zoom);
        check(vp.scale() == 1f);
        pinch.reset();
        pinch.down(3, 300, 200);
        pinch.down(8, 500, 200);
        pinch.move(300, 220, 500, 220, zoom);
        pinch.move(300, 250, 520, 240, zoom);
        check(!pinch.zooming() && !pinch.up(8, true) && !pinch.up(3, true));
        pinch.down(5, 300, 200);
        pinch.down(2, 500, 200);
        check(pinch.up(2, false) && pinch.up(5, false));
        int layouts = 0;
        for (int[] display :
                new int[][] {{320, 640}, {800, 360}, {1024, 600}, {640, 280}, {1024, 768}}) {
            int w = display[0], h = display[1];
            for (int k = 1; k <= 12; k++)
                for (int scale : new int[] {50, 100, 200})
                    for (int ax : new int[] {30, w / 2, w - 30})
                        for (int ay : new int[] {30, h / 2, h - 30})
                            for (int pos : new int[] {-1, 0, 500, 1000}) {
                                FolderPanel f =
                                        new FolderPanel(k, w, h, ax, ay, 25, scale, pos, pos);
                                if (f.x < -.01f
                                        || f.y < -.01f
                                        || f.x + f.width > w + .01
                                        || f.y + f.height > h + .01
                                        || f.hit(ax, ay) >= 0)
                                    throw new AssertionError(
                                            "unsafe panel " + w + " " + k + " " + ax + " " + ay);
                                if (k == 6 && (f.cols != 2 || f.rows != 3))
                                    throw new AssertionError("6-key panel");
                                for (int i = 0; i < k; i++)
                                    if (f.hit(
                                                    f.x + (i % f.cols + .5f) * f.cw,
                                                    f.y + (i / f.cols + .5f) * f.ch)
                                            != i) throw new AssertionError("wrong cell");
                                layouts++;
                            }
        }
        check(layouts == 6480);
    }
}
