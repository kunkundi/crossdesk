package cn.crossdesk.mobile;

import android.graphics.Color;
import android.graphics.drawable.GradientDrawable;
import android.text.TextUtils;
import android.text.format.Formatter;
import android.view.View;
import android.view.ViewGroup;
import android.widget.BaseAdapter;
import android.widget.LinearLayout;
import android.widget.ListView;
import android.widget.TextView;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import org.json.JSONArray;
import org.json.JSONObject;

/** A selection belongs to one remote directory. Transfers outlive this panel. */
final class RemoteFileList extends BaseAdapter {
    private final MobileUi ui;
    private final NativeSession session;
    private final Runnable showTransfers;
    private final ListView list;
    private final TextView location, feedback, count, total;
    private final LinearLayout locationBar, navigation, footer;
    private final View download;
    private final ArrayList<JSONObject> entries = new ArrayList<>();
    private final LinkedHashMap<String, Long> selected = new LinkedHashMap<>();
    private String parent = "@roots";
    private JSONObject lastRequest;

    RemoteFileList(MobileUi ui, LinearLayout menu, NativeSession session, Runnable showTransfers) {
        this.ui = ui;
        this.session = session;
        this.showTransfers = showTransfers;
        locationBar = ui.row();
        locationBar.setBackground(ui.background(ui.input, 10));
        locationBar.setPadding(ui.dp(10), 0, ui.dp(10), 0);
        locationBar.addView(ui.icon("display", ui.secondary), ui.size(17, 17));
        location = ui.text("", 13, false);
        location.setPaddingRelative(ui.dp(8), 0, 0, 0);
        location.setSingleLine();
        location.setEllipsize(TextUtils.TruncateAt.MIDDLE);
        locationBar.addView(location, new LinearLayout.LayoutParams(0, -2, 1));
        menu.addView(locationBar, ui.size(-1, 36));
        navigation = ui.row();
        nav("home", L10n.tr("主目录"), () -> open("", null));
        nav("drive", L10n.tr("磁盘"), () -> open("@roots", null));
        nav("up", L10n.tr("上级目录"), () -> open(parent, null));
        navigation.addView(ui.iconButton("refresh", L10n.tr("刷新"),
                () -> open(session.remoteDirectory, null)), ui.size(40, 40));
        menu.addView(navigation);
        ui.divider(menu);
        ui.gap(menu, 6);
        feedback = ui.action("", ui.blue, this::reload);
        feedback.setTextSize(13);
        feedback.setMinHeight(ui.dp(36));
        feedback.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
        menu.addView(feedback);
        list = new ListView(ui.context);
        list.setDivider(null);
        list.setAdapter(this);
        list.setOnItemClickListener((view, row, position, id) -> select(getItem(position)));
        list.setOnItemLongClickListener((view, row, position, id) -> {
            android.widget.Toast.makeText(ui.context, getItem(position).optString("name"),
                    android.widget.Toast.LENGTH_SHORT).show();
            return true;
        });
        menu.addView(list, new LinearLayout.LayoutParams(-1, 0, 1));
        footer = ui.row();
        footer.setPadding(ui.dp(4), ui.dp(8), 0, 0);
        LinearLayout summary = ui.column();
        count = ui.text("", 14, true);
        total = ui.text("", 12, false);
        total.setTextColor(ui.secondary);
        summary.addView(count);
        ui.gap(summary, 2);
        summary.addView(total);
        footer.addView(summary, new LinearLayout.LayoutParams(0, -2, 1));
        download = FileUi.button(ui, "download", L10n.tr("下载"), Color.WHITE, ui.primaryFill, this::download);
        footer.addView(download, new LinearLayout.LayoutParams(0, ui.dp(44), 1));
        menu.addView(footer);
        if (session.downloadPending) {
            message(L10n.tr("加载中…"), false);
            updateSelection();
        } else open(session.remoteDirectory, null);
    }

    private void nav(String icon, String label, Runnable click) {
        navigation.addView(FileUi.button(ui, icon, label, ui.blue, Color.TRANSPARENT, click),
                new LinearLayout.LayoutParams(0, ui.dp(46), 1));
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
                locationBar.setVisibility(View.GONE);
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
        if (selected.remove(name) == null && selected.size() < 256) selected.put(name, entry.optLong("size"));
        updateSelection();
    }

    private void updateSelection() {
        footer.setVisibility(selected.isEmpty() ? View.GONE : View.VISIBLE);
        count.setText(session.downloadPending ? L10n.tr("加载中…") : L10n.format("已选 {0} 项", selected.size()));
        long bytes = 0;
        for (long size : selected.values()) bytes += Math.min(Math.max(size, 0), Long.MAX_VALUE - bytes);
        total.setText(Formatter.formatShortFileSize(ui.context, bytes));
        download.setEnabled(!session.downloadPending);
        download.setAlpha(session.downloadPending ? .5f : 1f);
        notifyDataSetChanged();
    }

    private void download() {
        if (session.downloadPending || selected.isEmpty()) return;
        JSONObject request = new JSONObject();
        try { request.put("path", session.remoteDirectory).put("names", new JSONArray(selected.keySet())); }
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
        boolean checked = !folder && selected.containsKey(name);
        row.badge.bind(name, folder);
        row.name.setText(name);
        row.size.setText(folder ? "" : Formatter.formatShortFileSize(ui.context, item.optLong("size")));
        row.check.setName(folder ? "chevron" : "check");
        row.check.setColor(folder ? ui.secondary : checked ? Color.WHITE : Color.TRANSPARENT);
        row.check.setBackground(folder ? null : checked ? row.filled : row.ring);
        row.folder = folder;
        row.checked = checked;
        row.root.setBackground(checked ? row.highlight : null);
        row.root.setAlpha(folder || checked || selected.size() < 256 ? 1f : .5f);
        return row.root;
    }

    private final class Row {
        final LinearLayout root = new LinearLayout(ui.context) {
            @Override public void onInitializeAccessibilityNodeInfo(android.view.accessibility.AccessibilityNodeInfo info) {
                super.onInitializeAccessibilityNodeInfo(info);
                info.setCheckable(!folder);
                info.setChecked(checked);
            }
        };
        final FileUi.Badge badge = new FileUi.Badge(ui, 34);
        final TextView name = ui.text("", 14, false), size = ui.text("", 12, false);
        final MobileUi.Icon check = ui.icon("check", ui.blue);
        final GradientDrawable ring = ui.background(Color.TRANSPARENT, 10);
        final GradientDrawable filled = ui.background(ui.primaryFill, 10);
        final GradientDrawable highlight = ui.background(FileUi.tint(ui.blue), 12);
        boolean folder, checked;
        Row() {
            root.setTag(this);
            root.setGravity(android.view.Gravity.CENTER_VERTICAL);
            root.setMinimumHeight(ui.dp(50));
            root.setPadding(ui.dp(7), ui.dp(5), ui.dp(9), ui.dp(5));
            root.addView(badge);
            name.setPaddingRelative(ui.dp(10), 0, ui.dp(4), 0);
            name.setSingleLine();
            name.setEllipsize(TextUtils.TruncateAt.MIDDLE);
            size.setTextColor(ui.secondary);
            size.setPaddingRelative(0, 0, ui.dp(10), 0);
            ring.setStroke(ui.dp(1.5f), ui.mutedIcon);
            check.setPadding(ui.dp(2), ui.dp(2), ui.dp(2), ui.dp(2));
            root.addView(name, new LinearLayout.LayoutParams(0, -2, 1));
            root.addView(size);
            root.addView(check, ui.size(20, 20));
        }
    }
}
