package cn.crossdesk.mobile;

import android.app.AlertDialog;
import android.content.Context;
import android.content.SharedPreferences;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Rect;
import android.text.InputFilter;
import android.text.InputType;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewConfiguration;
import android.widget.Button;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.Toast;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.function.BooleanSupplier;

final class GamePadView extends FrameLayout {
    private static final int STICK = 1, LOOK = 2;
    private static final float TAP_SLOP_DP = 6;
    private static final String[] ARROWS = {"↑", "←", "↓", "→"};
    private final java.util.LinkedHashMap<Integer,String> keys = new java.util.LinkedHashMap<>();
    private final NativeSession session;
    private final MouseStyle mouse;
    private float previewX = .5f, previewY = .53f;
    private long flashUntil;

    boolean busyPointer() {
        return pad != null && (pad.touchpad.busy() || pad.mouseSlots.size() > 0);
    }

    private boolean trackpadActive() {
        return video == null ? mouse.trackpad : video.mappedTrackpad();
    }

    void mouseSettingsChanged() {
        release();
        mouse.reload();
        pad.updateTouchpad();
        if (video != null) video.refreshCursorVisibility();
        pad.invalidate();
        invalidate();
    }

    void mouseMenu() {
        MouseStyle.dialog(
                getContext(),
                () -> {
                    if (video != null && video.desktopControls instanceof SessionControls sc)
                        sc.applyMouseSettings();
                    else {
                        mouseSettingsChanged();
                        if (getContext() instanceof MapPreview preview) preview.updateDeck();
                    }
                });
    }

    @Override
    protected void dispatchDraw(Canvas c) {
        super.dispatchDraw(c);
        if (editing || !mouse.show || pad == null) return;
        boolean down =
                pad.mouseSlots.size() > 0 || android.os.SystemClock.uptimeMillis() < flashUntil;
        if (video != null) video.drawMappedPointer(c, down);
        else mouse.pointer(c, previewX * getWidth(), previewY * getHeight(), down);
    }

    private final RemoteVideoView video;
    private final BooleanSupplier inputEnabled;
    private final Runnable editingChanged;
    private final SharedPreferences prefs;
    private final float density;
    private final Pad pad;
    private final LinearLayout tools;
    private final Button profiles;
    private final Rect controlInsets = new Rect();
    private final List<Control> controls = new ArrayList<>();
    private final List<String> names = new ArrayList<>();
    private int active, directions, minSize, maxSize, selectedId;
    private boolean editing, canCopy;

    private final ArrayList<MapConfig.Profile> library = new ArrayList<>();
    private MapConfig.Profile profile = new MapConfig.Profile();
    private final MapEditor editor;
    private final java.util.LinkedHashMap<Integer, String> choices =
            new java.util.LinkedHashMap<>();

    private MapConfig mapping(int id) {
        return profile.buttons.get(id - 3);
    }

    private void persist(String layout) throws JSONException {
        JSONArray array = new JSONArray();
        for (MapConfig.Profile p : library) array.put(p.json());
        prefs.edit()
                .putString("layouts_v1", layout)
                .putString("mapping_v2", array.toString())
                .apply();
    }

    private void saveMapping() {
        try {
            persist(prefs.getString("layouts_v1", ""));
            pad.invalidate();
        } catch (JSONException e) {
            editor.toast("保存失败");
        }
    }

    private void syncProfiles(String op, int id, int old, String next) throws JSONException {
        JSONObject data = new JSONObject(next);
        JSONArray profiles = data.getJSONArray("profiles");
        if (library.isEmpty()) {
            JSONArray extra = new JSONArray(prefs.getString("mapping_v2", "[]"));
            for (int i = 0; i < profiles.length(); i++) {
                MapConfig.Profile p = new MapConfig.Profile();
                if (i < extra.length())
                    try {
                        p = MapConfig.Profile.read(extra.getJSONObject(i), choices.keySet());
                    } catch (JSONException ignored) {
                    }
                library.add(p);
            }
        } else if (op.equals("copy") && profiles.length() == library.size() + 1)
            library.add(MapConfig.Profile.read(library.get(old).json(), choices.keySet()));
        else if (op.equals("deleteProfile") && profiles.length() == library.size() - 1)
            library.remove(old);
        else if (op.equals("remove") && id >= 3 && id - 3 < library.get(old).buttons.size())
            library.get(old).buttons.remove(id - 3);
        while (library.size() > profiles.length()) library.remove(library.size() - 1);
        while (library.size() < profiles.length()) library.add(new MapConfig.Profile());
        for (int i = 0; i < library.size(); i++) {
            JSONArray a = profiles.getJSONObject(i).getJSONArray("buttons");
            List<MapConfig> list = library.get(i).buttons;
            if (list.size() > a.length()) list.clear();
            while (list.size() < a.length())
                list.add(new MapConfig(a.getJSONArray(list.size()).getInt(0)));
        }
        profile = library.get(active);
        refreshPointer();
        persist(next);
    }

    private void addControl() {
        ArrayList<String> items =
                new ArrayList<>(Arrays.asList("单键 / 组合键", "连发键", "宏按键", "功能夹", "呼出键盘"));
        if (stickControl() == null) items.add("方向摇杆");
        new AlertDialog.Builder(getContext())
                .setTitle("添加控件")
                .setItems(
                        items.toArray(new String[0]),
                        (d, index) -> {
                            if (index == 5) {
                                change("addStick", 0, 0);
                                return;
                            }
                            if (profile.buttons.size() >= 100) {
                                editor.toast("每套方案最多 100 个按键");
                                return;
                            }
                            if (index == 4) {
                                int previous = profile.buttons.size();
                                change("add", 0, 32);
                                if (profile.buttons.size() == previous + 1 && selectedId >= 3) {
                                    mapping(selectedId).keyboard = true;
                                    saveMapping();
                                }
                                return;
                            }
                            editor.pick(
                                    new int[0],
                                    codes -> {
                                        MapConfig b = new MapConfig(codes[codes.length - 1]);
                                        b.steps.set(0, codes);
                                        b.mode = new int[] {0, 2, 3, 4}[index];
                                        editButton(null, b);
                                    });
                        })
                .show();
    }

    private void editButton(Control c, MapConfig draft) {
        editor.modify(
                draft,
                c == null ? 100 : c.size,
                (b, size) -> {
                    if (c == null) change("add", 0, b.base());
                    else change("bind", c.id, b.base());
                    int id = c == null ? selectedId : c.id;
                    if (id < 3 || id - 3 >= profile.buttons.size()) return;
                    profile.buttons.set(id - 3, b);
                    if (size != (c == null ? 100 : c.size)) apply("resize", id, 0, "", 0, 0, size);
                    saveMapping();
                },
                c == null ? null : () -> change("remove", c.id, 0));
    }

    private void menu() {
        String[] options = {
            "鼠标样式与触摸板",
            "整体大小、透明度与灵敏度",
            "添加预设方案",
            "复制分享码",
            "导入分享码",
            "使用帮助",
            mouse.mappedIcons ? "映射鼠标键改用文字" : "映射鼠标键改用图标"
        };
        new AlertDialog.Builder(getContext())
                .setTitle("按键映射  ·  " + names.get(active))
                .setItems(
                        options,
                        (d, i) -> {
                            if (i == 0) {
                                mouseMenu();
                                return;
                            }
                            i--;
                            if (i == 0)
                                editor.settings(
                                        profile,
                                        () -> {
                                            saveMapping();
                                            change("", 0, 0);
                                        });
                            if (i == 1) presetMenu();
                            if (i == 2) exportProfile();
                            if (i == 3) importDialog();
                            if (i == 5) {
                                mouse.toggleMappingIcons();
                                pad.invalidate();
                            }
                            if (i == 4)
                                new AlertDialog.Builder(getContext())
                                        .setTitle("操作提示")
                                        .setMessage(
                                                "拖动移动，双指缩放。点选后再点一次可改键。编辑自动保存，点 ✓ 开始使用。\n\n"
                                                    + "用 + 创建组合键、连发、宏和功能夹。带锁标记的键再点一次松开。宏只执行一轮，再点可中断。打开菜单或切换到后台会停止输入。\n\n"
                                                    + "点方案名切换或复制，点设置可以导入和分享触屏按键方案。")
                                        .setPositiveButton("知道了", null)
                                        .show();
                        })
                .show();
    }

