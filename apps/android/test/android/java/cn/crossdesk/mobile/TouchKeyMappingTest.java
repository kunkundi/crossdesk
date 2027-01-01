package cn.crossdesk.mobile;

import org.json.*;
import org.junit.Test;

import java.util.*;

public class TouchKeyMappingTest implements KeyRunner.Output {
    List<String> events = new ArrayList<>();
    List<Runnable> tasks = new ArrayList<>();
    boolean enabled = true;
    int checks;

    public void edge(int slot, int code, boolean down) {
        events.add((down ? "+" : "-") + code + "@" + slot);
    }

    public void schedule(Runnable run, int delay) {
        check(delay >= 30);
        tasks.add(run);
    }

    public void cancel(Runnable run) {
        tasks.remove(run);
    }

    public boolean enabled() {
        return enabled;
    }

    public void refresh() {}

    void check(boolean ok) {
        checks++;
        if (!ok) throw new AssertionError("check " + checks + " " + events);
    }

    void next() {
        tasks.remove(0).run();
    }

    void expect(String s) {
        check(String.join(" ", events).equals(s));
        events.clear();
    }

    void run() throws Exception {
        KeyRunner k = new KeyRunner(this);
        int[][] zoom = {{18, -3}}, ctrl = {{17, 83}}, seq = {{17, 67}, {17, 86}, {13}};
        k.press(3, 0, zoom, 60, 70);
        k.lift(3);
        expect("+18@24 +-3@25 --3@25 -18@24");
        k.press(4, 1, ctrl, 60, 70);
        k.lift(4);
        check(k.active(4));
        expect("+17@32 +83@33");
        k.press(4, 1, ctrl, 60, 70);
        check(!k.active(4));
        expect("-83@33 -17@32");
        k.press(3, 2, ctrl, 60, 70);
        next();
        next();
        k.lift(3);
        expect("+17@24 +83@25 -83@25 -17@24 +17@24 +83@25 -83@25 -17@24");
        check(tasks.isEmpty());
        k.press(3, 3, seq, 60, 70);
        k.lift(3);
        while (!tasks.isEmpty()) next();
        expect("+17@24 +67@25 -67@25 -17@24 +17@24 +86@25 -86@25 -17@24 +13@24 -13@24");
        check(!k.active(3));
        k.press(3, 3, seq, 60, 70);
        Runnable stale = tasks.get(0);
        k.press(3, 3, seq, 60, 70);
        stale.run();
        expect("+17@24 +67@25 -67@25 -17@24");
        check(tasks.isEmpty());
        k.press(3, 2, ctrl, 60, 70);
        k.press(4, 1, ctrl, 60, 70);
        enabled = false;
        next();
        expect("+17@24 +83@25 +17@32 +83@33 -83@25 -17@24 -83@33 -17@32");
        check(tasks.isEmpty());
        k.press(3, 2, ctrl, 60, 70);
        expect("");
        enabled = true;
        k.press(1000, 0, new int[][] {{-4}}, 60, 70);
        k.lift(1000);
        expect("+-4@8000");
        k.press(9, 3, new int[][] {{16, 17, 18, 91, 65, -1}, {66}}, 100, 130);
        k.clear();
        expect(
                "+16@72 +17@73 +18@74 +91@75 +65@76 +-1@77 --1@77 -65@76 -91@75 -18@74 -17@73"
                    + " -16@72");
        Set<Integer> keys = new HashSet<>(Arrays.asList(17, 18, 32, 67, 86, 13, 91));
        MapConfig.Profile p = new MapConfig.Profile();
        for (int a = 0; a < 5; a++) {
            MapConfig m = new MapConfig(32);
            m.name = "按键" + a;
            m.mode = a;
            m.shape = a % 3;
            m.sensitivity = 175;
            m.alpha = 70;
            m.steps.set(0, seq[0]);
            if (a >= 3) m.steps.add(seq[1]);
            p.buttons.add(m);
        }
        p.autoHide = true;
        p.blockTap = true;
        String saved = p.json().toString();
        MapConfig.Profile other = MapConfig.Profile.read(new JSONObject(saved), keys);
        check(other.json().toString().equals(saved));
        check(other.buttons.get(4).steps.size() == 2);
        other.buttons.get(3).name = "changed";
        check(!p.buttons.get(3).name.equals("changed"));
        check(new MapConfig(-5).base() == 32);
        check(new MapConfig(-2).base() == -2);
        for (String invalid :
                new String[] {
                    "[[]]",
                    "[[17,17]]",
                    "[[254]]",
                    "[[-6]]",
                    "[[17,18,32,67,86,13,91]]",
                    "[[13],[13]]"
                }) {
            try {
                MapConfig.read(p.buttons.get(0).json().put("steps", new JSONArray(invalid)), keys);
                check(false);
            } catch (JSONException expected) {
                check(true);
            }
        }
    }

    @Test
    public void profileAndKeySequences() throws Exception {
        run();
    }
}
