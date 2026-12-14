package cn.crossdesk.mobile;

import android.net.Uri;
import java.io.File;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Collection;
import java.util.HashMap;
import java.util.Map;
import java.util.function.Consumer;

/** Main-thread transfer history owned by the session, independent of its current Activity. */
final class SessionFiles {
    enum State { QUEUED, READING, TRANSFERRING, COMPLETED, FAILED, SAVING, SAVED, SAVE_FAILED }

    static final class Transfer {
        final int number;
        final Uri source;
        String name;
        State state;
        int percent;
        File file;
        private long wireId;

        private Transfer(int number, Uri source, String name) {
            this.number = number;
            this.source = source;
            this.name = name;
            state = sending() ? State.QUEUED : State.TRANSFERRING;
        }

        boolean sending() { return source != null; }
        boolean canSave() { return file != null && (state == State.COMPLETED || state == State.SAVE_FAILED); }

        String status() {
            return switch (state) {
                case QUEUED -> L10n.tr("等待发送");
                case READING -> L10n.tr("正在读取所选文件…");
                case TRANSFERRING -> percent + "%";
                case COMPLETED -> L10n.tr("已完成");
                case FAILED -> L10n.tr("失败");
                case SAVING -> L10n.tr("正在保存…");
                case SAVED -> L10n.tr("文件已保存");
                case SAVE_FAILED -> L10n.tr("文件保存失败，请重试");
            };
        }

        String summary() {
            if (state == State.FAILED) return L10n.format("{0} 传输失败", name);
            return L10n.tr(sending() ? "发送 " : "接收 ") + name + " · " + status();
        }
    }

    private final ArrayList<Transfer> history = new ArrayList<>();
    private final ArrayDeque<Transfer> pending = new ArrayDeque<>();
    private final Map<Long, Transfer> incoming = new HashMap<>();
    private final Map<File, Transfer> received = new HashMap<>();
    private final Consumer<Uri> prepare;
    private final Consumer<String> changed;
    private Transfer active, lastSend, lastReceive;
    private int total, finished, failed;
    private boolean closed, paused;

    SessionFiles(Consumer<Uri> prepare, Consumer<String> changed) {
        this.prepare = prepare;
        this.changed = changed;
    }

    int size() { return history.size(); }
    Transfer get(int position) { return history.get(position); }

    void enqueue(Collection<Uri> uris) {
        if (closed || uris.isEmpty()) return;
        for (Uri uri : uris) {
            Transfer item = new Transfer(size() + 1, uri, SessionDocuments.safeName(uri.getLastPathSegment()));
            history.add(item);
            pending.addLast(item);
            total++;
        }
        next("");
    }

    void retry(Transfer item) {
        if (closed || paused || !item.sending() || item.state != State.FAILED ||
                item.number > size() || get(item.number - 1) != item) return;
        // Re-read the original URI. Native code deletes the staged copy even after a failure.
        item.state = State.QUEUED;
        item.wireId = 0;
        item.percent = 0;
        pending.addLast(item);
        finished--;
        failed--;
        next("");
    }

    void pauseSending(boolean value) {
        paused = value;
        if (!paused && !pending.isEmpty()) next("");
    }

    private void next(String feedback) {
        if (!paused && active == null && !pending.isEmpty()) {
            active = lastSend = pending.removeFirst();
            active.state = State.READING;
            prepare.accept(active.source);
        }
        changed.accept(feedback);
    }

    void preparationFailed(String name) {
        if (active == null || active.state != State.READING) return;
        if (name != null) active.name = name;
        finishSend(false);
    }

    void transfer(long id, String name, double progress, boolean outgoing, File path) {
        if (closed) return;
        if (outgoing) {
            if (active == null) return;
            // Start emits 0 before any ACK. A retry receives a new ID.
            if (active.state == State.READING && progress == 0) active.wireId = id;
            if (active.wireId != id || id == 0) return;
            active.name = name;
            if (progress < 0 || progress >= 1) {
                finishSend(progress >= 1);
                return;
            }
            active.state = State.TRANSFERRING;
            active.percent = (int)(progress * 100);
            changed.accept("");
            return;
        }

        // A path becomes available only after publication. While receiving, the
        // wire ID distinguishes concurrent files even if their names coincide.
        if (path != null && received.containsKey(path)) return;
        Transfer item = incoming.get(id);
        if (item == null) {
            item = new Transfer(size() + 1, null, name);
            history.add(item);
            incoming.put(id, item);
        }
        lastReceive = item;
        item.name = name;
        if (progress < 0 || progress >= 1) {
            incoming.remove(id);
            if (progress >= 1 && path != null) {
                item.file = path;
                item.state = State.COMPLETED;
                item.percent = 100;
                received.put(path, item);
            } else item.state = State.FAILED;
            changed.accept(item.summary());
        } else {
            item.percent = (int)(progress * 100);
            changed.accept("");
        }
    }

    private void finishSend(boolean success) {
        active.state = success ? State.COMPLETED : State.FAILED;
        if (success) active.percent = 100;
        else failed++;
        finished++;
        active = null;
        if (pending.isEmpty()) changed.accept(sendStatus());
        else next(success ? "" : lastSend.summary());
    }

    String sendStatus() {
        if (total == 0) return "";
        String status = lastSend == null ? "" : lastSend.summary();
        if (total == 1) return status;
        String batch = L10n.format("已处理 {0}/{1} 项", finished, total);
        if (failed > 0) batch += " · " + L10n.format("{0} 项失败", failed);
        return status + "\n" + batch;
    }

    String receiveStatus() { return lastReceive == null ? "" : lastReceive.summary(); }

    boolean canSave(File file) {
        Transfer item = received.get(file);
        return item != null && item.canSave();
    }

    boolean beginSave(File file) {
        if (!canSave(file)) return false;
        received.get(file).state = State.SAVING;
        changed.accept("");
        return true;
    }

    void finishSave(File file, boolean success) {
        Transfer item = received.get(file);
        if (item == null || item.state != State.SAVING) return;
        item.state = success ? State.SAVED : State.SAVE_FAILED;
        changed.accept(item.status());
    }

    void close() {
        closed = true;
        pending.clear();
        incoming.clear();
        received.clear();
        history.clear();
        active = lastSend = lastReceive = null;
        total = finished = failed = 0;
    }
}
