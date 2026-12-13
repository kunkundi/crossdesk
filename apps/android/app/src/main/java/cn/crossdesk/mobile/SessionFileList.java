package cn.crossdesk.mobile;

import android.content.res.ColorStateList;
import android.graphics.drawable.ColorDrawable;
import android.graphics.drawable.InsetDrawable;
import android.text.SpannableString;
import android.text.Spanned;
import android.text.TextUtils;
import android.text.style.ForegroundColorSpan;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.BaseAdapter;
import android.widget.LinearLayout;
import android.widget.ListView;
import android.widget.ProgressBar;
import android.widget.TextView;
import java.io.File;
import java.util.function.Consumer;

/** Only the visible transfer rows need views, even for a large document selection. */
final class SessionFileList extends BaseAdapter {
    private final MobileUi ui;
    private final SessionFiles files;
    private final Consumer<File> save;
    private final Consumer<SessionFiles.Transfer> retry;
    private final TextView count;
    private final LinearLayout heading;

    SessionFileList(MobileUi ui, SessionFiles files, Consumer<File> save,
                    Consumer<SessionFiles.Transfer> retry) {
        this.ui = ui;
        this.files = files;
        this.save = save;
        this.retry = retry;
        heading = ui.row();
        heading.addView(ui.text(L10n.tr("传输记录"), 14, true));
        count = ui.text("", 12, true);
        count.setTextColor(ui.secondary);
        count.setGravity(Gravity.CENTER);
        count.setBackground(ui.background(ui.input, 10));
        count.setPadding(ui.dp(7), 0, ui.dp(7), 0);
        heading.addView(new View(ui.context), ui.size(7, 1));
        heading.addView(count, ui.size(-2, 20));
    }

    void attach(LinearLayout menu) {
        menu.addView(heading, ui.size(-1, 36));
        LinearLayout empty = ui.column();
        empty.setGravity(Gravity.CENTER);
        empty.addView(ui.icon("history", ui.mutedIcon), ui.size(36, 36));
        ui.gap(empty, 10);
        TextView hint = ui.text(L10n.tr("暂无传输记录"), 14, false);
        hint.setTextColor(ui.secondary);
        empty.addView(hint);
        menu.addView(empty, new LinearLayout.LayoutParams(-1, 0, 1));
        ListView list = new ListView(ui.context);
        list.setEmptyView(empty);
        list.setDivider(new InsetDrawable(new ColorDrawable(ui.line), ui.dp(52), 0, 0, 0));
        list.setDividerHeight(1);
        list.setItemsCanFocus(true);
        list.setAdapter(this);
        menu.addView(list, new LinearLayout.LayoutParams(-1, 0, 1));
        notifyDataSetChanged();
    }

    @Override public void notifyDataSetChanged() {
        heading.setVisibility(files.size() == 0 ? View.GONE : View.VISIBLE);
        count.setText(String.valueOf(files.size()));
        super.notifyDataSetChanged();
    }

    @Override public int getCount() { return files.size(); }
    @Override public SessionFiles.Transfer getItem(int position) { return files.get(position); }
    @Override public long getItemId(int position) { return getItem(position).number; }
    @Override public boolean hasStableIds() { return true; }

    @Override public View getView(int position, View recycled, ViewGroup parent) {
        Row row = recycled == null ? new Row() : (Row) recycled.getTag();
        row.bind(getItem(position));
        return row.root;
    }

    private final class Row {
        final LinearLayout root = ui.row();
        final FileUi.Badge badge = new FileUi.Badge(ui, 40);
        final TextView name = ui.text("", 14, true);
        final TextView status = ui.text("", 12, false);
        final ProgressBar progress = new ProgressBar(ui.context, null, android.R.attr.progressBarStyleHorizontal);
        final TextView action = ui.action("", ui.blue, this::act);
        SessionFiles.Transfer item;

        Row() {
            root.setTag(this);
            root.setMinimumHeight(ui.dp(69));
            root.setPadding(0, ui.dp(8), 0, ui.dp(8));
            root.addView(badge);
            LinearLayout text = ui.column();
            text.setPadding(ui.dp(12), 0, ui.dp(6), 0);
            name.setSingleLine();
            name.setEllipsize(TextUtils.TruncateAt.MIDDLE);
            text.addView(name);
            ui.gap(text, 4);
            status.setTextColor(ui.secondary);
            text.addView(status);
            progress.setProgressTintList(ColorStateList.valueOf(ui.blue));
            progress.setProgressBackgroundTintList(ColorStateList.valueOf(ui.line));
            text.addView(progress, ui.size(-1, 8));
            root.addView(text, new LinearLayout.LayoutParams(0, -2, 1));
            action.setTextSize(13);
            action.setMinHeight(ui.dp(36));
            action.setMinWidth(ui.dp(58));
            action.setMaxWidth(ui.dp(104));
            action.setPadding(ui.dp(6), 0, ui.dp(6), 0);
            root.addView(action, ui.size(-2, -2));
        }

        void bind(SessionFiles.Transfer entry) {
            item = entry;
            badge.bind(entry.name, false);
            name.setText(entry.name);
            name.setTooltipText(entry.name);
            String prefix = "#" + entry.number + "  " + L10n.tr(entry.sending() ? "发送" : "接收") + "  ·  ";
            SpannableString caption = new SpannableString(prefix + entry.status());
            int statusColor = switch (entry.state) {
                case FAILED, SAVE_FAILED -> ui.red;
                case COMPLETED, SAVED -> ui.green;
                case TRANSFERRING -> ui.blue;
                default -> ui.secondary;
            };
            caption.setSpan(new ForegroundColorSpan(statusColor), prefix.length(), caption.length(), Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
            status.setText(caption);
            progress.setVisibility(entry.state == SessionFiles.State.TRANSFERRING ? View.VISIBLE : View.GONE);
            progress.setProgress(entry.percent);
            boolean canRetry = entry.sending() && entry.state == SessionFiles.State.FAILED && retry != null;
            action.setVisibility(entry.canSave() || canRetry ? View.VISIBLE : View.GONE);
            if (action.getVisibility() == View.GONE) return;
            int color = entry.state == SessionFiles.State.COMPLETED ? ui.blue : ui.red;
            if (action.getBackground() == null || color != action.getCurrentTextColor()) {
                action.setTextColor(color);
                action.setBackground(ui.background(FileUi.tint(color), 10));
            }
            action.setText(L10n.tr(entry.state == SessionFiles.State.COMPLETED ? "保存" : "重试"));
            action.setContentDescription(action.getText() + " · " + entry.name + " · #" + entry.number);
        }

        void act() {
            if (item.canSave()) save.accept(item.file);
            else if (item.sending() && retry != null) retry.accept(item);
        }
    }
}
