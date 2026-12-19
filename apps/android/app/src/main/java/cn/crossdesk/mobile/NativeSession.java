package cn.crossdesk.mobile;

import android.content.ClipboardManager;
import android.content.Context;
import android.net.Uri;
import android.os.Handler;
import android.os.Looper;
import android.util.Base64;
import android.view.Surface;
import org.json.JSONArray;
import org.json.JSONObject;
import java.nio.ByteBuffer;
import java.io.File;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.security.KeyStore;
import java.security.cert.X509Certificate;
import java.util.Collection;
import java.util.concurrent.Executors;
import java.util.concurrent.ScheduledExecutorService;
import java.util.concurrent.ScheduledFuture;
import java.util.concurrent.TimeUnit;
import javax.net.ssl.TrustManager;
import javax.net.ssl.TrustManagerFactory;
import javax.net.ssl.X509TrustManager;

final class NativeSession implements AutoCloseable {
    static final int MAX_CLIPBOARD_BYTES = 128 * 1024;
    static { System.loadLibrary("crossdesk_android"); }
    interface Listener {
        void status(String message);
        void connected();
        void ended(String reason);
        void data(JSONObject message);
        default void cursorChanged(int shape, RemoteCursorBitmap bitmap, boolean positionUpdate) { }
        void videoSize(int width, int height);
        void clipboard(String text);
        void statistics(RemoteNetworkStatistics.Snapshot value);
        default void filesChanged(String feedback) { }
        default void fileBrowserChanged(JSONObject event) { }
        default void controlFeedback(String message) { }
        default void disconnectLockChanged() { }
        default void microphoneChanged() { }
        default void cameraChanged() { }
        default void windowsUnlockChanged() { }
        default void privacyChanged() { }
        default void displayResolutionFailed(long requestId) { }
        default void signaling(int state, String deviceId) { }
        default void signalingEnded(String reason) { ended(reason); }
        default void presence(JSONObject message) { }
        default void announcement(JSONObject message) { }
        default void announcementFailed(String requestId) { }
        default void hostKeyChanged(String expected, String observed) { ended(L10n.tr("直连证书无效")); }
        default void passwordRejected() { ended(L10n.tr("远端密码错误")); }
    }
    // Serializes all peer creation/API calls/destruction, including across activities.
    private static final ScheduledExecutorService RTC = Executors.newSingleThreadScheduledExecutor(r -> new Thread(r, "CrossDesk RTC"));
    private final Handler main = new Handler(Looper.getMainLooper());
    private final Context context;
    private final String cacheDirectory;
    private volatile Listener listener;
    final ClipboardSync clipboardSync;
    private final SecretStore secrets;
    private final RemoteResolutionStore resolutionStore;
    static final String PROXY_PREFERENCE = "signalingProxy";
    final String signalingProxy;
    static final String SESSION_PROXY_PREFERENCE = "proxyRemoteSession";
    static final String FORCE_RELAY_PREFERENCE = "forceRelay";
    final boolean proxyRemoteSession;
    private final boolean forceRelay;
    private final String host, scope;
    private final boolean direct;
    private final String remote;
    private String password, identity = "";
    String expectedKey = "", verifiedKey = "";
    boolean savedCredential, windowsUnlockEnabled;
    private volatile String unlockTarget = "";
    private String unlockToSave = "";
    private String unlockDraft = "";
    boolean hasUnlockDraft() { return !unlockDraft.isEmpty(); }
    boolean hasBlankUnlockDraft() { return unlockDraft.equals("B"); }
    private boolean unlockSubmitted, unlockFromStore;
    boolean unlockAllowsBlank;
    private final Runnable unlockTimeout = () -> finishWindowsUnlock("expired");
    private volatile boolean unlockForeground;

