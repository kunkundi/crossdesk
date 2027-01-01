package cn.crossdesk.mobile;

import android.content.Context;
import android.content.SharedPreferences;
import android.graphics.*;
import android.view.View;
import android.widget.*;

import java.util.Collections;

/** The app owns these preferences. Importing a keyboard scheme never changes the mouse. */
final class MouseStyle {
    boolean show, trackpad, tap, hold, mappedIcons, split, reverse, pinch;
    int shape, scale, speed, holdMs;
    final float density;
    private final SharedPreferences store;
    private final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Path arrow = new Path();

    MouseStyle(Context c) {
        density = c.getResources().getDisplayMetrics().density;
        store = c.getSharedPreferences("mapped_pointer_v2", Context.MODE_PRIVATE);
        arrow.moveTo(0, 0);
        arrow.lineTo(.4f, 18.2f);
        arrow.lineTo(4.9f, 13.9f);
        arrow.lineTo(8.4f, 21.5f);
        arrow.lineTo(11.9f, 19.9f);
        arrow.lineTo(8.4f, 12.5f);
        arrow.lineTo(14.8f, 12.5f);
        arrow.close();
        reload();
    }

    void reload() {
        pinch = store.getBoolean("pinch", false);
        show = store.getBoolean("show", true);
        trackpad = store.getBoolean("trackpad", false);
        tap = store.getBoolean("tap", true);
        hold = store.getBoolean("hold", true);
        mappedIcons = store.getBoolean("round", true);
        split = store.getBoolean("splitMouse", false);
        reverse = store.getBoolean("reverse", false);
        shape = store.getInt("shape", 0);
        scale = store.getInt("scale", 100);
        speed = store.getInt("speed", 110);
        holdMs = store.getInt("hold_ms", 380);
    }

    void toggleMappingIcons() {
        mappedIcons = !mappedIcons;
        store.edit().putBoolean("round", mappedIcons).apply();
    }

    void save() {
        store.edit()
                .putBoolean("pinch", pinch)
                .putBoolean("show", show)
                .putBoolean("trackpad", trackpad)
                .putBoolean("hold", hold)
                .putBoolean("tap", tap)
                .putBoolean("splitMouse", split)
                .putBoolean("reverse", reverse)
                .putInt("scale", scale)
                .putInt("shape", shape)
                .putInt("speed", speed)
                .putInt("hold_ms", holdMs)
                .apply();
    }

    private void color(int c) {
        p.setColor(c);
        p.setStyle(Paint.Style.FILL);
    }

    private void line(int c, float w) {
        color(c);
        p.setStyle(Paint.Style.STROKE);
        p.setStrokeWidth(w);
        p.setStrokeJoin(Paint.Join.ROUND);
    }

    void pointer(Canvas canvas, float x, float y, boolean pressed) {
        int state = canvas.save();
        canvas.translate(x, y);
        float factor = density * scale / 100f;
        canvas.scale(factor, factor);
        if (pressed) {
            color(0x555887ff);
            canvas.drawCircle(0, 0, 13, p);
            line(0xff83caff, 1.1f);
            canvas.drawCircle(0, 0, 13, p);
        }
        if (shape == 2) {
            color(0x98364a64);
            canvas.drawCircle(0, 0, 8, p);
            line(Color.WHITE, 1.7f);
            canvas.drawCircle(0, 0, 8, p);
            color(0xff7eb2ff);
            canvas.drawCircle(0, 0, 2, p);
        } else {
            boolean dark = shape == 1;
            canvas.translate(.5f, 1);
            line(0x49000000, 2.5f);
            canvas.drawPath(arrow, p);
            canvas.translate(-.5f, -1);
            color(dark ? 0xff161b22 : Color.WHITE);
            canvas.drawPath(arrow, p);
            line(dark ? Color.WHITE : 0xff171b23, 1.25f);
            canvas.drawPath(arrow, p);
        }
        canvas.restoreToCount(state);
    }

    private static Switch toggle(MapEditor e, LinearLayout box, String title, boolean on) {
        Switch s = new Switch(e.ctx);
        s.setText(title);
        s.setTextSize(14);
        s.setTextColor(Color.WHITE);
        s.setSwitchPadding(e.dp(10));
        s.setMinHeight(e.dp(41));
        s.setChecked(on);
        s.setTrackTintList(
                new android.content.res.ColorStateList(
                        new int[][] {{android.R.attr.state_checked}, {}},
                        new int[] {0xff249f83, 0xff526476}));
        s.setThumbTintList(android.content.res.ColorStateList.valueOf(0xfff6faff));
        e.add(box, s);
        return s;
    }

