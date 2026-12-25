package cn.crossdesk.mobile;

import org.json.JSONObject;

/** Host-confirmed privacy state; all access belongs to the main thread. */
final class RemotePrivacyScreen {
    private boolean userDesktop = true, lockScreenSupported;
    boolean isUserDesktop() { return userDesktop; }
    boolean desktopAvailable() { return userDesktop || lockScreenSupported; }
    boolean received, supported, inputBlockSupported, overlay, inputBlocked, remotePaused, pending;
    boolean unlockNotice;
    long localUnlockRevision;
    int state;
    long revision, requestRevision, requestId, receivedAt, requestedAt;
    String reason = "", failure = "";
    private String lastHostFailure;
    private boolean sawFailureAtRevision;

    void setInteractiveStage(String stage) {
        userDesktop = !"lock-screen".equals(stage) &&
                !"credential-ui".equals(stage) && !"secure-desktop".equals(stage);
    }

    void receive(JSONObject message, long now) {
        try {
            if (message.getInt("type") != 10) return;
            JSONObject value = message.getJSONObject("privacy_status");
            int next = value.getInt("state");
            long rev = value.getLong("revision");
            if (next < 0 || next > 5 || rev < 0 || rev > 0xffffffffL ||
                    received && (int)(rev - revision) < 0) return;
            boolean support = value.getBoolean("supported"), cover = value.getBoolean("overlay_active");
            boolean paused = value.getBoolean("remote_paused");
            if (next == 3 && (!support || !cover || paused)) return;
            boolean blockSupport = value.getBoolean("input_block_supported"), blocked = value.getBoolean("input_blocked");
            String detail = value.getString("reason");
            long unlock = value.has("local_unlock_revision") ? value.getLong("local_unlock_revision") : 0;
            if (unlock < 0 || unlock > 0xffffffffL) return;
            boolean locallyUnlocked = received && (int)(unlock - localUnlockRevision) > 0;
            if (locallyUnlocked) unlockNotice = true;
            if (next == 3) unlockNotice = false;
            // The host can temporarily report unsupported without changing the revision.
            if (rev != revision) sawFailureAtRevision = false;
            if (next == 5) {
                if (!sawFailureAtRevision) lastHostFailure = detail;
                sawFailureAtRevision = true;
            } else if (locallyUnlocked || next == 2 || next == 3) {
                lastHostFailure = null;
            }
            localUnlockRevision = unlock;
            state = next; revision = rev; supported = support; overlay = cover; remotePaused = paused;
            lockScreenSupported = support && Boolean.TRUE.equals(value.opt("lock_screen_supported"));
            inputBlockSupported = blockSupport; inputBlocked = blocked; reason = detail;
            received = true; receivedAt = now; failure = "";
            if (pending && (int)(revision - requestRevision) > 0 && state != 2 && state != 4) pending = false;
        } catch (org.json.JSONException ignored) { }
    }
    boolean active() { return overlay || remotePaused || state == 2 || state == 3 || state == 4; }
    boolean fresh(long now) { return received && now - receivedAt <= 5000; }
    boolean enabled(long now) { return fresh(now) && state == 3 && overlay && !remotePaused; }
    String buttonTitle(long now) {
        if (enabled(now)) return L10n.tr("隐私屏已开启");
        if (fresh(now) && supported && state == 1 && !active()) return L10n.tr("隐私屏已关闭");
        return L10n.tr("隐私屏");
    }
    String sessionWarning(long now) {
        if (lastHostFailure != null && fresh(now) && state == 1 && !active()) {
            return L10n.tr("当前屏幕未受保护，被控电脑前的人可能看到你的操作。");
        }
        boolean awaitingConfirmation = (state == 2 || state == 3) && (!fresh(now) || !desktopAvailable());
        if (lastHostFailure != null || awaitingConfirmation) {
            return L10n.tr("暂时无法确认隐私保护，被控电脑前的人可能看到你的操作。");
        }
        return "";
    }
    String feedback(long now) {
        if (!desktopAvailable()) return "";
        if (failure.isEmpty() && (pending || fresh(now) && (state == 2 || state == 4))) return "";
        if (failure.isEmpty() && fresh(now) && supported) {
            if (enabled(now)) return "";
            if (state == 1 && !active()) {
                return lastHostFailure == null ? "" : withDetail(L10n.tr("隐私屏异常"), lastHostFailure);
            }
        }
        return withDetail(status(now), detail(now));
    }
    private static String withDetail(String status, String detail) {
        return detail.isEmpty() ? status : status + "：" + detail;
    }
    boolean canToggle(long now) {
        return desktopAvailable() && !pending && fresh(now) && state != 4 && (active() || supported && state == 1);
    }
    boolean canLock(long now) {
        return desktopAvailable() && !pending && fresh(now) && supported;
    }
    long begin(long now) { return begin(now, false); }
    long begin(long now, boolean lock) {
        tick(now);
        if (!(lock ? canLock(now) : canToggle(now))) return -1;
        pending = true; requestedAt = now; requestRevision = revision; failure = "";
        lastHostFailure = null;
        return ++requestId;
    }
    void failed(long id) {
        if (pending && requestId == id) { pending = false; failure = L10n.tr("指令发送失败，请重试"); }
    }
    void tick(long now) {
        if (pending && now - requestedAt >= 15000) {
            pending = false; failure = L10n.tr("请求超时，尚未确认电脑的隐私屏状态");
        }
    }
    String status(long now) {
        if (!failure.isEmpty()) return failure;
        if (!received) return L10n.tr("等待电脑返回隐私屏状态；旧版电脑端可能不支持");
        if (!fresh(now)) return L10n.tr("隐私屏状态已过期，等待电脑确认");
        if (state == 2) return L10n.tr("正在开启隐私屏…");
        if (state == 4) return L10n.tr("正在关闭隐私屏…");
        if (pending) return L10n.tr("指令已发送，等待电脑确认…");
        if (state == 5) return L10n.tr("隐私屏异常");
        if (!supported || state == 0) return L10n.tr("隐私屏暂不可用");
        if (state == 3 && overlay && !remotePaused)
            return L10n.tr("隐私屏已开启");
        return state == 1 && !active() ? L10n.tr("隐私屏已关闭") : L10n.tr("隐私屏状态待确认");
    }
    String detail(long now) {
        return fresh(now) && (state == 0 || state == 5 || !supported) ? reason : "";
    }
}