    private final int port;
    private long handle;
    private boolean remoteUnresponsive;
    // Main-thread state follows the retained peer across Activity recreation.
    private boolean signalingResumePending;
    void markBackgrounded() { signalingResumePending = true; }
    void verifySignaling(boolean canResume) {
        boolean afterBackground = signalingResumePending && canResume;
        if (afterBackground) signalingResumePending = false;
        execute(() -> { if (handle != 0) nVerifySignaling(handle, afterBackground); });
    }
    private boolean signalReady, joining, started;
    private volatile boolean connected, supportsTextInput, supportsRelativeMouse, supportsNativeTouch, supportsNativePen;
    private volatile boolean prefersImeKeys;
    private volatile RemoteMouseInput.WheelBackend wheelBackend = RemoteMouseInput.WheelBackend.DEFAULT;
    RemoteMouseInput.WheelBackend wheelBackend() { return wheelBackend; }
    // Checked on submission so releases queued before switching retain their RTC order.
    private volatile boolean viewOnly;
    boolean isViewOnly() { return viewOnly; }
    void setViewOnly(boolean value) {
        if (viewOnly == value) return;
        viewOnly = value;
        files.pauseSending(value);
        if (value) {
            clipboardSync.setEnabled(false);
            downloadPending = false;
            execute(() -> nFileBrowser(handle, null, false, false));
            stopMicrophone();
            stopCamera();
            cancelWindowsUnlock();
            listener.windowsUnlockChanged();
        }
        listener.disconnectLockChanged();
    }
    void setUnlockForeground(boolean foreground) {
        unlockForeground = foreground;
        if (!foreground) cancelWindowsUnlock();
    }
    private void windowsUnlockEvent(JSONObject event) {
        String target = event.optString("target"), state = event.optString("state");
        if (target.isEmpty()) return;
        if (!"offer".equals(state)) {
            if (target.equals(unlockTarget)) finishWindowsUnlock(state);
            return;
        }
        if (!windowsUnlockEnabled || viewOnly || !unlockForeground) return;
        unlockTarget = target;
        unlockAllowsBlank = event.optBoolean("blank");
        main.postDelayed(unlockTimeout, 120000);
        listener.windowsUnlockChanged();
    }
    boolean hasWindowsUnlockOffer() { return !unlockTarget.isEmpty() && !unlockSubmitted; }
    private String unlockKey() { return RecentConnections.unlockKey(host + ":" + port, remote); }
    boolean trySavedWindowsUnlock() {
        if (!hasWindowsUnlockOffer()) return false;
        try {
            String saved = secrets.get(unlockKey());
            boolean pending = saved.startsWith(RecentConnections.PENDING_UNLOCK);
            String prefix = pending ? RecentConnections.PENDING_UNLOCK : unlockTarget + ":";
            if (!saved.startsWith(prefix)) return false;
            String value = saved.substring(prefix.length());
            boolean blank = value.equals("B") && unlockAllowsBlank;
            if (!blank && (!value.startsWith("P") || value.length() < 2)) return false;
            if (pending) { unlockDraft = value; return false; }
            unlockFromStore = submitWindowsUnlock(blank ? "" : value.substring(1), blank, false);
            return unlockFromStore;
        } catch (Exception error) {
            listener.controlFeedback(L10n.tr("已保存密码无法读取，请重新输入"));
            return false;
        }
    }
    boolean confirmWindowsUnlock(String password, boolean blank, boolean remember, boolean useDraft) {
        if (useDraft) {
            if (!unlockDraft.startsWith("P")) return false;
            password = unlockDraft.substring(1);
        }
        if (!submitWindowsUnlock(password, blank, remember)) return false;
        unlockFromStore = useDraft || (blank && hasBlankUnlockDraft());
        return true;
    }
    private boolean submitWindowsUnlock(String password, boolean blank, boolean remember) {
        if (!hasWindowsUnlockOffer() || closed || !connected || viewOnly || !unlockForeground ||
            blank != password.isEmpty() || (blank && !unlockAllowsBlank) || password.indexOf('\0') >= 0) return false;
        byte[] bytes = password.getBytes(StandardCharsets.UTF_8);
        if (bytes.length > 1024) {
            java.util.Arrays.fill(bytes, (byte) 0);
            return false;
        }
        String target = unlockTarget;
        unlockSubmitted = true;
        if (remember) unlockToSave = target + ":" + (blank ? "B" : "P" + password);
        main.removeCallbacks(unlockTimeout);
        main.postDelayed(unlockTimeout, 35000);
        RTC.execute(() -> {
            try {
                if (closed || !connected || viewOnly || !unlockForeground || !target.equals(unlockTarget) ||
                        !nWindowsUnlock(handle, target, bytes, blank))
                    ui(() -> { if (target.equals(unlockTarget)) finishWindowsUnlock("failed"); });
            } finally { java.util.Arrays.fill(bytes, (byte) 0); }
        });
        return true;
    }
    private void finishWindowsUnlock(String state) {
        if (unlockSubmitted) {
            if ("accepted".equals(state) && !unlockToSave.isEmpty() && !viewOnly && unlockForeground) {
                try { secrets.put(unlockKey(), unlockToSave); }
                catch (Exception error) { listener.controlFeedback(L10n.tr("无法更新本机保存的 Windows 密码。")); }
            } else if ("accepted".equals(state) && hasUnlockDraft()) {
                secrets.remove(unlockKey());
            } else if ("rejected".equals(state)) {
                if (unlockFromStore) secrets.remove(unlockKey());
                listener.controlFeedback(L10n.tr("Windows 拒绝了账号密码。请关闭此提示，在远端登录界面重试或选择 PIN。"));
            } else if ("failed".equals(state)) listener.controlFeedback(L10n.tr("无法提交 Windows 密码。"));
            else if ("expired".equals(state)) listener.controlFeedback(L10n.tr("请在远端登录界面完成解锁。"));
        }
        cancelWindowsUnlock();
        listener.windowsUnlockChanged();
    }
    void cancelWindowsUnlock() {
        main.removeCallbacks(unlockTimeout);
        unlockTarget = unlockToSave = unlockDraft = "";
        unlockSubmitted = unlockFromStore = false;
    }

    Boolean lockOnDisconnect;
    boolean otherControllersConnected, disconnectLockFailed;
    private long nextLockRequest, lockRequest, lockDeadline;
    private final Runnable lockTimeout = () -> completeDisconnectLock(lockRequest, false);
    boolean lockPending() { return lockRequest != 0; }
    void requestDisconnectLock() {
        if (closed || !connected || viewOnly || !Boolean.FALSE.equals(lockOnDisconnect)
                || otherControllersConnected || lockPending()) return;
        long request = nextLockRequest = nextLockRequest % 0xffffffffL + 1;
        lockRequest = request;
        lockDeadline = android.os.SystemClock.elapsedRealtime() + 10000;
        disconnectLockFailed = false;
        listener.disconnectLockChanged();
        main.postDelayed(lockTimeout, 10000);
        execute(() -> {
            if (viewOnly || !connected || !nDisconnectLock(handle, request))
                ui(() -> completeDisconnectLock(request, false));
        });
    }
    private void completeDisconnectLock(long request, boolean accepted) {
        if (closed || request == 0 || request != lockRequest) return;
        main.removeCallbacks(lockTimeout);
        lockRequest = 0;
        if (accepted && android.os.SystemClock.elapsedRealtime() < lockDeadline) {
            listener.ended("");
        } else {
            disconnectLockFailed = true;
            listener.disconnectLockChanged();
        }
    }
    boolean supportsMicrophone, microphoneSharing;
    private boolean windowsMicrophone;
    private volatile long microphoneRequest;
    private long nextMicrophoneRequest;
    boolean microphonePending() { return microphoneRequest != 0; }

