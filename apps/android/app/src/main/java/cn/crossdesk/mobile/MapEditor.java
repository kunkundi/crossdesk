package cn.crossdesk.mobile;

import android.app.AlertDialog;
import android.content.Context;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.text.InputFilter;
import android.view.Gravity;
import android.view.View;
import android.widget.*;

import java.util.*;
import java.util.function.*;

/** Touch-first editor. Drafts are isolated until the user explicitly saves. */
final class MapEditor {
    final Context ctx;
    final Map<Integer, String> keys;
    static final int MINT = 0xff77e5c3,
            INK = 0xff111d26,
            MUTED = 0xffadbdc8,
            PANEL = 0xff1b2835,
            CARD = 0xff2b3c4d;

    MapEditor(Context c, Map<Integer, String> keys) {
        ctx = c;
        this.keys = keys;
    }

    int dp(float d) {
        return Math.round(d * ctx.getResources().getDisplayMetrics().density);
    }

    LinearLayout box(boolean horizontal) {
        LinearLayout row = new LinearLayout(ctx);
        row.setOrientation(horizontal ? LinearLayout.HORIZONTAL : LinearLayout.VERTICAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        return row;
    }

    static GradientDrawable bg(int color, float radius) {
        GradientDrawable d = new GradientDrawable();
        d.setCornerRadius(radius);
        d.setColor(color);
        return d;
    }

    TextView text(String s, int size, int color) {
        TextView v = new TextView(ctx);
        v.setText(s);
        v.setTextSize(size);
        v.setTextColor(color);
        v.setGravity(Gravity.CENTER_VERTICAL);
        v.setPadding(dp(5), dp(6), dp(5), dp(6));
        return v;
    }

    TextView chip(String s, boolean on, Runnable click) {
        TextView v = text(s, 14, on ? INK : Color.WHITE);
        v.setGravity(Gravity.CENTER);
        v.setBackground(bg(on ? MINT : CARD, dp(9)));
        v.setOnClickListener(x -> click.run());
        v.setMinHeight(dp(43));
        v.setSingleLine();
        v.setEllipsize(android.text.TextUtils.TruncateAt.END);
        return v;
    }

    void add(LinearLayout row, View v) {
        boolean line = row.getOrientation() == LinearLayout.HORIZONTAL;
        LinearLayout.LayoutParams p =
                new LinearLayout.LayoutParams(line ? 0 : -1, -2, line ? 1 : 0);
        p.setMargins(dp(3), dp(3), dp(3), dp(3));
        row.addView(v, p);
    }

    void title(LinearLayout row, String s) {
        row.addView(text(s, 13, MUTED));
    }

    void range(
            LinearLayout row,
            String label,
            int start,
            int min,
            int max,
            int step,
            String unit,
            IntConsumer set) {
        LinearLayout line = box(true);
        TextView t = text(label + "  " + start + unit, 13, Color.WHITE);
        line.addView(t, new LinearLayout.LayoutParams(dp(139), dp(42)));
        SeekBar bar = new SeekBar(ctx);
        bar.setMax((max - min) / step);
        bar.setProgress((start - min) / step);
        bar.setProgressTintList(android.content.res.ColorStateList.valueOf(MINT));
        bar.setThumbTintList(android.content.res.ColorStateList.valueOf(MINT));
        bar.setOnSeekBarChangeListener(
                new SeekBar.OnSeekBarChangeListener() {
                    public void onProgressChanged(SeekBar b, int p, boolean user) {
                        int v = min + p * step;
                        t.setText(label + "  " + v + unit);
                        set.accept(v);
                    }

                    public void onStartTrackingTouch(SeekBar b) {}

                    public void onStopTrackingTouch(SeekBar b) {}
                });
        add(line, bar);
        row.addView(line);
    }

    void options(LinearLayout row, String[] values, int selected, IntConsumer callback) {
        LinearLayout line = box(true);
        for (int i = 0; i < values.length; i++) {
            final int j = i;
            add(line, chip(values[i], i == selected, () -> callback.accept(j)));
        }
        row.addView(line);
    }

    final class Sheet {
        final AlertDialog dialog;
        final LinearLayout body = box(false), footer = box(true);
        final ScrollView scroll = new ScrollView(ctx);

        Sheet(String heading) {
            LinearLayout root = box(false);
            root.setPadding(dp(10), dp(4), dp(10), dp(6));
            root.setBackgroundColor(PANEL);
            TextView title = text(heading, 17, Color.WHITE);
            title.setTypeface(Typeface.DEFAULT_BOLD);
            root.addView(title);
            scroll.addView(body);
            root.addView(scroll, new LinearLayout.LayoutParams(-1, -2, 1));
            root.addView(footer);
            dialog = new AlertDialog.Builder(ctx).setView(root).create();
            add(footer, chip("取消", false, dialog::dismiss));
        }

        void ok(String label, Runnable action) {
            add(
                    footer,
                    chip(
                            label,
                            true,
                            () -> {
                                dialog.dismiss();
                                action.run();
                            }));
        }

        void show() {
            dialog.show();
            android.view.Window w = dialog.getWindow();
            if (w != null) {
                w.setBackgroundDrawable(
                        new android.graphics.drawable.ColorDrawable(Color.TRANSPARENT));
                w.setSoftInputMode(
                        android.view.WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE);
                w.setLayout(
                        Math.min(
                                dp(530),
                                ctx.getResources().getDisplayMetrics().widthPixels - dp(12)),
                        -2);
            }
        }
    }

    String label(int[] chord) {
        StringJoiner out = new StringJoiner("+");
        for (int code : chord) out.add(keys.getOrDefault(code, "?"));
        return out.toString();
    }

    String caption(MapConfig b) {
        if (!b.name.isEmpty()) return b.name;
        if (b.mode == KeyRunner.FOLDER) return "功能夹";
        if (b.mode == KeyRunner.SEQUENCE) return "宏 " + b.steps.size();
        return label(b.steps.get(0));
    }

    void toast(String msg) {
        Toast.makeText(ctx, msg, Toast.LENGTH_SHORT).show();
    }

    void pick(int[] initial, Consumer<int[]> result) {
        Sheet sheet = new Sheet("选择按键   ·   按顺序点选组合键");
        List<Integer> chosen = new ArrayList<>();
        for (int code : initial) chosen.add(code);
        LinearLayout top = box(true);
        TextView summary = text("", 16, MINT);
        add(top, summary);
        LinearLayout grid = box(false);
        int[] page = {0};
        Runnable[] redraw = new Runnable[1];
        top.addView(
                chip(
                        "  清空  ",
                        false,
                        () -> {
                            chosen.clear();
                            redraw[0].run();
                        }));
        sheet.body.addView(top);
        sheet.body.addView(grid);
        String[] groups = {"常用", "字母", "数字", "功能", "其他"};
        int[][] lists = {
            {
                -1, -2, -3, -4, -5, 17, 16, 18, 91, 32, 27, 9, 13, 8, 46, 37, 38, 40, 39, 87, 65,
                83, 68, 69, 82
            },
            java.util.stream.IntStream.rangeClosed(65, 90).toArray(),
            {
                49, 50, 51, 52, 53, 54, 55, 56, 57, 48, 103, 104, 105, 111, 106, 100, 101, 102, 109,
                107, 97, 98, 99, 96, 110, 144
            },
            java.util.stream.IntStream.rangeClosed(112, 135).toArray(),
            {
                192, 189, 187, 219, 221, 220, 186, 222, 188, 190, 191, 20, 36, 35, 45, 33, 34, 19,
                44, 93, 145
            }
        };
        redraw[0] =
                () -> {
                    summary.setText(
                            chosen.isEmpty()
                                    ? "最多同时按 6 键"
                                    : label(chosen.stream().mapToInt(i -> i).toArray()));
                    grid.removeAllViews();
                    options(
                            grid,
                            groups,
                            page[0],
                            i -> {
                                page[0] = i;
                                redraw[0].run();
                            });
                    int[] group = lists[page[0]];
                    for (int i = 0; i < group.length; i += 5) {
                        LinearLayout line = box(true);
                        for (int j = i; j < i + 5; j++) {
                            if (j >= group.length) {
                                add(line, new View(ctx));
                                continue;
                            }
                            int k = group[j];
                            String t = keys.get(k);
                            TextView key =
                                    chip(
                                            t,
                                            chosen.contains(k),
                                            () -> {
                                                if (!chosen.remove(Integer.valueOf(k))) {
                                                    if (chosen.size() >= 6) {
                                                        toast("最多同时按 6 键");
                                                        return;
                                                    }
                                                    chosen.add(k);
                                                }
                                                redraw[0].run();
                                            });
                            if (t.length() > 4) key.setTextSize(11);
                            add(line, key);
                        }
                        grid.addView(line);
                    }
                };
        redraw[0].run();
        add(
                sheet.footer,
                chip(
                        "确定",
                        true,
                        () -> {
                            if (chosen.isEmpty()) {
                                toast("请选择按键");
                                return;
                            }
                            sheet.dialog.dismiss();
                            result.accept(chosen.stream().mapToInt(i -> i).toArray());
                        }));
        sheet.show();
    }

    void settings(MapConfig.Profile profile, Runnable save) {
        Sheet s = new Sheet("方案设置");
        int[] v = {profile.opacity, profile.look, profile.wheel, profile.scale};
        range(s.body, "整体大小", v[3], 50, 200, 1, "%", n -> v[3] = n);
        title(s.body, "按当前方案的单键大小等比调整，100% 还原。按键触摸范围同步变化。");
        range(s.body, "整体不透明度", v[0], 5, 100, 1, "%", n -> v[0] = n);
        range(s.body, "转向灵敏度", v[1], 10, 300, 1, "%", n -> v[1] = n);
        range(s.body, "滚轮步数", v[2], 1, 6, 1, " 格", n -> v[2] = n);
        Switch hide = new Switch(ctx), block = new Switch(ctx);
        hide.setText("电脑显示光标时隐藏映射键");
        hide.setChecked(profile.autoHide);
        block.setText("电脑隐藏光标时忽略空白处轻点");
        block.setChecked(profile.blockTap);
        for (Switch toggle : new Switch[] {hide, block}) {
            toggle.setMinHeight(dp(42));
            toggle.setTextColor(Color.WHITE);
            toggle.setTextSize(14);
            add(s.body, toggle);
        }
        title(s.body, "光标选项仅在远程会话生效，依赖电脑端回传光标状态。");
        title(s.body, "空白处滑动可以转动视角。启用按键内滑动后，按住该键也能转向。");
        s.ok(
                "保存",
                () -> {
                    profile.autoHide = hide.isChecked();
                    profile.blockTap = block.isChecked();
                    profile.scale = v[3];
                    profile.opacity = v[0];
                    profile.look = v[1];
                    profile.wheel = v[2];
                    save.run();
                });
        s.show();
    }

    void rename(String current, Consumer<String> changed) {
        Sheet sheet = new Sheet("重命名");
        EditText name = new EditText(ctx);
        name.setSingleLine();
        name.setText(current);
        name.setTextColor(Color.WHITE);
        name.setHintTextColor(MUTED);
        name.setHint("留空恢复原图标或键名");
        name.setFilters(new InputFilter[] {new InputFilter.LengthFilter(16)});
        name.selectAll();
        add(sheet.body, name);
        sheet.ok("保存", () -> changed.accept(name.getText().toString().trim()));
        sheet.show();
    }

    void modify(MapConfig draft, int size, BiConsumer<MapConfig, Integer> save, Runnable delete) {
        Sheet s = new Sheet(delete == null ? "添加映射" : "编辑映射");
        EditText input = new EditText(ctx);
        input.setSingleLine();
        input.setHint("重命名按键（留空使用原图标或键名）");
        input.setText(draft.name);
        input.setFilters(new InputFilter[] {new InputFilter.LengthFilter(16)});
        input.setTextSize(15);
        input.setTextColor(Color.WHITE);
        input.setHintTextColor(MUTED);
        input.setBackground(bg(INK, dp(8)));
        input.setPadding(dp(12), dp(9), dp(12), dp(9));
        add(s.body, input);
        LinearLayout dynamic = box(false);
        s.body.addView(dynamic);
        int[] percent = {size};
        Runnable[] redraw = new Runnable[1];
        redraw[0] =
                () -> {
                    dynamic.removeAllViews();
                    options(
                            dynamic,
                            MapConfig.MODES,
                            draft.mode,
                            i -> {
                                if (i < 3 && draft.steps.size() > 1) {
                                    new AlertDialog.Builder(ctx)
                                            .setMessage("切换后只保留第一组按键，继续吗？")
                                            .setPositiveButton(
                                                    "继续",
                                                    (d, w) -> {
                                                        draft.steps
                                                                .subList(1, draft.steps.size())
                                                                .clear();
                                                        draft.mode = i;
                                                        redraw[0].run();
                                                    })
                                            .setNegativeButton("取消", null)
                                            .show();
                                    return;
                                }
                                draft.mode = i;
                                redraw[0].run();
                            });
                    String[] notes = {
                        "按下生效，松手释放。点下方键位可重新组合。",
                        "点一次持续按住，再点一次松开。",
                        "按住循环触发，松手停止。",
                        "按顺序执行一次，再次点击可以中止。",
                        "点击展开，按住子键触发。点击空白处收起。"
                    };
                    title(dynamic, notes[draft.mode]);
                    if (draft.mode == KeyRunner.FOLDER) {
                        title(dynamic, "展开后拖动 × 调整弹出位置，点 × 收起。");
                        add(
                                dynamic,
                                chip(
                                        draft.popupX < 0 ? "位置 · 跟随功能夹" : "位置 · 已自定义，点此恢复跟随",
                                        false,
                                        () -> {
                                            draft.popupX = draft.popupY = -1;
                                            redraw[0].run();
                                        }));
                    }
                    draft.syncNames();
                    boolean folder = draft.mode == KeyRunner.FOLDER;
                    for (int i = 0; i < draft.steps.size(); i++) {
                        int index = i;
                        int[] codes = draft.steps.get(i);
                        LinearLayout line = box(true);
                        add(
                                line,
                                chip(
                                        (draft.mode >= 3 ? (index + 1) + "   " : "")
                                                + label(codes)
                                                + "    ▾",
                                        false,
                                        () ->
                                                pick(
                                                        codes,
                                                        arr -> {
                                                            draft.steps.set(index, arr);
                                                            redraw[0].run();
                                                        })));
                        if (folder)
                            line.addView(
                                    chip(
                                            draft.alias(i).isEmpty()
                                                    ? " 重命名 "
                                                    : " " + draft.alias(i) + " ",
                                            false,
                                            () ->
                                                    rename(
                                                            draft.alias(index),
                                                            name -> {
                                                                draft.aliases.set(index, name);
                                                                redraw[0].run();
                                                            })),
                                    new LinearLayout.LayoutParams(dp(85), -2));
                        if (draft.steps.size() > 1) {
                            if (i > 0)
                                line.addView(
                                        chip(
                                                "  ↑  ",
                                                false,
                                                () -> {
                                                    Collections.swap(draft.steps, index, index - 1);
                                                    Collections.swap(
                                                            draft.aliases, index, index - 1);
                                                    redraw[0].run();
                                                }));
                            line.addView(
                                    chip(
                                            "  ×  ",
                                            false,
                                            () -> {
                                                draft.steps.remove(index);
                                                draft.aliases.remove(index);
                                                redraw[0].run();
                                            }));
                        }
                        dynamic.addView(line);
                    }
                    if (draft.mode >= 3 && draft.steps.size() < (folder ? 12 : 24))
                        add(
                                dynamic,
                                chip(
                                        folder ? "＋ 添加子键" : "＋ 添加步骤",
                                        false,
                                        () ->
                                                pick(
                                                        new int[0],
                                                        arr -> {
                                                            draft.steps.add(arr);
                                                            redraw[0].run();
                                                        })));
                    if (draft.mode == 2 || draft.mode == 3) {
                        range(
                                dynamic,
                                "按下时长",
                                draft.duration,
                                30,
                                2000,
                                10,
                                " ms",
                                n -> draft.duration = n);
                        range(
                                dynamic,
                                "间隔",
                                draft.interval,
                                30,
                                3000,
                                10,
                                " ms",
                                n -> draft.interval = n);
                    }
                    if (!folder) {
                        Switch drag = new Switch(ctx);
                        drag.setText("按住滑动控制鼠标");
                        drag.setTextColor(Color.WHITE);
                        drag.setChecked(draft.drag);
                        drag.setMinHeight(dp(44));
                        drag.setOnCheckedChangeListener(
                                (b, on) -> {
                                    draft.drag = on;
                                    redraw[0].run();
                                });
                        add(dynamic, drag);
                        if (draft.drag)
                            range(
                                    dynamic,
                                    "按键灵敏度",
                                    draft.sensitivity,
                                    10,
                                    300,
                                    1,
                                    "%",
                                    n -> draft.sensitivity = n);
                    }
                    options(
                            dynamic,
                            MapConfig.SHAPES,
                            draft.shape,
                            i -> {
                                draft.shape = i;
                                redraw[0].run();
                            });
                    range(dynamic, "大小", percent[0], 50, 300, 1, "%", n -> percent[0] = n);
                    range(dynamic, "不透明度", draft.alpha, 5, 100, 1, "%", n -> draft.alpha = n);
                };
        redraw[0].run();
        if (delete != null) {
            TextView del =
                    chip(
                            "删除",
                            false,
                            () ->
                                    new AlertDialog.Builder(ctx)
                                            .setMessage("删除这个按键？")
                                            .setNegativeButton("取消", null)
                                            .setPositiveButton(
                                                    "删除",
                                                    (d, i) -> {
                                                        s.dialog.dismiss();
                                                        delete.run();
                                                    })
                                            .show());
            del.setTextColor(0xffffa7a4);
            add(s.footer, del);
        }
        add(
                s.footer,
                chip(
                        "保存",
                        true,
                        () -> {
                            if (draft.mode == KeyRunner.LOCK
                                    && draft.steps.get(0)[draft.steps.get(0).length - 1] < -3) {
                                toast("滚轮请使用按住或连发");
                                return;
                            }
                            draft.name = input.getText().toString().trim();
                            s.dialog.dismiss();
                            save.accept(draft, percent[0]);
                        }));
        s.show();
    }
}
