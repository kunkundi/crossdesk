package cn.crossdesk.mobile;

import android.app.AlertDialog;
import android.content.Context;
import android.content.SharedPreferences;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.widget.Button;
import android.widget.FrameLayout;
import java.util.Arrays;
import java.util.List;

/** Touch IDs stay bound to their initial control until release. */
final class GamePadView extends FrameLayout {
    private static final int STICK = 1, LOOK = 2, FIRE = 3, AIM = 4, PRIMARY = 5, SECONDARY = 6;
    private static final int[] VISIBLE_CONTROLS = {STICK, AIM, FIRE, PRIMARY, SECONDARY};
    private static final List<Integer> CODES = bindingCodes();
    private static final String[] NAMES =
        CODES.stream()
            .map(code -> {
                String name = RemoteShortcuts.keyName(code, "windows");
                return name.isEmpty() ? RemoteShortcuts.modifierName(code, "windows") : name;
            })
            .toArray(String[]::new);

    private static List<Integer> bindingCodes() {
        List<Integer> keys = RemoteShortcuts.keys();
        keys.addAll(Arrays.asList(16, 17, 18));
        return keys;
    }
    private final NativeSession session;
    private final SharedPreferences prefs;
    private final int[] bindings = {CODES.indexOf(32), CODES.indexOf(82)};
    private final Pad pad;
    private final float density;

    GamePadView(Context context, NativeSession session) {
        super(context);
        this.session = session;
        density = getResources().getDisplayMetrics().density;
        prefs = context.getSharedPreferences("game_controls", Context.MODE_PRIVATE);
        for (int i = 0; i < 2; i++) {
            int index = CODES.indexOf(prefs.getInt("action" + i, CODES.get(bindings[i])));
            if (index >= 0)
                bindings[i] = index;
        }
        pad = new Pad(context);
        addView(pad, new LayoutParams(-1, -1));
        Button settings = new Button(context);
        settings.setText("⚙");
        settings.setContentDescription(L10n.tr("游戏按键"));
        settings.setTextColor(Color.WHITE);
        settings.setBackgroundColor(0x88404448);
        settings.setPadding(0, 0, 0, 0);
        LayoutParams position = new LayoutParams(dp(44), dp(44), Gravity.TOP | Gravity.LEFT);
        position.setMargins(dp(12), dp(12), 0, 0);
        addView(settings, position);
        settings.setOnClickListener(v -> chooseSlot());
    }
    private int dp(float value) {
        return Math.round(value * density);
    }
    void release() {
        pad.release();
    }
    private void chooseSlot() {
        release();
        String[] slots = {"①  " + NAMES[bindings[0]], "②  " + NAMES[bindings[1]]};
        new AlertDialog.Builder(getContext())
            .setTitle(L10n.tr("游戏按键"))
            .setItems(slots, (dialog, slot) -> chooseBinding(slot, slots[slot]))
            .show();
    }

    private void chooseBinding(int slot, String title) {
        new AlertDialog.Builder(getContext())
            .setTitle(title)
            .setSingleChoiceItems(NAMES, bindings[slot], (dialog, choice) -> {
                bindings[slot] = choice;
                prefs.edit().putInt("action" + slot, CODES.get(choice)).apply();
                pad.invalidate();
                dialog.dismiss();
            }).show();
    }

