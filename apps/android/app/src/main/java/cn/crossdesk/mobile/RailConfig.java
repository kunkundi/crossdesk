package cn.crossdesk.mobile;

import org.json.*;

import java.util.*;

/** Saved independently of the remote or an imported game layout. */
final class RailConfig {
    static final String[] TITLES = {"操作", "键盘", "显示桌面", "展示所有窗口"};
    static final int MAX = 20;

    static final class Item {
        final int kind, key;
        final int[] mods;
        final String title;

        Item(int kind) {
            this.kind = kind;
            title = TITLES[kind];
            key = 0;
            mods = new int[0];
        }

        Item(String name, int key, int[] mods) {
            this.kind = 4;
            this.title = name;
            this.key = key;
            this.mods = mods.clone();
        }
    }

    boolean backExit = false;
    boolean direct = true, menuRight, nativeOrb = true, orbLeft;
    int orbPercent = -1, orbRevision;

    void setPlacement(boolean left, int vertical) {
        orbLeft = left;
        orbPercent = Math.max(0, Math.min(100, vertical));
        orbRevision++;
    }

    int mouse = 15, mouseRevision;

    int menuX(int safeWidth, int railWidth, int menuWidth, int gap) {
        return menuRight ? Math.max(gap, safeWidth - railWidth - menuWidth - gap) : gap;
    }

    final ArrayList<Item> items = new ArrayList<>();

    RailConfig() {
        defaults();
    }

    void defaults() {
        items.clear();
        for (int i = 0; i < 4; i++) items.add(new Item(i));
    }

    boolean contains(int kind) {
        for (Item i : items) if (i.kind == kind) return true;
        return false;
    }

    static boolean valid(int code, int[] mods) {
        if (!((code >= 48 && code <= 57)
                || (code >= 65 && code <= 90)
                || (code >= 112 && code <= 123)
                || (code >= 33 && code <= 40)
                || code == 8
                || code == 9
                || code == 13
                || code == 27
                || code == 32
                || code == 45
                || code == 46)) return false;
        HashSet<Integer> seen = new HashSet<>();
        for (int k : mods)
            if ((k != 16 && k != 17 && k != 18 && k != 91) || !seen.add(k)) return false;
        return code != 46 || !seen.contains(17) || !seen.contains(18);
    }

    String encode() throws JSONException {
        JSONArray a = new JSONArray();
        for (Item i : items)
            a.put(
                    new JSONObject()
                            .put("kind", i.kind)
                            .put("title", i.title)
                            .put("key", i.key)
                            .put("mods", new JSONArray(i.mods)));
        return new JSONObject()
                .put("direct", direct)
                .put("backExit", backExit)
                .put("menuRight", menuRight)
                .put("nativeOrb", nativeOrb)
                .put("orbLeft", orbLeft)
                .put("orbPercent", orbPercent)
                .put("orbRevision", orbRevision)
                .put("mouse", mouse)
                .put("mouseRevision", mouseRevision)
                .put("items", a)
                .toString();
    }

    static RailConfig read(String json) {
        RailConfig result = new RailConfig();
        if (json == null) return result;
        try {
            JSONObject o = new JSONObject(json);
            result.menuRight = o.optBoolean("menuRight", false);
            result.nativeOrb = o.optBoolean("nativeOrb", true);
            result.orbLeft = o.optBoolean("orbLeft", false);
            result.orbPercent = Math.max(-1, Math.min(100, o.optInt("orbPercent", -1)));
            result.orbRevision = o.optInt("orbRevision", 0);
            result.backExit = o.optBoolean("backExit", false);
            result.direct = o.optBoolean("direct", true);
            result.mouse = o.optInt("mouse", 15) & 15;
            result.mouseRevision = o.optInt("mouseRevision", 0);
            JSONArray a = o.getJSONArray("items");
            result.items.clear();
            for (int j = 0; j < Math.min(a.length(), MAX); j++) {
                JSONObject entry = a.getJSONObject(j);
                int kind = entry.getInt("kind");
                if (kind >= 0 && kind < 4) {
                    if (!result.contains(kind)) result.items.add(new Item(kind));
                    continue;
                }
                if (kind != 4) continue;
                int key = entry.getInt("key");
                String title = entry.getString("title").trim();
                JSONArray m = entry.getJSONArray("mods");
                if (m.length() > 4 || title.isEmpty() || title.length() > 16) continue;
                int[] mods = new int[m.length()];
                for (int k = 0; k < mods.length; k++) mods[k] = m.getInt(k);
                if (valid(key, mods)) result.items.add(new Item(title, key, mods));
            }
            if (!result.contains(0)) result.defaults();
        } catch (JSONException ex) {
            result.defaults();
        }
        return result;
    }
}
