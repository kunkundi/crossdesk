package cn.crossdesk.mobile;

import android.app.AlertDialog;
import android.content.Context;
import android.content.SharedPreferences;
import android.graphics.Color;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewConfiguration;
import android.widget.LinearLayout;
import android.widget.TextView;
import android.widget.Toast;

import org.json.JSONArray;
import org.json.JSONObject;

import java.util.Arrays;
import java.util.function.IntConsumer;

/** Local session control. A gesture starting on the tab never reaches the video. */
final class DisplaySwitchBar extends LinearLayout {
    // Matches the control channel's accepted display indices.
    static final int MAX_DISPLAYS = 8;
    private final MobileUi ui;
    private final IntConsumer select;
    private final Runnable cancelInput;
    private final SharedPreferences preferences;
    private final LinearLayout pill;
    private final View icon;
    private final TextView counter;
    private final int touchSlop;
    private String[] names = {};
    private int selected;
    private boolean onLeft, collapsed;
    private float downX, downY;
    private boolean tracking, moved;
    private AlertDialog picker;

    DisplaySwitchBar(Context context, MobileUi ui, IntConsumer select, Runnable cancelInput) {
        super(context);
        this.ui = ui;
        this.select = select;
        this.cancelInput = cancelInput;
        preferences = context.getSharedPreferences("settings", Context.MODE_PRIVATE);
        onLeft = preferences.getBoolean("displaySwitchOnLeft", false);
        collapsed = preferences.getBoolean("displaySwitchCollapsed", false);
        touchSlop = ViewConfiguration.get(context).getScaledTouchSlop();
        setOrientation(VERTICAL);
        setFocusable(true);
        setMinimumWidth(ui.dp(48));
        pill = ui.column();
        pill.setGravity(Gravity.CENTER);
        pill.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS);
        pill.setBackground(ui.background(0xE62B3444, 10));
        addView(pill, new LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.MATCH_PARENT));
        icon = ui.icon("display", Color.WHITE);
        pill.addView(icon, ui.size(18, 18));
        counter = ui.text("", 12, true);
        counter.setTextColor(Color.WHITE);
        counter.setSingleLine();
        counter.setGravity(Gravity.CENTER);
        pill.addView(counter);
        setOnClickListener(v -> {
            if (collapsed) setCollapsed(false);
            else showPicker();
        });
        render();
    }

    boolean multiple() { return names.length > 1; }
    boolean onLeft() { return onLeft; }

    void update(JSONArray displays, int index) {
        String[] next = new String[Math.min(displays.length(), MAX_DISPLAYS)];
        for (int i = 0; i < next.length; ++i) {
            JSONObject info = displays.optJSONObject(i);
            String name = info == null ? "" : info.optString("name");
            next[i] = (i + 1) + " · " + (name.isEmpty() ? L10n.tr("显示器") : name);
        }
        if (index == selected && Arrays.equals(next, names)) return;
        dismissPicker();
        tracking = false;
        names = next;
        selected = index;
        render();
    }

    private void render() {
        icon.setVisibility(collapsed ? GONE : VISIBLE);
        String number = (selected + 1) + "/" + names.length;
        counter.setText(collapsed ? (onLeft ? "›" : "‹") : number);
        setGravity((onLeft ? Gravity.LEFT : Gravity.RIGHT) | Gravity.CENTER_VERTICAL);
        pill.setMinimumWidth(ui.dp(collapsed ? 24 : 48));
        setContentDescription((collapsed ? L10n.tr("展开切屏栏") : L10n.tr("选择显示器")) + " · "
                + L10n.tr("显示器") + " " + number);
        requestLayout();
    }

    private void setCollapsed(boolean value) {
        collapsed = value;
        preferences.edit().putBoolean("displaySwitchCollapsed", value).apply();
        render();
    }

    void showPicker() {
        if (names.length == 0) {
            Toast.makeText(getContext(), L10n.tr("等待远端屏幕信息"), Toast.LENGTH_SHORT).show();
            return;
        }
        dismissPicker();
        cancelInput.run();
        AlertDialog dialog = new AlertDialog.Builder(getContext())
                .setTitle(L10n.tr("选择显示器"))
                .setSingleChoiceItems(names, selected, (d, index) -> { d.dismiss(); select.accept(index); })
                .setNegativeButton(L10n.tr("取消"), null).create();
        if (multiple()) {
            // Full-width rows keep translated actions readable at large font sizes.
            LinearLayout options = ui.column();
            addPickerAction(options, onLeft ? L10n.tr("移至右侧") : L10n.tr("移至左侧"), () -> {
                onLeft = !onLeft;
                preferences.edit().putBoolean("displaySwitchOnLeft", onLeft).apply();
                render();
            }, dialog);
            addPickerAction(options, collapsed ? L10n.tr("展开切屏栏") : L10n.tr("收起切屏栏"),
                    () -> setCollapsed(!collapsed), dialog);
            dialog.getListView().addFooterView(options, null, false);
        }
        picker = dialog;
        picker.setOnDismissListener(d -> { if (picker == d) picker = null; });
        picker.show();
    }

    private void addPickerAction(LinearLayout options, String label, Runnable action, AlertDialog dialog) {
        TextView row = ui.action(label, MobileUi.BLUE, () -> { dialog.dismiss(); action.run(); });
        row.setGravity(Gravity.START | Gravity.CENTER_VERTICAL);
        row.setPadding(ui.dp(24), ui.dp(6), ui.dp(24), ui.dp(6));
        options.addView(row, new LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.WRAP_CONTENT));
    }

    void dismissPicker() {
        if (picker != null) picker.dismiss();
        picker = null;
    }

    @Override public boolean onTouchEvent(MotionEvent event) {
        float x = event.getRawX(), y = event.getRawY();
        switch (event.getActionMasked()) {
            case MotionEvent.ACTION_DOWN:
                cancelInput.run();
                downX = x; downY = y; moved = false; tracking = true;
                break;
            case MotionEvent.ACTION_MOVE:
                if (Math.hypot(x - downX, y - downY) > touchSlop) moved = true;
                break;
            case MotionEvent.ACTION_UP:
                if (tracking) {
                    float dx = x - downX, dy = y - downY;
                    if (!collapsed && Math.abs(dy) >= ui.dp(24) && Math.abs(dy) > Math.abs(dx)) {
                        int next = selected + (dy < 0 ? 1 : -1);
                        if (next >= 0 && next < names.length) select.accept(next);
                    } else if (!moved && Math.hypot(dx, dy) <= touchSlop) {
                        performClick();
                    }
                }
                tracking = false;
                break;
            case MotionEvent.ACTION_POINTER_DOWN:
            case MotionEvent.ACTION_CANCEL:
                tracking = false;
                break;
            default: break;
        }
        return true;
    }

    @Override public boolean onGenericMotionEvent(MotionEvent event) {
        return event.getActionMasked() == MotionEvent.ACTION_SCROLL || super.onGenericMotionEvent(event);
    }

    @Override public CharSequence getAccessibilityClassName() { return "android.widget.Button"; }

    @Override protected void onDetachedFromWindow() {
        dismissPicker();
        super.onDetachedFromWindow();
    }
}
