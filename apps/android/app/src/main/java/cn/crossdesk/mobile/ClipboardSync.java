package cn.crossdesk.mobile;

import android.content.ClipData;
import android.content.ClipDescription;
import android.content.ClipboardManager;
import android.os.PersistableBundle;
import android.text.TextUtils;
import java.util.function.Consumer;

/** Main-thread clipboard state belongs to one connection, even across Activity recreation. */
final class ClipboardSync {
    private static final String REMOTE_COPY = "cn.crossdesk.mobile.REMOTE_COPY";
    private final ClipboardManager board;
    private final Consumer<String> send, report;
    private final ClipboardManager.OnPrimaryClipChangedListener listener = this::localChanged;
    private boolean enabled, focused;
    private long timestamp;

    ClipboardSync(ClipboardManager board, Consumer<String> send, Consumer<String> report) {
        this.board = board;
        this.send = send;
        this.report = report;
    }

    boolean enabled() { return enabled; }

    void setEnabled(boolean value) {
        if (value == enabled) return;
        if (!value) {
            enabled = false;
            if (focused) board.removePrimaryClipChangedListener(listener);
            return;
        }
        if (!focused) return;
        try {
            // Start with the next copy, even when sync is enabled automatically.
            ClipDescription current = board.getPrimaryClipDescription();
            timestamp = current == null ? 0 : current.getTimestamp();
            board.addPrimaryClipChangedListener(listener);
            enabled = true;
        } catch (SecurityException denied) {
            report.accept(L10n.tr("无法访问剪贴板，请重试。"));
        }
    }

    void setFocused(boolean value, boolean autoSync) {
        if (focused == value) return;
        focused = value;
        if (!enabled) {
            if (focused && autoSync) setEnabled(true);
            return;
        }
        if (!focused) {
            board.removePrimaryClipChangedListener(listener);
            return;
        }
        try {
            board.addPrimaryClipChangedListener(listener);
            localChanged(); // Copies in another app don't always generate a callback.
        } catch (SecurityException denied) {
            enabled = false;
            report.accept(L10n.tr("无法访问剪贴板，请重试。"));
        }
    }

    static String text(ClipData clip) {
        for (int i = 0; clip != null && i < clip.getItemCount(); i++) {
            CharSequence value = clip.getItemAt(i).getText();
            if (!TextUtils.isEmpty(value)) return value.toString();
        }
        return "";
    }

    // Prefer an unprocessed local change over a concurrent remote write.
    private boolean localChanged() {
        if (!enabled || !focused) return false;
        try {
            ClipDescription description = board.getPrimaryClipDescription();
            if (description == null || description.getTimestamp() == timestamp) return false;
            timestamp = description.getTimestamp();
            PersistableBundle extras = description.getExtras();
            if (extras != null && extras.getBoolean(REMOTE_COPY)) return false;
            if (extras != null && extras.getBoolean(ClipDescription.EXTRA_IS_SENSITIVE)) return true;
            if (description.hasMimeType("text/*")) {
                ClipData clip = board.getPrimaryClip();
                if (clip == null || clip.getDescription().getTimestamp() != timestamp) return true;
                String value = text(clip);
                if (!value.isEmpty()) send.accept(value);
            }
        } catch (SecurityException denied) {
            report.accept(L10n.tr("无法访问剪贴板，请重试。"));
        }
        return true;
    }

    void receive(String value) {
        if (!enabled || !focused || localChanged()) return;
        try {
            copy(value);
        } catch (SecurityException denied) {
            report.accept(L10n.tr("复制失败，请重试"));
        }
    }

    void copy(String value) {
        ClipData clip = ClipData.newPlainText("CrossDesk", value);
        // Mark both automatic and manual writes. The system can notify again
        // after classifying a clip, or after focus has moved to a dialog.
        PersistableBundle extras = new PersistableBundle();
        extras.putBoolean(REMOTE_COPY, true);
        clip.getDescription().setExtras(extras);
        board.setPrimaryClip(clip);
    }
}
