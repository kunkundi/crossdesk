package cn.crossdesk.mobile;

import android.text.TextUtils;
import android.text.format.Formatter;
import android.view.View;
import android.view.ViewGroup;
import android.widget.BaseAdapter;
import android.widget.CheckBox;
import android.widget.LinearLayout;
import android.widget.ListView;
import android.widget.TextView;
import java.util.ArrayList;
import java.util.LinkedHashSet;
import org.json.JSONArray;
import org.json.JSONObject;

/** A selection belongs to one remote directory. Transfers outlive this panel. */
final class RemoteFileList extends BaseAdapter {
    private final MobileUi ui;
    private final NativeSession session;
    private final Runnable showTransfers;
    private final ListView list;
    private final TextView location, feedback, download;
    private final LinearLayout navigation;
    private final ArrayList<JSONObject> entries = new ArrayList<>();
    private final LinkedHashSet<String> selected = new LinkedHashSet<>();
    private String parent = "@roots";
    private JSONObject lastRequest;

    static TextView button(MobileUi ui, String label, Runnable click) {
        TextView button = ui.action(label, ui.blue, click);
        button.setMinHeight(ui.dp(36));
        button.setMaxLines(2);
        button.setAutoSizeTextTypeUniformWithConfiguration(10, 14, 1, android.util.TypedValue.COMPLEX_UNIT_SP);
        return button;
    }

    RemoteFileList(MobileUi ui, LinearLayout menu, NativeSession session, Runnable showTransfers) {
        this.ui = ui;
        this.session = session;
        this.showTransfers = showTransfers;
        location = ui.text("", 12, false);
        location.setTextColor(ui.secondary);
        location.setSingleLine();
        location.setEllipsize(TextUtils.TruncateAt.MIDDLE);
        menu.addView(location);
        navigation = ui.row();
        nav(L10n.tr("主目录"), () -> open("", null));
        nav(L10n.tr("磁盘"), () -> open("@roots", null));
        nav(L10n.tr("上级目录"), () -> open(parent, null));
        navigation.addView(ui.iconButton("refresh", L10n.tr("刷新"),
                () -> open(session.remoteDirectory, null)), ui.size(36, 36));
        menu.addView(navigation);
        feedback = button(ui, "", this::reload);
        feedback.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
        menu.addView(feedback);
        list = new ListView(ui.context);
        list.setAdapter(this);
        list.setOnItemClickListener((view, row, position, id) -> select(getItem(position)));
        menu.addView(list, new LinearLayout.LayoutParams(-1, 0, 1));
        download = ui.primary("", this::download);
        menu.addView(download, ui.size(-1, 40));
        if (session.downloadPending) {
            message(L10n.tr("加载中…"), false);
            updateSelection();
        } else open(session.remoteDirectory, null);
    }

    private void nav(String label, Runnable click) {
        navigation.addView(button(ui, label, click), new LinearLayout.LayoutParams(0, ui.dp(40), 1));
    }

    private void open(String path, String folder) {
        if (session.downloadPending) return;
        lastRequest = new JSONObject();
        try { lastRequest.put("path", path).put("folder", folder); }
        catch (org.json.JSONException impossible) { throw new IllegalArgumentException(impossible); }
        reload();
    }

    void close() {
        session.browseFiles(new JSONObject(java.util.Collections.singletonMap("close", true)));
    }

    private void reload() {
        entries.clear();
        selected.clear();
        updateSelection();
        message(L10n.tr("加载中…"), false);
        session.browseFiles(lastRequest);
    }

    private void message(String text, boolean retry) {
        feedback.setText(text);
        feedback.setTextColor(retry ? ui.blue : ui.secondary);
        feedback.setEnabled(retry);
        feedback.setVisibility(text.isEmpty() ? View.GONE : View.VISIBLE);
    }

    void receive(JSONObject event) {
        switch (event.optString("state")) {
            case "page" -> {
                if (!event.optBoolean("append")) {
                    entries.clear();
                    selected.clear();
                    session.remoteDirectory = event.optString("path");
                    parent = event.optString("parent");
                    location.setText(session.remoteDirectory.equals("@roots") ? L10n.tr("磁盘") : session.remoteDirectory);
                    list.setSelection(0);
                }
                JSONArray page = event.optJSONArray("entries");
                for (int i = 0; page != null && i < page.length(); i++) entries.add(page.optJSONObject(i));
                message(event.optBoolean("more") ? L10n.tr("加载中…") : entries.isEmpty() ? L10n.tr("空文件夹") : "", false);
                updateSelection();
            }
            case "error" -> message(L10n.tr("加载失败，点击重试"), true);
            case "unsupported" -> {
                navigation.setVisibility(View.GONE);
                message(L10n.tr("远端不支持文件浏览，请从电脑发送文件。"), false);
            }
            case "queued" -> showTransfers.run();
            case "failed" -> {
                if (lastRequest == null) open(session.remoteDirectory, null);
                updateSelection();
                message(L10n.tr("下载失败，请重试"), false);
            }
        }
    }

    private void select(JSONObject entry) {
        if (session.downloadPending) return;
        String name = entry.optString("name");
        if (entry.optBoolean("directory")) { open(session.remoteDirectory, name); return; }
        if (!selected.remove(name) && selected.size() < 256) selected.add(name);
        updateSelection();
    }

    private void updateSelection() {
        download.setVisibility(selected.isEmpty() ? View.GONE : View.VISIBLE);
        download.setText(session.downloadPending ? L10n.tr("加载中…") : L10n.tr("下载") + " (" + selected.size() + ")");
        download.setEnabled(!session.downloadPending);
        notifyDataSetChanged();
    }

    private void download() {
        if (session.downloadPending || selected.isEmpty()) return;
        JSONObject request = new JSONObject();
        try { request.put("path", session.remoteDirectory).put("names", new JSONArray(selected)); }
        catch (org.json.JSONException impossible) { throw new IllegalArgumentException(impossible); }
        session.browseFiles(request);
        updateSelection();
    }

    @Override public int getCount() { return entries.size(); }
    @Override public JSONObject getItem(int position) { return entries.get(position); }
    @Override public long getItemId(int position) { return position; }
    @Override public View getView(int position, View recycled, ViewGroup parent) {
        Row row = recycled == null ? new Row() : (Row) recycled.getTag();
        JSONObject item = getItem(position);
        boolean folder = item.optBoolean("directory");
        String name = item.optString("name");
        row.name.setText(name);
        row.name.setTextColor(folder ? ui.blue : ui.ink);
        row.size.setText(folder ? "›" : Formatter.formatShortFileSize(ui.context, item.optLong("size")));
        row.check.setVisibility(folder ? View.GONE : View.VISIBLE);
        row.check.setChecked(selected.contains(name));
        row.check.setEnabled(selected.size() < 256 || row.check.isChecked());
        return row.root;
    }

    private final class Row {
        final LinearLayout root = ui.row();
        final TextView name = ui.text("", 14, false), size = ui.text("", 12, false);
        final CheckBox check = new CheckBox(ui.context);
        Row() {
            root.setTag(this);
            root.setMinimumHeight(ui.dp(46));
            name.setMaxLines(2);
            name.setEllipsize(TextUtils.TruncateAt.END);
            size.setTextColor(ui.secondary);
            check.setClickable(false);
            check.setFocusable(false);
            root.addView(name, new LinearLayout.LayoutParams(0, -2, 1));
            root.addView(size);
            root.addView(check);
        }
    }
}
