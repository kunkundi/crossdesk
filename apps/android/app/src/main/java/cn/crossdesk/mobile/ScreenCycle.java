package cn.crossdesk.mobile;

import org.json.JSONArray;
import org.json.JSONObject;

import java.util.ArrayList;

/** Maps visible display entries back to the host's unfiltered slot numbers. */
final class ScreenCycle {
    static final int SWIPE_DP = 32;

    static boolean showHighlight(float dx, float dy) {
        return Math.max(Math.abs(dx), Math.abs(dy)) >= 9;
    }

    static float highlightTop(float height, float center) {
        return Math.max(0, Math.min(height * .75f, center - height * .125f));
    }

    static int direction(float dx, float dy) {
        float primary = Math.abs(dx) > Math.abs(dy) ? dx : dy;
        return Math.abs(primary) < SWIPE_DP ? 0 : primary < 0 ? 1 : -1;
    }

    static ArrayList<Integer> slots(JSONArray displays, boolean linux) {
        ArrayList<Integer> list = new ArrayList<>();
        for (int i = 0; i < Math.min(displays.length(), 32); i++) {
            JSONObject out = displays.optJSONObject(i);
            if (out == null || !out.optBoolean("available", true)) continue;
            if (linux
                    && (out.optInt("right") <= out.optInt("left")
                            || out.optInt("bottom") <= out.optInt("top"))) continue;
            list.add(i);
        }
        return list;
    }

    static int next(java.util.List<Integer> slots, int current, int direction) {
        int n = slots.size(), pos = slots.indexOf(current);
        if (n < 2 || direction == 0) return -1;
        if (pos < 0) return slots.get(direction > 0 ? 0 : n - 1);
        return slots.get((pos + (direction > 0 ? 1 : -1) + n) % n);
    }
}
