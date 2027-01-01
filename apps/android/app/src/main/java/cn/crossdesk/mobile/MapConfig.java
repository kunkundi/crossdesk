package cn.crossdesk.mobile;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.util.ArrayList;
import java.util.List;

final class MapConfig {
    static final String[] MODES = {"按住", "锁定", "连发", "宏按键", "功能夹"};
    static final String[] SHAPES = {"圆形", "圆角方形", "方形"};
    String name = "";
    int popupX = -1, popupY = -1;
    final List<String> aliases = new ArrayList<>();

    String alias(int i) {
        return i < aliases.size() ? aliases.get(i) : "";
    }

    void syncNames() {
        while (aliases.size() < steps.size()) aliases.add("");
        while (aliases.size() > steps.size()) aliases.remove(aliases.size() - 1);
    }

    int mode, shape, alpha = 100, sensitivity = 100, duration = 60, interval = 90;
    boolean drag, keyboard;
    final List<int[]> steps = new ArrayList<>();

    MapConfig(int key) {
        steps.add(new int[] {key});
        drag = key < 0 && key >= -3;
    }

    int[][] actions() {
        return steps.toArray(new int[0][]);
    }

    int base() {
        int[] first = steps.get(0);
        int k = first[first.length - 1];
        return k < -3 || k == 91 || k == 93 || k == 144 || k == 145 || k == 44 || k == 19 ? 32 : k;
    }

    JSONObject json() throws JSONException {
        syncNames();
        JSONArray a = new JSONArray();
        for (int[] chord : steps) {
            JSONArray row = new JSONArray();
            for (int code : chord) row.put(code);
            a.put(row);
        }
        return new JSONObject()
                .put("name", name)
                .put("mode", mode)
                .put("shape", shape)
                .put("alpha", alpha)
                .put("look", sensitivity)
                .put("drag", drag)
                .put("keyboard", keyboard)
                .put("hold", duration)
                .put("wait", interval)
                .put("steps", a)
                .put("aliases", new JSONArray(aliases))
                .put("popupX", popupX)
                .put("popupY", popupY);
    }

    private static int range(int value, int low, int high) throws JSONException {
        if (value < low || value > high) throw new JSONException("invalid mapping");
        return value;
    }

    static MapConfig read(JSONObject o, java.util.Set<Integer> valid) throws JSONException {
        MapConfig m = new MapConfig(32);
        m.name = o.getString("name");
        range(m.name.length(), 0, 16);
        m.mode = range(o.getInt("mode"), 0, 4);
        m.shape = range(o.getInt("shape"), 0, 2);
        m.alpha = range(o.getInt("alpha"), 5, 100);
        m.sensitivity = range(o.getInt("look"), 10, 300);
        m.drag = o.getBoolean("drag");
        m.duration = range(o.getInt("hold"), 30, 2000);
        m.interval = range(o.getInt("wait"), 30, 3000);
        m.steps.clear();
        JSONArray steps = o.getJSONArray("steps");
        range(
                steps.length(),
                1,
                m.mode == KeyRunner.SEQUENCE ? 24 : m.mode == KeyRunner.FOLDER ? 12 : 1);
        for (int i = 0; i < steps.length(); i++) {
            JSONArray row = steps.getJSONArray(i);
            int[] chord = new int[range(row.length(), 1, 6)];
            for (int j = 0; j < row.length(); j++) {
                int key = row.getInt(j);
                if (!valid.contains(key) && !(key >= -5 && key <= -1))
                    throw new JSONException("key");
                for (int k = 0; k < j; k++)
                    if (chord[k] == key) throw new JSONException("duplicate");
                chord[j] = key;
            }
            m.steps.add(chord);
        }
        JSONArray aliases = o.optJSONArray("aliases");
        for (int i = 0; i < steps.length(); i++) {
            String name = aliases == null ? "" : aliases.optString(i, "");
            range(name.length(), 0, 16);
            m.aliases.add(name);
        }
        m.popupX = range(o.optInt("popupX", -1), -1, 1000);
        m.popupY = range(o.optInt("popupY", -1), -1, 1000);
        m.keyboard = o.optBoolean("keyboard", false);
        if (m.keyboard
                && (m.drag
                        || m.mode != KeyRunner.HOLD
                        || m.steps.get(0).length != 1
                        || m.steps.get(0)[0] != 32)) throw new JSONException("keyboard");
        return m;
    }

    static final class Profile {
        String stickName = "";
        int scale = 100;
        int opacity = 90, look = 100, wheel = 1;
        boolean autoHide, blockTap;
        final List<MapConfig> buttons = new ArrayList<>();

        JSONObject json() throws JSONException {
            JSONArray a = new JSONArray();
            for (MapConfig b : buttons) a.put(b.json());
            return new JSONObject()
                    .put("scale", scale)
                    .put("stickName", stickName)
                    .put("opacity", opacity)
                    .put("look", look)
                    .put("wheel", wheel)
                    .put("autoHide", autoHide)
                    .put("blockTap", blockTap)
                    .put("items", a);
        }

        static Profile read(JSONObject o, java.util.Set<Integer> valid) throws JSONException {
            Profile p = new Profile();
            p.scale = range(o.optInt("scale", 100), 50, 200);
            p.stickName = o.optString("stickName", "");
            range(p.stickName.length(), 0, 16);
            p.opacity = range(o.getInt("opacity"), 5, 100);
            p.look = range(o.getInt("look"), 10, 300);
            p.wheel = range(o.getInt("wheel"), 1, 6);
            p.autoHide = o.optBoolean("autoHide", false);
            p.blockTap = o.optBoolean("blockTap", false);
            JSONArray a = o.getJSONArray("items");
            range(a.length(), 0, 100);
            for (int i = 0; i < a.length(); i++)
                p.buttons.add(MapConfig.read(a.getJSONObject(i), valid));
            return p;
        }
    }
}
