package cn.crossdesk.mobile;

import org.json.*;
import org.junit.Test;

import java.util.*;

public final class ScreenCycleTest {
    static int checks;

    static void check(boolean ok) {
        if (!ok) throw new AssertionError("Failed at " + (checks + 1));
        checks++;
    }

    @Test
    public void displaySelectionAndSwipeThresholds() throws Exception {
        check(ScreenCycle.direction(0, 0) == 0);
        check(ScreenCycle.direction(-31, 16) == 0);
        check(ScreenCycle.direction(-32, 4) == 1);
        check(ScreenCycle.direction(32, -2) == -1);
        check(ScreenCycle.direction(13, 80) == -1);
        check(ScreenCycle.direction(25, -58) == 1);
        JSONArray screens =
                new JSONArray(
                        "[{left:-1920,right:0,top:0,bottom:1080},null,{left:0,right:0,top:0,bottom:1080},{left:0,right:1920,top:0,bottom:1080},{left:0,right:1920,top:0,bottom:0}]");
        JSONArray outputs = new JSONArray("[{available:false},{available:true},{}]");
        check(ScreenCycle.slots(outputs, false).equals(Arrays.asList(1, 2)));
        List<Integer> linux = ScreenCycle.slots(screens, true);
        check(linux.equals(Arrays.asList(0, 3)));
        List<Integer> all = ScreenCycle.slots(screens, false);
        check(all.equals(Arrays.asList(0, 2, 3, 4)));
        check(ScreenCycle.next(linux, 0, 1) == 3);
        check(ScreenCycle.next(all, 4, 1) == 0);
        check(ScreenCycle.next(all, 0, -1) == 4);
        check(ScreenCycle.next(all, 3, -1) == 2);
        check(ScreenCycle.next(linux, 1, 1) == 0);
        check(ScreenCycle.next(linux, 1, -1) == 3);
        check(ScreenCycle.next(linux, 0, 0) == -1);
        check(ScreenCycle.next(Collections.emptyList(), 0, 1) == -1);
        check(ScreenCycle.next(Collections.singletonList(1), 1, -1) == -1);
        for (int i = 0; i < 40; i++) screens.put(new JSONObject());
        check(Collections.max(ScreenCycle.slots(screens, false)) == 31);
        JSONObject layout = new JSONObject().put("buttons", new JSONArray());
        MapConfig.Profile p = new MapConfig.Profile();
        DesktopPreset.add(layout, p);
        JSONArray buttons = layout.getJSONArray("buttons");
        check(buttons.length() == 22 && p.buttons.size() == 22);
        Set<Integer> valid = new HashSet<>(Arrays.asList(9, 16, 17, 18, 27, 32, 46, 91));
        for (int i = 48; i <= 57; i++) valid.add(i);
        for (int i = 65; i <= 90; i++) valid.add(i);
        for (int i = 112; i <= 123; i++) valid.add(i);
        MapConfig.Profile copy = MapConfig.Profile.read(new JSONObject(p.json().toString()), valid);
        check(copy.buttons.size() == 22 && copy.opacity == 95);
        int groups = 0, keyboards = 0;
        Set<Integer> mice = new HashSet<>();
        for (int i = 0; i < buttons.length(); i++) {
            JSONArray row = buttons.getJSONArray(i);
            MapConfig b = copy.buttons.get(i);
            check(
                    row.getInt(0) == b.base()
                            && b.shape == 0
                            && row.getBoolean(4)
                            && row.getInt(1) >= 0
                            && row.getInt(1) <= 1000
                            && row.getInt(2) >= 0
                            && row.getInt(2) <= 1000);
            if (b.mode == KeyRunner.FOLDER) groups++;
            if (b.keyboard) keyboards++;
            if (b.steps.get(0)[0] < 0) mice.add(b.steps.get(0)[0]);
        }
        check(mice.equals(Set.of(-1, -2, -3, -4, -5)));
        check(groups == 6 && keyboards == 1);
        check(copy.buttons.get(3).steps.get(11)[0] == 123);
        JSONObject old = new MapConfig(32).json();
        old.remove("keyboard");
        check(!MapConfig.read(old, valid).keyboard);
        boolean rejected = false;
        try {
            MapConfig.read(new MapConfig(65).json().put("keyboard", true), valid);
        } catch (JSONException e) {
            rejected = true;
        }
        check(rejected);
    }
}