    private void exportProfile() {
        try {
            JSONObject p =
                    new JSONObject(prefs.getString("layouts_v1", ""))
                            .getJSONArray("profiles")
                            .getJSONObject(active);
            JSONObject item = new JSONObject().put("layout", p).put("mapping", profile.json());
            String text =
                    "CDK1."
                            + android.util.Base64.encodeToString(
                                    item.toString().getBytes(StandardCharsets.UTF_8),
                                    android.util.Base64.NO_WRAP);
            android.content.ClipboardManager cm =
                    getContext().getSystemService(android.content.ClipboardManager.class);
            cm.setPrimaryClip(android.content.ClipData.newPlainText("CrossDesk 按键方案", text));
            editor.toast("方案已复制，可粘贴到另一台设备导入");
        } catch (Exception e) {
            editor.toast("复制失败");
        }
    }

    private void importDialog() {
        if (!canCopy) {
            editor.toast("最多 12 套方案，请先删除不用的方案");
            return;
        }
        EditText text = new EditText(getContext());
        text.setHint("粘贴 CDK1. 开头的分享码");
        text.setMaxLines(4);
        text.setFilters(new InputFilter[] {new InputFilter.LengthFilter(196608)});
        new AlertDialog.Builder(getContext())
                .setTitle("导入触屏按键方案")
                .setView(text)
                .setMessage("只导入可信来源的分享码。导入后请先检查宏和快捷键。")
                .setPositiveButton(
                        "检查",
                        (d, i) -> {
                            try {
                                String code = text.getText().toString().trim();
                                if (!code.startsWith("CDK1.")) throw new JSONException("format");
                                String raw =
                                        new String(
                                                android.util.Base64.decode(
                                                        code.substring(5),
                                                        android.util.Base64.DEFAULT),
                                                StandardCharsets.UTF_8);
                                int depth = 0;
                                boolean quoted = false, escaped = false;
                                for (int k = 0; k < raw.length(); k++) {
                                    char ch = raw.charAt(k);
                                    if (quoted && escaped) {
                                        escaped = false;
                                        continue;
                                    }
                                    if (quoted && ch == '\\') {
                                        escaped = true;
                                        continue;
                                    }
                                    if (ch == '"') {
                                        quoted = !quoted;
                                        continue;
                                    }
                                    if (quoted) continue;
                                    if (ch == '[' || ch == '{') depth++;
                                    if (ch == ']' || ch == '}') depth--;
                                    if (depth > 32 || depth < 0) throw new JSONException("depth");
                                }
                                JSONObject o = new JSONObject(raw);
                                MapConfig.Profile p =
                                        MapConfig.Profile.read(
                                                o.getJSONObject("mapping"), choices.keySet());
                                JSONObject l = o.getJSONObject("layout");
                                String name = l.getString("name");
                                if (name.trim().isEmpty()
                                        || name.getBytes(StandardCharsets.UTF_8).length > 64)
                                    throw new JSONException("name");
                                JSONArray btn = l.getJSONArray("buttons");
                                if (btn.length() != p.buttons.size())
                                    throw new JSONException("size");
                                for (int j = 0; j < btn.length(); j++)
                                    if (btn.getJSONArray(j).getInt(0) != p.buttons.get(j).base())
                                        throw new JSONException("binding");
                                JSONObject single =
                                        new JSONObject()
                                                .put("active", 0)
                                                .put("profiles", new JSONArray().put(l));
                                JSONObject req = new JSONObject().put("saved", single.toString());
                                JSONObject normalized =
                                        new JSONObject(
                                                new JSONObject(
                                                                NativeSession.gameLayout(
                                                                        req.toString()
                                                                                .getBytes(
                                                                                        StandardCharsets
                                                                                                .UTF_8)))
                                                        .getString("saved"));
                                JSONArray a = normalized.getJSONArray("profiles");
                                if (a.length() != 1
                                        || a.getJSONObject(0).getJSONArray("buttons").length()
                                                != p.buttons.size())
                                    throw new JSONException("layout");
                                int macro = 0;
                                for (MapConfig b : p.buttons)
                                    if (b.mode == KeyRunner.SEQUENCE) macro++;
                                JSONObject layout = a.getJSONObject(0);
                                new AlertDialog.Builder(getContext())
                                        .setTitle("导入为新方案")
                                        .setMessage(
                                                name
                                                        + "\n"
                                                        + btn.length()
                                                        + " 个按键，"
                                                        + macro
                                                        + " 个宏。不会覆盖已有方案。")
                                        .setPositiveButton("导入", (dd, ii) -> install(layout, p))
                                        .setNegativeButton("取消", null)
                                        .show();
                            } catch (Exception | StackOverflowError e) {
                                editor.toast("分享码不完整或格式不支持");
                            }
                        })
                .setNegativeButton("取消", null)
                .show();
    }

    private void install(JSONObject layout, MapConfig.Profile p) {
        if (!canCopy) {
            editor.toast("最多 12 套方案");
            return;
        }
        try {
            String name = layout.getString("name");
            if (names.contains(name)) {
                int n = 2;
                String stem = name.getBytes(StandardCharsets.UTF_8).length > 56 ? "导入方案" : name;
                while (names.contains(stem + " " + n)) n++;
                layout.put("name", stem + " " + n);
            }
            JSONObject all = new JSONObject(prefs.getString("layouts_v1", ""));
            all.put("active", library.size());
            all.getJSONArray("profiles").put(layout);
            library.add(p);
            persist(all.toString());
            selectedId = 0;
            pad.clearGesture();
            change("", 0, 0);
            editor.toast("已添加 " + names.get(active));
        } catch (JSONException e) {
            editor.toast("无法添加该方案");
        }
    }

    private void presetMenu() {
        String[] options = {"动作游戏", "3ds Max", "办公快捷键", "空白方案", "桌面功能键"};
        new AlertDialog.Builder(getContext())
                .setTitle("添加独立副本")
                .setItems(options, (d, i) -> preset(i, options[i]))
                .show();
    }

    private static void putButton(
            JSONObject l, MapConfig.Profile p, String label, int x, int y, int... codes)
            throws JSONException {
        MapConfig b = new MapConfig(codes[codes.length - 1]);
        b.steps.set(0, codes);
        b.name = label;
        b.shape = 1;
        p.buttons.add(b);
        l.getJSONArray("buttons")
                .put(new JSONArray().put(b.base()).put(x).put(y).put(102).put(true));
    }

    private void preset(int which, String name) {
        try {
            JSONObject l =
                    new JSONObject()
                            .put("name", name)
                            .put("dirs", new JSONArray("[87,65,83,68]"))
                            .put("has_stick", which == 0)
                            .put("stick", new JSONArray("[65,860,105,true]"))
                            .put("buttons", new JSONArray());
            MapConfig.Profile p = new MapConfig.Profile();
            if (which == 0) {
                putButton(l, p, "开火", 958, 780, -1);
                putButton(l, p, "瞄准", 840, 790, -2);
                putButton(l, p, "跳跃", 955, 520, 32);
                putButton(l, p, "换弹", 835, 515, 82);
                putButton(l, p, "互动", 725, 760, 69);
                putButton(l, p, "蹲下", 720, 980, 17);
                putButton(l, p, "疾跑", 85, 385, 16);
                p.buttons.get(6).mode = 1;
                putButton(l, p, "背包", 120, 60, 66);
                putButton(l, p, "菜单", 15, 60, 27);
                putButton(l, p, "武器", 950, 150, 49);
                MapConfig b = p.buttons.get(9);
                b.mode = 4;
                b.steps.add(new int[] {50});
                b.steps.add(new int[] {51});
                b.steps.add(new int[] {52});
            } else if (which == 1) {
                putButton(l, p, "旋转", 70, 862, 18, -3);
                putButton(l, p, "平移", 192, 862, -3);
                putButton(l, p, "放大", 65, 590, -4);
                putButton(l, p, "缩小", 190, 590, -5);
                putButton(l, p, "移动", 678, 930, 87);
                putButton(l, p, "旋转物体", 780, 930, 69);
                putButton(l, p, "缩放", 880, 930, 82);
                putButton(l, p, "选择", 980, 930, 81);
                putButton(l, p, "聚焦", 975, 665, 90);
                putButton(l, p, "视口", 860, 665, 18, 87);
                putButton(l, p, "撤销", 36, 110, 17, 90);
                putButton(l, p, "保存", 152, 110, 17, 83);
                putButton(l, p, "左键", 973, 400, -1);
                putButton(l, p, "右键", 859, 400, -2);
            } else if (which == 2) {
                putButton(l, p, "撤销", 22, 930, 17, 90);
                putButton(l, p, "重做", 145, 930, 17, 89);
                putButton(l, p, "全选", 270, 930, 17, 65);
                putButton(l, p, "复制", 616, 930, 17, 67);
                putButton(l, p, "粘贴", 740, 930, 17, 86);
                putButton(l, p, "保存", 865, 930, 17, 83);
                putButton(l, p, "回车", 980, 930, 13);
                putButton(l, p, "切换", 980, 650, 18, 9);
                putButton(l, p, "查找", 855, 650, 17, 70);
                putButton(l, p, "删除", 980, 360, 8);
            } else if (which == 4) DesktopPreset.add(l, p);
            install(l, p);
        } catch (JSONException e) {
            editor.toast("无法创建方案");
        }
    }

