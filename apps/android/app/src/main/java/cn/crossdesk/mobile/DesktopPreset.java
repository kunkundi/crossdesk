package cn.crossdesk.mobile;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

/** Independent copy of the wide desktop layout. Positions are normalized to the usable area. */
final class DesktopPreset {
    private final MapConfig.Profile profile;
    private final JSONArray buttons;

    private DesktopPreset(JSONObject layout, MapConfig.Profile p) throws JSONException {
        profile = p;
        buttons = layout.getJSONArray("buttons");
    }

    private MapConfig key(String label, int x, int y, int code) {
        MapConfig b = new MapConfig(code);
        b.name = label;
        profile.buttons.add(b);
        int size = code < 0 ? (code == -3 ? 85 : 94) : 102;
        buttons.put(new JSONArray().put(b.base()).put(x).put(y).put(size).put(true));
        return b;
    }

    private void group(String label, int x, int y, int[]... rows) {
        MapConfig b = key(label, x, y, rows[0][rows[0].length - 1]);
        b.mode = KeyRunner.FOLDER;
        b.steps.clear();
        for (int[] row : rows) b.steps.add(row);
    }

    private void series(String label, int x, int y, int first, int n) {
        int[][] rows = new int[n][1];
        for (int i = 0; i < n; i++) rows[i][0] = first + i;
        group(label, x, y, rows);
    }

    static void add(JSONObject layout, MapConfig.Profile p) throws JSONException {
        DesktopPreset d = new DesktopPreset(layout, p);
        p.opacity = 95;
        d.key("Tab", 140, 177, 9);
        d.key("", 205, 177, 32).keyboard = true;
        d.series("数字", 350, 142, 48, 10);
        d.series("Fn", 450, 142, 112, 12);
        d.key("Del", 876, 39, 46);
        d.group("qwer", 44, 339, new int[] {81}, new int[] {87}, new int[] {69}, new int[] {82});
        d.group(
                "视角",
                44,
                490,
                new int[] {84},
                new int[] {70},
                new int[] {76},
                new int[] {80},
                new int[] {90},
                new int[] {18, 87});
        d.group(
                "组合",
                43,
                629,
                new int[] {17, 90},
                new int[] {17, 89},
                new int[] {17, 67},
                new int[] {17, 86},
                new int[] {17, 88},
                new int[] {17, 83});
        d.group(
                "常组",
                44,
                773,
                new int[] {17, 67},
                new int[] {17, 86},
                new int[] {17, 83},
                new int[] {17, 65},
                new int[] {17, 88},
                new int[] {17, 90});
        p.buttons
                .get(p.buttons.size() - 1)
                .aliases
                .addAll(java.util.Arrays.asList("复制", "粘贴", "保存", "全选", "剪切", "撤销"));
        d.key("A", 203, 591, 65);
        d.key("S", 263, 591, 83);
        d.key("Shift", 151, 800, 16);
        d.key("Ctrl", 135, 939, 17);
        d.key("Alt", 205, 930, 18);
        d.key("Space", 480, 975, 32);
        d.key("N", 596, 853, 78);
        d.key("M", 648, 853, 77);
        d.key("", 914, 284, -4);
        d.key("", 913, 401, -5);
        d.key("", 885, 537, -1);
        d.key("", 956, 533, -2);
        d.key("", 844, 828, -3);
    }
}
