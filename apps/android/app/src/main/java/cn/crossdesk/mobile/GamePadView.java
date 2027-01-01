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
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.function.BooleanSupplier;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

final class GamePadView extends FrameLayout {
    private static final int STICK = 1, LOOK = 2;
    private static final float TAP_SLOP_DP = 6;
    private static final String[] ARROWS = {"↑", "←", "↓", "→"};
    private final java.util.LinkedHashMap<Integer,String> keys = new java.util.LinkedHashMap<>();
    private final NativeSession session;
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

    private static final class Control {
        final int id, key, size;
        final float radius;
        final float x, y;
        Control(JSONObject data, float left, float top) throws JSONException {
            id = data.getInt("id");
            key = data.getInt("key");
            size = data.getInt("size");
            radius = (float) data.getDouble("radius");
            x = left + (float) data.getDouble("x");
            y = top + (float) data.getDouble("y");
        }
    }

    GamePadView(Context context, NativeSession session, RemoteVideoView video, BooleanSupplier inputEnabled,
                Runnable editingChanged) {
        super(context);
        this.session = session;
        this.video = video;
        this.inputEnabled = inputEnabled;
        this.editingChanged = editingChanged;
        density = getResources().getDisplayMetrics().density;
        prefs = context.getSharedPreferences("game_controls", Context.MODE_PRIVATE);
        pad = new Pad(context);
        addView(pad, new LayoutParams(-1, -1));
        tools = new LinearLayout(context);
        tools.setLayoutDirection(LAYOUT_DIRECTION_LTR);
        tool("✓", () -> setEditing(false)).setContentDescription(L10n.tr("完成"));
        profiles = tool("", this::chooseProfile);
        profiles.setMaxWidth(dp(150));
        tool("+", () -> keyDialog("add", 0).show()).setContentDescription(L10n.tr("添加控件"));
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
    boolean isEditing() { return editing; }
    void setEditing(boolean value) {
        if (editing == value) return;
        release();
        editing = value;
        editingChanged.run();
        selectedId = 0;
        updateTools();
        pad.invalidate();
        if (value) {
            String hint = controls.isEmpty() ? "点 + 添加控件，或点布局名称切换方案" : "轻点选中，双指缩放，再点编辑";
            Toast.makeText(getContext(), L10n.tr(hint), Toast.LENGTH_SHORT).show();
        }
    }
    boolean toggleMouseCapture() {
        return !editing && inputEnabled.getAsBoolean() && video.toggleMouseCapture();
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
            canCopy = scene.getBoolean("canCopy");
            names.clear();
            JSONArray titles = scene.getJSONArray("names");
            for (int i = 0; i < titles.length(); i++) names.add(titles.getString(i));
            JSONArray dirs = scene.getJSONArray("dirs");
            directions = 0;
            for (int i = 0; i < 4; i++) directions |= dirs.getInt(i) << (8 * i);
            if (op.equals("select") || op.equals("copy") || op.equals("deleteProfile") || op.equals("remove")) {
                selectedId = 0;
                pad.clearGesture();
            }
            controls.clear();
            JSONArray items = scene.getJSONArray("controls");
            for (int i = 0; i < items.length(); i++) controls.add(new Control(items.getJSONObject(i), left, top));
            if (op.equals("addStick")) selectedId = STICK;
            if (op.equals("add") && !controls.isEmpty()) selectedId = controls.get(controls.size() - 1).id;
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
        updateControlLayout();
    }
    private void updateControlLayout() {
        if (getWidth() == 0 || getHeight() == 0) return;
        profiles.setMaxWidth(Math.max(dp(44), Math.min(dp(150), controlWidth() - dp(172))));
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
                if (dx * dx + dy * dy <= c.radius * c.radius) return c;
            }
            return null;
        }
        private void stick(float x, float y) {
            Control c = stickControl();
            if (c == null) return;
            int baseSize = c.size > 0 ? c.size : 100;
            float travel = 46 * baseSize / 100f;
            float dx = (x - c.x) / travel, dy = (y - c.y) / travel, len = Math.max(1, (float) Math.hypot(dx, dy));
            if (stickX == dx / len && stickY == dy / len)
                return;
            stickX = dx / len;
            stickY = dy / len;
            session.gameInput(STICK, stickX, stickY, directions);
        }
        private void release() {
            synthesizedWheel.reset();
            video.cancelContacts();
            owners.clear();
            lookTapBegan = -1;
            stickX = stickY = 0;
            clearGesture();
            if (!editing) session.gameInput(0, 0, 0, 0);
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
                    if (up && pinchSize != drag.size) apply("resize", drag.id, 0, "", 0, 0, pinchSize);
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
            for (int key = -1; key >= -2; key--)
                for (int i = 0; i < owners.size(); i++)
                    if (owners.valueAt(i).key == key)
                        return owners.keyAt(i);
            return -1;
        }
        @Override
        public boolean onGenericMotionEvent(MotionEvent e) {
            // Hover can reach the pad before a newly opened menu has been laid out.
            if (!editing && inputEnabled.getAsBoolean() && video.gameMouseEvent(e)) return true;
            return super.onGenericMotionEvent(e);
        }
        @Override
        public boolean onTouchEvent(MotionEvent e) {
            if (!inputEnabled.getAsBoolean()) return true;
            if (!editing && video.gameMouseEvent(e)) return true;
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
            if (a == MotionEvent.ACTION_DOWN || a == MotionEvent.ACTION_POINTER_DOWN) {
                Control c = hit(x, y);
                // Both views fill the video area. A finger keeps its initial target until up.
                if (c == null && e.getToolType(idx) == MotionEvent.TOOL_TYPE_FINGER && video.handleNativeTouch(e))
                    return true;
                int id = c == null ? LOOK : c.id;
                if (owners.indexOfKey(id) >= 0)
                    return true;
                owners.put(id, new Contact(finger, c == null ? 0 : c.key, x, y));
                if (id == LOOK && e.getToolType(idx) == MotionEvent.TOOL_TYPE_FINGER && video.acceptsGameTaps())
                    lookTapBegan = e.getEventTime();
                if (id == STICK)
                    stick(x, y);
                else if (c != null)
                    session.gameInput(id, 1, 0, c.key);
            } else if (a == MotionEvent.ACTION_MOVE) {
                video.handleNativeTouch(e);
                int camera = camera();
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
                    if (id == camera && (x != prev.x || y != prev.y))
                        session.gameInput(LOOK, 2 * (x - prev.x), 2 * (y - prev.y), 0);
                    prev.x = x;
                    prev.y = y;
                }
            } else if (a == MotionEvent.ACTION_UP || a == MotionEvent.ACTION_POINTER_UP) {
                int i = 0;
                while (i < owners.size() && owners.valueAt(i).finger != finger) ++i;
                if (i < owners.size()) {
                    int id = owners.keyAt(i);
                    if (id == LOOK && lookTapBegan >= 0) {
                        Contact start = owners.valueAt(i);
                        if (e.getEventTime() - lookTapBegan <= 400 && Math.hypot(x - start.x, y - start.y) <= TAP_SLOP_DP)
                            video.sendGameTap(start.x * density, start.y * density);
                        lookTapBegan = -1;
                    }
                    owners.removeAt(i);
                    if (id == STICK)
                        stickX = stickY = 0;
                    if (id != LOOK)
                        session.gameInput(id, 0, 0, 0);
                } else {
                    video.handleNativeTouch(e);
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
                boolean selected = editing && selectedId == c.id;
                int baseSize = c.size > 0 ? c.size : 100;
                int percent = selected && pinchSize > 0 ? pinchSize : baseSize;
                float r = c.radius * percent / baseSize, scale = percent / 100f;
                float x = moved && c == drag ? dragX : c.x, y = moved && c == drag ? dragY : c.y;
                paint.setStyle(Paint.Style.FILL);
                paint.setColor(selected ? 0xe0202020 : owners.indexOfKey(c.id) >= 0 ? 0xbe335d79 : 0x88404448);
                canvas.drawCircle(x, y, r, paint);
                paint.setStyle(Paint.Style.STROKE);
                if (selected) {
                    paint.setStrokeWidth(6);
                    paint.setColor(Color.BLACK);
                    canvas.drawCircle(x, y, r, paint);
                }
                paint.setStrokeWidth(selected ? 3 : 1);
                paint.setColor(selected ? 0xffffd341 : 0xbbffffff);
                canvas.drawCircle(x, y, r, paint);
                paint.setStyle(Paint.Style.FILL);
                if (c.id == STICK) {
                    paint.setColor(0xaaeeeeee);
                    canvas.drawCircle(x + stickX * 32 * scale, y + stickY * 32 * scale, 17 * scale, paint);
                } else {
                    String label = keyName(c.key);
                    paint.setColor(Color.WHITE);
                    paint.setTextSize((label.length() > 6 ? 9 : 13) * scale);
                    paint.setTextAlign(Paint.Align.CENTER);
                    canvas.drawText(label, x, y - (paint.ascent() + paint.descent()) / 2, paint);
                }
            }
            Control c = editing ? selectedControl() : null;
            if (c != null) {
                int baseSize = c.size > 0 ? c.size : 100;
                int percent = pinchSize > 0 ? pinchSize : baseSize;
                float x = moved && c == drag ? dragX : c.x, y = moved && c == drag ? dragY : c.y;
                float left = Math.max(controlInsets.left / density,
                        Math.min((getWidth() - controlInsets.right) / density - 48, x - 24));
                float radius = c.radius * percent / baseSize;
                float top = y - radius - 20;
                if (top < controlInsets.top / density)
                    top = Math.min((getHeight() - controlInsets.bottom) / density - 20, y + radius);
                paint.setColor(Color.BLACK);
                canvas.drawRoundRect(left, top, left + 48, top + 20, 6, 6, paint);
                paint.setColor(0xffffd341);
                paint.setTextAlign(Paint.Align.CENTER);
                paint.setTextSize(13);
                canvas.drawText(percent + "%", left + 24, top + 10 - (paint.ascent() + paint.descent()) / 2, paint);
            }
            canvas.restore();
        }
    }
}