    private final class Control {
        final int id, key, size;
        final float radius;
        final float x, y;
        Control(JSONObject data, float left, float top) throws JSONException {
            id = data.getInt("id");
            key = data.getInt("key");
            size = data.getInt("size");
            float w = controlWidth() / density, h = controlHeight() / density;
            radius =
                    Math.min(
                            Math.min(w, h) / 2f,
                            (float) data.getDouble("radius") * profile.scale / 100f);
            x = left + Math.max(radius, Math.min(w - radius, (float) data.getDouble("x")));
            y = top + Math.max(radius, Math.min(h - radius, (float) data.getDouble("y")));
        }
    }

    GamePadView(Context context, NativeSession session, RemoteVideoView video, BooleanSupplier inputEnabled,
                Runnable editingChanged) {
        super(context);
        this.session = session;
        mouse=video==null?new MouseStyle(context):video.mouseStyle;
        this.video = video;
        this.inputEnabled = inputEnabled;
        this.editingChanged = editingChanged;
        density = getResources().getDisplayMetrics().density;
        prefs = context.getSharedPreferences("game_controls", Context.MODE_PRIVATE);
        editor=new MapEditor(context,choices);
        pad = new Pad(context);
        pad.updateTouchpad();
        addView(pad, new LayoutParams(-1, -1));
        tools = new LinearLayout(context);
        tools.setLayoutDirection(LAYOUT_DIRECTION_LTR);
        tool("✓", () -> setEditing(false)).setContentDescription(L10n.tr("完成"));
        profiles = tool("", this::chooseProfile);
        profiles.setMaxWidth(dp(150));
        tool("+", this::addControl).setContentDescription("添加控件");
        tool("设置",this::menu);
        tool("⇅", this::moveTools).setContentDescription(L10n.tr("上下切换编辑栏"));
        LayoutParams pos = new LayoutParams(-2, dp(44), Gravity.TOP | Gravity.LEFT);
        pos.setMargins(dp(12), dp(12), dp(12), dp(12));
        addView(tools, pos);
        updateTools();
    }
    private int dp(float value) {
        return Math.round(value * density);
    }
    // The pad receives native touches in video coordinates. Inset only the
    // editor and the layout sent to the game control placement algorithm.
    void setControlInsets(int left, int top, int right, int bottom) {
        if (left == controlInsets.left && top == controlInsets.top &&
                right == controlInsets.right && bottom == controlInsets.bottom) return;
        controlInsets.set(left, top, right, bottom);
        int gap = dp(12);
        LayoutParams pos = (LayoutParams) tools.getLayoutParams();
        pos.setMargins(left + gap, top + gap, right + gap, bottom + gap);
        tools.setLayoutParams(pos);
        updateControlLayout();
    }
    private int controlWidth() { return getWidth() - controlInsets.left - controlInsets.right; }
    private int controlHeight() { return getHeight() - controlInsets.top - controlInsets.bottom; }
    private Button tool(String text, Runnable action) {
        Button b = new Button(getContext());
        b.setText(text);
        b.setTextColor(Color.WHITE);
        b.setBackground(MapEditor.bg("✓".equals(text)?0xff13765f:0xee1b2835,dp(11)));
        b.setTextSize("+".equals(text)?22:14);
        b.setMinWidth(dp(44));
        b.setMinimumWidth(dp(44));
        b.setPadding(dp(8), 0, dp(8), 0);
        b.setAllCaps(false);
        b.setSingleLine();
        b.setEllipsize(android.text.TextUtils.TruncateAt.END);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(-2, -1);
        lp.rightMargin = dp(4);
        tools.addView(b, lp);
        b.setOnClickListener(v -> action.run());
        return b;
    }
    private void moveTools() {
        LayoutParams pos = (LayoutParams) tools.getLayoutParams();
        boolean atTop = (pos.gravity & Gravity.VERTICAL_GRAVITY_MASK) == Gravity.TOP;
        pos.gravity = Gravity.LEFT | (atTop ? Gravity.BOTTOM : Gravity.TOP);
        tools.setLayoutParams(pos);
    }
    private void updateTools() {
        tools.setVisibility(editing ? VISIBLE : GONE);
        profiles.setText(names.isEmpty() ? "" : names.get(active) + " ▾");
    }

    private final DeskIcons deskIcons = new DeskIcons();
    private boolean hiddenByPointer;

    void previewDrag(float dx, float dy) {
        if (video == null) pad.moveMapped(dx / density, dy / density, 1f);
    }

    // Release held inputs without collapsing the open folder or changing the layout.
    void pauseForMenu() {
        pad.release(true);
    }

    void refreshPointer() {
        boolean hide =
                !editing
                        && profile.autoHide
                        && video != null
                        && video.knownPointer
                        && !video.pointerHidden;
        if (hide != hiddenByPointer) {
            hiddenByPointer = hide;
            release();
            pad.invalidate();
        }
    }

