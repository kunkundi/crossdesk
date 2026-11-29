package cn.crossdesk.mobile;

import android.app.AlertDialog;
import android.content.Context;
import android.content.SharedPreferences;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.PointF;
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
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

final class GamePadView extends FrameLayout {
    private static final int STICK = 1, LOOK = 2;
    private static final String[] ARROWS = {"↑", "←", "↓", "→"};
    private final java.util.LinkedHashMap<Integer,String> keys = new java.util.LinkedHashMap<>();
    private final NativeSession session;
    private final SharedPreferences prefs;
    private final float density;
    private final Pad pad;
    private final LinearLayout tools;
    private final Button settings, profiles, add;
    private final List<Control> controls = new ArrayList<>();
    private final List<String> names = new ArrayList<>();
    private int active, directions, minSize, maxSize;
    private boolean editing, canAdd, canCopy;

    private static final class Control {
        final int id, key, size;
        final float radius;
        float x, y;
        Control(JSONObject data) throws JSONException {
            id = data.getInt("id");
            key = data.getInt("key");
            size = data.getInt("size");
            radius = (float) data.getDouble("radius");
            x = (float) data.getDouble("x");
            y = (float) data.getDouble("y");
        }
    }

    GamePadView(Context context, NativeSession session) {
        super(context);
        this.session = session;
        density = getResources().getDisplayMetrics().density;
        prefs = context.getSharedPreferences("game_controls", Context.MODE_PRIVATE);
        pad = new Pad(context);
        addView(pad, new LayoutParams(-1, -1));
        tools = new LinearLayout(context);
        tools.setLayoutDirection(LAYOUT_DIRECTION_LTR);
        settings = tool("⚙", () -> setEditing(!editing));
        profiles = tool("", this::chooseProfile);
        profiles.setMaxWidth(dp(150));
        add = tool("+", () -> keyDialog("add", 0).show());
        add.setContentDescription(L10n.tr("添加按键"));
        LayoutParams pos = new LayoutParams(-2, dp(44), Gravity.TOP | Gravity.LEFT);
        pos.setMargins(dp(12), dp(12), 0, 0);
        addView(tools, pos);
        updateTools();
    }
    private int dp(float value) {
        return Math.round(value * density);
    }
    private Button tool(String text, Runnable action) {
        Button b = new Button(getContext());
        b.setText(text);
        b.setTextColor(Color.WHITE);
        b.setBackgroundColor(0xb0404448);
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
    private void updateTools() {
        settings.setText(editing ? "✓" : "⚙");
        settings.setContentDescription(L10n.tr(editing ? "完成" : "游戏按键"));
        profiles.setText(names.isEmpty() ? "" : names.get(active) + " ▾");
        profiles.setVisibility(editing ? VISIBLE : GONE);
        add.setVisibility(editing ? VISIBLE : GONE);
        add.setEnabled(canAdd);
    }
    private void setEditing(boolean value) {
        release();
        editing = value;
        updateTools();
        pad.invalidate();
        if (value)
            Toast.makeText(getContext(), L10n.tr("拖动移动，轻点编辑"), Toast.LENGTH_SHORT).show();
    }
    private void apply(String op, int id, int key, String name, float x, float y, int size) {
        if (getWidth() == 0 || getHeight() == 0)
            return;
        try {
            String saved = prefs.getString("layouts_v1", "");
            JSONObject q = new JSONObject()
                               .put("saved", saved)
                               .put("op", op)
                               .put("id", id)
                               .put("key", key)
                               .put("size", size)
                               .put("name", name)
                               .put("x", x)
                               .put("y", y)
                               .put("w", getWidth() / density)
                               .put("h", getHeight() / density)
                               .put("first", prefs.getInt("action0", 32))
                               .put("second", prefs.getInt("action1", 82));
            JSONObject scene =
                new JSONObject(NativeSession.gameLayout(q.toString().getBytes(StandardCharsets.UTF_8)));
            String next = scene.getString("saved");
            if (!next.equals(saved))
                prefs.edit().putString("layouts_v1", next).apply();
            if (keys.isEmpty()) {
                JSONArray options = scene.getJSONArray("keys");
                for (int i=0;i<options.length();i++) {
                    JSONObject option = options.getJSONObject(i);
                    keys.put(option.getInt("key"),option.getString("label"));
                }
            }
            active = scene.getInt("active");
            minSize = scene.getInt("minSize");
            maxSize = scene.getInt("maxSize");
            canAdd = scene.getBoolean("canAdd");
            canCopy = scene.getBoolean("canCopy");
            names.clear();
            JSONArray titles = scene.getJSONArray("names");
            for (int i = 0; i < titles.length(); i++) names.add(titles.getString(i));
            JSONArray dirs = scene.getJSONArray("dirs");
            directions = 0;
            for (int i = 0; i < 4; i++) directions |= dirs.getInt(i) << (8 * i);
            controls.clear();
            JSONArray items = scene.getJSONArray("controls");
            for (int i = 0; i < items.length(); i++) controls.add(new Control(items.getJSONObject(i)));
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
            .setTitle(L10n.tr("游戏布局"))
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
    private AlertDialog.Builder keyDialog(String op, int id) {
        List<Integer> codes = new ArrayList<>();
        if (!op.equals("direction"))
            codes.addAll(Arrays.asList(-1, -2, -3));
        codes.addAll(keys.keySet());
        List<String> labels = new ArrayList<>();
        if (op.equals("bind"))
            labels.add(L10n.tr("删除"));
        for (int code : codes) labels.add(keyName(code));
        return new AlertDialog.Builder(getContext())
            .setTitle(L10n.tr(op.equals("add") ? "添加按键" : "游戏按键"))
            .setItems(labels.toArray(new String[0]),
                (d, i) -> {
                    if (op.equals("bind") && i == 0)
                        change("remove", id, 0);
                    else
                        change(op, id, codes.get(i - (op.equals("bind") ? 1 : 0)));
                });
    }
    private void editControl(Control c) {
        AlertDialog.Builder menu;
        if (c.id == STICK) {
            String[] labels = new String[4];
            for (int i = 0; i < 4; i++)
                labels[i] = ARROWS[i] + "   " + keyName((directions >>> (8 * i)) & 255);
            menu = new AlertDialog.Builder(getContext()).setTitle(L10n.tr("游戏按键"))
                       .setItems(labels, (d, i) -> keyDialog("direction", i).show());
        } else {
            menu = keyDialog("bind", c.id);
        }
        menu.setNeutralButton(L10n.tr("调整大小") + " · " + c.size + "%", (d, i) -> resizeControl(c)).show();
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
    protected void onDetachedFromWindow() {
        release();
        super.onDetachedFromWindow();
    }

    private final class Pad extends View {
        final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        final android.util.SparseIntArray owners = new android.util.SparseIntArray();
        final android.util.SparseArray<PointF> last = new android.util.SparseArray<>();
        float stickX, stickY, grabX, grabY, downX, downY;
        Control drag;
        int dragFinger = -1;
        boolean moved;
        Pad(Context c) {
            super(c);
        }
        private Control hit(float x, float y) {
            for (Control c : controls)
                if (Math.hypot(x - c.x, y - c.y) <= c.radius)
                    return c;
            return null;
        }
        private void stick(Control c, float x, float y) {
            float travel = 46 * c.size / 100f;
            float dx = (x - c.x) / travel, dy = (y - c.y) / travel, len = Math.max(1, (float) Math.hypot(dx, dy));
            if (stickX == dx / len && stickY == dy / len)
                return;
            stickX = dx / len;
            stickY = dy / len;
            session.gameInput(STICK, stickX, stickY, directions);
        }
        private void release() {
            owners.clear();
            last.clear();
            stickX = stickY = 0;
            if (drag != null) {
                drag.x = downX + grabX;
                drag.y = downY + grabY;
            }
            drag = null;
            dragFinger = -1;
            session.gameInput(0, 0, 0, 0);
            invalidate();
        }
        private boolean editorTouch(MotionEvent e) {
            int a = e.getActionMasked(), idx = e.getActionIndex();
            if (a == MotionEvent.ACTION_DOWN) {
                downX = e.getX() / density;
                downY = e.getY() / density;
                drag = hit(downX, downY);
                moved = false;
                if (drag != null) {
                    dragFinger = e.getPointerId(0);
                    grabX = drag.x - downX;
                    grabY = drag.y - downY;
                }
            } else if (drag != null) {
                if (a == MotionEvent.ACTION_MOVE)
                    idx = e.findPointerIndex(dragFinger);
                if (idx < 0 || e.getPointerId(idx) != dragFinger)
                    return true;
                float x = e.getX(idx) / density, y = e.getY(idx) / density;
                moved |= Math.hypot(x - downX, y - downY) * density
                    > ViewConfiguration.get(getContext()).getScaledTouchSlop();
                if (moved) {
                    drag.x = x + grabX;
                    drag.y = y + grabY;
                }
                if (a == MotionEvent.ACTION_UP || a == MotionEvent.ACTION_POINTER_UP) {
                    Control target = drag;
                    drag = null;
                    dragFinger = -1;
                    if (moved)
                        apply("move", target.id, 0, "", target.x, target.y, 0);
                    else
                        editControl(target);
                }
            }
            invalidate();
            return true;
        }
        private int camera() {
            if (owners.indexOfKey(LOOK) >= 0)
                return LOOK;
            for (int key = -1; key >= -2; key--)
                for (Control c : controls)
                    if (c.key == key && owners.indexOfKey(c.id) >= 0)
                        return c.id;
            return -1;
        }
        @Override
        public boolean onTouchEvent(MotionEvent e) {
            int a = e.getActionMasked(), idx = e.getActionIndex(), finger = e.getPointerId(idx);
            if (a == MotionEvent.ACTION_CANCEL) {
                release();
                return true;
            }
            if (editing)
                return editorTouch(e);
            float x = e.getX(idx) / density, y = e.getY(idx) / density;
            if (a == MotionEvent.ACTION_DOWN || a == MotionEvent.ACTION_POINTER_DOWN) {
                Control c = hit(x, y);
                int id = c == null ? LOOK : c.id;
                if (owners.indexOfKey(id) >= 0)
                    return true;
                owners.put(id, finger);
                last.put(id, new PointF(x, y));
                if (id == STICK)
                    stick(c, x, y);
                else if (c != null)
                    session.gameInput(id, 1, 0, c.key);
            } else if (a == MotionEvent.ACTION_MOVE) {
                int camera = camera();
                for (int i = 0; i < owners.size(); i++) {
                    int id = owners.keyAt(i), p = e.findPointerIndex(owners.valueAt(i));
                    if (p < 0)
                        continue;
                    x = e.getX(p) / density;
                    y = e.getY(p) / density;
                    PointF prev = last.get(id);
                    if (id == STICK)
                        stick(controls.get(0), x, y);
                    if (id == camera && (x != prev.x || y != prev.y))
                        session.gameInput(LOOK, 2 * (x - prev.x), 2 * (y - prev.y), 0);
                    prev.set(x, y);
                }
            } else if (a == MotionEvent.ACTION_UP || a == MotionEvent.ACTION_POINTER_UP) {
                int i = owners.indexOfValue(finger);
                if (i >= 0) {
                    int id = owners.keyAt(i);
                    owners.removeAt(i);
                    last.remove(id);
                    if (id == STICK)
                        stickX = stickY = 0;
                    if (id != LOOK)
                        session.gameInput(id, 0, 0, 0);
                }
            }
            invalidate();
            return true;
        }
        @Override
        protected void onDraw(Canvas canvas) {
            canvas.save();
            canvas.scale(density, density);
            for (Control c : controls) {
                float r = c.radius, scale = c.size / 100f;
                paint.setStyle(Paint.Style.FILL);
                paint.setColor(owners.indexOfKey(c.id) >= 0 || c == drag ? 0xbe335d79 : 0x88404448);
                canvas.drawCircle(c.x, c.y, r, paint);
                paint.setStyle(Paint.Style.STROKE);
                paint.setStrokeWidth(1);
                paint.setColor(editing ? 0xff77cfff : 0xbbffffff);
                canvas.drawCircle(c.x, c.y, r, paint);
                paint.setStyle(Paint.Style.FILL);
                if (c.id == STICK) {
                    paint.setColor(0xaaeeeeee);
                    canvas.drawCircle(c.x + stickX * 32 * scale, c.y + stickY * 32 * scale, 17 * scale, paint);
                } else {
                    String label = keyName(c.key);
                    paint.setColor(Color.WHITE);
                    paint.setTextSize((label.length() > 6 ? 9 : 13) * scale);
                    paint.setTextAlign(Paint.Align.CENTER);
                    canvas.drawText(label, c.x, c.y - (paint.ascent() + paint.descent()) / 2, paint);
                }
            }
            canvas.restore();
        }
    }
}
