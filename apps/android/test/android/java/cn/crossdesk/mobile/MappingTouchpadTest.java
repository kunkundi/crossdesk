package cn.crossdesk.mobile;

import org.junit.Test;

import java.util.*;

public final class MappingTouchpadTest implements MappingTouchpad.Target {
    private int checks;
    private final ArrayList<String> events = new ArrayList<>();
    private Runnable timer;
    private final MappingTouchpad pad = new MappingTouchpad(this, 5f);

    public void motion(float x, float y) {
        events.add("m" + Math.round(x) + "," + Math.round(y));
    }

    public void click(boolean right) {
        events.add(right ? "right" : "left");
    }

    public void drag(boolean down) {
        events.add(down ? "press" : "release");
    }

    public void scroll(int n) {
        events.add("w" + n);
    }

    public void schedule(Runnable t, int delay) {
        if (timer != null || delay != pad.holdMs) throw new AssertionError("timer");
        timer = t;
    }

    public void remove(Runnable t) {
        if (timer == t) timer = null;
    }

    private void check(boolean ok) {
        if (!ok) throw new AssertionError("check " + (checks + 1) + " " + events);
        checks++;
    }

    private void expect(String e) {
        check(String.join(" ", events).equals(e));
        events.clear();
    }

    private void start() {
        pad.down(7, 100, 100, 0);
    }

    private void hold() {
        Runnable r = timer;
        timer = null;
        r.run();
    }

    private void pair() {
        start();
        pad.down(12, 60, 60, 60);
    }

    private void finish(int id, float x, float y, long time) {
        check(pad.up(id, x, y, time, false));
    }

    private void test() {
        start();
        check(pad.owns(7) && !pad.owns(2) && pad.busy());
        pad.move(7, 102, 99);
        finish(7, 101, 100, 140);
        expect("left");
        check(!pad.busy() && timer == null);
        for (int i = 0; i < 2; i++) {
            start();
            finish(7, 100, 100, 60);
        }
        expect("left left");
        start();
        pad.move(7, 109, 91);
        pad.move(7, 112, 89);
        finish(7, 112, 89, 200);
        expect("m9,-9 m3,-2");
        start();
        hold();
        pad.move(7, 104, 100);
        finish(7, 104, 100, 460);
        expect("press m4,0 release");
        start();
        hold();
        pad.cancel();
        pad.cancel();
        expect("press release");
        start();
        Runnable old = timer;
        pad.cancel();
        old.run();
        expect("");
        pair();
        check(timer == null);
        finish(7, 100, 100, 130);
        pad.move(12, 85, 70);
        finish(12, 85, 70, 210);
        expect("right");
        pair();
        finish(12, 60, 60, 110);
        finish(7, 100, 100, 210);
        expect("right");
        pair();
        pad.move(7, 100, 114);
        pad.move(12, 60, 74);
        finish(7, 100, 114, 200);
        finish(12, 60, 74, 230);
        expect("w-1");
        pair();
        pad.move(12, 60, 46);
        pad.move(7, 100, 86);
        finish(12, 60, 46, 200);
        finish(7, 100, 86, 250);
        expect("w1");
        pair();
        pad.move(7, 100, 138);
        pad.move(12, 60, 22);
        pad.cancel();
        expect("");
        pad.reverse = true;
        pair();
        pad.move(7, 100, 117);
        pad.move(12, 60, 77);
        pad.cancel();
        expect("w1");
        pad.reverse = false;
        start();
        pad.move(7, 119, 100);
        pad.down(4, 200, 200, 140);
        finish(4, 200, 200, 200);
        finish(7, 119, 100, 220);
        expect("m19,0");
        start();
        hold();
        pad.down(9, 50, 50, 450);
        pad.cancel();
        expect("press release");
        start();
        check(pad.up(7, 100, 100, 100, true));
        expect("");
        pair();
        pad.down(5, 250, 300, 70);
        finish(7, 100, 100, 90);
        finish(12, 60, 60, 100);
        expect("");
        start();
        pad.move(99, 20, 20);
        check(!pad.up(99, 20, 20, 60, false));
        finish(7, 100, 100, 100);
        expect("left");
        pad.tap = false;
        start();
        finish(7, 100, 100, 60);
        expect("");
        pad.longPress = false;
        start();
        check(timer == null);
        pad.cancel();
        check(!pad.busy());
    }

    @Test
    public void pointerGestures() throws Exception {
        test();
    }
}