    boolean isEditing() { return editing; }
    void setEditing(boolean value) {
        if (editing == value) return;
        release();
        editing = value;
        refreshPointer();
        editingChanged.run();
        selectedId = 0;
        updateTools();
        pad.invalidate();
        if (value) {
            String hint = controls.isEmpty() ? "点 + 添加控件，或点布局名称切换方案" : "点选后再点编辑，拖动移位，双指缩放";
            Toast.makeText(getContext(), L10n.tr(hint), Toast.LENGTH_SHORT).show();
        }
    }
    boolean toggleMouseCapture() {
        return !editing && inputEnabled.getAsBoolean() && video!=null && video.toggleMouseCapture();
    }
    private void apply(String op, int id, int key, String name, float x, float y, int size) {
        if (controlWidth() <= 0 || controlHeight() <= 0) return;
        float left = controlInsets.left / density, top = controlInsets.top / density;
        try {
            String saved = prefs.getString("layouts_v1", "");
            JSONObject q = new JSONObject()
                               .put("saved", saved)
                               .put("blankName", L10n.tr("空白布局"))
                               .put("op", op)
                               .put("id", id)
                               .put("key", key)
                               .put("size", size)
                               .put("name", name)
                               .put("x", x - left)
                               .put("y", y - top)
                               .put("w", controlWidth() / density)
                               .put("h", controlHeight() / density)
                               .put("first", prefs.getInt("action0", 32))
                               .put("second", prefs.getInt("action1", 82));
            if(saved.isEmpty() && op.isEmpty())q.put("op","select").put("id",1);
            JSONObject scene =
                new JSONObject(NativeSession.gameLayout(q.toString().getBytes(StandardCharsets.UTF_8)));
            String next = scene.getString("saved");
            int old=active;
            if (keys.isEmpty()) {
                JSONArray options = scene.getJSONArray("keys");
                for (int i=0;i<options.length();i++) {
                    JSONObject option = options.getJSONObject(i);
                    keys.put(option.getInt("key"),option.getString("label"));
                }
            }
            active = scene.getInt("active");
            if (choices.isEmpty()) {
                choices.putAll(keys);
                choices.put(-1, "左键");
                choices.put(-2, "右键");
                choices.put(-3, "中键");
                choices.put(-4, "滚轮↑");
                choices.put(-5, "滚轮↓");
                choices.put(91, "Win");
                choices.put(93, "Menu");
                choices.put(144, "Num锁");
                choices.put(145, "滚动锁");
                choices.put(44, "PrtSc");
                choices.put(19, "Pause");
            }
            syncProfiles(op, id, old, next);

            minSize = scene.getInt("minSize");
            maxSize = scene.getInt("maxSize");
            canCopy = scene.getBoolean("canCopy");
            names.clear();
            JSONArray titles = scene.getJSONArray("names");
            for (int i = 0; i < titles.length(); i++) names.add(titles.getString(i));
            JSONArray dirs = scene.getJSONArray("dirs");
            directions = 0;
            for (int i = 0; i < 4; i++) directions |= dirs.getInt(i) << (8 * i);
            if (op.equals("select")
                    || op.equals("copy")
                    || op.equals("deleteProfile")
                    || op.equals("remove")) {
                selectedId = 0;
                pad.clearGesture();
            }
            controls.clear();
            JSONArray items = scene.getJSONArray("controls");
            for (int i = 0; i < items.length(); i++) controls.add(new Control(items.getJSONObject(i), left, top));
            if (op.equals("addStick")) selectedId = STICK;
            if (op.equals("add") && !controls.isEmpty())
                selectedId = controls.get(controls.size() - 1).id;
            updateTools();
            pad.invalidate();
        } catch (JSONException error) {
            throw new IllegalStateException("Invalid game layout", error);
        }
    }
    private void change(String op, int id, int key) {
        apply(op, id, key, "", 0, 0, 0);
    }
    private String keyName(int k) {
        if (k < 0)
            return k == -1 ? "LMB" : k == -2 ? "RMB" : "MMB";
        return keys.getOrDefault(k, "");
    }
    private void chooseProfile() {
        List<String> rows = new ArrayList<>(names);
        rows.set(active, "✓ " + rows.get(active));
        if (canCopy)
            rows.add(L10n.tr("复制布局"));
        rows.add(L10n.tr("重命名"));
        if (names.size() > 1)
            rows.add(L10n.tr("删除"));
        new AlertDialog.Builder(getContext())
            .setTitle(L10n.tr("布局方案"))
            .setItems(rows.toArray(new String[0]),
                (d, i) -> {
                    if (i < names.size())
                        change("select", i, 0);
                    else if (canCopy && i == names.size())
                        nameProfile(true);
                    else if (i == names.size() + (canCopy ? 1 : 0))
                        nameProfile(false);
                    else
                        new AlertDialog.Builder(getContext())
                            .setMessage(L10n.tr("删除") + " · " + names.get(active) + "?")
                            .setNegativeButton(L10n.tr("取消"), null)
                            .setPositiveButton(
                                L10n.tr("删除"), (dialog, which) -> change("deleteProfile", 0, 0))
                            .show();
                })
            .show();
    }
    private void nameProfile(boolean copy) {
        EditText input = new EditText(getContext());
        input.setSingleLine();
        input.setHint(L10n.tr("名称"));
        if (!copy) {
            input.setText(names.get(active));
            input.selectAll();
        }
        AlertDialog dialog = new AlertDialog.Builder(getContext())
                                 .setTitle(L10n.tr(copy ? "复制布局" : "重命名"))
                                 .setView(input)
                                 .setNegativeButton(L10n.tr("取消"), null)
                                 .setPositiveButton(L10n.tr("保存"), null)
                                 .create();
        dialog.setOnShowListener(
            d -> dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener(v -> {
                String name = input.getText().toString().trim();
                if (!copy && name.equals(names.get(active))) {
                    dialog.dismiss();
                    return;
                }
                if (name.isEmpty() || name.getBytes(StandardCharsets.UTF_8).length > 64
                    || names.contains(name)) {
                    input.setError(L10n.tr("名称无效或已存在"));
                    return;
                }
                apply(copy ? "copy" : "rename", 0, 0, name, 0, 0, 0);
                dialog.dismiss();
            }));
        dialog.show();
    }
    private Control stickControl() {
        return !controls.isEmpty() && controls.get(0).id == STICK ? controls.get(0) : null;
    }
    private AlertDialog.Builder keyDialog(String op, int id) {
        List<Integer> codes = new ArrayList<>();
        if (!op.equals("direction"))
            codes.addAll(Arrays.asList(-1, -2, -3));
        codes.addAll(keys.keySet());
        List<String> labels = new ArrayList<>();
        if (op.equals("add") && stickControl() == null)
            labels.add(L10n.tr("方向摇杆"));
        else if (op.equals("bind"))
            labels.add(L10n.tr("删除"));
        int firstKey = labels.size();
        for (int code : codes) labels.add(keyName(code));
        return new AlertDialog.Builder(getContext())
            .setTitle(L10n.tr(op.equals("add") ? "添加控件" : "游戏按键"))
            .setItems(labels.toArray(new String[0]),
                (d, i) -> {
                    if (i < firstKey)
                        change(op.equals("add") ? "addStick" : "remove", id, 0);
                    else
                        change(op, id, codes.get(i - firstKey));
                });
    }
    private void editControl(Control c) {
        AlertDialog.Builder menu;
        if (c.id == STICK) {
            String[] labels = new String[4];
            for (int i = 0; i < 4; i++)
                labels[i] = ARROWS[i] + "   " + keyName((directions >>> (8 * i)) & 255);
            menu = new AlertDialog.Builder(getContext()).setTitle(L10n.tr("方向摇杆"))
                       .setNegativeButton(L10n.tr("删除"), (d, i) -> change("remove", STICK, 0))
                       .setItems(labels, (d, i) -> keyDialog("direction", i).show());
        } else if(mapping(c.id).keyboard){
            menu=new AlertDialog.Builder(getContext()).setTitle("呼出键盘")
                .setNegativeButton("删除",(d,i)->change("remove",c.id,0));
        } else {
            try{editButton(c,MapConfig.read(mapping(c.id).json(),choices.keySet()));}
            catch(JSONException e){editor.toast("无法读取按键");}
            return;
        }
        menu.setPositiveButton(
                "重命名",
                (d, i) ->
                        editor.rename(
                                c.id == STICK ? profile.stickName : mapping(c.id).name,
                                name -> {
                                    if (c.id == STICK) profile.stickName = name;
                                    else mapping(c.id).name = name;
                                    saveMapping();
                                }));
        menu.setNeutralButton(L10n.tr("调整大小") + " · " + c.size + "%", (d, i) -> resizeControl(c))
                .show();
    }
    private void resizeControl(Control c) {
        EditText input = new EditText(getContext());
        input.setInputType(InputType.TYPE_CLASS_NUMBER);
        input.setFilters(new InputFilter[] {new InputFilter.LengthFilter(3)});
        input.setText(String.valueOf(c.size));
        input.selectAll();
        String range = minSize + "% – " + maxSize + "%";
        AlertDialog dialog = new AlertDialog.Builder(getContext())
            .setTitle(L10n.tr("调整大小")).setMessage(range).setView(input)
            .setNegativeButton(L10n.tr("取消"), null).setPositiveButton(L10n.tr("保存"), null).create();
        dialog.setOnShowListener(d -> dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener(v -> {
            String value = input.getText().toString();
            int size = value.isEmpty() ? 0 : Integer.parseInt(value);
            if (size < minSize || size > maxSize) {
                input.setError(range);
                return;
            }
            apply("resize", c.id, 0, "", 0, 0, size);
            dialog.dismiss();
        }));
        dialog.show();
    }
    void release() {
        pad.release();
    }
    @Override
    protected void onSizeChanged(int w, int h, int oldW, int oldH) {
        super.onSizeChanged(w, h, oldW, oldH);
        updateControlLayout();
    }
    private void updateControlLayout() {
        if (getWidth() == 0 || getHeight() == 0) return;
        profiles.setMaxWidth(Math.max(dp(44), Math.min(dp(150), controlWidth() - dp(236))));
        release();
        change("", 0, 0);
    }
    @Override
    public void onWindowFocusChanged(boolean focus) {
        super.onWindowFocusChanged(focus);
        if (!focus)
            release();
    }