    static void dialog(Context c, Runnable updated) {
        MapEditor e = new MapEditor(c, Collections.emptyMap());
        MouseStyle v = new MouseStyle(c);
        MapEditor.Sheet s = e.new Sheet("鼠标样式与触摸板");
        e.title(s.body, "常驻鼠标样式  ·  按键映射的图标单独设置");
        FrameLayout sample = new FrameLayout(c);
        View preview =
                new View(c) {
                    final DeskIcons icons = new DeskIcons();

                    protected void onDraw(Canvas g) {
                        g.drawColor(0xff445366);
                        float w = getWidth(), h = getHeight();
                        g.save();
                        g.clipRect(0, 0, w / 3, h);
                        g.drawColor(0xffd7e0ea);
                        g.restore();
                        for (int i = 0; i < 2; i++)
                            v.pointer(g, w * (.14f + i * .33f), h * .34f, false);
                        if (!v.split) return;
                        float size = Math.min(w * .15f, h * .76f);
                        for (int j = 0; j < 3; j++)
                            icons.auxiliary(g, w * (.57f + .17f * j), h * .5f, size, j, false);
                    }
                };
        sample.addView(preview, -1, -1);
        VirtualMouseBar original =
                new VirtualMouseBar(
                        new MobileUi(c), new RemoteMouseInput((x, y, flag, steps, click) -> {}));
        original.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS);
        FrameLayout.LayoutParams lp =
                new FrameLayout.LayoutParams(
                        e.dp(VirtualMouseBar.WIDTH_DP),
                        e.dp(VirtualMouseBar.HEIGHT_DP),
                        android.view.Gravity.CENTER_VERTICAL | android.view.Gravity.RIGHT);
        lp.rightMargin = e.dp(6);
        sample.addView(original, lp);
        s.body.addView(sample, -1, e.dp(78));
        LinearLayout choices = e.box(false);
        s.body.addView(choices);
        Runnable[] render = new Runnable[1];
        render[0] =
                () -> {
                    choices.removeAllViews();
                    original.setVisibility(v.split ? View.GONE : View.VISIBLE);
                    e.options(
                            choices,
                            new String[] {"分体鼠标", "CrossDesk 原生"},
                            v.split ? 0 : 1,
                            i -> {
                                v.split = i == 0;
                                render[0].run();
                            });
                    e.title(choices, "映射时的指针");
                    e.options(
                            choices,
                            new String[] {"白箭头", "黑箭头", "圆点", "随电脑"},
                            v.shape,
                            i -> {
                                v.shape = i;
                                render[0].run();
                            });
                    preview.invalidate();
                };
        render[0].run();
        Switch show = toggle(e, s.body, "按键映射时显示指针", v.show);
        Switch mode = toggle(e, s.body, "映射时用空白区域作触摸板", v.trackpad);
        e.title(s.body, "单指滑动移动指针，轻点左击，双指轻点右击、上下滑动滚动。键盘展开时空白处临时开启触摸板。");
        e.range(
                s.body,
                "指针大小",
                v.scale,
                60,
                200,
                5,
                "%",
                n -> {
                    v.scale = n;
                    preview.invalidate();
                });
        e.range(s.body, "移动速度", v.speed, 25, 300, 5, "%", n -> v.speed = n);
        Switch pinch = toggle(e, s.body, "映射时双指缩放画面", v.pinch);
        e.title(s.body, "在空白处捏合或张开缩放远程画面。开启触摸板时双指同向滑动仍滚动。");
        Switch tap = toggle(e, s.body, "轻点左击、双指轻点右击", v.tap);
        Switch hold = toggle(e, s.body, "长按左键拖动", v.hold);
        e.range(s.body, "长按时长", v.holdMs, 250, 800, 10, " ms", n -> v.holdMs = n);
        Switch reverse = toggle(e, s.body, "反转触摸板滚动方向", v.reverse);
        e.title(s.body, "常驻鼠标可在工具栏中显示或收起。分体模式可在功能栏设置中单独选择按键。");
        s.ok(
                "保存",
                () -> {
                    v.pinch = pinch.isChecked();
                    v.show = show.isChecked();
                    v.trackpad = mode.isChecked();
                    v.tap = tap.isChecked();
                    v.hold = hold.isChecked();
                    v.reverse = reverse.isChecked();
                    v.save();
                    updated.run();
                });
        s.show();
    }
}
