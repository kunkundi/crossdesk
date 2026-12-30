package cn.crossdesk.mobile;

import android.content.*;
import android.graphics.Color;
import android.text.InputFilter;
import android.widget.*;

import org.json.JSONException;

import java.util.*;

final class RailEditor {
    private final MapEditor e;
    private final RailConfig draft;
    private final String os;
    private final LinearLayout list;

    private static SharedPreferences prefs(Context ctx) {
        return ctx.getSharedPreferences("desk_rail_v4", Context.MODE_PRIVATE);
    }

    static void store(Context ctx, RailConfig config) {
        try {
            prefs(ctx).edit().putString("config", config.encode()).apply();
        } catch (JSONException ex) {
            throw new IllegalArgumentException(ex);
        }
    }

    static RailConfig load(Context ctx) {
        return RailConfig.read(prefs(ctx).getString("config", null));
    }

    private Switch toggle(LinearLayout parent, String name, boolean on) {
        Switch v = new Switch(e.ctx);
        v.setText(name);
        v.setTextColor(Color.WHITE);
        v.setTextSize(14);
        v.setMinHeight(e.dp(42));
        v.setChecked(on);
        e.add(parent, v);
        return v;
    }

    RailEditor(Context ctx, String platform, boolean visible, Runnable saved) {
        this(ctx, platform, visible, null, -1, saved);
    }