    @Override
    protected void onVisibilityChanged(View view, int state) {
        super.onVisibilityChanged(view, state);
        if (state != VISIBLE && pad != null) release();
    }

    @Override
    protected void onDetachedFromWindow() {
        release();
        super.onDetachedFromWindow();
    }

    private static final class Contact {
        final int finger, key;
        float x, y;
        Contact(int finger, int key, float x, float y) {
            this.finger = finger;
            this.key = key;
            this.x = x;
            this.y = y;
        }
    }

    private final class Pad extends View {
        final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        final android.util.SparseArray<Contact> owners = new android.util.SparseArray<>();
        float stickX, stickY, downX, downY, dragX, dragY, pinchSpan;
        Control drag;
        int dragFinger = -1, pinchFinger = -1, pinchSize;
        long lookTapBegan = -1;
        boolean moved, tapToEdit;
        static final int CHILD = 1000;
        int folder;
        final android.util.SparseBooleanArray mouseSlots = new android.util.SparseBooleanArray();
        private static final int TOUCH_CLICK = 9101, TOUCH_DRAG = 9102;
        private final Runnable releaseTap =
                () -> {
                    if (mouseSlots.get(TOUCH_CLICK)) output(TOUCH_CLICK, 0, 0, 0);
                };

        private void finishTap() {
            removeCallbacks(releaseTap);
            releaseTap.run();
        }

        private boolean acceptsPad() {
            return !editing
                    && isShown()
                    && hasWindowFocus()
                    && inputEnabled.getAsBoolean()
                    && (session == null || (!session.isViewOnly() && !session.isClosed()));
        }

        private void moveMapped(float dx, float dy, float modifier) {
            float gain = density * mouse.speed * .01f * modifier;
            float mx = dx * gain, my = dy * gain;
            if (video != null) video.mappedMotion(mx, my);
            else {
                previewX =
                        Math.min(.996f, Math.max(.004f, previewX + mx / Math.max(1, getWidth())));
                previewY =
                        Math.min(.996f, Math.max(.004f, previewY + my / Math.max(1, getHeight())));
                output(LOOK, mx, my, 0);
            }
            GamePadView.this.invalidate();
        }

        private final MappingTouchpad touchpad =
                new MappingTouchpad(
                        new MappingTouchpad.Target() {
                            public void motion(float dx, float dy) {
                                finishTap();
                                moveMapped(dx, dy, 1f);
                            }

                            public void drag(boolean pressed) {
                                finishTap();
                                if (pressed && acceptsPad()) output(TOUCH_DRAG, 1, 0, -1);
                                else if (mouseSlots.get(TOUCH_DRAG)) output(TOUCH_DRAG, 0, 0, 0);
                            }

                            public void click(boolean right) {
                                if (!acceptsPad()
                                        || (profile.blockTap
                                                && video != null
                                                && video.pointerHidden)) return;
                                finishTap();
                                output(TOUCH_CLICK, 1, 0, right ? -2 : -1);
                                postDelayed(releaseTap, 42);
                            }

                            public void scroll(int steps) {
                                finishTap();
                                if (video != null) video.mappedWheel(steps * profile.wheel);
                                else
                                    output(
                                            TOUCH_CLICK,
                                            Math.abs(steps) * profile.wheel,
                                            0,
                                            steps > 0 ? -4 : -5);
                            }

                            public void schedule(Runnable task, int ms) {
                                postDelayed(task, ms);
                            }

                            public void remove(Runnable task) {
                                removeCallbacks(task);
                            }
                        },
                        Math.min(
                                6,
                                ViewConfiguration.get(getContext()).getScaledTouchSlop()
                                        / density));

        void updateTouchpad() {
            touchpad.holdMs = mouse.holdMs;
            touchpad.tap = mouse.tap;
            touchpad.longPress = mouse.hold;
            touchpad.reverse = mouse.reverse;
        }

        private void output(int slot, float x, float y, int key) {
            if (slot >= 3 && x != 0 && key < 0 && key >= -3) {
                if (video != null && trackpadActive()) video.aimMappedPointer();
                mouseSlots.put(slot, true);
                flashUntil = android.os.SystemClock.uptimeMillis() + 145;
                GamePadView.this.invalidate();
                GamePadView.this.postInvalidateDelayed(155);
            } else if (slot >= 3 && x == 0 && mouseSlots.get(slot)) {
                mouseSlots.delete(slot);
                GamePadView.this.invalidate();
            }
            if (session == null) ((MapPreview) getContext()).output(slot, x, y, key, choices);
            else session.gameInput(slot, x, y, key);
        }

        final KeyRunner runner =
                new KeyRunner(
                        new KeyRunner.Output() {
                            public void edge(int slot, int code, boolean down) {
                                if (code == KeyRunner.WHEEL_UP || code == KeyRunner.WHEEL_DOWN) {
                                    if (down && video == null) output(slot, profile.wheel, 0, code);
                                    else if (down)
                                        video.mappedWheel(
                                                code == KeyRunner.WHEEL_UP
                                                        ? profile.wheel
                                                        : -profile.wheel);
                                } else output(slot, down ? 1 : 0, 0, down ? code : 0);
                            }

                            public boolean enabled() {
                                return !editing
                                        && isShown()
                                        && hasWindowFocus()
                                        && inputEnabled.getAsBoolean()
                                        && (session == null
                                                || (!session.isViewOnly() && !session.isClosed()));
                            }

                            public void schedule(Runnable task, int ms) {
                                postDelayed(task, ms);
                            }

                            public void cancel(Runnable task) {
                                removeCallbacks(task);
                            }

                            public void refresh() {
                                invalidate();
                            }
                        });

        private void fade(int p) {
            paint.setAlpha(paint.getAlpha() * p / 100);
        }

        private void drawShape(Canvas canvas, int shape, float x, float y, float r) {
            if (shape == 0) canvas.drawCircle(x, y, r, paint);
            else {
                float corner = shape == 1 ? r * .42f : 0;
                canvas.drawRoundRect(x - r, y - r, x + r, y + r, corner, corner, paint);
            }
        }

        private int handleFinger = -1, dragPopupX = -1, dragPopupY = -1;
        private float handleX, handleY, baseX, baseY;

        private Control anchor() {
            for (Control c : controls) if (c.id == folder) return c;
            return null;
        }

        private FolderPanel popup(Control c) {
            MapConfig b = mapping(c.id);
            return new FolderPanel(
                    b.steps.size(),
                    controlWidth() / density,
                    controlHeight() / density,
                    c.x - controlInsets.left / density,
                    c.y - controlInsets.top / density,
                    c.radius,
                    profile.scale,
                    dragPopupX < 0 ? b.popupX : dragPopupX,
                    dragPopupY < 0 ? b.popupY : dragPopupY);
        }

        private void clearHandle() {
            handleFinger = dragPopupX = dragPopupY = -1;
        }

        private boolean handleFolder(MotionEvent e, int finger, float x, float y) {
            int a = e.getActionMasked();
            if (folder == 0) return false;
            Control c = anchor();
            if (c == null) {
                folder = 0;
                clearHandle();
                return false;
            }
            if (handleFinger < 0
                    && (a == MotionEvent.ACTION_DOWN || a == MotionEvent.ACTION_POINTER_DOWN)
                    && Math.hypot(x - c.x, y - c.y) <= c.radius) {
                handleFinger = finger;
                handleX = x;
                handleY = y;
                FolderPanel p = popup(c);
                baseX = p.x + p.width / 2;
                baseY = p.y + p.height / 2;
                return true;
            }
            if (handleFinger < 0) return false;
            if (a == MotionEvent.ACTION_MOVE) {
                int j = e.findPointerIndex(handleFinger);
                if (j < 0) {
                    clearHandle();
                    return false;
                }
                float dx = e.getX(j) / density - handleX, dy = e.getY(j) / density - handleY;
                if (dragPopupX >= 0 || Math.hypot(dx, dy) > 5) {
                    dragPopupX =
                            Math.max(
                                    0,
                                    Math.min(
                                            1000,
                                            Math.round(
                                                    (baseX + dx)
                                                            * 1000
                                                            * density
                                                            / Math.max(1, controlWidth()))));
                    dragPopupY =
                            Math.max(
                                    0,
                                    Math.min(
                                            1000,
                                            Math.round(
                                                    (baseY + dy)
                                                            * 1000
                                                            * density
                                                            / Math.max(1, controlHeight()))));
                    invalidate();
                }
                return true;
            }
            if ((a == MotionEvent.ACTION_POINTER_UP || a == MotionEvent.ACTION_UP)
                    && finger == handleFinger) {
                if (!(android.os.Build.VERSION.SDK_INT >= 33
                        && (e.getFlags() & MotionEvent.FLAG_CANCELED) != 0)) {
                    if (dragPopupX < 0) folder = 0;
                    else {
                        MapConfig b = mapping(folder);
                        b.popupX = dragPopupX;
                        b.popupY = dragPopupY;
                        saveMapping();
                    }
                }
                clearHandle();
                invalidate();
                return true;
            }
            return a == MotionEvent.ACTION_POINTER_DOWN;
        }