    long beginMicrophone() {
        if (closed || !connected || viewOnly || !supportsMicrophone) return 0;
        nextMicrophoneRequest = nextMicrophoneRequest % 0xffffffffL + 1;
        microphoneRequest = nextMicrophoneRequest;
        listener.microphoneChanged();
        return microphoneRequest;
    }
    void microphonePermission(long request, boolean granted) {
        if (request == 0 || request != microphoneRequest || closed) return;
        if (!granted) {
            stopMicrophone();
            listener.controlFeedback(L10n.tr("无法使用本机麦克风。请检查默认输入设备和麦克风权限。"));
            return;
        }
        boolean windows = windowsMicrophone;
        execute(() -> {
            if (request != microphoneRequest || viewOnly || !connected) return;
            nMicrophone(handle, request, windows);
            tickMicrophone(request);
        });
    }
    private void tickMicrophone(long request) {
        if (closed || request != microphoneRequest) return;
        int delay = nTickMicrophone(handle);
        if (delay > 0) RTC.schedule(() -> tickMicrophone(request), delay, TimeUnit.MILLISECONDS);
    }
    void stopMicrophone() {
        if (microphoneRequest == 0) return;
        microphoneRequest = 0;
        microphoneSharing = false;
        execute(() -> nMicrophone(handle, 0, false));
        listener.microphoneChanged();
    }
    // Camera mapping state: default off, gated by connection/capability/view-only.
    boolean supportsCamera;
    final CameraShareState cameraState = new CameraShareState();
    private CameraCapture cameraCapture;
    private static final String CAMERA_LOCAL_ERROR =
            "无法使用默认摄像头。请检查摄像头是否被占用，并确认已授予相机权限。";
    boolean cameraPending() { return cameraState.pending(); }
    boolean cameraSharing() { return cameraState.sharing(); }
    long beginCamera() {
        if (closed || !connected || viewOnly || !supportsCamera) return 0;
        long request = cameraState.begin(true);
        if (request != 0) listener.cameraChanged();
        return request;
    }
    void cameraPermission(long request, boolean granted) {
        if (request == 0 || !cameraState.matches(request) || closed) return;
        if (!granted) {
            stopCamera();
            listener.controlFeedback(L10n.tr(CAMERA_LOCAL_ERROR));
            return;
        }
        execute(() -> {
            if (request != cameraState.request() || viewOnly || !connected || !supportsCamera) return;
            nCamera(handle, request, false);
            tickCamera(request);
        });
    }
    private void tickCamera(long request) {
        if (closed || request != cameraState.request() || !cameraState.pending()) return;
        int delay = nTickCamera(handle);
        if (delay > 0 && request == cameraState.request() && !closed)
            RTC.schedule(() -> tickCamera(request), delay, TimeUnit.MILLISECONDS);
    }
    void stopCamera() {
        long previous = cameraState.stop();
        stopCameraCapture();
        if (previous == 0) return;
        execute(() -> nCamera(handle, 0, false));
        listener.cameraChanged();
    }
    private void stopCameraCapture() {
        CameraCapture capture = cameraCapture;
        cameraCapture = null;
        if (capture != null) capture.stop();
    }
    private void startCameraCapture(final long request) {
        stopCameraCapture();
        final long captureHandle = handle;
        if (captureHandle == 0) { stopCamera(); return; }
        CameraCapture capture = new CameraCapture(context, false, new CameraCapture.Sink() {
            @Override public void frame(ByteBuffer nv12, int width, int height, long capturedMicros) {
                if (request != cameraState.request()) return;
                nCameraFrame(captureHandle, request, nv12, width, height, capturedMicros);
            }
            @Override public void failed() {
                if (request == cameraState.request() && cameraState.pending()) {
                    stopCamera();
                    listener.controlFeedback(L10n.tr(CAMERA_LOCAL_ERROR));
                }
            }
        });
        cameraCapture = capture;
        capture.start();
    }
    private void onCameraEvent(JSONObject event) {
        long request = event.optLong("request");
        boolean capturing = event.optBoolean("capturing");
        boolean sharing = event.optBoolean("sharing");
        if (!cameraState.event(request, capturing, sharing)) return;
        if (capturing) {
            // The first capturing event follows camera_status ready; the later
            // sharing event (also capturing) must not restart the capture.
            if (cameraCapture == null) {
                if (cameraState.pending() && !closed && connected && !viewOnly) startCameraCapture(request);
                else {
                    stopCamera();
                    return;
                }
            }
        } else {
            stopCameraCapture();
        }
        listener.cameraChanged();
        String error = event.optString("error");
        if (!error.isEmpty()) listener.controlFeedback(L10n.tr(error));
    }
    int cursorShape; // Main-thread state survives Activity recreation.
    RemoteCursorBitmap cursorBitmap;
    int cursorDisplay = -1;
    int frameDisplay = -1;
    float cursorX, cursorY;
    private int touchDisplay;
    final RemotePrivacyScreen privacyScreen = new RemotePrivacyScreen();
    private int signalState;
    private volatile long signalGeneration;
    private boolean presenceRequested;
    private volatile boolean closed;
    private boolean cursorPosted, pendingPositionUpdate;
    private int pendingCursorDisplay;
    private float pendingCursorX, pendingCursorY;
    private Runnable pendingAppearance;
    private final Runnable applyCursor = () -> {
        Runnable appearance;
        boolean positionUpdate;
        synchronized (this) {
            cursorPosted = false;
            appearance = pendingAppearance;
            pendingAppearance = null;
            positionUpdate = pendingPositionUpdate;
            pendingPositionUpdate = false;
            if (positionUpdate) {
                cursorDisplay = pendingCursorDisplay;
                cursorX = pendingCursorX;
                cursorY = pendingCursorY;
            }
        }
        if (closed) return;
        if (appearance != null) appearance.run();
        listener.cursorChanged(cursorShape, cursorBitmap, positionUpdate);
    };
    private Surface surface;
    // Owned by RTC along with the native peer and display selection.
    private ScheduledFuture<?> firstFrameRetry;
    private void scheduleFirstFrameRetry(int delaySeconds) {
        if (firstFrameRetry != null) firstFrameRetry.cancel(false);
        firstFrameRetry = null;
        if (closed || !connected || surface == null || !surface.isValid()) return;
        firstFrameRetry = RTC.schedule(() -> {
            firstFrameRetry = null;
            if (!closed && nRefreshWaitingVideo(handle))
                scheduleFirstFrameRetry(Math.min(8, delaySeconds * 2));
        }, delaySeconds, TimeUnit.SECONDS);
    }
    private volatile AudioPlayer audio;
    private final SessionDocuments documents;
    private boolean supportsFileBrowser;
    String remoteDirectory = "";
    boolean downloadPending;
    void browseFiles(JSONObject command) {
        if (closed || !connected || viewOnly) return;
        if (command.has("names")) {
            if (downloadPending) return;
            downloadPending = true;
        }
        byte[] request = command.toString().getBytes(StandardCharsets.UTF_8);
        execute(() -> {
            if (connected && !viewOnly) nFileBrowser(handle, request, false, supportsFileBrowser);
        });
    }
    final SessionFiles files = new SessionFiles(this::prepareFile, feedback -> listener.filesChanged(feedback));
    // Schedule on the RTC executor so every new file can wake the idle pump immediately.
    private ScheduledFuture<?> fileTick;
    private void pumpFiles() {
        if (fileTick != null) fileTick.cancel(false);
        if (closed || !connected || handle == 0) return;
        boolean sending = nPumpFiles(handle);
        fileTick = RTC.schedule(this::pumpFiles, sending ? 10 : 1000, TimeUnit.MILLISECONDS);
    }
    private final RemoteNetworkStatistics networkStatistics=new RemoteNetworkStatistics();
    private final Runnable statisticsTick=new Runnable(){public void run(){
        if(closed)return;
        privacyScreen.tick(android.os.SystemClock.elapsedRealtime());
        listener.privacyChanged();
        listener.statistics(networkStatistics.snapshot(RemoteNetworkStatistics.now()));
        if(!closed)main.postDelayed(this,1000);
    }};
    private final Runnable timeout;

