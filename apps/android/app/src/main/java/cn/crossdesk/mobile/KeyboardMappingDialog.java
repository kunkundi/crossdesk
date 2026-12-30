package cn.crossdesk.mobile;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.SharedPreferences;
import android.view.KeyEvent;
import android.view.View;
import android.widget.*;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import static cn.crossdesk.mobile.L10n.tr;

/** Edits an isolated draft. Cancel never changes an active hardware keyboard. */
final class KeyboardMappingDialog {
    private final Activity context;
    private final SharedPreferences prefs;
    private final String platformKey, deviceKey;
    private final boolean mac;
    private final Runnable saved;
    private final LinearLayout content;
    private final AlertDialog dialog;
    private final boolean device, swap;
    private boolean reset;
    private JSONObject draft;

    KeyboardMappingDialog(Activity context, SharedPreferences prefs, String platformKey,
                          String deviceKey, boolean mac, boolean swap, Runnable saved) {
        this.context = context;
        this.prefs = prefs;
        this.platformKey = platformKey;
        this.deviceKey = deviceKey;
        this.mac = mac;
        this.swap = swap;
        this.saved = saved;
        device = prefs.contains(deviceKey);
        content = new LinearLayout(context);
        content.setOrientation(LinearLayout.VERTICAL);
        int inset = (int)(20 * context.getResources().getDisplayMetrics().density);
        content.setPadding(inset, inset / 2, inset, 0);
        ScrollView scroll = new ScrollView(context);
        scroll.addView(content);
        dialog = new AlertDialog.Builder(context).setTitle(tr("按键映射")).setView(scroll)
                .setPositiveButton(tr("保存"), null).setNegativeButton(tr("取消"), null)
                .setNeutralButton(tr("恢复默认"), null).create();
    }

    static String platformProfile(SharedPreferences prefs, String key) {
        // The former global toggle is the fallback until a platform profile is saved.
        return prefs.getString(key, prefs.getBoolean("rightCtrlAsWin", false) ? "RCtrl=Win" : "");
    }

    static JSONObject model(String profile, boolean mac, boolean swap, String op, int row, int index) {
        try {
            JSONObject request = new JSONObject().put("profile", profile).put("mac", mac)
                    .put("swap", swap).put("op", op).put("row", row).put("index", index)
                    .put("left", tr("左 {0}")).put("right", tr("右 {0}"));
            return new JSONObject(NativeSession.keyboardMapping(request.toString()));
        } catch (JSONException e) { throw new IllegalStateException(e); }
    }

    static int modifiers(KeyEvent event) {
        return (event.isCtrlPressed() ? 1 : 0) | (event.isShiftPressed() ? 2 : 0)
                | (event.isAltPressed() ? 4 : 0) | (event.isMetaPressed() ? 8 : 0);
    }

    void show() {
        dialog.show();
        dialog.getButton(AlertDialog.BUTTON_NEUTRAL).setOnClickListener(v -> load(true));
        dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener(v -> {
            SharedPreferences.Editor editor = prefs.edit();
            if (reset) editor.remove(deviceKey);
            else editor.putString(device ? deviceKey : platformKey, draft.optString("profile"));
            editor.apply();
            saved.run();
            dialog.dismiss();
        });
        load(false);
    }

    private void load(boolean restore) {
        String platform = platformProfile(prefs, platformKey);
        String profile = restore ? (device ? platform : "@plain") : prefs.getString(deviceKey, platform);
        reset = restore && device;
        draft = model(profile, mac, swap, "", -1, -1);
        render();
    }

    private void change(String op, int row, int index) {
        if (op.equals("preset") && index == 3) return;
        JSONObject next = model(draft.optString("profile"), mac, swap, op, row, index);
        if (!next.has("selected")) {
            Toast.makeText(context, op.equals("source") ? tr("这个本地按键已有替代规则") :
                    tr("保存失败，请重试"), Toast.LENGTH_SHORT).show();
        } else {
            draft = next;
            reset = false;
        }
        render();
    }

    private TextView text(String value) {
        TextView label = new TextView(context);
        label.setText(value);
        return label;
    }

