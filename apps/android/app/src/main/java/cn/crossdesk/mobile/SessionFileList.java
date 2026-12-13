package cn.crossdesk.mobile;

import android.content.res.ColorStateList;
import android.text.TextUtils;
import android.view.View;
import android.view.ViewGroup;
import android.widget.BaseAdapter;
import android.widget.LinearLayout;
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

    SessionFileList(MobileUi ui, SessionFiles files, Consumer<File> save,
                    Consumer<SessionFiles.Transfer> retry) {
        this.ui = ui;
        this.files = files;
        this.save = save;
        this.retry = retry;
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
        final TextView name = ui.text("", 13, true);
        final TextView status = ui.text("", 12, false);
        final ProgressBar progress = new ProgressBar(ui.context, null, android.R.attr.progressBarStyleHorizontal);
        final TextView action = ui.action("", ui.blue, this::act);
        SessionFiles.Transfer item;

        Row() {
            root.setTag(this);
            root.setMinimumHeight(ui.dp(64));
            root.setPadding(0, ui.dp(6), 0, ui.dp(6));
            LinearLayout text = ui.column();
            name.setMaxLines(2);
            name.setEllipsize(TextUtils.TruncateAt.END);
            text.addView(name);
            ui.gap(text, 3);
            text.addView(status);
            progress.setProgressTintList(ColorStateList.valueOf(ui.blue));
            progress.setProgressBackgroundTintList(ColorStateList.valueOf(ui.line));
            text.addView(progress, ui.size(-1, 8));
            root.addView(text, new LinearLayout.LayoutParams(0, -2, 1));
            action.setTextSize(13);
            action.setMinWidth(ui.dp(56));
            action.setMaxWidth(ui.dp(104));
            action.setPadding(ui.dp(6), 0, ui.dp(6), 0);
            root.addView(action, ui.size(-2, -2));
        }

        void bind(SessionFiles.Transfer entry) {
            item = entry;
            name.setText(entry.name);
            String direction = L10n.tr(entry.sending() ? "发送" : "接收");
            String caption = "#" + entry.number + " · " + direction + " · " + entry.status();
            status.setText(caption);
            status.setTextColor(switch (entry.state) {
                case FAILED, SAVE_FAILED -> ui.red;
                case COMPLETED, SAVED -> ui.green;
                default -> ui.secondary;
            });
            progress.setVisibility(entry.state == SessionFiles.State.TRANSFERRING ? View.VISIBLE : View.GONE);
            progress.setProgress(entry.percent);
            boolean canRetry = entry.sending() && entry.state == SessionFiles.State.FAILED && retry != null;
            action.setVisibility(entry.canSave() || canRetry ? View.VISIBLE : View.GONE);
            action.setText(L10n.tr(entry.state == SessionFiles.State.COMPLETED ? "保存" : "重试"));
            action.setContentDescription(action.getText() + " · " + entry.name + " · #" + entry.number);
        }

        void act() {
            if (item.canSave()) save.accept(item.file);
            else if (item.sending() && retry != null) retry.accept(item);
        }
    }
}
