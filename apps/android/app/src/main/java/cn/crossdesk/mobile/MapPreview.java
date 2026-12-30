package cn.crossdesk.mobile;

import android.app.Activity;
import android.graphics.*;
import android.os.Bundle;
import android.view.*;
import android.widget.*;

import java.util.*;

/** Standalone local preview. No RTC session, remote video or network input. */
public final class MapPreview extends Activity {
    private GamePadView pad;
    private FrameLayout area;
    private DeskRail preview, deck;
    private View demo;
    private final RemoteViewport viewport = new RemoteViewport();

    void zoom(float factor, float x, float y, float dx, float dy) {
        int w = area.getWidth(), h = area.getHeight();
        if (!viewport.isFittedTo(w, h)) viewport.fit(w, h, w, h);
        viewport.zoomBy(factor, x, y, dx, dy);
        demo.setScaleX(viewport.scale());
        demo.setScaleY(viewport.scale());
        demo.setTranslationX(viewport.offsetX());
        demo.setTranslationY(viewport.offsetY());
        status.setText("画面缩放  " + Math.round(viewport.scale() * 100) + "%");
    }

    private VirtualMouseBar original;

    void updateDeck() {
        if (original != null) {
            original.cancelInput();
            area.removeView(original);
            original = null;
        }
        MouseStyle mouse = new MouseStyle(this);
        if (deck != null) {
            deck.cancelPresses();
            area.removeView(deck);
            deck = null;
        }
        RailConfig config = RailEditor.load(this);
        if (config.mouseRevision != 0 && config.mouse != 0 && !pad.isEditing() && preview == null) {
            if (mouse.split) {
                deck = new DeskRail(this, false, listener(), false, config);
                area.addView(deck, -1, -1);
            } else {
                RemoteMouseInput input =
                        new RemoteMouseInput(
                                (x, y, flag, wheel, click) -> {
                                    if (flag == 7) listener().wheel(wheel);
                                    if (flag > 0 && flag <= 6)
                                        listener().mouse(1 << ((flag - 1) / 2), flag % 2 == 1);
                                });
                input.relativeMotion = pad::previewDrag;
                input.viewportWidth = Math.max(1, area.getWidth());
                input.viewportHeight = Math.max(1, area.getHeight());
                original = new VirtualMouseBar(new MobileUi(this), input);
                FrameLayout.LayoutParams lp =
                        new FrameLayout.LayoutParams(
                                dp(VirtualMouseBar.WIDTH_DP),
                                dp(VirtualMouseBar.HEIGHT_DP),
                                Gravity.BOTTOM | Gravity.RIGHT);
                lp.setMargins(dp(8), dp(8), dp(8), dp(8));
                area.addView(original, lp);
                original.dragHandle.setOnTouchListener(
                        new View.OnTouchListener() {
                            float x, y;

                            public boolean onTouch(View v, MotionEvent event) {
                                if (event.getActionMasked() == MotionEvent.ACTION_DOWN) {
                                    x = event.getRawX() - original.getX();
                                    y = event.getRawY() - original.getY();
                                } else if (event.getActionMasked() == MotionEvent.ACTION_MOVE) {
                                    original.setX(
                                            Math.max(
                                                    0,
                                                    Math.min(
                                                            area.getWidth() - original.getWidth(),
                                                            event.getRawX() - x)));
                                    original.setY(
                                            Math.max(
                                                    0,
                                                    Math.min(
                                                            area.getHeight() - original.getHeight(),
                                                            event.getRawY() - y)));
                                }
                                return true;
                            }
                        });
            }
        }
    }

    private int screen;

    private void closePreview() {
        if (preview == null) return;
        preview.cancelPresses();
        area.removeView(preview);
        preview = null;
        status.setText(pad.isEditing() ? "点 + 添加按键，点设置添加预设" : "本地试按  ·  不会发送到电脑");
    }

    private void previewRail() {
        if (preview != null) {
            closePreview();
            return;
        }
        pad.pauseForMenu();
        if (deck != null) deck.cancelPresses();
        if (original != null) original.cancelInput();
        preview = new DeskRail(this, false, listener(), true, RailEditor.load(this));
        area.addView(preview, -1, -1);
        status.setText("在右栏上滑动  ·  模拟切屏");
    }

    private DeskRail.Listener listener() {
        return new DeskRail.Listener() {
            public void action(RailConfig.Item item) {
                closePreview();
                if (item.kind == 0) {
                    settings();
                    return;
                }
                status.setText("本地演示  ·  " + item.title);
            }

            public void dismiss() {
                closePreview();
            }

            public void switchScreen(int direction) {
                preview.cancelPresses();
                screen = ScreenCycle.next(Arrays.asList(0, 1, 2), screen, direction);
                status.setText("模拟显示器  " + (screen + 1) + " / 3");
            }

            public void mouse(int bit, boolean down) {
                status.setText(
                        "试按  ·  "
                                + (bit == 1 ? "左键" : bit == 2 ? "右键" : "中键")
                                + (down ? "按下" : "松开"));
            }

            public void wheel(int count) {
                status.setText("试按  ·  滚轮" + (count > 0 ? "↑" : "↓") + " × " + Math.abs(count));
            }

            public void drag(float dx, float dy) {
                pad.previewDrag(dx, dy);
            }
        };
    }

    private void settings() {
        closePreview();
        new RailEditor(this, "windows", deck != null || original != null, this::updateDeck);
    }