    NativeSession(Context context, String host, int port, String remote, String password, Listener listener) {
        this.context = context.getApplicationContext(); this.listener = listener;
        clipboardSync = new ClipboardSync(this.context.getSystemService(ClipboardManager.class),
                this::sendAutomaticClipboard, error -> this.listener.controlFeedback(error));
        cacheDirectory = this.context.getCacheDir().getAbsolutePath();
        this.host = host; this.port = port; this.remote = remote; this.password = password;
        forceRelay = this.context.getSharedPreferences("settings", Context.MODE_PRIVATE)
                .getBoolean(FORCE_RELAY_PREFERENCE, false);
        proxyRemoteSession = this.context.getSharedPreferences("settings", Context.MODE_PRIVATE)
                .getBoolean(SESSION_PROXY_PREFERENCE, false);
        signalingProxy = this.context.getSharedPreferences("settings", Context.MODE_PRIVATE).getString(PROXY_PREFERENCE, "");
        timeout = () -> fail(remote.isEmpty() ? L10n.tr("服务器连接超时，请检查服务器地址和网络")
                : L10n.tr("连接超时，请检查设备 ID、服务器及远端在线状态"));
        direct = remote.contains(":");
        scope = host.toLowerCase(java.util.Locale.ROOT) + ":" + port;
        secrets = new SecretStore(this.context);
        resolutionStore = new RemoteResolutionStore(this.context);
        documents = new SessionDocuments(this.context);
    }
    void start() {
        if (started || closed) return;
        started = true;
        main.postDelayed(timeout, 40000);
        execute(() -> {
            try {
                boolean controllerOnly = !remote.isEmpty();
                identity = controllerOnly ? "" : secrets.get(scope);
                String certificates = controllerOnly ? "" : exportTrust().getAbsolutePath();
                File logs = new File(context.getNoBackupFilesDir(), "logs");
                if (!logs.isDirectory() && !logs.mkdirs()) throw new IllegalStateException("Log directory unavailable");
                handle = nCreate(this, host, port, identity, logs.getAbsolutePath(), certificates, trustKey(context), controllerOnly);
                if (handle == 0) { fail(L10n.tr("原生连接初始化失败")); return; }
                nFileDirectory(handle,new File(documents.directory,"received").getAbsolutePath());
                if (direct) join("");
                if (surface != null && surface.isValid()) nSurface(handle, surface);
            } catch (Exception error) { fail(L10n.tr("安全存储或证书初始化失败，请重试或清除应用数据")); }
        });
    }
    void connectAs(String deviceId) {
        if (!direct && !remote.isEmpty() && !deviceId.isEmpty()) execute(() -> join(deviceId));
    }
    boolean isClosed() { return closed; }
    // Called only on RTC, shared by every foreground/background session and UI export.
    // This key belongs to the installation, not to a signaling server or login ID.
    private static String trustKey(Context context) throws Exception {
        SecretStore store = new SecretStore(context);
        var preferences = context.getSharedPreferences("settings", Context.MODE_PRIVATE);
        String seed = store.get("device-trust:v1");
        if (seed.isEmpty()) {
            if (preferences.getBoolean("deviceTrustInitialized", false))
                throw new IllegalStateException("Device signing identity missing");
            seed = nGenerateTrustKey();
            if (seed == null) throw new IllegalStateException("Device signing identity unavailable");
            store.put("device-trust:v1", seed);
        }
        if (!preferences.edit().putBoolean("deviceTrustInitialized", true).commit())
            throw new IllegalStateException("Device signing identity marker unavailable");
        return seed;
    }
    static void pairingInfo(Context context, String deviceId, java.util.function.Consumer<JSONObject> completed) {
        Context app = context.getApplicationContext();
        RTC.execute(() -> {
            JSONObject info = null;
            try { info = new JSONObject(nTrustInfo(trustKey(app), deviceId.split("@", 2)[0])); }
            catch (Exception ignored) { }
            JSONObject result = info;
            new Handler(Looper.getMainLooper()).post(() -> completed.accept(result));
        });
    }
    // UI callbacks run on the main thread. A service-owned state can replace
    // the Activity listener without recreating either native peer.
    void setListener(Listener value) { listener = java.util.Objects.requireNonNull(value); }
    private void publishSignaling() {
        int state = signalState;
        // Only expose the public device ID, never the identity's @password suffix.
        String deviceId = identity.split("@", 2)[0];
        ui(() -> listener.signaling(state, deviceId));
    }
    private File exportTrust() throws Exception {
        TrustManagerFactory factory = TrustManagerFactory.getInstance(TrustManagerFactory.getDefaultAlgorithm());
        factory.init((KeyStore) null);
        StringBuilder pem = new StringBuilder();
        for (TrustManager manager : factory.getTrustManagers()) {
            if (manager instanceof X509TrustManager trust) {
                for (X509Certificate certificate : trust.getAcceptedIssuers()) {
                    pem.append("-----BEGIN CERTIFICATE-----\n")
                            .append(Base64.encodeToString(certificate.getEncoded(), Base64.NO_WRAP))
                            .append("\n-----END CERTIFICATE-----\n");
                }
            }
        }
        if (pem.length() == 0) throw new IllegalStateException("Empty Android trust store");
        File output = new File(context.getNoBackupFilesDir(), "trusted-roots.pem");
        Files.write(output.toPath(), pem.toString().getBytes(StandardCharsets.US_ASCII));
        return output;
    }
    private void execute(Runnable task) { RTC.execute(() -> { if (!closed) task.run(); }); }
    private void ui(Runnable task) { main.post(() -> { if (!closed) task.run(); }); }
    private void fail(String reason) {
        ui(() -> {
            if (remote.isEmpty()) listener.signalingEnded(reason);
            else listener.ended(reason);
            close();
        });
    }
    private void join(String deviceId) {
        if (handle == 0 || joining) return;
        joining = true;
        if (!nConnect(handle, deviceId, remote, password, expectedKey, savedCredential, forceRelay, windowsUnlockEnabled && !viewOnly)) fail(L10n.tr("无法发起远程连接"));
        password = "";
    }
    // Called on arbitrary native callback threads; borrowed payloads were copied by JNI.
    @SuppressWarnings("unused") private void onNativeEvent(int type, byte[] bytes) {
        execute(() -> {
            if (type == 14) {
                if (connected) nFileBrowser(handle, bytes, true, supportsFileBrowser && !viewOnly);
                return;
            }
            String value = new String(bytes, StandardCharsets.UTF_8);
            try {
                if (type == 3) {
                    if (value.contains("@")) {
                        identity = value;
                        secrets.put(scope, identity);
                    } else if (!identity.startsWith(value + "@")) identity = value;
                    publishSignaling(); return;
                }
                if (type == 6) {
                    if (!viewOnly) ui(() -> { if (!viewOnly) listener.clipboard(value); });
                    return;
                }
                JSONObject event = new JSONObject(value);
                if (type == 1) {
                    int status = event.getInt("status");
                    if (!event.getBoolean("controller")) {
                        long generation=event.optLong("generation");
                        if(signalGeneration!=generation){signalGeneration=generation;presenceRequested=false;}
                        signalState = status;
                        signalReady = status == 1;
                        if (signalReady && remote.isEmpty()) main.removeCallbacks(timeout);
                        publishSignaling();
                    }
                    if (connected) return; // ICE and media have an independent lifetime.
                    if (status == 6) fail(L10n.tr("服务器 TLS 证书校验失败"));
                    else if (status == 2) fail(L10n.tr("服务器登录失败，请检查服务器地址和网络"));
                    else if (!remote.isEmpty() && status == 7) ui(() -> listener.status(L10n.tr("服务器升级中")));
                    else if (!remote.isEmpty() && (status == 0 || status == 4)) ui(() -> listener.status(L10n.tr("正在连接信令服务器…")));
                } else if (type == 11 && !connected && remote.equals(event.optString("transmission_id"))) {
                    remoteUnresponsive = "REMOTE_UNRESPONSIVE".equals(event.optString("error_code"));
                    if (!remoteUnresponsive) {
                        String progress = "checking".equals(event.optString("status"))
                            ? L10n.tr("正在确认设备状态…") : L10n.tr("正在建立远程连接");
                        ui(() -> listener.status(progress));
                    }
                } else if (type == 2) {
                    int status = event.getInt("status");
                    String detail = event.optString("detail");
                    // Any transport status other than connected ends camera sharing
                    // (including reconnects); release the camera before teardown.
                    if (status != 1) ui(this::stopCamera);
                    if (direct && detail.startsWith("HostKeyChanged:")) {
                        ui(() -> { listener.hostKeyChanged(expectedKey,detail.substring(15)); close(); });
                        return;
                    }
                    if (status == 1) {
                        if (connected) return; // Repeated transport readiness is the same desktop session.
                        verifiedKey = detail;
                        connected = true; main.removeCallbacks(timeout);
                        nReady(handle,BuildConfig.VERSION_NAME,resolutionStore.load(host,port,remote).toString().getBytes(StandardCharsets.UTF_8));
                        scheduleFirstFrameRetry(1);
                        audio = new AudioPlayer();
                        nControl(handle, 2, 1);
                        pumpFiles();
                        ui(() -> { listener.connected(); if (!closed) statisticsTick.run(); });
                    } else if (status == 0 || status == 2) ui(() -> listener.status(L10n.tr("正在建立安全连接…")));
                    else if (status == 6) ui(() -> { listener.passwordRejected(); close(); });
                    else {
                        String[] reasons = {"", "", "", L10n.tr("连接已断开"), L10n.tr("连接失败"), L10n.tr("远端已关闭连接"),
                                L10n.tr("远端密码错误"), L10n.tr("找不到该设备 ID"), L10n.tr("远端当前不可用"), L10n.tr("无法通过代理取得中继地址")};
                        if (remoteUnresponsive && status == 8) fail(L10n.tr("对端未响应，请确认设备在线后重试。"));
                        else if (direct && status == 4) {
                            String[] lines = (detail.isEmpty() ? "IP 直连失败，请检查电脑的直连地址和网络。" : detail).split("\n");
                            for (int i = 0; i < lines.length; i++) lines[i] = L10n.tr(lines[i]);
                            fail(String.join("\n", lines));
                        }
                        else fail(status >= 0 && status < reasons.length ? reasons[status] : L10n.tr("连接已结束"));
                    }
                } else if (type == 13) {
                    ui(() -> windowsUnlockEvent(event));
                } else if (type == 12) {
                    ui(() -> {
                        if (event.optLong("request") != microphoneRequest) return;
                        microphoneSharing = event.optBoolean("sharing");
                        if (!microphoneSharing) microphoneRequest = 0;
                        listener.microphoneChanged();
                        String error = event.optString("error");
                        if (!error.isEmpty()) listener.controlFeedback(L10n.tr(error));
                    });
                } else if (type == 16) {
                    ui(() -> onCameraEvent(event));
                } else if (type == 4) {
                    if(event.optInt("type",-1)==14){
                        JSONObject codec = event.getJSONObject("video_codec");
                        networkStatistics.receiveVideoStatus(codec.getString("encoder"), codec.optString("capture_method"));
                        return;
                    }
                    JSONObject info=event.optJSONObject("host_info");
                    if(info!=null){
                        String version = info.optString("app_version");
                        String platform = info.optString("platform");
                        networkStatistics.receiveHost(platform, nValidAppVersion(version) ? version : "");
                        // The first audio request can arrive before the host admits this controller.
                        AudioPlayer player = audio;
                        if (player != null) nControl(handle, 2, player.isEnabled() ? 1 : 0);
                        supportsFileBrowser = info.optBoolean("supports_file_browser");
                        if (!supportsFileBrowser) nFileBrowser(handle, null, false, false);
                        // Older Macs accept text but cannot report an active input method.
                        prefersImeKeys = "windows".equals(platform) ||
                                ("macos".equals(platform) && info.optBoolean("prefers_ime_keys", true));
                        supportsTextInput=info.optBoolean("supports_text_input",false);
                        supportsNativePen = info.optBoolean("supports_native_pen", false);
                        supportsNativeTouch = info.optBoolean("supports_native_touch", false);
                        supportsRelativeMouse = info.optBoolean("supports_relative_mouse", false);
                        if ("linux".equals(platform)) {
                            // Linux hosts predating the backend hint use the X11 wheel convention here.
                            wheelBackend = info.optBoolean("uses_wayland_pointer")
                                    ? RemoteMouseInput.WheelBackend.WAYLAND : RemoteMouseInput.WheelBackend.X11;
                        } else {
                            wheelBackend = RemoteMouseInput.WheelBackend.DEFAULT;
                        }
                    }
                    ui(() -> {
                        if (info != null) {
                            Object policy = info.opt("lock_on_disconnect");
                            lockOnDisconnect = policy instanceof Boolean ? (Boolean)policy : null;
                            otherControllersConnected = info.optBoolean("other_controllers_connected");
                            listener.disconnectLockChanged();
                            supportsMicrophone = info.optBoolean("supports_microphone");
                            windowsMicrophone = "windows".equals(info.optString("platform"));
                            if (!supportsMicrophone) stopMicrophone();
                            boolean cameraSupported = info.optBoolean("supports_camera_mapping");
                            if (supportsCamera != cameraSupported) {
                                supportsCamera = cameraSupported;
                                listener.cameraChanged();
                            }
                            if (!supportsCamera) stopCamera();
                        }
                        if (event.optInt("type", -1) == 23) {
                            completeDisconnectLock(event.optLong("request_id"), event.optBoolean("accepted"));
                            return;
                        }
                        if(event.optInt("type",-1)==10){
                            privacyScreen.receive(event,android.os.SystemClock.elapsedRealtime());
                            listener.privacyChanged();
                        } else if(event.optInt("type",-1)==5){
                            JSONObject service=event.optJSONObject("service_status");
                            privacyScreen.setInteractiveStage(service==null?"":service.optString("interactive_stage",""));
                            listener.privacyChanged();
                        }
                        listener.data(event);
                    });
                }
                else if (type == 5) {
                    int width = event.getInt("width"), height = event.getInt("height");
                    int display = event.getInt("display");
                    ui(() -> {
                        frameDisplay = display;
                        listener.videoSize(width, height);
                    });
                } else if (type == 7) networkStatistics.receive(new RemoteNetworkStatistics.Report(event),RemoteNetworkStatistics.now());
                else if (type == 8 && signalReady) ui(() -> listener.announcement(event));
                else if (type == 9 && signalReady && presenceRequested) {
                    long generation=event.optLong("generation");
                    if(generation==signalGeneration)ui(()->{if(generation==signalGeneration)listener.presence(event);});
                } else if (type == 15) {
                    ui(() -> {
                        String state = event.optString("state");
                        if (state.equals("queued") || state.equals("failed") || state.equals("unsupported"))
                            downloadPending = false;
                        if (!viewOnly) listener.fileBrowserChanged(event);
                    });
                } else if(type==10){
                    long id=event.getLong("id");
                    String name=event.getString("name"),path=event.optString("path");
                    double progress=event.getDouble("progress");boolean sending=event.getBoolean("sending");
                    ui(()->files.transfer(id,name,progress,sending,path.isEmpty()?null:new File(path)));
                }
            } catch (Exception error) {
                if (type == 3) fail(L10n.tr("设备身份保存失败，请检查安全存储"));
            }
        });
    }
    // A move must not displace a pending bitmap change before the UI runs.
    @SuppressWarnings("unused") private synchronized void onNativeCursor(
            int shape, int[] colors, int width, int height, int hotX, int hotY, float scale,
            boolean appearanceChanged, boolean positionUpdate, int display,
            float x, float y, float visualX, float visualY) {
        if (closed) return;
        // Only the viewer uses glyph offsets. Mouse input needs the exact hotspot.
        boolean viewer = viewOnly;
        if (positionUpdate || viewer) {
            pendingPositionUpdate = true;
            pendingCursorDisplay = display;
            pendingCursorX = viewer ? visualX : x;
            pendingCursorY = viewer ? visualY : y;
        }
        if (appearanceChanged) pendingAppearance = () -> {
            cursorShape = shape;
            cursorBitmap = colors == null ? null : new RemoteCursorBitmap(colors, width, height, hotX, hotY, scale);
        };
        if (!cursorPosted) cursorPosted = main.post(applyCursor);
    }
    @SuppressWarnings("unused") private void onNativeAudio(byte[] pcm) {
        AudioPlayer player = audio;
        if (!closed && player != null) player.offer(pcm);
    }
    @SuppressWarnings("unused") private void onNativeVideoFrame(long id,double latency,int width,int height){
        if(!closed)networkStatistics.frame(id,latency,width,height,RemoteNetworkStatistics.now());
    }
    void videoSettings(RemoteVideoSettings.Values settings,long requestId){
        if(!settings.valid()||requestId<0||requestId>0xffffffffL)return;
        execute(()->{if(connected&&!nVideoSettings(handle,settings.quality,settings.frameRate,requestId))ui(()->listener.data(settings.status(requestId,false)));});
    }
    void displayResolution(RemoteDisplayResolutions.Request request){
        execute(()->{if(viewOnly||!connected||!nDisplayResolution(handle,request.displayId,request.displayKey,request.mode.width,request.mode.height,request.id))ui(()->listener.displayResolutionFailed(request.id));});
    }
    void rememberDisplayResolution(RemoteDisplayResolutions.Display display){
        if(!closed&&connected)resolutionStore.remember(host,port,remote,display);
    }
    void announcementRequest(JSONObject request,String requestId){
        byte[] bytes=request.toString().getBytes(StandardCharsets.UTF_8);
        execute(()->{if(!signalReady||identity.isEmpty()||!nAnnouncementRequest(handle,bytes))ui(()->listener.announcementFailed(requestId));});
    }
    void presenceRequest(JSONArray ids){
        // Own the caller's list before crossing to the serialized RTC executor.
        String devices=ids.toString();
        execute(()->{
            if(!signalReady||identity.isEmpty())return;
            try{
                JSONObject request=new JSONObject().put("type","recent_connections_presence")
                    .put("user_id",identity.split("@",2)[0]).put("devices",new JSONArray(devices)).put("subscribe",true);
                if(nPresenceRequest(handle,request.toString().getBytes(StandardCharsets.UTF_8)))presenceRequested=true;
            }catch(org.json.JSONException ignored){ }
        });
    }
    void surface(Surface value) {
        execute(() -> {
            surface = value;
            if (handle != 0) nSurface(handle, value);
            scheduleFirstFrameRetry(1);
        });
    }
    void pointer(float x, float y, int flag, int wheel, boolean compatibilityClick) {
        if (viewOnly) return;
        execute(() -> { if (connected) nPointer(handle, x, y, flag, wheel, compatibilityClick); });
    }
    void pointerRelative(int flag, float dx, float dy, int wheel) {
        if (viewOnly) return;
        execute(() -> {
            if (connected && supportsRelativeMouse) nPointerRelative(handle, flag, dx, dy, wheel);
        });
    }
    static native String keyboardMapping(String request);
    static native String gameLayout(byte[] request);
    boolean supportsTextInput() { return supportsTextInput; }
    boolean prefersImeKeys() { return prefersImeKeys; }
    boolean supportsNativeTouch() { return supportsNativeTouch; }
    boolean supportsNativePen() { return supportsNativePen; }
    void touch(float[] points, boolean pen) {
        if (viewOnly) return;
        execute(() -> {
            if (connected && (points.length == 0 || (pen ? supportsNativePen : supportsNativeTouch)))
                nTouch(handle, touchDisplay, points, pen);
        });
    }
    boolean supportsRelativeMouse() { return supportsRelativeMouse; }
    void gameInput(int control, float x, float y, int binding) {
        if (viewOnly) return;
        execute(() -> {
            if (connected && (control != 2 || supportsRelativeMouse))
                nGameInput(handle, control, x, y, binding, supportsRelativeMouse);
        });
    }
    void key(int code, boolean down, String profile, boolean swap) {
        if (viewOnly) return;
        execute(() -> { if (connected) nPhysicalKey(handle, code, down, profile, swap); });
    }
    void chord(int code, int[] addedModifiers, boolean releaseKey) {
        if (viewOnly || closed || !connected) return;
        execute(() -> {
            if (!connected) return;
            try {
                for (int modifier : addedModifiers) nKey(handle, modifier, true);
                nKey(handle, code, true);
            } finally {
                if (releaseKey) nKey(handle, code, false);
                for (int i = addedModifiers.length - 1; i >= 0; i--) nKey(handle, addedModifiers[i], false);
            }
        });
    }
    boolean textEdit(int deletions,String text) {
        byte[] bytes=text.getBytes(StandardCharsets.UTF_8);
        boolean unicode=supportsTextInput;
        if(viewOnly||closed||!connected||deletions<0||deletions>4096||bytes.length>16*1024||text.indexOf('\0')>=0)return false;
        if(!unicode)for(char ch:text.toCharArray())if(KeyMap.ascii(ch)==0)return false;
        // Validate the entire edit before deleting anything. One RTC task preserves order.
        execute(()->{
            if(!connected)return;
            for(int i=0;i<deletions;i++){nKey(handle,8,true);nKey(handle,8,false);}
            if(unicode){if(bytes.length>0)nText(handle,bytes);}
            else for(char ch:text.toCharArray()){
                int code=KeyMap.ascii(ch);boolean shift=(code&0x100)!=0;
                if(shift)nKey(handle,16,true);nKey(handle,code&255,true);nKey(handle,code&255,false);if(shift)nKey(handle,16,false);
            }
        });
        return true;
    }
    void control(int type, int value) {
        if (type == 4 && frameDisplay != value) frameDisplay = -1;
        AudioPlayer player = audio;
        if (type == 2 && player != null) player.setEnabled(value != 0);
        execute(() -> {
            if (!connected) return;
            nControl(handle, type, value);
            if (type == 4) {
                touchDisplay = value;
                scheduleFirstFrameRetry(1);
                networkStatistics.resetVideo();
            }
        });
    }
    void lockPrivacy() { sendPrivacy(true); }
    void togglePrivacy() { sendPrivacy(false); }
    private void sendPrivacy(boolean lock) {
        if (viewOnly || closed || !connected) return;
        boolean enable=!privacyScreen.active();
        long request=privacyScreen.begin(android.os.SystemClock.elapsedRealtime(),lock);
        if(request<0)return;
        listener.privacyChanged();
        execute(()->{if(connected&&!nPrivacy(handle,lock?3:enable?1:2,true))ui(()->{
            privacyScreen.failed(request);listener.privacyChanged();
        });});
    }
    private void sendAutomaticClipboard(String value) {
        sendClipboard(value, error -> {
            if (!error.isEmpty() && clipboardSync.enabled()) listener.controlFeedback(error);
        });
    }