        private int folderHit(float x, float y) {
            Control c = anchor();
            if (c == null) return -1;
            return popup(c).hit(x - controlInsets.left / density, y - controlInsets.top / density);
        }

        private void drawFolder(Canvas canvas) {
            Control c = anchor();
            if (c == null) return;
            MapConfig b = mapping(folder);
            paint.setStyle(Paint.Style.FILL);
            paint.setColor(0x9804080c);
            canvas.drawCircle(c.x, c.y, c.radius, paint);
            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeCap(Paint.Cap.ROUND);
            paint.setColor(0x55ffffff);
            paint.setStrokeWidth(.8f);
            canvas.drawCircle(c.x, c.y, c.radius, paint);
            paint.setStrokeWidth(Math.max(1.5f, c.radius * .10f));
            paint.setColor(handleFinger < 0 ? 0xfff3f5fa : MapEditor.MINT);
            float r = c.radius * .29f;
            canvas.drawLine(c.x - r, c.y - r, c.x + r, c.y + r, paint);
            canvas.drawLine(c.x - r, c.y + r, c.x + r, c.y - r, paint);
            FolderPanel p = popup(c);
            float left = p.x + controlInsets.left / density,
                    top = p.y + controlInsets.top / density;
            int save = canvas.save();
            canvas.translate(left, top);
            float cr = Math.min(12, p.ch * .24f);
            paint.setStyle(Paint.Style.FILL);
            paint.setColor(0x9b08090e);
            canvas.drawRoundRect(0, 0, p.width, p.height, cr, cr, paint);
            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(1);
            paint.setColor(0x47ffffff);
            canvas.drawRoundRect(0, 0, p.width, p.height, cr, cr, paint);
            paint.setColor(0x88ffffff);
            for (int i = 1; i < p.cols; i++)
                canvas.drawLine(i * p.cw, 3, i * p.cw, p.height - 3, paint);
            for (int i = 1; i < p.rows; i++)
                canvas.drawLine(3, i * p.ch, p.width - 3, i * p.ch, paint);
            paint.setStyle(Paint.Style.FILL);
            paint.setTextAlign(Paint.Align.CENTER);
            for (int i = 0; i < p.count; i++) {
                float x = (i % p.cols + .5f) * p.cw, y = (i / p.cols + .5f) * p.ch;
                if (runner.active(CHILD + i)) {
                    paint.setColor(0x99467cdd);
                    canvas.drawRoundRect(
                            x - p.cw / 2 + 1,
                            y - p.ch / 2 + 1,
                            x + p.cw / 2 - 1,
                            y + p.ch / 2 - 1,
                            cr,
                            cr,
                            paint);
                }
                String label = b.alias(i).isEmpty() ? editor.label(b.steps.get(i)) : b.alias(i);
                paint.setColor(0xf2ffffff);
                paint.setTextSize(p.ch * .38f);
                if (paint.measureText(label) > p.cw * .88f)
                    paint.setTextSize(paint.getTextSize() * p.cw * .88f / paint.measureText(label));
                canvas.drawText(label, x, y - (paint.ascent() + paint.descent()) / 2, paint);
            }
            canvas.restoreToCount(save);
        }

        private final MappingPinch pinch = new MappingPinch();

        private void zoom(float factor, float fx, float fy, float dx, float dy) {
            touchpad.cancel();
            lookTapBegan = -1;
            owners.remove(LOOK);
            if (video != null) {
                video.cancelContacts();
                video.mappedZoom(factor, fx * density, fy * density, dx * density, dy * density);
            } else
                ((MapPreview) getContext())
                        .zoom(factor, fx * density, fy * density, dx * density, dy * density);
        }

        final SynthesizedMouseWheel synthesizedWheel;
        Pad(Context c) {
            super(c);
            synthesizedWheel = new SynthesizedMouseWheel(
                    this, HuaweiHonorInputCompat.isSupportedDevice(),
                    Math.round(SynthesizedMouseWheel.DEFAULT_STEP_DP * density),
                    this::handleTouchEvent,
                    null);
        }
        private Control hit(float x, float y) {
            // Hit the last drawn button first when a crowded layout overlaps.
            for (int i = controls.size() - 1; i >= 0; --i) {
                Control c = controls.get(i);
                float dx = x - c.x, dy = y - c.y;
                if (c.id>=3 && mapping(c.id).shape!=0) {
                    if(Math.abs(dx)<=c.radius && Math.abs(dy)<=c.radius)return c;
                } else if (dx * dx + dy * dy <= c.radius * c.radius) return c;
            }
            return null;
        }
        private void stick(float x, float y) {
            Control c = stickControl();
            if (c == null) return;
            float travel = 46 * c.size / 100f * profile.scale / 100f;
            float dx = (x - c.x) / travel, dy = (y - c.y) / travel, len = Math.max(1, (float) Math.hypot(dx, dy));
            if (stickX == dx / len && stickY == dy / len)
                return;
            stickX = dx / len;
            stickY = dy / len;
            output(STICK, stickX, stickY, directions);
        }

        private void release() {
            release(false);
        }