    RailEditor(
            Context ctx,
            String platform,
            boolean visible,
            Boolean currentLeft,
            int currentPct,
            Runnable saved) {
        e = new MapEditor(ctx, Collections.emptyMap());
        draft = load(ctx);
        os = platform.equals("macos") || platform.equals("linux") ? platform : "windows";
        MapEditor.Sheet sheet = e.new Sheet("功能栏设置");
        toggle(sheet.body, "点悬浮键时同时展开完整工具栏", draft.direct)
                .setOnCheckedChangeListener((v, b) -> draft.direct = b);
        e.title(sheet.body, "关闭后先显示右栏。拖动悬浮键可移动，只有在右栏上滑动才切换显示器。");
        LinearLayout menu = e.box(false), face = e.box(false), side = e.box(false);
        e.title(sheet.body, "完整工具栏位置  ·  右侧快捷栏保持在右边");
        sheet.body.addView(menu);
        e.title(sheet.body, "悬浮按钮样式");
        sheet.body.addView(face);
        e.title(sheet.body, "悬浮按钮位置  ·  0% 在顶部，100% 在底部");
        sheet.body.addView(side);
        boolean[] left = {currentLeft != null ? currentLeft : draft.orbLeft}, moved = {false};
        int[] pct = {currentPct >= 0 ? currentPct : draft.orbPercent >= 0 ? draft.orbPercent : 5};
        Runnable[] fill = new Runnable[1];
        fill[0] =
                () -> {
                    menu.removeAllViews();
                    face.removeAllViews();
                    side.removeAllViews();
                    e.options(
                            menu,
                            new String[] {"左侧", "右侧"},
                            draft.menuRight ? 1 : 0,
                            i -> {
                                draft.menuRight = i == 1;
                                fill[0].run();
                            });
                    e.options(
                            face,
                            new String[] {"双开关图标", "CrossDesk 原生"},
                            draft.nativeOrb ? 1 : 0,
                            i -> {
                                draft.nativeOrb = i == 1;
                                fill[0].run();
                            });
                    e.options(
                            side,
                            new String[] {"靠左", "靠右"},
                            left[0] ? 0 : 1,
                            i -> {
                                left[0] = i == 0;
                                moved[0] = true;
                                fill[0].run();
                            });
                };
        fill[0].run();
        e.range(
                sheet.body,
                "距顶部",
                pct[0],
                0,
                100,
                1,
                "%",
                v -> {
                    pct[0] = v;
                    moved[0] = true;
                });
        toggle(sheet.body, "系统返回手势退出远程", draft.backExit)
                .setOnCheckedChangeListener((v, b) -> draft.backExit = b);
        e.title(sheet.body, "开启后允许从左右边缘内滑。先收起菜单或键盘，再返回时确认断开。实体返回键同样生效。");
        boolean split = new MouseStyle(ctx).split;
        e.title(sheet.body, split ? "分体鼠标常驻按键" : "常驻鼠标  ·  CrossDesk 原生横条");
        boolean[] changed = {false};
        int previous = draft.mouse;
        if (!split) {
            toggle(sheet.body, "显示常驻鼠标", visible)
                    .setOnCheckedChangeListener(
                            (v, b) -> {
                                changed[0] = true;
                                draft.mouse = b ? (previous == 0 ? 15 : previous) : 0;
                            });
        }
        if (!visible) draft.mouse = 0;
        String[] labels = {"左键", "右键", "中键", "滚轮"};
        for (int i = 0; split && i < 4; i += 2) {
            LinearLayout line = e.box(true);
            sheet.body.addView(line);
            for (int j = i; j < i + 2; j++) {
                int bit = 1 << j;
                toggle(line, labels[j], (draft.mouse & bit) != 0)
                        .setOnCheckedChangeListener(
                                (v, b) -> {
                                    changed[0] = true;
                                    if (b) draft.mouse |= bit;
                                    else draft.mouse &= ~bit;
                                });
            }
        }
        e.title(sheet.body, "右侧快捷键  ·  点击自定义键修改，箭头排序，× 移除。条目较多时点右栏底部翻页。");
        list = e.box(false);
        sheet.body.addView(list);
        render();
        LinearLayout buttons = e.box(true);
        sheet.body.addView(buttons);
        e.add(
                buttons,
                e.chip(
                        "添加系统项",
                        false,
                        () -> {
                            if (!room()) return;
                            ArrayList<String> names = new ArrayList<>();
                            for (int i = 1; i < 4; i++)
                                if (!draft.contains(i)) names.add(RailConfig.TITLES[i]);
                            if (names.isEmpty()) {
                                e.toast("系统项已全部显示");
                                return;
                            }
                            new android.app.AlertDialog.Builder(ctx)
                                    .setTitle("添加系统项")
                                    .setItems(
                                            names.toArray(new String[0]),
                                            (d, i) -> {
                                                draft.items.add(
                                                        new RailConfig.Item(
                                                                Arrays.asList(RailConfig.TITLES)
                                                                        .indexOf(names.get(i))));
                                                render();
                                            })
                                    .show();
                        }));
        e.add(
                buttons,
                e.chip(
                        "恢复默认顺序",
                        false,
                        () -> {
                            ArrayList<RailConfig.Item> copy = new ArrayList<>(draft.items);
                            int n = 0;
                            for (RailConfig.Item a : copy) if (a.kind == 4) n++;
                            if (n + 4 > RailConfig.MAX) {
                                e.toast("请先腾出系统项的位置");
                                return;
                            }
                            draft.defaults();
                            for (RailConfig.Item a : copy) if (a.kind == 4) draft.items.add(a);
                            render();
                        }));
        e.add(
                sheet.footer,
                e.chip(
                        "＋ 快捷键",
                        false,
                        () -> {
                            if (room()) edit(-1);
                        }));
        sheet.ok(
                "保存",
                () -> {
                    if (moved[0]) draft.setPlacement(left[0], pct[0]);
                    if (changed[0]) draft.mouseRevision++;
                    else draft.mouse = previous;
                    try {
                        prefs(ctx).edit().putString("config", draft.encode()).apply();
                        saved.run();
                    } catch (JSONException ex) {
                        e.toast("保存失败");
                    }
                });
        sheet.show();
    }

    private boolean room() {
        if (draft.items.size() < RailConfig.MAX) return true;
        e.toast("右栏最多 20 项");
        return false;
    }

    private String label(RailConfig.Item it) {
        StringBuilder out = new StringBuilder();
        for (int k : it.mods) out.append(RemoteShortcuts.modifierName(k, os)).append("+");
        return out.append(RemoteShortcuts.keyName(it.key, os)).toString();
    }

    private void render() {
        list.removeAllViews();
        for (int i = 0; i < draft.items.size(); i++) {
            final int index = i;
            RailConfig.Item item = draft.items.get(i);
            LinearLayout row = e.box(true);
            list.addView(row);
            String name = item.title;
            if (item.kind == 4 && !name.equals(label(item))) name += "  ·  " + label(item);
            TextView v =
                    e.chip(
                            name,
                            false,
                            () -> {
                                if (item.kind == 4) edit(index);
                                else e.toast("内置功能，使用箭头排序");
                            });
            v.setTextSize(13);
            e.add(row, v);
            button(
                    row,
                    "↑",
                    i > 0,
                    () -> {
                        Collections.swap(draft.items, index, index - 1);
                        render();
                    });
            button(
                    row,
                    "↓",
                    i + 1 < draft.items.size(),
                    () -> {
                        Collections.swap(draft.items, index, index + 1);
                        render();
                    });
            button(
                    row,
                    "×",
                    item.kind != 0,
                    () -> {
                        draft.items.remove(index);
                        render();
                    });
        }
    }