    void sendClipboard(String value, java.util.function.Consumer<String> completion) {
        if (viewOnly || closed) return;
        if (value.isEmpty()) { completion.accept(L10n.tr("剪贴板中没有文本")); return; }
        if (value.indexOf(0) >= 0) { completion.accept(L10n.tr("指令发送失败，请重试")); return; }
        byte[] bytes = value.getBytes(StandardCharsets.UTF_8);
        if (bytes.length > MAX_CLIPBOARD_BYTES) { completion.accept(L10n.tr("剪贴板文本超过 128 KiB")); return; }
        execute(() -> {
            boolean sent = !viewOnly && connected && nClipboard(handle, bytes);
            ui(() -> completion.accept(sent ? "" : L10n.tr("指令发送失败，请重试")));
        });
    }
    void secureAttention() {
        if (viewOnly) return;
        execute(() -> {
            boolean sent = connected && nSecureAttention(handle);
            ui(() -> listener.controlFeedback(sent ? L10n.tr("已发送 Ctrl+Alt+Del") : L10n.tr("指令发送失败，请重试")));
        });
    }
    void sendFiles(Collection<Uri> uris){
        if(!closed&&connected&&!viewOnly)files.enqueue(uris);
    }
    void retryFile(SessionFiles.Transfer item) {
        if (!closed && connected && !viewOnly) files.retry(item);
    }
    private void prepareFile(Uri uri){
        documents.prepare(uri,new SessionDocuments.Prepared(){
            public void ready(File file,String name){execute(()->{
                if(viewOnly||!connected||!nSendFile(handle,file.getAbsolutePath(),name.getBytes(StandardCharsets.UTF_8))){
                    file.delete();failed(name);
                } else pumpFiles();
            });}
            public void failed(String name){ui(()->files.preparationFailed(name));}
        });
    }
    void saveFile(File file,Uri destination){
        if(closed||!files.beginSave(file))return;
        documents.save(file,destination,success->ui(()->files.finishSave(file,success)));
    }
    @Override public void close() {
        if (closed) return;
        stopCamera();
        clipboardSync.setEnabled(false);
        cancelWindowsUnlock();
        closed = true; files.close(); main.removeCallbacks(lockTimeout); main.removeCallbacks(timeout);main.removeCallbacks(statisticsTick);
        RTC.execute(() -> {
            main.removeCallbacks(timeout);
            if (fileTick != null) fileTick.cancel(false);
            if (firstFrameRetry != null) firstFrameRetry.cancel(false);
            if (audio != null) { audio.close(); audio = null; }
            password = "";
            if (handle != 0) { nDestroy(handle); handle = 0; }
            documents.close();
            surface = null;
        });
    }
    static native boolean nValidAppVersion(String version);
    static native boolean nHasAppUpdate(String version, byte[] releaseJson);
    static native String nCheckMobileUpdate(String version, byte[] releaseJson);
    static native String diagnosticReport(String directory, String host, int port, boolean failure);
    private static native long nCreate(NativeSession owner, String host, int port, String identity, String logs, String roots, String trustKey, boolean controllerOnly);
    private static native String nGenerateTrustKey();
    private static native String nTrustInfo(String seed, String deviceId);
    static native String normalizeProxy(String input, boolean full);
    static native String directEndpoint(String input);
    static native boolean isDomainEndpoint(String input);
    private static native boolean nConnect(long handle, String identity, String remote, String password, String expectedKey, boolean saved, boolean forceRelay, boolean windowsUnlock);
    private static native boolean nWindowsUnlock(long handle, String target, byte[] password, boolean blank);
    private static native void nReady(long handle,String appVersion,byte[] displayResolutions);
    private static native void nTouch(long handle, int display, float[] points, boolean pen);
    private static native void nPointer(long handle, float x, float y, int flag, int wheel, boolean compatibilityClick);
    private static native void nGameInput(long handle, int control, float x, float y, int binding, boolean relative);
    private static native void nPointerRelative(long handle,int flag,float dx,float dy,int wheel);
    private static native void nPhysicalKey(long handle, int code, boolean down, String profile, boolean swap);
    private static native void nKey(long handle, int code, boolean down);
    private static native void nText(long handle,byte[] text);
    private static native void nMicrophone(long handle, long request, boolean windows);
    private static native int nTickMicrophone(long handle);
    private static native void nCamera(long handle, long request, boolean front);
    private static native boolean nCameraFrame(long handle, long request, ByteBuffer nv12, int width, int height, long capturedMicros);
    private static native int nTickCamera(long handle);
    private static native void nControl(long handle, int type, int value);
    private static native boolean nDisconnectLock(long handle, long requestId);
    private static native boolean nDisplayResolution(long handle,int displayId,String displayKey,int width,int height,long requestId);
    private static native boolean nVideoSettings(long handle,int quality,int frameRate,long requestId);
    private static native boolean nAnnouncementRequest(long handle,byte[] data);
    private static native boolean nPresenceRequest(long handle,byte[] data);
    private static native boolean nClipboard(long handle, byte[] data);
    private static native boolean nSecureAttention(long handle);
    private static native boolean nPrivacy(long handle,int flag,boolean blockLocalInput);
    private static native void nFileDirectory(long handle,String directory);
    private static native boolean nSendFile(long handle,String path,byte[] name);
    private static native void nFileBrowser(long handle, byte[] bytes, boolean incoming, boolean supported);
    private static native boolean nPumpFiles(long handle);
    private static native boolean nRefreshWaitingVideo(long handle);
    private static native void nSurface(long handle, Surface surface);
    private static native void nVerifySignaling(long handle, boolean afterBackground);
    private static native void nDestroy(long handle);
}