        private void release(boolean keepFolder) {
            if (pinch.zooming() && video != null) video.finishMappedZoom();
            pinch.reset();
            touchpad.cancel();
            finishTap();
            synthesizedWheel.reset();
            if(video!=null)video.cancelContacts();
            owners.clear();
            lookTapBegan = -1;
            stickX = stickY = 0;
            clearGesture();
            runner.clear();
            mouseSlots.clear();
            flashUntil = 0;
            GamePadView.this.invalidate();
            if (!keepFolder) folder = 0;
            clearHandle();
            if (!editing) output(0, 0, 0, 0);
            invalidate();
        }
        private void clearGesture() {
            drag = null;
            dragFinger = pinchFinger = -1;
            pinchSize = 0;
            moved = false;
            if (editing) tools.setVisibility(VISIBLE);
        }
        private Control selectedControl() {
            for (Control c : controls)
                if (c.id == selectedId) return c;
            return null;
        }
        private boolean editorTouch(MotionEvent e) {
            int a = e.getActionMasked(), idx = e.getActionIndex();
            if (a == MotionEvent.ACTION_DOWN) {
                clearGesture();
                downX = e.getX() / density;
                downY = e.getY() / density;
                drag = hit(downX, downY);
                dragFinger = e.getPointerId(0);
                tapToEdit = drag != null && drag.id == selectedId;
                if (drag != null) selectedId = drag.id;
            } else if (dragFinger < 0) {
                return true;
            } else if (a == MotionEvent.ACTION_POINTER_DOWN && pinchFinger < 0) {
                int first = e.findPointerIndex(dragFinger);
                float x = e.getX(first) / density, y = e.getY(first) / density;
                float x2 = e.getX(idx) / density, y2 = e.getY(idx) / density;
                if (drag == null) drag = selectedControl();
                if (drag == null) drag = hit((x + x2) / 2, (y + y2) / 2);
                if (drag == null) drag = hit(x2, y2);
                pinchFinger = e.getPointerId(idx);
                pinchSpan = Math.max(1, (float)Math.hypot(x - x2, y - y2));
                moved = false;
                if (drag != null) {
                    selectedId = drag.id;
                    pinchSize = drag.size;
                    tools.setVisibility(INVISIBLE);
                }
            } else if (pinchFinger >= 0) {
                int first = e.findPointerIndex(dragFinger), second = e.findPointerIndex(pinchFinger);
                boolean up = a == MotionEvent.ACTION_POINTER_UP && (idx == first || idx == second);
                if (drag != null && first >= 0 && second >= 0 && (a == MotionEvent.ACTION_MOVE || up)) {
                    double span = Math.hypot(e.getX(first) - e.getX(second), e.getY(first) - e.getY(second)) / density;
                    pinchSize = Math.max(minSize, Math.min(maxSize, (int)Math.round(drag.size * span / pinchSpan)));
                    if (up && pinchSize != drag.size)
                        apply("resize", drag.id, 0, "", 0, 0, pinchSize);
                }
                if (up) clearGesture();
            } else if (drag != null) {
                if (a == MotionEvent.ACTION_MOVE)
                    idx = e.findPointerIndex(dragFinger);
                if (idx < 0 || e.getPointerId(idx) != dragFinger)
                    return true;
                float x = e.getX(idx) / density, y = e.getY(idx) / density;
                moved |= Math.hypot(x - downX, y - downY) * density
                    > ViewConfiguration.get(getContext()).getScaledTouchSlop();
                if (moved) {
                    tools.setVisibility(INVISIBLE);
                    dragX = drag.x + x - downX;
                    dragY = drag.y + y - downY;
                }
                if (a == MotionEvent.ACTION_UP || a == MotionEvent.ACTION_POINTER_UP) {
                    Control target = drag;
                    if (moved)
                        apply("move", target.id, 0, "", dragX, dragY, 0);
                    else if (tapToEdit)
                        editControl(target);
                    clearGesture();
                }
            } else if (a == MotionEvent.ACTION_UP) {
                selectedId = 0;
                clearGesture();
            }
            invalidate();
            return true;
        }
        private int camera() {
            if (owners.indexOfKey(LOOK) >= 0)
                return LOOK;
            for (int i = 0; i < owners.size(); i++) {
                int id = owners.keyAt(i);
                if (id >= 3
                        && id < CHILD
                        && mapping(id).drag
                        && mapping(id).mode != KeyRunner.FOLDER) return id;
                if (id >= CHILD && owners.valueAt(i).key < 0 && owners.valueAt(i).key >= -3)
                    return id;
            }
            return -1;
        }
        @Override
        public boolean onGenericMotionEvent(MotionEvent e) {
            // Hover can reach the pad before a newly opened menu has been laid out.
            if (!editing && inputEnabled.getAsBoolean() && video!=null && video.gameMouseEvent(e)) return true;
            return super.onGenericMotionEvent(e);
        }
        @Override
        public boolean onTouchEvent(MotionEvent e) {
            if (!hasWindowFocus()) { release(); return true; }
            if (!inputEnabled.getAsBoolean()) { release(true); return true; }
            if (!editing && video!=null && video.gameMouseEvent(e)) return true;
            if (synthesizedWheel.onTouchEvent(e)) return true;
            return handleTouchEvent(e);
        }