    private void button(LinearLayout row, String title, boolean active, Runnable tap) {
        TextView v = e.chip(title, false, tap);
        v.setEnabled(active);
        v.setAlpha(active ? 1f : .2f);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(e.dp(40), -2);
        lp.leftMargin = e.dp(3);
        row.addView(v, lp);
    }

    private void edit(int index) {
        RailConfig.Item old = index < 0 ? null : draft.items.get(index);
        MapEditor.Sheet sheet = e.new Sheet(old == null ? "添加快捷键" : "修改快捷键");
        EditText name = new EditText(e.ctx);
        name.setTextColor(Color.WHITE);
        name.setHintTextColor(MapEditor.MUTED);
        name.setSingleLine();
        name.setFilters(new InputFilter[] {new InputFilter.LengthFilter(16)});
        name.setHint("名称（留空显示组合键）");
        if (old != null && !old.title.equals(label(old))) name.setText(old.title);
        e.add(sheet.body, name);
        LinearLayout row = e.box(true);
        sheet.body.addView(row);
        Set<Integer> mods = new LinkedHashSet<>();
        if (old != null) for (int mod : old.mods) mods.add(mod);
        for (int mod : RemoteShortcuts.MODIFIERS) {
            TextView chip =
                    e.chip(RemoteShortcuts.modifierName(mod, os), mods.contains(mod), () -> {});
            chip.setOnClickListener(
                    v -> {
                        if (!mods.remove(mod)) mods.add(mod);
                        chip.setBackground(
                                MapEditor.bg(
                                        mods.contains(mod) ? MapEditor.MINT : MapEditor.CARD,
                                        e.dp(9)));
                        chip.setTextColor(mods.contains(mod) ? MapEditor.INK : Color.WHITE);
                    });
            e.add(row, chip);
        }
        e.title(sheet.body, "选择修饰键，再选择一个主键");
        List<Integer> keys = RemoteShortcuts.keys();
        int[] key = {old == null ? 0 : old.key};
        TextView[] last = {null};
        for (int i = 0; i < keys.size(); i++) {
            if (i % 5 == 0) {
                row = e.box(true);
                sheet.body.addView(row);
            }
            int code = keys.get(i);
            TextView chip = e.chip(RemoteShortcuts.keyName(code, os), code == key[0], () -> {});
            if (code == key[0]) last[0] = chip;
            if (chip.getText().length() > 4) chip.setTextSize(11);
            chip.setOnClickListener(
                    v -> {
                        if (last[0] != null) {
                            last[0].setTextColor(Color.WHITE);
                            last[0].setBackground(MapEditor.bg(MapEditor.CARD, e.dp(9)));
                        }
                        chip.setTextColor(MapEditor.INK);
                        chip.setBackground(MapEditor.bg(MapEditor.MINT, e.dp(9)));
                        last[0] = chip;
                        key[0] = code;
                    });
            e.add(row, chip);
        }
        e.add(
                sheet.footer,
                e.chip(
                        "确定",
                        true,
                        () -> {
                            int[] arr =
                                    RemoteShortcuts.normalize(
                                            mods.stream().mapToInt(n -> n).toArray());
                            if (!RailConfig.valid(key[0], arr)) {
                                e.toast(key[0] == 0 ? "请选择主键" : "请使用系统安全选项");
                                return;
                            }
                            String title = name.getText().toString().trim();
                            if (title.isEmpty())
                                title = label(new RailConfig.Item("", key[0], arr));
                            if (title.length() > 16) {
                                e.toast("请填写较短的快捷键名称");
                                return;
                            }
                            RailConfig.Item it = new RailConfig.Item(title, key[0], arr);
                            if (index < 0) draft.items.add(it);
                            else draft.items.set(index, it);
                            sheet.dialog.dismiss();
                            render();
                        }));
        sheet.show();
    }
}