    private Spinner spinner(String label, String op, int row, int selected, String[] values) {
        Spinner picker = new Spinner(context, Spinner.MODE_DIALOG);
        picker.setPrompt(label);
        picker.setContentDescription(label);
        ArrayAdapter<String> adapter = new ArrayAdapter<>(context, android.R.layout.simple_spinner_item, values);
        adapter.setDropDownViewResource(android.R.layout.simple_spinner_dropdown_item);
        picker.setAdapter(adapter);
        picker.setSelection(selected);
        picker.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
            public void onNothingSelected(AdapterView<?> parent) {}
            public void onItemSelected(AdapterView<?> parent, View view, int pos, long id) {
                if (pos != selected && picker.isAttachedToWindow()) change(op, row, pos);
            }
        });
        return picker;
    }

    private LinearLayout line() {
        LinearLayout line = new LinearLayout(context);
        line.setGravity(android.view.Gravity.CENTER_VERTICAL);
        line.setMinimumHeight((int)(48 * context.getResources().getDisplayMetrics().density));
        content.addView(line);
        return line;
    }

    private void picker(String label, String op, int row, int selected, String... values) {
        LinearLayout line = line();
        line.addView(text(label), new LinearLayout.LayoutParams(0, -2, 2));
        line.addView(spinner(label, op, row, selected, values), new LinearLayout.LayoutParams(0, -2, 3));
    }

    private static String[] labels(JSONArray keys) {
        String[] values = new String[keys.length()];
        for (int i = 0; i < values.length; ++i) values[i] = keys.optString(i);
        return values;
    }

    private void replacement(int row, JSONObject rule, String[] sources, String[] targets) {
        int source = rule.optInt("source"), target = rule.optInt("target");
        LinearLayout keys = line();
        keys.addView(spinner(tr("本地按键"), "source", row, source, sources), new LinearLayout.LayoutParams(0, -2, 1));
        keys.addView(text("→"));
        keys.addView(spinner(tr("远端按键"), "target", row, target, targets), new LinearLayout.LayoutParams(0, -2, 1));
        LinearLayout actions = line();
        Switch enabled = new Switch(context);
        enabled.setContentDescription(sources[source] + " → " + targets[target]);
        enabled.setChecked(rule.optBoolean("enabled"));
        enabled.setOnClickListener(v -> change("toggle", row, 0));
        actions.addView(enabled);
        actions.addView(new Space(context), new LinearLayout.LayoutParams(0, 1, 1));
        Button remove = new Button(context, null, android.R.attr.borderlessButtonStyle);
        remove.setText(tr("删除"));
        remove.setOnClickListener(v -> change("remove", row, 0));
        actions.addView(remove);
    }

    private void render() {
        content.removeAllViews();
        JSONArray selected = draft.optJSONArray("selected");
        dialog.getButton(AlertDialog.BUTTON_POSITIVE).setEnabled(selected != null);
        if (selected == null) {
            content.addView(text(tr("保存失败，请重试")));
            return;
        }
        if (mac) picker(tr("映射方案"), "preset", -1, draft.optInt("preset"),
                tr("原始按键"), tr("快捷键习惯"), tr("物理位置"), tr("自定义"));
        JSONArray targets = draft.optJSONArray("targets");
        for (int row = 0; row < 3; row++) {
            int current = selected.optInt(row);
            String[] options = new String[current == 3 ? 4 : 3];
            for (int i = 0; i < 3; i++) options[i] = targets.optString(i);
            if (current == 3) options[3] = tr("自定义");
            picker(draft.optJSONArray("sources").optString(row), "key", row, current, options);
        }
        Button add = new Button(context);
        add.setText(tr("添加替代规则"));
        add.setEnabled(draft.optBoolean("canAdd"));
        add.setOnClickListener(v -> change("add", -1, 0));
        content.addView(add);
        JSONArray rules = draft.optJSONArray("rules");
        String[] sources = labels(draft.optJSONArray("fromKeys"));
        String[] destinations = labels(draft.optJSONArray("toKeys"));
        for (int row = 0; row < rules.length(); row++)
            replacement(row, rules.optJSONObject(row), sources, destinations);
        content.addView(text(device && !reset ? tr("仅此设备") : tr("部分快捷键可能只在本机生效，远端不会响应。")));
    }
}