        private boolean handleTouchEvent(MotionEvent e) {
            int a = e.getActionMasked(), idx = e.getActionIndex(), finger = e.getPointerId(idx);
            if (a == MotionEvent.ACTION_CANCEL) {
                release();
                return true;
            }
            if (editing)
                return editorTouch(e);
            float x = e.getX(idx) / density, y = e.getY(idx) / density;
            if(handleFolder(e,finger,x,y))return true;
            if (a == MotionEvent.ACTION_DOWN || a == MotionEvent.ACTION_POINTER_DOWN) {
                if (folder != 0) {
                    int child = folderHit(x, y);
                    if (child >= 0) {
                        int id = CHILD + child;
                        if (owners.indexOfKey(id) < 0) {
                            int[] chord = mapping(folder).steps.get(child);
                            owners.put(id, new Contact(finger, chord[chord.length - 1], x, y));
                            runner.press(id, KeyRunner.HOLD, new int[][] {chord}, 0, 0);
                        }
                    } else folder = 0;
                    invalidate();
                    return true;
                }
                Control c = hiddenByPointer ? null : hit(x, y);
                // Only unclaimed contacts can form a touchpad gesture. Keep key ownership on
                // crossovers.
                if (c == null
                        && mouse.pinch
                        && e.getToolType(idx) == MotionEvent.TOOL_TYPE_FINGER) {
                    if (pinch.paired()) {
                        touchpad.cancel();
                        return true;
                    }
                    int prev = pinch.first < 0 ? -1 : e.findPointerIndex(pinch.first);
                    if (prev >= 0) pinch.single(e.getX(prev) / density, e.getY(prev) / density);
                    pinch.down(finger, x, y);
                    if (pinch.paired() && !trackpadActive()) {
                        owners.remove(LOOK);
                        lookTapBegan = -1;
                        if (video != null) video.cancelContacts();
                        return true;
                    }
                }
                if (c == null && trackpadActive()) {
                    touchpad.down(finger, x, y, e.getEventTime());
                    return true;
                }
                // Both views fill the video area. A finger keeps its initial target until up.
                if (c == null && e.getToolType(idx) == MotionEvent.TOOL_TYPE_FINGER && video!=null && video.handleNativeTouch(e))
                    return true;
                int id = c == null ? LOOK : c.id;
                if (owners.indexOfKey(id) >= 0)
                    return true;
                owners.put(id, new Contact(finger, c == null ? 0 : c.key, x, y));
                if (id == LOOK && e.getToolType(idx) == MotionEvent.TOOL_TYPE_FINGER && video!=null && !(profile.blockTap && video.pointerHidden) && video.acceptsGameTaps())
                    lookTapBegan = e.getEventTime();
                if (id == STICK) stick(x, y);
                else if (c != null) {
                    MapConfig b = mapping(id);
                    if (b.keyboard) {
                        invalidate();
                        return true;
                    }
                    if (b.mode == KeyRunner.FOLDER) {
                        folder = id;
                        if (!prefs.getBoolean("mappingFolderHint", false)) {
                            prefs.edit().putBoolean("mappingFolderHint", true).apply();
                            editor.toast("拖动 × 调整弹出位置，点 × 收起");
                        }
                    } else runner.press(id, b.mode, b.actions(), b.duration, b.interval);
                }
            } else if (a == MotionEvent.ACTION_MOVE) {
                if (mouse.pinch && pinch.first >= 0 && pinch.second >= 0) {
                    int one = e.findPointerIndex(pinch.first),
                            two = e.findPointerIndex(pinch.second);
                    if (one >= 0 && two >= 0)
                        pinch.move(
                                e.getX(one) / density,
                                e.getY(one) / density,
                                e.getX(two) / density,
                                e.getY(two) / density,
                                this::zoom);
                }
                if (trackpadActive()) {
                    for (int p = 0; p < e.getPointerCount(); p++)
                        touchpad.move(e.getPointerId(p), e.getX(p) / density, e.getY(p) / density);
                } else if (video != null && !pinch.paired()) video.handleNativeTouch(e);
                int camera =
                        pinch.paired() || (trackpadActive() && touchpad.busy()) ? -1 : camera();
                for (int i = 0; i < owners.size(); i++) {
                    Contact prev = owners.valueAt(i);
                    int id = owners.keyAt(i), p = e.findPointerIndex(prev.finger);
                    if (p < 0)
                        continue;
                    x = e.getX(p) / density;
                    y = e.getY(p) / density;
                    if (id == LOOK && lookTapBegan >= 0) {
                        if (Math.hypot(x - prev.x, y - prev.y) <= TAP_SLOP_DP)
                            continue;
                        lookTapBegan = -1;
                    }
                    if (id == STICK)
                        stick(x, y);
                    if (id == camera && (x != prev.x || y != prev.y)) {
                        float gain = profile.look / 50f;
                        if (id >= 3 && id < CHILD) gain *= mapping(id).sensitivity / 100f;
                        if (trackpadActive()) moveMapped(x - prev.x, y - prev.y, gain * .5f);
                        else output(LOOK, gain * (x - prev.x), gain * (y - prev.y), 0);
                    }
                    prev.x = x;
                    prev.y = y;
                }
            } else if (a == MotionEvent.ACTION_UP || a == MotionEvent.ACTION_POINTER_UP) {
                boolean wasZooming = pinch.zooming();
                if (pinch.up(finger, trackpadActive())) {
                    if (video != null && wasZooming && !pinch.paired()) video.finishMappedZoom();
                    return true;
                }
                if (trackpadActive()
                        && touchpad.up(
                                finger,
                                x,
                                y,
                                e.getEventTime(),
                                android.os.Build.VERSION.SDK_INT >= 33
                                        && (e.getFlags() & MotionEvent.FLAG_CANCELED) != 0))
                    return true;
                int i = 0;
                while (i < owners.size() && owners.valueAt(i).finger != finger) ++i;
                if (i < owners.size()) {
                    int id = owners.keyAt(i);
                    if (id == LOOK && lookTapBegan >= 0) {
                        Contact start = owners.valueAt(i);
                        if (e.getEventTime() - lookTapBegan <= 400 && Math.hypot(x - start.x, y - start.y) <= TAP_SLOP_DP)
                            if(video!=null)video.sendGameTap(start.x * density, start.y * density);
                        lookTapBegan = -1;
                    }
                    owners.removeAt(i);
                    if (id >= 3
                            && id < CHILD
                            && mapping(id).keyboard
                            && !(android.os.Build.VERSION.SDK_INT >= 33
                                    && (e.getFlags() & MotionEvent.FLAG_CANCELED) != 0)) {
                        if (video != null && video.desktopControls instanceof SessionControls sc)
                            post(sc::mappedKeyboard);
                        else editor.toast("连接电脑后可打开键盘");
                    }
                    if (id == STICK)
                        stickX = stickY = 0;
                    if(id==STICK)output(id,0,0,0);
                    else if(id!=LOOK)runner.lift(id);
                } else {
                    if(!trackpadActive() && video!=null)video.handleNativeTouch(e);
                }
            }
            invalidate();
            return true;
        }
        @Override
        protected void onDraw(Canvas canvas) {
            if(hiddenByPointer)return;
            canvas.save();
            canvas.scale(density, density);
            for (Control c : controls) {
                if(c.id==folder)continue;
                boolean selected = editing && selectedId == c.id;
                int percent = selected && pinchSize > 0 ? pinchSize : c.size;
                float r = c.radius * percent / c.size, scale = percent / 100f * profile.scale / 100f;
                float x = moved && c == drag ? dragX : c.x, y = moved && c == drag ? dragY : c.y;
                MapConfig b = c.id == STICK ? null : mapping(c.id);
                boolean held =
                        owners.indexOfKey(c.id) >= 0 || runner.active(c.id) || folder == c.id;
                int opacity =
                        editing
                                ? 100
                                : Math.max(
                                        3,
                                        profile.opacity
                                                * (b == null ? 100 : b.alpha)
                                                / (folder == 0 ? 100 : 180));
                int shape = b == null ? 0 : b.shape;
                if (b != null
                        && mouse.mappedIcons
                        && b.steps.size() == 1
                        && b.mode <= KeyRunner.REPEAT
                        && b.steps.get(0).length == 1
                        && b.steps.get(0)[0] < 0
                        && b.steps.get(0)[0] >= -5) {
                    int code = b.steps.get(0)[0];
                    deskIcons.mappedMouse(canvas, x, y, r, code, held, opacity, b.name, b.mode);
                    if (selected) {
                        paint.setStyle(Paint.Style.STROKE);
                        paint.setStrokeWidth(2.5f);
                        paint.setColor(MapEditor.MINT);
                        canvas.drawCircle(x, y, r, paint);
                        paint.setStyle(Paint.Style.FILL);
                    }
                    continue;
                }
                paint.setStyle(Paint.Style.FILL);
                paint.setColor(selected?0xff113d38:held?0xea127859:0x800c0b13);
                fade(opacity);drawShape(canvas,shape,x,y,r);
                paint.setStyle(Paint.Style.STROKE);
                paint.setStrokeWidth(selected?2.5f:held?2:1.2f);
                paint.setColor(selected || held?MapEditor.MINT:0x50ffffff);fade(opacity);
                drawShape(canvas,shape,x,y,r);
                paint.setStyle(Paint.Style.FILL);
                if (b == null) {
                    paint.setColor(0xcfedf4fa);
                    fade(opacity);
                    canvas.drawCircle(
                            x + stickX * 32 * scale, y + stickY * 32 * scale, 17 * scale, paint);
                    paint.setTextSize(10 * scale);
                    paint.setTextAlign(Paint.Align.CENTER);
                    for (int i = 0; i < 4; i++)
                        canvas.drawText(
                                keyName((directions >>> (8 * i)) & 255),
                                x + (i == 1 ? -40 : i == 3 ? 40 : 0) * scale,
                                y + (i == 0 ? -37 : i == 2 ? 43 : 3) * scale,
                                paint);
                    if (!profile.stickName.isEmpty()) {
                        paint.setTextSize(14 * scale);
                        paint.setColor(0xff112237);
                        fade(opacity);
                        if (paint.measureText(profile.stickName) > r * 1.1f)
                            paint.setTextSize(
                                    14 * scale * r * 1.1f / paint.measureText(profile.stickName));
                        float cy = y + stickY * 32 * scale, cx = x + stickX * 32 * scale;
                        paint.setStyle(Paint.Style.STROKE);
                        paint.setStrokeWidth(2 * scale);
                        paint.setColor(Color.BLACK);
                        fade(opacity);
                        canvas.drawText(
                                profile.stickName,
                                cx,
                                cy - (paint.ascent() + paint.descent()) / 2,
                                paint);
                        paint.setStyle(Paint.Style.FILL);
                        paint.setColor(Color.WHITE);
                        fade(opacity);
                        canvas.drawText(
                                profile.stickName,
                                cx,
                                cy - (paint.ascent() + paint.descent()) / 2,
                                paint);
                    }
                } else if (b.keyboard && b.name.isEmpty()) {
                    deskIcons.icon(
                            canvas,
                            DeskIcons.KEYCAP,
                            x,
                            y,
                            1.22f * r,
                            Color.argb(255 * opacity / 100, 255, 255, 255));
                } else {
                    String label = editor.caption(b);
                    paint.setColor(Color.WHITE);
                    fade(opacity);
                    paint.setTextSize(16 * scale);
                    paint.setTextAlign(Paint.Align.CENTER);
                    if (paint.measureText(label) > r * 1.76f)
                        paint.setTextSize(
                                paint.getTextSize() * r * 1.76f / paint.measureText(label));
                    canvas.drawText(
                            label,
                            x,
                            y
                                    - (paint.ascent() + paint.descent()) / 2
                                    - (b.mode == 0 || b.mode == KeyRunner.FOLDER ? 0 : 4 * scale),
                            paint);
                    if (b.mode != 0 && b.mode != KeyRunner.FOLDER) {
                        paint.setTextSize(8 * scale);
                        paint.setColor(0xffb4ffe9);
                        fade(opacity);
                        canvas.drawText(
                                new String[] {"", "锁定", "连发", "宏", "展开"}[b.mode],
                                x,
                                y + 13 * scale,
                                paint);
                    }
                }
            }
            if(folder!=0)drawFolder(canvas);
            Control c = editing ? selectedControl() : null;
            if (c != null) {
                int percent = pinchSize > 0 ? pinchSize : c.size;
                float x = moved && c == drag ? dragX : c.x, y = moved && c == drag ? dragY : c.y;
                float left = Math.max(controlInsets.left / density,
                        Math.min((getWidth() - controlInsets.right) / density - 48, x - 24));
                float radius = c.radius * percent / c.size;
                float top = y - radius - 20;
                if (top < controlInsets.top / density)
                    top = Math.min((getHeight() - controlInsets.bottom) / density - 20, y + radius);
                paint.setColor(Color.BLACK);
                canvas.drawRoundRect(left, top, left + 48, top + 20, 6, 6, paint);
                paint.setColor(0xffffd341);
                paint.setTextAlign(Paint.Align.CENTER);
                paint.setTextSize(13);
                canvas.drawText(
                        percent + "%",
                        left + 24,
                        top + 10 - (paint.ascent() + paint.descent()) / 2,
                        paint);
            }
            canvas.restore();
        }
    }
}
