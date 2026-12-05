package cn.crossdesk.mobile;

import android.net.Uri;
import java.io.File;
import java.util.ArrayDeque;
import java.util.Collection;
import java.util.Collections;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.function.Consumer;

/** 会话主线程状态，切到后台时继续使用同一份队列和收件记录。 */
final class SessionFiles {
    enum SaveState { READY, SAVING, SAVED, FAILED }

    private final ArrayDeque<Uri> pending = new ArrayDeque<>();
    private final Consumer<Uri> prepare;
    private final Consumer<String> changed;
    private Map<File, SaveState> received = Collections.emptyMap();
    private int total, finished, failed;
    private boolean sending;
    private String sendStatus = "", receiveStatus = "";

    SessionFiles(Consumer<Uri> prepare, Consumer<String> changed) {
        this.prepare = prepare;
        this.changed = changed;
    }

    void enqueue(Collection<Uri> uris) {
        if (uris.isEmpty()) return;
        if (!sending) total = finished = failed = 0;
        pending.addAll(uris);
        total += uris.size();
        if (sending) changed.accept("");
        else next();
    }

    private void next() {
        Uri uri = pending.pollFirst();
        if (uri == null) return;
        sending = true;
        sendStatus = L10n.tr("正在读取所选文件…");
        changed.accept("");
        prepare.accept(uri);
    }

    void transfer(String name, double progress, boolean outgoing, File path) {
        String status = progress < 0 ? L10n.format("{0} 传输失败", name)
                : L10n.tr(outgoing ? "发送 " : "接收 ") + name
                + (progress >= 1 ? L10n.tr(" · 已完成") : " · " + (int)(progress * 100) + "%");
        if (!outgoing) {
            receiveStatus = status;
            // 同名文件可能来自不同传输，只有完整路径才能识别同一份收件。
            if (progress >= 1 && path != null && !received.containsKey(path)) setSaveState(path, SaveState.READY);
            changed.accept(progress < 0 || progress >= 1 ? status : "");
            return;
        }
        if (!sending) return;
        sendStatus = status;
        if (progress >= 0 && progress < 1) {
            changed.accept("");
            return;
        }
        // 原生层只有一个出站槽位，成功或失败都要等本项结束才读取下一份。
        finished++;
        if (progress < 0) failed++;
        sending = false;
        changed.accept(progress < 0 ? status : pending.isEmpty() ? sendStatus() : "");
        next();
    }

    String sendStatus() {
        if (total <= 1) return sendStatus;
        String batch = L10n.format("已处理 {0}/{1} 项", finished, total);
        if (failed > 0) batch += " · " + L10n.format("{0} 项失败", failed);
        return sendStatus + "\n" + batch;
    }

    String receiveStatus() { return receiveStatus; }
    Map<File, SaveState> received() { return received; }
    boolean canSave(File file) {
        SaveState state = received.get(file);
        return state == SaveState.READY || state == SaveState.FAILED;
    }

    boolean beginSave(File file) {
        if (!canSave(file)) return false;
        setSaveState(file, SaveState.SAVING);
        changed.accept("");
        return true;
    }

    void finishSave(File file, boolean success) {
        if (received.get(file) != SaveState.SAVING) return;
        setSaveState(file, success ? SaveState.SAVED : SaveState.FAILED);
        changed.accept(L10n.tr(success ? "文件已保存" : "文件保存失败，请重试"));
    }

    private void setSaveState(File file, SaveState state) {
        // 仅收件列表或保存状态变动时创建快照，避免每次进度刷新重绘列表。
        Map<File, SaveState> updated = new LinkedHashMap<>(received);
        updated.put(file, state);
        received = Collections.unmodifiableMap(updated);
    }

    void close() {
        pending.clear();
        received = Collections.emptyMap();
        sending = false;
    }
}
