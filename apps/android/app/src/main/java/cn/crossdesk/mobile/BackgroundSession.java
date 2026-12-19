package cn.crossdesk.mobile;

import android.content.Context;
import org.json.JSONArray;
import org.json.JSONObject;
import java.util.UUID;

/** Main-thread session state; never retains a stopped Activity or its Views. */
final class BackgroundSession implements NativeSession.Listener {
    final Context context;
    final NativeSession session;
    // Own the identity connection only while the Activity is stopped.
    NativeSession signaling;
    final String token = UUID.randomUUID().toString();
    final String host, remote;
    final int port;
    NativeSession.Listener view;
    String identity = "", platform = "", clipboard = "", endReason = "";
    JSONArray displays = new JSONArray();
    RemoteVideoSettings videoSettings;
    RemoteDisplayResolutions displayResolutions=new RemoteDisplayResolutions();
    int signalState, selectedDisplay, width, height;
    boolean muted, remoteServiceAvailable, background, ended;

    BackgroundSession(Context context, NativeSession session, String host, int port, String remote) {
        this.context = context.getApplicationContext();
        this.session = session; this.host = host; this.port = port; this.remote = remote;
    }
    void attach(NativeSession.Listener listener) { view = listener; }
    void detach(NativeSession.Listener listener) { if (view == listener) view = null; }
    void setBackground(boolean value) {
        if (background == value || ended) return;
        background = value;
        // With no visible window, release rendering buffers and stop remote
        // audio. The RTC/control connection and file transfers remain alive.
        if (value) {
            session.surface(null);
            session.stopCamera();
        }
        session.control(2, value || muted ? 0 : 1);
        RemoteSessionService.refresh(this);
    }
    void finish(String reason) {
        if (ended) return;
        ended = true; endReason = reason; clipboard = "";
        session.close();
        if (signaling != null) { signaling.close(); signaling = null; }
        RemoteSessionService.release(context, this);
        NativeSession.Listener listener = view; view = null;
        if (listener != null) listener.ended(reason);
    }
    @Override public void disconnectLockChanged() { if (view != null) view.disconnectLockChanged(); }
    @Override public void ended(String reason) { finish(reason); }
    @Override public void signalingEnded(String reason) {
        signaling = null; signalState = -1; identity = "";
    }
    @Override public void passwordRejected() { finish(L10n.tr("远端访问密码已失效，请重新连接")); }
    @Override public void connected() { /* Already connected before the service takes ownership. */ }
    @Override public void status(String message) { if (view != null) view.status(message); }
    @Override public void signaling(int state, String id) {
        signalState = state; identity = id;
        if (view != null) view.signaling(state, id);
    }
    @Override public void cursorChanged(int shape, RemoteCursorBitmap bitmap, boolean positionUpdate) {
        if (view != null) view.cursorChanged(shape, bitmap, positionUpdate);
    }
    @Override public void data(JSONObject message) {
        if (view != null) { view.data(message); return; }
        RemoteDisplayResolutions.Display confirmed=displayResolutions.receive(message);
        if(confirmed!=null)session.rememberDisplayResolution(confirmed);
        if (message.optInt("type", -1) == 12 && videoSettings != null) videoSettings.receive(message);
        if (message.optInt("type", -1) == 5) {
            JSONObject service = message.optJSONObject("service_status");
            remoteServiceAvailable = service != null && service.optBoolean("available", false);
        }
        JSONObject info = message.optJSONObject("host_info");
        if (info != null) {
            platform = info.optString("platform", "");
            JSONArray values = info.optJSONArray("displays"); if (values != null) displays = values;
            if (videoSettings != null) videoSettings.setSupported(info.optBoolean("supports_video_settings", false), info.optBoolean("supports_high_frame_rate", false));
        }
    }
    @Override public void videoSize(int w, int h) {
        width = w; height = h;
        if (view != null) view.videoSize(w, h);
    }
    @Override public void clipboard(String text) { clipboard = text; if (view != null) view.clipboard(text); }
    @Override public void statistics(RemoteNetworkStatistics.Snapshot value) { if (view != null) view.statistics(value); }
    @Override public void fileBrowserChanged(JSONObject event) { if (view != null) view.fileBrowserChanged(event); }
    @Override public void filesChanged(String feedback) { if (view != null) view.filesChanged(feedback); }
    @Override public void controlFeedback(String text) { if (view != null) view.controlFeedback(text); }
    @Override public void displayResolutionFailed(long requestId) { if(view!=null)view.displayResolutionFailed(requestId);else displayResolutions.expire(requestId); }
    @Override public void microphoneChanged() { if (view != null) view.microphoneChanged(); }
    @Override public void cameraChanged() { if (view != null) view.cameraChanged(); }
    @Override public void windowsUnlockChanged() { if (view != null) view.windowsUnlockChanged(); }
    @Override public void privacyChanged() { if (view != null) view.privacyChanged(); }
    @Override public void presence(JSONObject message) { if (view != null) view.presence(message); }
    @Override public void announcement(JSONObject message) { if (view != null) view.announcement(message); }
    @Override public void announcementFailed(String id) { if (view != null) view.announcementFailed(id); }
}