    private final class Pad extends View {
        final int[] owner = new int[7];
        final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        final float[] lastX = new float[7], lastY = new float[7];
        float stickX, stickY;
        Pad(Context context) {
            super(context);
            Arrays.fill(owner, -1);
        }
        private float cx(int id) {
            if (id == STICK)
                return dp(72);
            return getWidth() - dp(id == AIM || id == PRIMARY ? 100 : 42);
        }
        private float cy(int id) {
            if (id == STICK)
                return getHeight() - dp(72);
            return getHeight() - dp(id == PRIMARY || id == SECONDARY ? 100 : 42);
        }
        private int hit(float x, float y) {
            for (int id : VISIBLE_CONTROLS)
                if (Math.hypot(x - cx(id), y - cy(id)) <= dp(id == STICK ? 56 : 26))
                    return id;
            return LOOK;
        }
        private void stick(float x, float y) {
            float radius = dp(46);
            float dx = (x - cx(STICK)) / radius, dy = (y - cy(STICK)) / radius;
            float length = Math.max(1f, (float) Math.hypot(dx, dy));
            if (stickX == dx / length && stickY == dy / length) return;
            stickX = dx / length;
            stickY = dy / length;
            session.gameInput(STICK, stickX, stickY, 0);
        }
        void release() {
            Arrays.fill(owner, -1);
            stickX = stickY = 0;
            session.gameInput(0, 0, 0, 0);
            invalidate();
        }
        @Override
        public boolean onTouchEvent(MotionEvent e) {
            int action = e.getActionMasked(), index = e.getActionIndex(),
                finger = e.getPointerId(index);
            float x = e.getX(index), y = e.getY(index);
            if (action == MotionEvent.ACTION_CANCEL) {
                release();
                return true;
            }
            if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_POINTER_DOWN) {
                int id = hit(x, y);
                if (owner[id] != -1)
                    return true;
                owner[id] = finger;
                lastX[id] = x;
                lastY[id] = y;
                if (id == STICK) {
                    stick(x, y);
                } else if (id != LOOK) {
                    session.gameInput(id, 1, 0, id >= PRIMARY ? CODES.get(bindings[id - PRIMARY]) : 0);
                }
            } else if (action == MotionEvent.ACTION_MOVE) {
                int stickIndex = owner[STICK] < 0 ? -1 : e.findPointerIndex(owner[STICK]);
                if (stickIndex >= 0) stick(e.getX(stickIndex), e.getY(stickIndex));
                int camera = owner[LOOK] >= 0 ? LOOK : owner[FIRE] >= 0 ? FIRE : AIM;
                for (int id = LOOK; id <= AIM; id++) {
                    if (owner[id] < 0) continue;
                    int i = e.findPointerIndex(owner[id]);
                    if (i < 0) continue;
                    float dx = e.getX(i) - lastX[id], dy = e.getY(i) - lastY[id];
                    if (id == camera && (dx != 0 || dy != 0)) {
                        session.gameInput(LOOK, 2 * dx / density, 2 * dy / density, 0);
                    }
                    lastX[id] = e.getX(i);
                    lastY[id] = e.getY(i);
                }
            } else if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_POINTER_UP) {
                for (int id = STICK; id <= SECONDARY; id++)
                    if (owner[id] == finger) {
                        owner[id] = -1;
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
        protected void onDraw(Canvas c) {
            super.onDraw(c);
            for (int id : VISIBLE_CONTROLS) {
                float x = cx(id), y = cy(id), r = dp(id == STICK ? 56 : 26);
                paint.setStyle(Paint.Style.FILL);
                paint.setColor(owner[id] >= 0 ? 0xbe335d79 : 0x88404448);
                c.drawCircle(x, y, r, paint);
                paint.setStyle(Paint.Style.STROKE);
                paint.setStrokeWidth(dp(1));
                paint.setColor(0xbbffffff);
                c.drawCircle(x, y, r, paint);
                paint.setStyle(Paint.Style.FILL);
                if (id == STICK) {
                    paint.setColor(0xaaeeeeee);
                    c.drawCircle(x + stickX * dp(32), y + stickY * dp(32), dp(17), paint);
                } else {
                    String label = id == FIRE ? "LMB"
                        : id == AIM           ? "RMB"
                                              : NAMES[bindings[id - PRIMARY]];
                    paint.setColor(Color.WHITE);
                    paint.setTextSize(dp(label.length() > 6 ? 9 : 13));
                    paint.setTextAlign(Paint.Align.CENTER);
                    c.drawText(label, x, y - (paint.ascent() + paint.descent()) / 2, paint);
                }
            }
        }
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
}