    @Override
    public void onBackPressed() {
        if (preview != null) closePreview();
        else super.onBackPressed();
    }

    private TextView status, edit;
    private final Map<Integer, String> held = new LinkedHashMap<>();
    private String stick = "";
    private int count;

    private int dp(int v) {
        return Math.round(getResources().getDisplayMetrics().density * v);
    }

    private TextView action(String label, Runnable tap) {
        TextView v = new TextView(this);
        v.setText(label);
        v.setTextSize(14);
        v.setGravity(Gravity.CENTER);
        v.setTextColor(MapEditor.MINT);
        v.setPadding(dp(7), 0, dp(7), 0);
        v.setOnClickListener(x -> tap.run());
        return v;
    }

    @Override
    public void onCreate(Bundle state) {
        super.onCreate(state);
        getWindow().getDecorView().setSystemUiVisibility(0);
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(MapEditor.INK);
        root.setOnApplyWindowInsetsListener(
                (view, insets) -> {
                    view.setPadding(
                            insets.getSystemWindowInsetLeft(),
                            insets.getSystemWindowInsetTop(),
                            insets.getSystemWindowInsetRight(),
                            insets.getSystemWindowInsetBottom());
                    return insets;
                });
        LinearLayout bar = new LinearLayout(this);
        bar.setGravity(Gravity.CENTER_VERTICAL);
        bar.setBackgroundColor(MapEditor.PANEL);
        bar.addView(action("‹ 返回", this::finish), -2, -1);
        status = new TextView(this);
        status.setGravity(Gravity.CENTER);
        status.setTextColor(Color.WHITE);
        status.setMaxLines(2);
        status.setTextSize(13);
        status.setText("本地试按  ·  不会发送到电脑");
        bar.addView(status, new LinearLayout.LayoutParams(0, -2, 1));
        bar.addView(action("栏设置", this::settings), -2, -1);
        bar.addView(action("功能栏", this::previewRail), -2, -1);
        bar.addView(
                action(
                        "鼠标样式",
                        () -> {
                            closePreview();
                            pad.mouseMenu();
                        }),
                -2,
                -1);
        edit =
                action(
                        "编辑映射",
                        () -> {
                            closePreview();
                            pad.setEditing(!pad.isEditing());
                        });
        bar.addView(edit, -2, -1);
        root.addView(bar, -1, dp(46));
        area = new FrameLayout(this);
        area.addView(
                demo =
                        new View(this) {
                            final Paint pen = new Paint(Paint.ANTI_ALIAS_FLAG);

                            protected void onDraw(Canvas c) {
                                pen.setColor(0x152ba69c);
                                float gap = dp(28);
                                for (float x = getWidth() / 2f % gap; x < getWidth(); x += gap)
                                    for (float y = getHeight() / 2f % gap;
                                            y < getHeight();
                                            y += gap) c.drawCircle(x, y, dp(1), pen);
                                pen.setTextAlign(Paint.Align.CENTER);
                                pen.setColor(0x507ddacb);
                                pen.setTextSize(dp(15));
                                c.drawText("按键试用", getWidth() / 2f, getHeight() / 2f - dp(9), pen);
                                pen.setTextSize(dp(12));
                                pen.setColor(0x75bdd4db);
                                c.drawText(
                                        "方案与远程会话共用",
                                        getWidth() / 2f,
                                        getHeight() / 2f + dp(14),
                                        pen);
                            }
                        },
                -1,
                -1);
        pad =
                new GamePadView(
                        this,
                        null,
                        null,
                        () -> preview == null,
                        () -> {
                            updateDeck();
                            edit.setText(pad.isEditing() ? "试按" : "编辑映射");
                            status.setText(
                                    pad.isEditing() ? "点 + 添加按键，点设置添加预设" : "本地试按  ·  不会发送到电脑");
                        });
        area.addView(pad, -1, -1);
        updateDeck();
        root.addView(area, new LinearLayout.LayoutParams(-1, 0, 1));
        setContentView(root);
    }

    void output(int slot, float x, float y, int code, Map<Integer, String> keys) {
        String last;
        if (slot == 0) {
            held.clear();
            stick = "";
            status.setText("本地试按  ·  已松开全部按键");
            return;
        }
        if (slot == 1) {
            StringJoiner dirs = new StringJoiner("+");
            float t = Math.max(.25f, .42f * Math.max(Math.abs(x), Math.abs(y)));
            boolean[] on = {y < -t, x < -t, y > t, x > t};
            for (int i = 0; i < 4; i++) if (on[i]) dirs.add(keys.get((code >>> (8 * i)) & 255));
            stick = dirs.toString();
            last = stick.isEmpty() ? "摇杆回中" : "摇杆";
        } else if (slot == 2) last = "移动  " + Math.round(x) + " , " + Math.round(y);
        else if (code < -3) {
            last = keys.get(code) + " × " + Math.round(x);
            count++;
        } else if (x != 0) {
            held.put(slot, keys.get(code));
            last = "按下 " + keys.get(code);
            count++;
        } else last = "松开 " + held.remove(slot);
        StringJoiner current = new StringJoiner(" + ");
        if (!stick.isEmpty()) current.add(stick);
        for (String s : held.values()) current.add(s);
        status.setText(
                last + "  ·  " + count + " 次" + (current.length() > 0 ? "   |   " + current : ""));
    }

    @Override
    protected void onPause() {
        closePreview();
        if (pad != null) pad.release();
        super.onPause();
    }
}
