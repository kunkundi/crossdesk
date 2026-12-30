package cn.crossdesk.mobile;

import static cn.crossdesk.mobile.MobileUi.DANGER_FILL;

import android.content.Context;
import android.content.SharedPreferences;
import android.graphics.Color;
import android.graphics.Rect;
import android.graphics.drawable.GradientDrawable;
import android.view.*;
import android.widget.*;

import cn.crossdesk.mobile.VirtualMousePreference.Mode;

import java.io.File;
import java.util.ArrayList;
import java.util.List;
import java.util.function.IntConsumer;

/** Safe-area overlay: a draggable 54 dp orb, an adaptive menu and a docked keyboard. */
@android.annotation.SuppressLint("ViewConstructor")
final class SessionControls extends FrameLayout implements RemoteVideoView.DesktopMouseControls {
    interface Actions {
        default void keyboardMapping() {}
        default void cycleDisplay(int direction) {}
        void disconnect(); void display(); void clipboard(); void key(int code);
        void chord(int code,int[] modifiers); void shortcut(int code); void text(String value); void mute(); void mouse();
        /** Toggles the virtual mouse bar and saves the choice for later sessions. */
        void virtualMouse();
        boolean autoRotate();
        void setAutoRotate(boolean enabled);
        default boolean layoutTextEnabled() { return false; }
        default boolean textEdit(int deletions,String value){return false;}
        void videoSettings(int field,int value);
        void retryVideoSettings();
        default void followScreen(boolean enabled) { }
        default void displayResolution(RemoteDisplayResolutions.Mode mode) { }
        default void displayScale(int percent) { }
        default void viewOnlyChanged(boolean viewOnly) { }
        void sendFile(); void saveFile(File file); void secureAttention();
        default void releasePhysicalKeys() { }
        default boolean preImeKey(KeyEvent event) { return false; }
        default void toggleMicrophone() { }
        default void togglePrivacy() { }
    }
    private final MobileUi ui;
    private final Actions actions;
    private final FrameLayout orb, orbFace;
    private DeskRail rail, mouseDeck;
    private RailConfig config;

    boolean systemBackExit() {
        return config != null && config.backExit;
    }

    private void updateDeckPreference() {
        if (config.mouseRevision == 0
                || config.mouseRevision == inputDefaults.getInt("mouseDeckRevision", 0)) return;
        regularMouseVisible = gameMouseVisible = config.mouse != 0;
        inputDefaults
                .edit()
                .putInt("mouseDeckRevision", config.mouseRevision)
                .putBoolean(VirtualMousePreference.GAME_KEY, gameMouseVisible)
                .putBoolean(VirtualMousePreference.KEY, regularMouseVisible)
                .apply();
    }

    private static final String ORB_REVISION = "orbRevision5";

    private void applyOrb() {
        if (config.orbPercent >= 0
                && config.orbRevision != inputDefaults.getInt(ORB_REVISION, -1)) {
            orbDockedLeft = config.orbLeft;
            orbFraction = config.orbPercent / 100f;
            inputDefaults
                    .edit()
                    .putBoolean(ORB_LEFT, orbDockedLeft)
                    .putFloat(ORB_FRACTION, orbFraction)
                    .putInt(ORB_REVISION, config.orbRevision)
                    .apply();
        }
        orbFace.animate().cancel();
        orbFace.setTranslationX(0);
        orbFace.setAlpha(1);
        orbIdle = false;
        orbFace.removeAllViews();
        if (config.nativeOrb) {
            orbFace.setBackground(ui.background(ui.dark ? ui.surface : 0xfff5f5f7, 27));
            orbFace.setElevation(ui.dp(7));
            ImageView brand = new ImageView(getContext());
            brand.setImageResource(R.drawable.mobile_brand);
            brand.setScaleType(ImageView.ScaleType.CENTER_CROP);
            brand.setBackground(ui.background(Color.WHITE, 23));
            brand.setClipToOutline(true);
            brand.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
            orbFace.addView(brand, new LayoutParams(ui.dp(46), ui.dp(46), Gravity.CENTER));
        } else {
            orbFace.setBackground(null);
            orbFace.setElevation(0);
            orbFace.addView(new DeskIcons.Orb(getContext()), new LayoutParams(-1, -1));
        }
        requestLayout();
        updateOrbIdleTimer();
    }

    private void railSettings() {
        closeMenu();
        cancelMouseInput();
        int percent =
                orbTravel() > 0
                        ? Math.round(
                                100 * bound((orb.getTop() - ui.dp(8)) / (float) orbTravel(), 0, 1))
                        : 5;
        new RailEditor(
                getContext(),
                platform,
                mouseVisible(),
                orbDockedLeft,
                percent,
                () -> {
                    config = RailEditor.load(getContext());
                    gameVideo.setSystemBackExit(config.backExit);
                    applyOrb();
                    updateDeckPreference();
                    if (mouseDeck != null) {
                        mouseDeck.cancelPresses();
                        removeView(mouseDeck);
                        mouseDeck = null;
                    }
                    positionMouse();
                });
    }

    private String platform = "";

    private boolean railOpen() {
        return rail != null;
    }

    private void closeRail() {
        if (rail == null) return;
        DeskRail old = rail;
        rail = null;
        old.cancelPresses();
        removeView(old);
        orb.setVisibility(VISIBLE);
        updateOrbIdleTimer();
    }

    private void screenSwipe(int direction) {
        if (direction == 0 || gameSession == null || pictureInPicture) return;
        if (rail != null) rail.cancelPresses();
        cancelMouseInput();
        actions.cycleDisplay(direction);
    }

    void mappedKeyboard() {
        if (gameSession == null
                || gameSession.isViewOnly()
                || pictureInPicture
                || gameSession.isClosed()) return;
        cancelMouseInput();
        if (gamePad != null && gamePad.isEditing()) gamePad.setEditing(false);
        toggleKeyboard();
    }

    private void railAction(RailConfig.Item item) {
        int index = item.kind;
        boolean full = menu != null;
        closeMenu();
        if (index == 0) {
            if (full) openRail();
            else openMenu("controls");
            return;
        }
        if (gameSession == null
                || gameSession.isViewOnly()
                || gameSession.isClosed()
                || pictureInPicture) return;
        if (index == 1) {
            mappedKeyboard();
            return;
        }
        cancelMouseInput();
        actions.releasePhysicalKeys();
        if (index == 4) {
            actions.chord(item.key, item.mods.clone());
            return;
        }
        if (macHost) {
            if (index == 2) actions.key(122); // F11
            else actions.chord(38, new int[] {17});
        } else if ("linux".equals(platform)) {
            if (index == 2) actions.chord(68, new int[] {91});
            else actions.key(91);
        } else if ("windows".equals(platform)) {
            actions.chord(index == 2 ? 68 : 9, new int[] {91});
        } else Toast.makeText(getContext(), "当前远端系统不支持该快捷键", Toast.LENGTH_SHORT).show();
    }

    private void openTools() {
        if (menu != null || rail != null) {
            closeMenu();
            return;
        }
        if (keyboard.isOpen()) closeKeyboard();
        if (config == null || config.direct || !canShowRail()) openMenu("controls");
        else openRail();
    }

    private boolean canShowRail() {
        return gameSession != null
                && gameVideo != null
                && waiting.getVisibility() == GONE
                && !(gamePad != null && gamePad.isEditing())
                && !pictureInPicture;
    }

    private DeskRail.Listener railListener() {
        return new DeskRail.Listener() {
            public void action(RailConfig.Item item) {
                railAction(item);
            }

            public void switchScreen(int dir) {
                if (rail != null) screenSwipe(dir);
            }

            public void dismiss() {
                closeMenu();
            }

            public void mouse(int bit, boolean down) {
                if (gameVideo == null || (down && gameSession.isViewOnly())) return;
                if (down && gameActive) gameVideo.aimMappedPointer();
                gameVideo.mouseInput.virtualButton(bit, down);
            }

            public void drag(float x, float y) {
                if (gameSession.isViewOnly()) return;
                if (gameActive && !gameVideo.mappedTrackpad()) gameSession.gameInput(2, x, y, 0);
                else gameVideo.mouseInput.drag(x, y);
            }

            public void wheel(int n) {
                if (gameSession.isViewOnly()) return;
                if (gameActive) gameVideo.mappedWheel(n);
                else gameVideo.mouseInput.wheel(0, n, gameSession.wheelBackend());
            }
        };
    }

    private void openRail() {
        if (rail != null || !canShowRail()) return;
        cancelMouseInput(true);
        actions.releasePhysicalKeys();
        rail = new DeskRail(getContext(), gameSession.isViewOnly(), railListener(), true, config);
        rail.setOnGenericMotionListener(CONSUME_MOUSE_BUTTONS);
        orb.setVisibility(INVISIBLE);
        rail.setElevation(ui.dp(11));
        addView(rail, new LayoutParams(-1, -1));
        if (inputDefaults != null && !inputDefaults.getBoolean("shortcutRailHint", false)) {
            inputDefaults.edit().putBoolean("shortcutRailHint", true).apply();
            Toast.makeText(getContext(), "在右栏上滑或左滑切下一屏，下滑或右滑切上一屏。", Toast.LENGTH_LONG).show();
        }
    }

    private final LinearLayout waiting;
    private View shield;
    private LinearLayout menu;
    static final String AUTO_KEYBOARD = "autoKeyboard";
    private final RemoteKeyboard keyboard;
    private final IntConsumer keyboardInsetChanged;
    private VirtualMouseBar mouseBar;
    private boolean regularMouseVisible = true, gameMouseVisible, pictureInPicture;
    private ScrollView menuScroll;
    private int menuColumns=3;
    private final ViewTreeObserver.OnGlobalLayoutListener legacyKeyboardLayout=this::legacyKeyboardLayout;
    private void legacyKeyboardLayout(){
        if(android.os.Build.VERSION.SDK_INT>=30)return;
        android.graphics.Rect visible=new android.graphics.Rect();getWindowVisibleDisplayFrame(visible);
        int height=Math.max(0,getRootView().getHeight()-visible.bottom);
        keyboardInsets(height,height>ui.dp(80),0);
    }
    private TextView videoFeedback,resolutionButton,resolutionFeedback;
    private Switch followScreen;
    private ScaleRow scaleRow;
    private RemoteDisplayResolutions resolutions=new RemoteDisplayResolutions();
    private int resolutionDisplay;
    private final View resizeNotice;
    private View menuResizeNotice;
    private RemoteDisplayResolutions.Request resizeRequest;
    private long resizeAfterFrame;
    private final Runnable checkResize = this::checkResizeFrame;
    private final Runnable endResize = this::clearResizeNotice;
    private android.app.AlertDialog resolutionDialog;
    private RemotePrivacyScreen privacy=new RemotePrivacyScreen();
    private final LinearLayout privacyNotice;
    private final TextView privacyNoticeText;
    private TextView viewOnlyNotice;
    private int videoBottom;
    private View privacyButton;
    private MobileUi.Icon privacyIcon;
    private View pointerShackle;
    private TextView privacyFeedback,privacyCaption;
    private TextView sendLabel, receiveLabel, transferButton;
    private SessionFileList fileList;
    private RemoteFileList remoteList;

    void closeFileBrowser() {
        if (remoteList != null) closeMenu();
    }

    void fileBrowserChanged(org.json.JSONObject event) {
        if (remoteList != null) remoteList.receive(event);
    }
    private String menuPage="controls";
    private RemoteNetworkStatistics.Snapshot network=new RemoteNetworkStatistics().snapshot(0);
    private RemoteVideoSettings settings=new RemoteVideoSettings(1);
    private final java.util.List<SettingRow> settingRows=new java.util.ArrayList<>();
    private TextView[][] trafficCells;
    private LinearLayout[] trafficRows;
    private static final int CONNECTION_MODE = 4, LOCAL_ENDPOINT = 5, REMOTE_ENDPOINT = 6, ENCRYPTION = 7;
    private TextView[] networkDetails;
    private boolean endpointsExpanded;
    private View encryptionLock,encryptionOpen;
    private boolean muted,relative=true;
    private static final String ORB_LEFT = "orbDockedLeft";
    private static final String ORB_FRACTION = "orbVerticalFraction";
    private boolean orbDockedLeft, orbDragging, orbPressed, orbHovered, orbIdle;
    private final Rect desktopBounds = new Rect();
    private float orbDragX, orbDragY, orbFraction = -1;
    private final List<SessionCutout> cutouts = new ArrayList<>();
    private final Runnable hideIdleOrb = () -> setOrbIdle(true);

    // Android dispatches mouse button events separately from the DOWN/UP handled by local controls.
    private static final OnGenericMotionListener CONSUME_MOUSE_BUTTONS = (v, event) -> {
        int action = event.getActionMasked();
        return (action == MotionEvent.ACTION_BUTTON_PRESS || action == MotionEvent.ACTION_BUTTON_RELEASE)
                && RemoteVideoView.isMouse(event);
    };

    SessionControls(Context context,MobileUi ui,IntConsumer keyboardInsetChanged,Actions actions){
        super(context);this.ui=ui;this.actions=actions;
        this.keyboardInsetChanged = keyboardInsetChanged;
        keyboard=new RemoteKeyboard(context,ui,actions,this::keyboardChanged);
        addView(keyboard,new LayoutParams(-1,ui.dp(44),Gravity.BOTTOM));
        // This container must remain transparent to remote touch outside its controls.
        waiting=ui.column();waiting.setMinimumWidth(ui.dp(200));waiting.setGravity(Gravity.CENTER);waiting.setPadding(ui.dp(20),ui.dp(20),ui.dp(20),ui.dp(20));waiting.setBackground(sessionStatusBackground());
        ProgressBar progress=new ProgressBar(context);progress.setIndeterminateTintList(android.content.res.ColorStateList.valueOf(Color.WHITE));waiting.addView(progress,ui.size(28,28));ui.gap(waiting,12);
        TextView message = ui.text(L10n.tr("等待远端画面…"), 14, false);
        message.setTextColor(Color.WHITE);message.setGravity(Gravity.CENTER);waiting.addView(message);addView(waiting,new LayoutParams(-2,-2,Gravity.CENTER));
        resizeNotice = makeResizeNotice();
        LayoutParams resizeLayout = new LayoutParams(-2, -2, Gravity.TOP | Gravity.CENTER_HORIZONTAL);
        resizeLayout.setMargins(ui.dp(16), ui.dp(12), ui.dp(16), 0);
        addView(resizeNotice, resizeLayout);
        privacyNotice = ui.row();
        android.graphics.drawable.GradientDrawable noticeBackground = ui.background(0xF224262B, 14);
        noticeBackground.setStroke(ui.dp(1), 0xFF46494F);
        privacyNotice.setBackground(noticeBackground);
        privacyNotice.setPadding(ui.dp(14), 0, 0, 0);
        // Taps on the warning must not reach the remote desktop behind it.
        privacyNotice.setClickable(true);
        privacyNotice.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
        privacyNoticeText = ui.text("", 14, false);
        privacyNotice.addView(ui.icon("eye", 0xFFFFC56D), ui.size(20, 20));
        privacyNoticeText.setTextColor(Color.WHITE);
        privacyNoticeText.setPadding(ui.dp(10), ui.dp(9), 0, ui.dp(9));
        privacyNoticeText.setMaxWidth(ui.dp(420));
        privacyNoticeText.setAccessibilityLiveRegion(ACCESSIBILITY_LIVE_REGION_POLITE);
        privacyNotice.addView(privacyNoticeText, new LinearLayout.LayoutParams(0, -2, 1));
        ImageButton dismissNotice = new ImageButton(context, null, android.R.attr.borderlessButtonStyle);
        dismissNotice.setImageResource(android.R.drawable.ic_menu_close_clear_cancel);
        dismissNotice.setColorFilter(0xFFD4D6DA);
        dismissNotice.setScaleType(ImageView.ScaleType.FIT_CENTER);
        dismissNotice.setPadding(ui.dp(16), ui.dp(16), ui.dp(16), ui.dp(16));
        dismissNotice.setContentDescription(L10n.tr("知道了"));
        dismissNotice.setOnClickListener(v -> { privacyNotice.setVisibility(GONE); renderResizeNotice(); });
        privacyNotice.addView(dismissNotice, ui.size(48, 48));
        LayoutParams noticeLayout = new LayoutParams(-2, -2, Gravity.TOP | Gravity.CENTER_HORIZONTAL);
        noticeLayout.setMargins(ui.dp(12), 0, ui.dp(12), 0);
        privacyNotice.setVisibility(GONE);
        addView(privacyNotice, noticeLayout);
        orb = new FrameLayout(context);
        orb.setContentDescription("功能菜单，拖动移位，松手贴边");
        orb.setFocusable(true);
        orb.setClipChildren(false);
        orb.setElevation(ui.dp(7));
        addView(orb, new LayoutParams(ui.dp(54), ui.dp(54)));
        // The face retracts at idle while the full button stays available for input.
        orbFace = new FrameLayout(context);
        orbFace.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS);
        orb.addView(orbFace,new LayoutParams(-1,-1));
        drag(orb,orb,this::openTools);
        orb.setOnGenericMotionListener(CONSUME_MOUSE_BUTTONS);
        orb.setOnHoverListener((v, event) -> {
            if (event.getActionMasked() == MotionEvent.ACTION_HOVER_ENTER ||
                    event.getActionMasked() == MotionEvent.ACTION_HOVER_EXIT) {
                setOrbHover(event.getActionMasked() == MotionEvent.ACTION_HOVER_ENTER);
            }
            return false;
        });
    }
    void setRelative(boolean value){relative=value;
        if (menu != null && menuPage.equals("controls")) openMenu("controls");
    }
    void setHostPlatform(String platform){
        this.platform=platform;
        keyboard.setPlatform(platform);
        macHost = "macos".equals(platform);
        knownHost = !platform.isEmpty() && !"unknown".equals(platform);
    }
    private boolean macHost, knownHost;
    static final String SWAP_MAC_CTRL_CMD_KEY = "swapMacCtrlCmd";
    boolean swapMacCtrlCmd() {
        return macHost && !gameActive && inputDefaults != null && inputDefaults.getBoolean(SWAP_MAC_CTRL_CMD_KEY, false);
    }
    @Override public boolean dispatchKeyEventPreIme(KeyEvent event) {
        // A local IME may consume a hardware key before Activity.dispatchKeyEvent.
        return (keyboard.editor.isFocused() && actions.preImeKey(event)) || super.dispatchKeyEventPreIme(event);
    }
    private NativeSession gameSession;
    private RemoteVideoView gameVideo;
    private GamePadView gamePad;
    private boolean gameActive;
    private static final int EDIT_GAME_CONTROLS = 14;
    private static final int PIN_POINTER = 16;
    private static final int INVERT_WHEEL = 17;
    private static final int FOLLOW_POINTER = 18;
    private static final int KEYBOARD_MAPPING = 19;
    private static final int MOUSE_STYLE = 20,
            MAP_POINTER = 21,
            MAP_TRACKPAD = 22,
            RAIL_SETTINGS = 23,
            MAP_ZOOM = 24;

    void applyMouseSettings() {
        cancelMouseInput();
        gameVideo.mouseStyle.reload();
        if (gameActive && !gameVideo.mouseStyle.pinch) gameVideo.resetMappedZoom();
        if (gamePad != null) gamePad.mouseSettingsChanged();

        gameVideo.refreshCursorVisibility();
        positionMouse();
    }

    private void mouseStyleMenu() {
        closeMenu();
        MouseStyle.dialog(getContext(), this::applyMouseSettings);
    }

    private void mouseSwitch(boolean pointer) {
        closeMenu();
        MouseStyle v = gameVideo.mouseStyle;
        if (pointer) v.show = !v.show;
        else v.trackpad = !v.trackpad;
        v.save();
        applyMouseSettings();
        android.widget.Toast.makeText(
                        getContext(),
                        pointer
                                ? (v.show ? "已显示鼠标指针" : "已隐藏鼠标指针")
                                : (v.trackpad ? "触摸板已开启，滑动移动指针" : "已切回游戏转向"),
                        android.widget.Toast.LENGTH_SHORT)
                .show();
    }

    boolean gameModeActive() { return gameActive; }
    boolean toggleMouseCapture() {
        return gameActive ? gamePad.toggleMouseCapture() : gameVideo != null && gameVideo.toggleMouseCapture();
    }
    @Override public boolean allowsMouseCapture() {
        return acceptsTouchpadScroll() && !pictureInPicture && !orbPressed && !keyboard.isOpen()
                && privacyNotice.getVisibility() != VISIBLE;
    }
    @Override public void desktopCaptureChanged(boolean captured) {
        if (!captured) setOrbHover(false);
        layoutOrb();
        positionMouse();
    }
    private void setOrbHover(boolean hovered) {
        if (orbHovered == hovered) return;
        orbHovered = hovered;
        // Keep the software cursor visible through the floating button.
        orb.setAlpha(hovered && gameVideo != null && gameVideo.desktopMouseCaptured() ? .5f : 1f);
        updateOrbIdleTimer();
    }
    @Override public boolean handleCapturedMouse(float px, float py, MotionEvent event) {
        // Captured buttons bypass Android's normal hit testing. A drag already
        // started on the desktop keeps its button until release.
        boolean overOrb = rail==null && px >= orb.getLeft() && px < orb.getRight() &&
                py >= orb.getTop() && py < orb.getBottom();
        setOrbHover(overOrb);
        if (!overOrb) return false;
        int action = event.getActionMasked();
        if ((action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_BUTTON_PRESS) &&
                ((event.getButtonState() | event.getActionButton()) & MotionEvent.BUTTON_PRIMARY) != 0)
            orb.performClick();
        return true;
    }
    private boolean acceptsGameInput() {
        return gameActive && !pictureInPicture && !orbPressed
                && menu == null && rail==null && waiting.getVisibility() == GONE;
    }
    private SharedPreferences inputDefaults;

    static void copyOrbPlacement(SharedPreferences defaults, SharedPreferences.Editor edit) {
        if (defaults.contains(ORB_FRACTION)) {
            edit.putInt(ORB_REVISION,defaults.getInt(ORB_REVISION,-1)).putBoolean(ORB_LEFT, defaults.getBoolean(ORB_LEFT, false))
                    .putFloat(ORB_FRACTION, defaults.getFloat(ORB_FRACTION, -1));
        }
    }

    void attachGamePad(NativeSession session, RemoteVideoView video, SharedPreferences defaults) {
        gameSession = session;
        gameVideo = video;
        renderResizeNotice();
        video.desktopControls = this;
        inputDefaults = defaults;
        config=RailEditor.load(getContext());
        video.setSystemBackExit(config.backExit);
        orbDockedLeft = defaults.getBoolean(ORB_LEFT, false);
        orbFraction = defaults.getFloat(ORB_FRACTION, -1);
        applyOrb();
        updateAutoKeyboard();
        gameMouseVisible = defaults.getBoolean(VirtualMousePreference.GAME_KEY,false);
        updateDeckPreference();
        if (!session.isViewOnly() && defaults.getBoolean("gameMode", false)) setGameActive(true);
        refreshTouchCapability();
        video.setStreamFrameRate(settings.applied.frameRate);
    }
    private void toggleNativeTouch() {
        inputDefaults.edit().putBoolean("nativeTouch", !gameVideo.nativeTouchEnabled()).apply();
        refreshTouchCapability();
    }
    void refreshTouchCapability() {
        if (gameVideo == null) return;
        gameVideo.setNativeTouch(
                !gameSession.isViewOnly() && inputDefaults.getBoolean("nativeTouch", false));
        positionMouse();
        if (menu != null && menuPage.equals("controls")) openMenu("controls");
    }
    private GradientDrawable sessionStatusBackground() {
        return ui.background(0xB0202024, 14);
    }
    void showViewOnlyNotice() {
        TextView notice = ui.text(L10n.tr("当前处于仅观看模式"), 20, false);
        notice.setGravity(Gravity.CENTER);
        notice.setTextColor(Color.WHITE);
        notice.setBackground(sessionStatusBackground());
        notice.setPadding(ui.dp(20), ui.dp(12), ui.dp(20), ui.dp(12));
        LayoutParams layout = new LayoutParams(-2, -2, Gravity.TOP | Gravity.CENTER_HORIZONTAL);
        layout.setMargins(ui.dp(16), ui.dp(64), ui.dp(16), 0);
        addView(notice, layout);
        viewOnlyNotice = notice;
        notice.postDelayed(this::hideViewOnlyNotice, 3000);
    }
    private void hideViewOnlyNotice() {
        if (viewOnlyNotice == null) return;
        removeView(viewOnlyNotice);
        viewOnlyNotice = null;
    }
    private void toggleViewOnly() {
        if (gameSession == null) return;
        boolean enable = !gameSession.isViewOnly();
        actions.releasePhysicalKeys();
        if (enable) closeMenu();
        closeKeyboard();
        cancelMouseInput();
        gameSession.setViewOnly(enable);
        renderResizeNotice();
        actions.viewOnlyChanged(enable);
        if (!enable) hideViewOnlyNotice();
        gameVideo.updateGestureExclusion();
        setGameActive(!enable && inputDefaults.getBoolean("gameMode", false));
        refreshTouchCapability();
    }
    private void toggleGame() {
        closeMenu(); closeKeyboard(); cancelMouseInput();
        setGameActive(!gameActive);
        inputDefaults.edit().putBoolean("gameMode", gameActive).apply();
        refreshTouchCapability();
    }
    private void setGameActive(boolean active) {
        if (active != gameActive) actions.releasePhysicalKeys();
        gameActive = active;
        syncTyping();
        updateAutoKeyboard();
        gameVideo.setGameMode(gameActive);
        gameVideo.setMouseBarMode(active ? Mode.FOLLOW : new VirtualMousePreference(inputDefaults).mode());
        if (gamePad == null) {
            gamePad = new GamePadView(getContext(), gameSession, gameVideo, this::acceptsGameInput, this::positionMouse);
            gameVideo.mappingOverlay=gamePad;
            gameVideo.refreshCursorVisibility();
            updateGamePadInsets();
            // Sibling layers let Android split simultaneous touches between the bar and the pad.
            FrameLayout safeArea = (FrameLayout) gameVideo.getParent();
            safeArea.addView(gamePad, safeArea.indexOfChild(gameVideo) + 1, new LayoutParams(-1, -1));
        }
        if (!active) { gamePad.release(); gamePad.setEditing(false); }
        updateGamePadVisibility();
    }
    private void updateGamePadInsets() {
        if (gamePad != null)
            gamePad.setControlInsets(getPaddingLeft(), getPaddingTop(), getPaddingRight(), getPaddingBottom());
    }
    void refreshMappingPointer(){
        if(gameActive && gamePad!=null)gamePad.refreshPointer();
    }
    private void updateGamePadVisibility() {
        if (gamePad != null)
            gamePad.setVisibility(gameActive && !pictureInPicture && waiting.getVisibility() == GONE ? VISIBLE : GONE);
    }
    void attachMouseBar(FrameLayout safeArea, int controlsIndex, VirtualMouseBar bar) {
        mouseBar=bar;
        // Keep the bar above the video for split touch, and below the orb and menu.
        safeArea.addView(bar,controlsIndex,new FrameLayout.LayoutParams(ui.dp(VirtualMouseBar.WIDTH_DP),ui.dp(VirtualMouseBar.HEIGHT_DP),Gravity.TOP|Gravity.LEFT));
        drag(bar.dragHandle,bar,null);
        bar.setVisibility(GONE);
        positionMouse();
    }

    void cancelMouseInput() {
        cancelMouseInput(false);
    }

    private void cancelMouseInput(boolean keepFolder) {
        if (mouseDeck != null) mouseDeck.cancelPresses();
        if (rail != null) rail.cancelPresses();
        if (gameVideo != null) gameVideo.releaseMouse();
        if (mouseBar != null) mouseBar.cancelInput();
        if (gameActive && gamePad != null) {
            if (keepFolder) gamePad.pauseForMenu();
            else gamePad.release();
        }
    }
    void setPictureInPicture(boolean value){
        pictureInPicture=value;
        if(value){closeRail();cancelMouseInput();closeMenu();closeKeyboard();}
        setVisibility(value?GONE:VISIBLE);updateGamePadVisibility();positionMouse();updateOrbIdleTimer();
    }
    private boolean mouseVisible() {
        return config!=null && config.mouse!=0 && (gameActive?gameMouseVisible:regularMouseVisible);
    }
    private void toggleMouse() {
        cancelMouseInput();
        if (config.mouse == 0) {
            config.mouse = 15;
            config.mouseRevision++;
            RailEditor.store(getContext(), config);
            inputDefaults.edit().putInt("mouseDeckRevision", config.mouseRevision).apply();
            if (mouseDeck != null) {
                removeView(mouseDeck);
                mouseDeck = null;
            }
            if (gameActive) {
                gameMouseVisible = true;
                inputDefaults.edit().putBoolean(VirtualMousePreference.GAME_KEY, true).apply();
            } else if (!regularMouseVisible) actions.virtualMouse();
        } else if (gameActive) {
            gameMouseVisible = !gameMouseVisible;
            inputDefaults.edit().putBoolean(VirtualMousePreference.GAME_KEY, gameMouseVisible).apply();
        } else {
            actions.virtualMouse();
        }
        closeMenu();
    }
    /** Outside games the activity shares this preference with the settings page. */
    void setVirtualMouseVisible(boolean value) {
        if (regularMouseVisible == value) return;
        regularMouseVisible = value;
        positionMouse();
    }
    private void positionMouse(){
        if (mouseBar == null || config == null || gameVideo == null) return;
        boolean enabled =
                gameSession != null
                        && !gameSession.isViewOnly()
                        && VirtualMousePreference.shown(
                                mouseVisible(),
                                gameActive && gamePad != null && gamePad.isEditing(),
                                pictureInPicture,
                                waiting.getVisibility() != GONE);
        boolean split = gameVideo.mouseStyle.split;
        boolean shown = enabled && !gameVideo.desktopMouseCaptured();
        boolean visible = shown && split;
        if (visible && mouseDeck == null) {
            mouseDeck = new DeskRail(getContext(), false, railListener(), false, config);
            mouseDeck.setElevation(ui.dp(2));
            addView(mouseDeck, new LayoutParams(-1, -1));
        }
        int bottom = keyboard.isOpen() ? keyboard.preferredHeight() + keyboard.bottomInset() : 0;
        if (mouseDeck != null) {
            if (!visible && mouseDeck.getVisibility() == VISIBLE) mouseDeck.cancelPresses();
            LayoutParams params = (LayoutParams) mouseDeck.getLayoutParams();
            if (params.bottomMargin != bottom) {
                params.bottomMargin = bottom;
                mouseDeck.setLayoutParams(params);
            }
            mouseDeck.setVisibility(visible ? VISIBLE : GONE);
        }
        if (!shown && mouseBar.getVisibility() == VISIBLE) mouseBar.cancelInput();
        boolean needsAnchor =
                enabled
                        && (!split
                                || (!gameActive
                                        && new VirtualMousePreference(inputDefaults).mode()
                                                != Mode.MANUAL));
        if (needsAnchor) {
            float maxY =
                    getHeight()
                            - getPaddingBottom()
                            - bottom
                            - ui.dp(gameVideo.mouseBarHeightDp() + 8);
            float maxX = getWidth() - getPaddingRight() - ui.dp(VirtualMouseBar.WIDTH_DP + 8);
            gameVideo.positionMouseBar(mouseBar, getPaddingLeft(), getPaddingTop(), maxX, maxY);
        } else gameVideo.positionMouseBar(null, 0, 0);
        mouseBar.setVisibility(enabled && !split ? (shown ? VISIBLE : INVISIBLE) : GONE);
    }
    void refreshSessionControls() {
        if (menu != null && menuPage.equals("controls")) openMenu("controls");
    }
    void setMuted(boolean value){muted=value;
        if (menu != null && menuPage.equals("controls")) openMenu("controls");
    }
    boolean acceptsTouchpadScroll() { return menu == null && rail==null && waiting.getVisibility() == GONE; }
    boolean acceptsRemappedMouseButton() {
        return acceptsTouchpadScroll() && !keyboard.isOpen() && !orbHovered && (!gameActive || gameVideo.mouseCaptured());
    }
    boolean menuOpen() { return menu != null || rail!=null; }
    /** Returns true if Back dismissed a panel or released mouse capture. */
    boolean dismissPanelOnBack() {
        if(railOpen()){closeMenu();return true;}
        if(menu==null && gamePad!=null && gamePad.isEditing()){gamePad.setEditing(false);return true;}
        if (remoteList != null) { openMenu("files"); return true; }
        if (menuOpen()) { closeMenu(); return true; }
        if (gameVideo != null && gameVideo.releaseMouseCapture()) return true;
        return closeKeyboard();
    }
    void showControlsMenu() { if (menu == null) openMenu("controls"); }
    void videoSize(int width,int height){waiting.setVisibility(GONE);updateGamePadVisibility();positionMouse();}
    void resetVideoStatistics(){statistics(new RemoteNetworkStatistics.Snapshot(network.report,0,0,0,Double.NaN,network.rtt,network.remoteEncoder,network.localDecoder,network.host,network.captureMethod));}
    void statistics(RemoteNetworkStatistics.Snapshot value){network=value;renderNetwork();}
    void videoSettings(RemoteVideoSettings value){
        settings=value;
        if(gameVideo!=null)gameVideo.setStreamFrameRate(value.applied.frameRate);
        renderVideoSettings();
    }
    void displayResolutions(RemoteDisplayResolutions value, int display) {
        resolutions = value;
        resolutionDisplay = display;
        RemoteDisplayResolutions.Display current = value.display(display);
        if (value.pending && value.requested.scalePercent != 0) {
            if (resizeRequest != null) clearResizeNotice();
        } else if (value.pending && value.requested.displayId == display) {
            if (resizeRequest != value.requested) {
                clearResizeNotice();
                resizeRequest = value.requested;
            }
        } else if (resizeRequest != null) {
            if (value.failed || !resizeRequest.confirms(current)) {
                clearResizeNotice();
            } else if (resizeAfterFrame < 0 && gameSession != null) {
                resizeAfterFrame = gameSession.submittedFrameId();
                postDelayed(checkResize, 300);
                postDelayed(endResize, 5000);
            }
        }
        renderResolutions();
    }
    private void checkResizeFrame() {
        RemoteDisplayResolutions.Request request = resizeRequest;
        if (request == null || gameSession == null || gameVideo == null) return;
        if (gameSession.submittedFrameId() <= resizeAfterFrame || pictureInPicture || !isShown()) {
            postDelayed(checkResize, 200);
            return;
        }
        gameVideo.checkResizeFrame(request, visible -> {
            if (resizeRequest != request) return;
            if (visible) clearResizeNotice();
            else postDelayed(checkResize, 200);
        });
    }
    private void clearResizeNotice() {
        removeCallbacks(checkResize);
        removeCallbacks(endResize);
        resizeAfterFrame = -1;
        resizeRequest = null;
        renderResizeNotice();
    }
    private View makeResizeNotice() {
        LinearLayout row = ui.row();
        GradientDrawable background = ui.background(ui.dark ? 0xE62C2C2E : 0xEDF9F9FB, 22);
        background.setStroke(ui.dp(.5f), ui.dark ? 0x30FFFFFF : 0x80FFFFFF);
        row.setBackground(background);
        row.setElevation(ui.dp(4));
        row.setMinimumHeight(ui.dp(44));
        row.setPadding(ui.dp(18), ui.dp(11), ui.dp(18), ui.dp(11));
        ProgressBar spinner = new ProgressBar(getContext());
        spinner.setIndeterminateTintList(android.content.res.ColorStateList.valueOf(ui.secondary));
        spinner.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
        LinearLayout.LayoutParams size = ui.size(16, 16);
        size.setMarginEnd(ui.dp(10));
        row.addView(spinner, size);
        TextView label = ui.text(L10n.tr("屏幕尺寸自适应调整中"), 15, false);
        label.setTypeface(
                android.graphics.Typeface.create(
                        "sans-serif-medium", android.graphics.Typeface.NORMAL));
        row.addView(label, new LinearLayout.LayoutParams(-2, -2, 1));
        row.setAccessibilityLiveRegion(ACCESSIBILITY_LIVE_REGION_POLITE);
        row.setVisibility(GONE);
        return row;
    }
    private void renderResizeNotice() {
        boolean active = resizeRequest != null && gameSession != null && !gameSession.isViewOnly();
        resizeNotice.setVisibility(active && menu == null && privacyNotice.getVisibility() != VISIBLE ? VISIBLE : GONE);
        if (menuResizeNotice != null) menuResizeNotice.setVisibility(active ? VISIBLE : GONE);
    }
    void privacyScreen(RemotePrivacyScreen value){privacy=value;renderPrivacy();}
    void videoBottomChanged(int bottom) {
        if (bottom == videoBottom) return;
        videoBottom = bottom;
        positionPrivacyNotice();
    }

    private void positionPrivacyNotice() {
        if (privacyNotice.getVisibility() != VISIBLE || privacyNotice.getHeight() == 0) return;
        int gap = ui.dp(12);
        int limit = keyboard.isOpen() ? keyboard.getTop() : getHeight() - getPaddingBottom();
        int lowestTop = limit - privacyNotice.getHeight() - gap;
        // Use the letterbox below the video when available, or overlay its lower edge.
        float y = videoBottom > 0 ? Math.min(videoBottom + gap, lowestTop) : lowestTop;
        y = aboveOverlappingControl(y, mouseBar, gap);
        y = aboveOverlappingControl(y, orb, gap);
        privacyNotice.setY(Math.max(getPaddingTop(), y));
    }

    private float aboveOverlappingControl(float y, View control, int gap) {
        if (control != null && control.getVisibility() == VISIBLE &&
                privacyNotice.getRight() > control.getX() && privacyNotice.getLeft() < control.getX() + control.getWidth() &&
                y + privacyNotice.getHeight() > control.getY() && y < control.getY() + control.getHeight()) {
            return control.getY() - privacyNotice.getHeight() - gap;
        }
        return y;
    }
    void filesChanged() {
        if (gameSession == null) return;
        if (fileList != null) fileList.notifyDataSetChanged();
        if (transferButton == null) return;
        SessionFiles files = gameSession.files;
        transferLabel(sendLabel, files.sendStatus());
        transferLabel(receiveLabel, files.receiveStatus());
        SessionFiles.Transfer only = files.size() == 1 ? files.get(0) : null;
        String title = files.size() == 0 ? "" : L10n.tr("文件传输") + " (" + files.size() + ")";
        if (only != null && only.canSave())
            title = L10n.tr(only.state == SessionFiles.State.SAVE_FAILED ? "重试" : "保存收到的文件");
        transferLabel(transferButton, title);
    }

    private void showTransfers() {
        SessionFiles files = gameSession.files;
        if (files.size() == 1 && files.get(0).canSave()) actions.saveFile(files.get(0).file);
        else if (files.size() > 0) openMenu("files");
    }

    private void transferLabel(TextView label, String status) {
        if (!status.contentEquals(label.getText())) label.setText(status);
        label.setVisibility(status.isEmpty() ? GONE : VISIBLE);
    }

    private void closeMenu(){closeMenu(true);}
    private void closeMenu(boolean restoreMouse){
        closeRail();
        if (remoteList != null) { remoteList.close(); remoteList = null; }
        if (resolutionDialog != null) { resolutionDialog.dismiss(); resolutionDialog = null; }
        resolutionButton = resolutionFeedback = null;
        followScreen = null;
        scaleRow = null;
        menuResizeNotice = null;
        if (menu != null) { removeView(menu); menu = null; menuScroll = null; }
        if (shield != null) { removeView(shield); shield = null; }
        videoFeedback = sendLabel = receiveLabel = transferButton = null;
        fileList = null;
        privacyFeedback = privacyCaption = null;
        privacyButton = null;
        privacyIcon = null;
        pointerShackle = null;
        trafficCells = null;
        trafficRows = null;
        networkDetails = null;
        encryptionLock = encryptionOpen = null;
        settingRows.clear();
        orb.setContentDescription("功能菜单，拖动移位，松手贴边");
        if (restoreMouse) { positionMouse(); renderResizeNotice(); }
        updateOrbIdleTimer();
    }
    private void openMenu(String page){
        closeRail();
        if (gameSession != null) gameSession.cancelTextFocus();
        cancelMouseInput(true);
        closeMenu(false);menuPage=page;
        shield=new View(getContext());
        shield.setElevation(ui.dp(6)); // Above persistent keys, below the orb and menu.
        shield.setOnGenericMotionListener(CONSUME_MOUSE_BUTTONS);
        shield.setOnClickListener(v->closeMenu());addView(shield,new LayoutParams(-1,-1));
        menu=ui.column();menu.setPadding(ui.dp(12),ui.dp(12),ui.dp(12),ui.dp(12));ui.card(menu,18);menu.setElevation(ui.dp(12));
        menu.setClickable(true);
        renderResizeNotice();
        menu.setOnGenericMotionListener(CONSUME_MOUSE_BUTTONS);
        menu.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
        LinearLayout header=ui.row();
        if (!page.equals("controls")) {
            boolean browser = page.equals("browser");
            header.addView(ui.iconButton("back", L10n.tr(browser ? "文件传输" : "返回控制栏"),
                    () -> openMenu(browser ? "files" : "controls")), ui.size(28, 32));
        }
        String label = switch (page) {
            case "controls" -> "●  已连接";
            case "video" -> "画面设置";
            case "browser" -> "远端文件";
            case "files" -> "文件传输";
            default -> "网络状态";
        };
        boolean filePage = page.equals("files") || page.equals("browser");
        TextView title = ui.text(L10n.tr(label), filePage ? 17 : 14, true);
        if (page.equals("controls")) {
            title.setText("已连接  ·  工具栏");
            title.setOnClickListener(
                    v -> {
                        if (gameSession != null && !gameSession.displayFixed) actions.display();
                    });
        }
        header.addView(title,new LinearLayout.LayoutParams(0,-2,1));
        header.addView(ui.iconButton("close", L10n.tr("关闭控制栏"), this::closeMenu), ui.size(30, 32));
        menu.addView(header);ui.gap(menu,9);
        if (page.equals("video")) {
            videoFeedback = ui.text("", 12, false);
            videoFeedback.setOnClickListener(v -> actions.retryVideoSettings());videoFeedback.setPadding(0,0,0,ui.dp(9));menu.addView(videoFeedback);}
        LinearLayout body = ui.column();
        if (page.equals("browser")) {
            remoteList = new RemoteFileList(ui, menu, gameSession, () -> openMenu("files"));
        } else if (page.equals("files")) {
            if (!gameSession.isViewOnly()) {
                LinearLayout buttons = ui.row();
                buttons.addView(FileUi.button(ui, "upload", L10n.tr("发送文件"), ui.blue,
                        FileUi.tint(ui.blue), actions::sendFile), new LinearLayout.LayoutParams(0, ui.dp(50), 1));
                buttons.addView(new View(getContext()), ui.size(10, 1));
                int teal = FileUi.teal(ui);
                buttons.addView(
                        FileUi.button(
                                ui,
                                "display",
                                L10n.tr("远端文件"),
                                teal,
                                FileUi.tint(teal),
                                () -> openMenu("browser")),
                        new LinearLayout.LayoutParams(0, ui.dp(50), 1));
                menu.addView(buttons);
                ui.gap(menu, 8);
            }
            fileList = new SessionFileList(ui, gameSession.files, actions::saveFile,
                    gameSession.isViewOnly() ? null : gameSession::retryFile);
            fileList.attach(menu);
        } else {
            menuScroll = new ScrollView(getContext());
            menu.addView(menuScroll, new LinearLayout.LayoutParams(-1, 0, 1));
            menuScroll.addView(body);
            if (page.equals("network")) {
                // Reserve the scrollbar's width plus a gap before right-aligned statistics.
                menuScroll.setScrollBarStyle(View.SCROLLBARS_OUTSIDE_INSET);
                body.setPadding(0, 0, ui.dp(6), 0);
            }
        }
        if(page.equals("controls")){
            VirtualMousePreference mouse = new VirtualMousePreference(inputDefaults);
            Mode mode = inputDefaults == null ? Mode.MANUAL : mouse.mode();
            boolean pinned = mode == Mode.PINNED;
            boolean follows = mode == Mode.FOLLOW;
            boolean inverted = inputDefaults != null && inputDefaults.getBoolean(VirtualMousePreference.INVERT_WHEEL_KEY, false);
            boolean pointerOn=gameVideo!=null && gameVideo.mouseStyle.show;
            boolean padOn=gameVideo!=null && gameVideo.mouseStyle.trackpad;
            String[] labels = {
                L10n.tr("键盘"),
                mouseVisible() ? L10n.tr("收起鼠标") : L10n.tr("虚拟鼠标"),
                relative ? L10n.tr("相对鼠标") : L10n.tr("绝对鼠标"),
                L10n.tr("显示器"),
                L10n.tr("画面设置"),
                muted ? L10n.tr("静音") : L10n.tr("声音"),
                L10n.tr("文件传输"),
                L10n.tr("网络状态"),
                L10n.tr("剪贴板"),
                L10n.tr("隐私屏"),
                L10n.tr(gameActive ? "退出游戏模式" : "游戏模式"),
                L10n.tr("原生触控"),
                L10n.tr("仅观看"),
                L10n.tr("自动旋转屏幕"),
                L10n.tr("编辑游戏按键"),
                L10n.tr(
                        gameSession != null && gameSession.microphoneSharing
                                ? "停止共享麦克风"
                                : gameSession != null && gameSession.microphonePending()
                                        ? "连接中…"
                                        : "共享麦克风"),
                L10n.tr("固定指针"),
                L10n.tr("翻转滚轮方向"),
                L10n.tr("跟随指针"),
                L10n.tr("按键映射"),
                "鼠标样式",
                pointerOn ? "隐藏指针" : "显示指针",
                padOn ? "关闭触摸板" : "开启触摸板",
                "功能栏设置",
                gameVideo != null && gameVideo.mouseStyle.pinch ? "关闭双指缩放" : "开启双指缩放"
            };
            String[] icons = {
                "keyboard",
                "mouse",
                "mouse",
                "display",
                "sliders",
                "audio",
                "folder",
                "chart",
                "clipboard",
                "eye",
                "gamepad",
                "mouse",
                "monitor_eye",
                "rotate",
                "settings",
                "microphone",
                "cursor_lock",
                "invert_wheel",
                "cursor_follow",
                "key_mapping",
                "settings",
                "cursor_follow",
                "mouse",
                "settings",
                "display"
            };
            Runnable[] clicks = {
                () -> {
                    closeMenu();
                    toggleKeyboard();
                },
                this::toggleMouse,
                actions::mouse,
                actions::display,
                () -> openMenu("video"),
                actions::mute,
                () -> openMenu("files"),
                () -> openMenu("network"),
                actions::clipboard,
                actions::togglePrivacy,
                this::toggleGame,
                this::toggleNativeTouch,
                this::toggleViewOnly,
                () -> {
                    actions.setAutoRotate(!actions.autoRotate());
                    openMenu("controls");
                },
                () -> {
                    closeMenu();
                    gamePad.setEditing(true);
                },
                actions::toggleMicrophone,
                () -> {
                    float startAngle = pointerShackle.getRotationY();
                    gameVideo.setFixedMousePointer(!pinned);
                    mouse.setMode(pinned ? Mode.MANUAL : Mode.PINNED);
                    openMenu("controls");
                    if (pointerShackle != null) {
                        pointerShackle.setRotationY(startAngle);
                        pointerShackle
                                .animate()
                                .rotationY(pinned ? 180 : 0)
                                .setDuration(200)
                                .start();
                    }
                },
                () -> {
                    gameVideo.setInvertWheel(!inverted);
                    inputDefaults
                            .edit()
                            .putBoolean(VirtualMousePreference.INVERT_WHEEL_KEY, !inverted)
                            .apply();
                    openMenu("controls");
                },
                () -> {
                    Mode next = follows ? Mode.MANUAL : Mode.FOLLOW;
                    gameVideo.setMouseBarMode(next);
                    mouse.setMode(next);
                    openMenu("controls");
                },
                () -> {
                    closeMenu();
                    actions.releasePhysicalKeys();
                    actions.keyboardMapping();
                },
                this::mouseStyleMenu,
                () -> mouseSwitch(true),
                () -> mouseSwitch(false),
                this::railSettings,
                () -> {
                    closeMenu();
                    MouseStyle v = gameVideo.mouseStyle;
                    v.pinch = !v.pinch;
                    v.save();
                    applyMouseSettings();
                    Toast.makeText(
                                    getContext(),
                                    v.pinch ? "已开启双指缩放" : "已关闭双指缩放",
                                    Toast.LENGTH_SHORT)
                            .show();
                }
            };
            menuColumns=controlColumns();
            java.util.List<Integer> visibleControls=new java.util.ArrayList<>();
            int[] controlOrder = {RAIL_SETTINGS, 0, 1, MOUSE_STYLE, MAP_POINTER, MAP_TRACKPAD, MAP_ZOOM, 12, PIN_POINTER, FOLLOW_POINTER, INVERT_WHEEL, KEYBOARD_MAPPING, 2, 11, 10, EDIT_GAME_CONTROLS, 3, 4, 13, 5, 15, 8, 6, 7, 9};
            for (int index : controlOrder) {
                if (index == 3 && gameSession != null && gameSession.displayFixed) continue;
                if ((index==MAP_POINTER || index==MAP_TRACKPAD || index==MAP_ZOOM || index==EDIT_GAME_CONTROLS) && !gameActive) continue;
                if(index>=MOUSE_STYLE && gameVideo==null)continue;
                if(index==11 && gameActive && padOn)continue;
                if ((index == PIN_POINTER || index == FOLLOW_POINTER) && (gameActive || gameVideo == null)) continue;
                if (index == INVERT_WHEEL && gameVideo == null) continue;
                if (index == KEYBOARD_MAPPING && (!knownHost || gameActive)) continue;

                if (index == 12 && gameSession == null) continue;
                if (gameSession != null && gameSession.isViewOnly() &&
                        index != RAIL_SETTINGS && index != 3 && index != 4 && index != 5 && index != 7 && index != 12 && index != 13) continue;
                if (index == 15 && (gameSession == null || !gameSession.supportsMicrophone)) continue;
                if (index == 11 && (gameSession == null || !gameSession.supportsNativeTouch())) continue;
                if (index == 2 && gameVideo != null && (gameVideo.nativeTouchEnabled() || gameVideo.pointerPinned())) continue;
                if (gameActive && (index == 2 || index == INVERT_WHEEL)) continue;
                if (index == 9 && !privacy.desktopAvailable()) continue;
                // Fill the last column with the wheel so the pointer modes share a row.
                if (index == INVERT_WHEEL && visibleControls.indexOf(PIN_POINTER) == menuColumns - 1)
                    visibleControls.add(menuColumns - 1, index);
                else visibleControls.add(index);
            }
            int controlCount=visibleControls.size();
            for(int row=0;row<(controlCount+menuColumns-1)/menuColumns;row++){LinearLayout line=ui.row();for(int col=0;col<menuColumns;col++){int position=row*menuColumns+col;if(position>=controlCount){View spacer=new View(getContext());LinearLayout.LayoutParams p=new LinearLayout.LayoutParams(0,ui.dp(52),1);if(col>0)p.leftMargin=ui.dp(7);line.addView(spacer,p);continue;}int index=visibleControls.get(position);LinearLayout control=ui.column();control.setGravity(Gravity.CENTER);control.setBackground(ui.background(ui.dark?ui.control:0xFFF0F0F2,10));MobileUi.Icon icon=ui.icon(icons[index],ui.ink);
                    control.addView(index == PIN_POINTER ? pointerLockIcon(icon, pinned) : icon, ui.size(19,19));
                    ui.gap(control,4);TextView caption=ui.text(labels[index],10,false);caption.setMaxLines(2);caption.setAutoSizeTextTypeUniformWithConfiguration(8,10,1,android.util.TypedValue.COMPLEX_UNIT_SP);caption.setGravity(Gravity.CENTER);control.addView(caption);control.setContentDescription(labels[index]);control.setClickable(true);control.setFocusable(true);control.setOnClickListener(v->clicks[index].run());
                    if ((index==MAP_POINTER && pointerOn) || (index==MAP_TRACKPAD && padOn)
                            || (index == 1 && mouseVisible()) || (index==MAP_ZOOM && gameVideo.mouseStyle.pinch)
                            || (index == 11 && gameVideo.nativeTouchEnabled()) || (index == 12 && gameSession.isViewOnly())
                            || (index == 8 && gameSession != null && gameSession.clipboardSync.enabled())
                            || (index == 15 && gameSession.microphoneSharing) || (index == 13 && actions.autoRotate())
                            || (index == PIN_POINTER && pinned) || (index == FOLLOW_POINTER && follows)
                            || (index == INVERT_WHEEL && inverted)) {
                        control.setSelected(true);
                        control.setBackground(ui.background(ui.accentSurface,10));
                    }
                    if(index==9){privacyButton=control;privacyIcon=icon;privacyCaption=caption;}
                    LinearLayout.LayoutParams p=new LinearLayout.LayoutParams(0,ui.dp(52),1);if(col>0)p.leftMargin=ui.dp(7);line.addView(control,p);
                }body.addView(line);if((row+1)*menuColumns<controlCount)ui.gap(body,7);}
            privacyFeedback = ui.text("", 11, false);
            privacyFeedback.setTextColor(ui.secondary);privacyFeedback.setPadding(0,ui.dp(7),0,0);privacyFeedback.setAccessibilityLiveRegion(ACCESSIBILITY_LIVE_REGION_POLITE);body.addView(privacyFeedback);renderPrivacy();
            ui.gap(body,7);
            sendLabel = ui.text("", 11, false);
            sendLabel.setTextColor(ui.secondary);sendLabel.setAccessibilityLiveRegion(ACCESSIBILITY_LIVE_REGION_POLITE);body.addView(sendLabel);
            receiveLabel = ui.text("", 11, false);
            receiveLabel.setTextColor(ui.secondary);receiveLabel.setAccessibilityLiveRegion(ACCESSIBILITY_LIVE_REGION_POLITE);body.addView(receiveLabel);
            transferButton = ui.action("", ui.blue, this::showTransfers);
            transferButton.setTextSize(13);
            body.addView(transferButton);
            filesChanged();
        }else if(page.equals("network")){
            networkPage(body);
        }else if(page.equals("video")){
            TextView resolutionTitle = ui.text(L10n.tr("被控端分辨率"), 12, false);
            resolutionTitle.setTextColor(ui.secondary);body.addView(resolutionTitle);ui.gap(body,5);
            resolutionButton = ui.action("", ui.ink, this::chooseResolution);
            resolutionButton.setTextSize(13);resolutionButton.setBackground(ui.background(ui.dark?ui.control:0xFFF0F0F2,7));body.addView(resolutionButton,ui.size(-1,34));
            followScreen = new Switch(getContext());
            followScreen.setText(L10n.tr("跟随本机屏幕"));
            followScreen.setTextSize(13);
            followScreen.setTextColor(ui.ink);
            followScreen.setMinHeight(ui.dp(44));
            followScreen.setPaddingRelative(ui.dp(12), 0, 0, 0);
            followScreen.setSwitchPadding(ui.dp(8));
            followScreen.setOnCheckedChangeListener((button, checked) -> {
                RemoteDisplayResolutions.Display display = resolutions.display(resolutionDisplay);
                if (display == null || checked == resolutions.follows(display)) return;
                actions.followScreen(checked);
                // A fixed mode on a virtual display needs host confirmation.
                renderResolutions();
            });
            body.addView(followScreen, ui.size(-1, -2));
            menuResizeNotice = makeResizeNotice();
            body.addView(menuResizeNotice, ui.size(-2, -2));
            scaleRow = new ScaleRow(body);
            resolutionFeedback = ui.text("", 12, false);
            resolutionFeedback.setTextColor(ui.secondary);resolutionFeedback.setAccessibilityLiveRegion(ACCESSIBILITY_LIVE_REGION_POLITE);body.addView(resolutionFeedback);ui.gap(body,12);renderResolutions();
            settingRows.add(
                    new SettingRow(
                            body,
                            0,
                            L10n.tr("画面质量"),
                            new String[] {L10n.tr("低"), L10n.tr("中"), L10n.tr("高")},
                            new int[] {0, 1, 2}));
            ui.gap(body,12);
            settingRows.add(
                    new SettingRow(
                            body,
                            1,
                            L10n.tr("画面采集帧率"),
                            new String[] {"30 fps", "60 fps", "120 fps", "144 fps"},
                            new int[] {30, 60, 120, 144}));
            ui.gap(body,12);
            settingRows.add(
                    new SettingRow(
                            body,
                            2,
                            L10n.tr("画面偏好"),
                            RemoteVideoSettings.preferences(),
                            new int[] {0, 1, 2}));
            renderVideoSettings();
        }
        if (!filePage) {
            ui.gap(menu, 9);
            TextView disconnect = ui.action(L10n.tr("断开连接"), Color.WHITE, () -> {
                closeMenu(); closeKeyboard(); actions.disconnect();
            });
            disconnect.setMinHeight(ui.dp(34));
            disconnect.setTextSize(14);
            disconnect.setBackground(ui.background(DANGER_FILL, 8));
            menu.addView(disconnect, ui.size(-1, 34));
        }
        addView(menu,new LayoutParams(panelWidth(getWidth()),panelHeight(getHeight())));orb.bringToFront();
        orb.setContentDescription(L10n.tr("收起远程控制菜单"));
        if(page.equals("controls") && canShowRail())openRail();
        updateOrbIdleTimer();
    }
    private void renderPrivacy(){
        boolean showPrivacy = privacy.desktopAvailable() && (gameSession == null || !gameSession.isViewOnly());
        if (menu != null && menuPage.equals("controls") && (privacyButton != null) != showPrivacy) {
            openMenu("controls");return;
        }
        long now=android.os.SystemClock.elapsedRealtime();privacy.tick(now);
        String warning = privacy.sessionWarning(now);
        // Acknowledging a warning hides it until the privacy state changes.
        if (!android.text.TextUtils.equals(privacyNoticeText.getText(), warning)) {
            privacyNotice.setVisibility(warning.isEmpty() ? GONE : VISIBLE);
            if (!warning.isEmpty() && gameVideo != null && gameVideo.desktopMouseCaptured())
                gameVideo.releaseMouse();
            privacyNoticeText.setText(warning);
            renderResizeNotice();
        }
        if (privacyFeedback != null) {
            String feedback = privacy.feedback(now);
            if (!android.text.TextUtils.equals(privacyFeedback.getText(), feedback)) privacyFeedback.setText(feedback);
            privacyFeedback.setVisibility(feedback.isEmpty() ? GONE : VISIBLE);
        }
        if(privacyButton==null)return;
        boolean enabled=privacy.enabled(now);
        String action = privacy.active() ? L10n.tr("关闭隐私屏") : L10n.tr("开启隐私屏");
        privacyIcon.setName(enabled?"eye_off":"eye");
        privacyCaption.setText(privacy.buttonTitle(now));
        privacyButton.setSelected(enabled);
        privacyButton.setContentDescription(action+"，"+privacy.status(now));
        privacyButton.setEnabled(privacy.canToggle(now));privacyButton.setAlpha(privacyButton.isEnabled()?1f:.45f);
    }
    private final class SettingRow {
        final int field;final int[] values;final SegmentedControl group;
        SettingRow(LinearLayout body,int field,String title,String[] labels,int[] values){
            this.field=field;this.values=values;
            TextView label=ui.text(title,12,false);label.setTextColor(ui.secondary);body.addView(label);ui.gap(body,5);
            group=new SegmentedControl(ui,labels,selectionIndex(),settings.supported,index->actions.videoSettings(field,values[index]));
            group.setPadding(ui.dp(2),ui.dp(2),ui.dp(2),ui.dp(2));body.addView(group);
            for(int i=0;i<labels.length;i++){
                TextView button=(TextView)group.getChildAt(i);button.setTextSize(12);button.setMinHeight(ui.dp(28));button.setSingleLine();button.setAutoSizeTextTypeUniformWithConfiguration(9,12,1,android.util.TypedValue.COMPLEX_UNIT_SP);
                button.setContentDescription(title + "，" + labels[i]);
                button.setLayoutParams(new LinearLayout.LayoutParams(0,ui.dp(28),1));
            }
        }
        int selectionIndex(){
            if (!settings.pending && settings.appliedRequestId < 0) return -1;
            int selected=field==0?settings.selection.quality:field==1?settings.selection.frameRate:settings.selection.preference;
            for(int i=0;i<values.length;i++)if(values[i]==selected)return i;return 0;
        }
        void render(){
            group.setSelection(selectionIndex());group.setOptionsEnabled(settings.supported);
            if(field==1) for(int i=0;i<values.length;i++)
                group.getChildAt(i).setVisibility(values[i]<=60||settings.highFrameRate?VISIBLE:GONE);
        }
    }
    private final class ScaleRow implements SeekBar.OnSeekBarChangeListener {
        final LinearLayout row = ui.row();
        final TextView value = ui.text("", 12, false);
        final SeekBar slider = new SeekBar(getContext()) {
            @Override public boolean dispatchTouchEvent(MotionEvent event) {
                // A vertical scroll cancels the drag but still calls onStopTrackingTouch.
                if (event.getActionMasked() == MotionEvent.ACTION_CANCEL) dragging = null;
                return super.dispatchTouchEvent(event);
            }
        };
        RemoteDisplayResolutions.Display dragging;

        ScaleRow(LinearLayout body) {
            row.setGravity(Gravity.CENTER_VERTICAL);
            TextView label = ui.text("DPI", 12, false);
            label.setTextColor(ui.secondary);
            row.addView(label);
            slider.setOnSeekBarChangeListener(this);
            row.addView(slider, new LinearLayout.LayoutParams(0, ui.dp(44), 1));
            value.setGravity(Gravity.END);
            value.setMinWidth(ui.dp(40));
            row.addView(value);
            body.addView(row);
        }
        void render(RemoteDisplayResolutions.Display display, boolean enabled) {
            boolean visible = display != null && !display.scaleOptions.isEmpty();
            row.setVisibility(visible ? VISIBLE : GONE);
            slider.setEnabled(visible && enabled);
            row.setAlpha(enabled ? 1f : .45f);
            if (!visible || dragging != null) return;
            int percent = display.scalePercent;
            if (resolutions.pending && resolutions.requested.displayId == display.id
                    && display.scaleOptions.contains(resolutions.requested.scalePercent))
                percent = resolutions.requested.scalePercent;
            slider.setMax(display.scaleOptions.size() - 1);
            slider.setProgress(display.scaleOptions.indexOf(percent));
            show(percent);
        }
        private void show(int percent) {
            String label = String.format(java.util.Locale.ROOT, "%d%%", percent);
            value.setText(label);
            slider.setContentDescription("DPI " + label);
            if (android.os.Build.VERSION.SDK_INT >= 30) slider.setStateDescription(label);
        }
        @Override public void onStartTrackingTouch(SeekBar bar) {
            dragging = resolutions.display(resolutionDisplay);
        }
        @Override public void onProgressChanged(SeekBar bar, int index, boolean fromUser) {
            if (!fromUser || !bar.isEnabled()) return;
            RemoteDisplayResolutions.Display display = dragging != null ? dragging : resolutions.display(resolutionDisplay);
            if (display == null || index >= display.scaleOptions.size()) return;
            int percent = display.scaleOptions.get(index);
            show(percent);
            if (dragging == null) actions.displayScale(percent); // Keyboard or accessibility action.
        }
        @Override public void onStopTrackingTouch(SeekBar bar) {
            RemoteDisplayResolutions.Display start = dragging, current = resolutions.display(resolutionDisplay);
            dragging = null;
            if (start != null && current != null && start.id == current.id && start.scaleKey.equals(current.scaleKey)
                    && start.scaleOptions.equals(current.scaleOptions) && bar.isEnabled())
                actions.displayScale(start.scaleOptions.get(bar.getProgress()));
            renderResolutions();
        }
    }
    private void renderResolutions(){
        renderResizeNotice();
        if(resolutionButton==null)return;
        RemoteDisplayResolutions.Display display=resolutions.display(resolutionDisplay);
        boolean canAdjust = (gameSession == null || !gameSession.isViewOnly()) && resolutions.desktopAvailable && !resolutions.pending;
        scaleRow.render(display, canAdjust);
        boolean supported = display != null && !display.modes.isEmpty();
        boolean enabled = canAdjust && supported;
        followScreen.setVisibility(supported ? VISIBLE : GONE);
        followScreen.setEnabled(enabled);
        followScreen.setChecked(display != null && resolutions.follows(display));
        resolutionButton.setText(display==null?L10n.tr("设备不支持"):display.current.label()+" ▾");
        resolutionButton.setEnabled(enabled);resolutionButton.setAlpha(enabled?1f:.45f);
        String feedback = resolutions.pending && (resolutions.requested.scalePercent == 0 ||
                resolutions.requested.displayId != resolutionDisplay) ? "" : resolutions.feedback();
        resolutionFeedback.setText(feedback);
        resolutionFeedback.setVisibility(feedback.isEmpty() ? GONE : VISIBLE);
    }
    private void chooseResolution(){
        RemoteDisplayResolutions.Display display=resolutions.display(resolutionDisplay);
        if(display==null||resolutions.pending||display.modes.isEmpty())return;
        String[] labels=new String[display.modes.size()];
        int selected=-1;
        for(int i=0;i<display.modes.size();i++){
            labels[i]=display.modes.get(i).label();
            if(display.current.same(display.modes.get(i)))selected=i;
        }
        resolutionDialog=new android.app.AlertDialog.Builder(getContext())
            .setTitle(L10n.tr("被控端分辨率"))
            .setSingleChoiceItems(labels,selected,(dialog,index)->{
                dialog.dismiss();resolutionDialog=null;
                RemoteDisplayResolutions.Display current=resolutions.display(resolutionDisplay);
                if(current!=null&&current.id==display.id&&current.key.equals(display.key))actions.displayResolution(display.modes.get(index));
            }).setNegativeButton(L10n.tr("取消"),null).show();
    }
    private void renderVideoSettings(){
        if (videoFeedback != null) {
            String feedback = settings.feedback();
            videoFeedback.setText(feedback);
            videoFeedback.setEnabled(settings.failed);
            videoFeedback.setTextColor(settings.failed ? ui.blue : ui.secondary);
            videoFeedback.setVisibility(feedback.isEmpty() ? GONE : VISIBLE);
        }
        for(SettingRow row:settingRows)row.render();
    }
    private void networkPage(LinearLayout body){
        endpointsExpanded = false;
        trafficCells=new TextView[4][3];trafficRows=new LinearLayout[4];
        String[] names = {L10n.tr("视频"), L10n.tr("音频"), L10n.tr("数据"), L10n.tr("合计")};
        LinearLayout heading = trafficRow(body, "", new TextView[3], false);
        ((TextView) heading.getChildAt(1)).setText(L10n.tr("接收"));
        ((TextView) heading.getChildAt(2)).setText(L10n.tr("发送"));
        ((TextView) heading.getChildAt(3)).setText(L10n.tr("丢包率"));
        for(int i=0;i<heading.getChildCount();i++)((TextView)heading.getChildAt(i)).setTextColor(ui.secondary);
        for(int i=0;i<4;i++)trafficRows[i]=trafficRow(body,names[i],trafficCells[i],i==3);
        ui.gap(body,10);ui.divider(body);ui.gap(body,10);
        String[] titles = {
            L10n.tr("帧率"),
            L10n.tr("分辨率"),
            L10n.tr("画面延时"),
            L10n.tr("连接延时（RTT）"),
            L10n.tr("连接方式"),
            L10n.tr("本端地址"),
            L10n.tr("对端地址"),
            L10n.tr("媒体加密"),
            L10n.tr("控制端"),
            L10n.tr("被控端"),
            L10n.tr("采集方式"),
            L10n.tr("被控端编码器"),
            L10n.tr("控制端解码器")
        };
        networkDetails=new TextView[titles.length];
        for(int i=0;i<titles.length;i++){LinearLayout row=ui.row();
            boolean longValue=i>=LOCAL_ENDPOINT && i!=ENCRYPTION;
            TextView title=ui.text(titles[i],12,false);title.setTextColor(ui.secondary);row.addView(title,longValue?new LinearLayout.LayoutParams(-2,-2):new LinearLayout.LayoutParams(0,-2,1));
            if(i==ENCRYPTION){
                encryptionLock = ui.icon("lock", ui.green);
                encryptionOpen = ui.icon("unlock", ui.secondary);
                for(View icon:new View[]{encryptionLock,encryptionOpen}){LinearLayout.LayoutParams p=ui.size(14,14);p.rightMargin=ui.dp(4);row.addView(icon,p);}}
            TextView value=ui.text("—",12,false);value.setFontFeatureSettings("tnum");
            if(longValue){value.setGravity(Gravity.END);value.setSingleLine();value.setEllipsize(android.text.TextUtils.TruncateAt.MARQUEE);value.setMarqueeRepeatLimit(-1);value.setSelected(true);LinearLayout.LayoutParams p=new LinearLayout.LayoutParams(0,-2,1);p.leftMargin=ui.dp(8);row.addView(value,p);}else row.addView(value);
            if(i==CONNECTION_MODE) {
                row.setOnClickListener(v -> { endpointsExpanded=!endpointsExpanded; renderNetwork(); });
            }
            networkDetails[i]=value;
            LinearLayout.LayoutParams layout=new LinearLayout.LayoutParams(-1,-2);
            if(i>0)layout.topMargin=ui.dp(7);
            body.addView(row,layout);
        }
        renderNetwork();
    }
    private LinearLayout trafficRow(LinearLayout body,String title,TextView[] cells,boolean total){
        LinearLayout row=ui.row();row.setPadding(ui.dp(4),ui.dp(5),ui.dp(4),ui.dp(5));body.addView(row);if(total)row.setBackground(ui.background(ui.dark?ui.control:0x122E7ADB,5));
        TextView label=ui.text(title,11,total);row.addView(label,ui.size(28,-2));
        for(int i=0;i<3;i++){
            TextView cell = ui.text("—", 11, total);
            cell.setGravity(Gravity.END);cell.setSingleLine();
            cell.setFontFeatureSettings("tnum");
            cell.setAutoSizeTextTypeUniformWithConfiguration(8,11,1,android.util.TypedValue.COMPLEX_UNIT_SP);
            LinearLayout.LayoutParams p=i==2?ui.size(46,16):new LinearLayout.LayoutParams(0,ui.dp(16),1);p.leftMargin=ui.dp(4);row.addView(cell,p);cells[i]=cell;}
        return row;
    }
    private void renderNetwork(){
        if(trafficCells==null)return;
        String[] names={L10n.tr("视频"),L10n.tr("音频"),L10n.tr("数据"),L10n.tr("合计")};
        for(int i=0;i<4;i++){
            RemoteNetworkStatistics.Traffic traffic=network.report==null?null:network.report.traffic[i];
            String in=RemoteNetworkStatistics.bitrate(traffic==null?-1:traffic.inbound),out=RemoteNetworkStatistics.bitrate(traffic==null?-1:traffic.outbound),loss=RemoteNetworkStatistics.loss(traffic==null?Double.NaN:traffic.loss);
            trafficCells[i][0].setText(in);trafficCells[i][1].setText(out);trafficCells[i][2].setText(loss);
            trafficRows[i].setContentDescription(
                    L10n.format("{0}，接收 {1}，发送 {2}，丢包率 {3}", names[i], in, out, loss));
        }
        boolean direct=network.report!=null && network.report.mode==0
                && !network.report.localEndpoint.isEmpty() && !network.report.remoteEndpoint.isEmpty();
        if(!direct) endpointsExpanded=false;
        View modeRow=(View)networkDetails[CONNECTION_MODE].getParent();
        modeRow.setClickable(direct);
        modeRow.setFocusable(direct);
        String mode=network.mode();
        if(direct) mode+=endpointsExpanded?"  ▾":"  ▸";
        String[] values = {
            network.fps + " FPS",
            network.resolution(),
            RemoteNetworkStatistics.latency(network.latency),
            RemoteNetworkStatistics.latency(network.rtt),
            mode,
            direct ? network.report.localEndpoint : "",
            direct ? network.report.remoteEndpoint : "",
            network.report == null
                    ? "—"
                    : network.report.srtp ? L10n.tr("SRTP 已启用") : L10n.tr("未启用"),
            "Android / " + BuildConfig.VERSION_NAME,
            network.host,
            network.captureMethod.isEmpty() ? "—" : network.captureMethod,
            network.remoteEncoder.isEmpty() ? "—" : network.remoteEncoder,
            network.localDecoder.isEmpty() ? "—" : network.localDecoder
        };
        for(int i=LOCAL_ENDPOINT;i<=REMOTE_ENDPOINT;i++)
            ((View)networkDetails[i].getParent()).setVisibility(endpointsExpanded?VISIBLE:GONE);
        // Reassigning identical text every statistics tick restarts the marquee.
        for(int i=0;i<values.length;i++)if(!android.text.TextUtils.equals(networkDetails[i].getText(),values[i]))networkDetails[i].setText(values[i]);
        networkDetails[CONNECTION_MODE].setTextColor(direct?ui.blue:ui.ink);
        networkDetails[ENCRYPTION].setTextColor(network.report!=null&&network.report.srtp?ui.green:ui.secondary);
        encryptionLock.setVisibility(network.report!=null&&network.report.srtp?VISIBLE:GONE);encryptionOpen.setVisibility(network.report!=null&&!network.report.srtp?VISIBLE:GONE);
    }
    private View pointerLockIcon(MobileUi.Icon body, boolean pinned) {
        FrameLayout icon = new FrameLayout(getContext());
        icon.addView(body);
        pointerShackle = ui.icon("cursor_shackle", ui.ink);
        pointerShackle.setPivotX(ui.dp(19) * 18.5f / 24);
        pointerShackle.setRotationY(pinned ? 0 : 180);
        icon.addView(pointerShackle);
        return icon;
    }

    private int controlColumns(){return getMeasuredHeight()<ui.dp(400)&&getMeasuredWidth()>=ui.dp(400)?4:3;}
    private int panelWidth(int width) {
        width -= getPaddingLeft() + getPaddingRight();
        if (menuPage.equals("controls") && canShowRail()) {
            int remaining =
                    width
                            - DeskRail.barWidth(width, getResources().getDisplayMetrics().density)
                            - ui.dp(25);
            return Math.max(
                    1,
                    Math.min(
                            remaining,
                            Math.min(ui.dp(365), Math.max(ui.dp(277), Math.round(width * .41f)))));
        }
        int preferred = controlColumns() == 4 ? ui.dp(380) : Math.max(ui.dp(280), Math.min(ui.dp(340), width - ui.dp(160)));
        return Math.max(1, Math.min(width - ui.dp(16), preferred));
    }
    private int panelHeight(int height){
        height -= getPaddingTop() + getPaddingBottom();
        if (remoteList != null) return Math.min(ui.dp(566), Math.max(1, height - ui.dp(16)));
        if (fileList != null) {
            int rows = Math.max(2, Math.min(6, fileList.getCount()));
            return Math.min(ui.dp((gameSession.isViewOnly() ? 104 : 162) + 70 * rows), Math.max(1, height - ui.dp(16)));
        }
        // First measure every row at its natural height, then cap only to the
        // safe viewport. The weighted ScrollView takes any remaining space.
        LinearLayout.LayoutParams scrollParams=(LinearLayout.LayoutParams)menuScroll.getLayoutParams();
        scrollParams.height=LayoutParams.WRAP_CONTENT;scrollParams.weight=0;
        menu.measure(MeasureSpec.makeMeasureSpec(panelWidth(getMeasuredWidth()),MeasureSpec.EXACTLY),
                     MeasureSpec.makeMeasureSpec(0,MeasureSpec.UNSPECIFIED));
        int contentHeight=menu.getMeasuredHeight();
        scrollParams.height=0;scrollParams.weight=1;
        menu.forceLayout();menuScroll.forceLayout();
        return Math.min(contentHeight,Math.max(1,height-ui.dp(16)));
    }
    private void positionMenu() {
        if (menu == null) return;
        int gap = ui.dp(8);
        float x = orbDockedLeft ? orb.getRight() + ui.dp(12) : orb.getLeft() - ui.dp(12) - menu.getWidth();
        if (config != null) {
            int safeWidth = getWidth() - getPaddingLeft() - getPaddingRight();
            int strip =
                    rail == null
                            ? 0
                            : DeskRail.barWidth(
                                    safeWidth, getResources().getDisplayMetrics().density);
            x = getPaddingLeft() + config.menuX(safeWidth, strip, menu.getWidth(), gap);
            if (rail == null
                    && orb.getVisibility() == VISIBLE
                    && config.menuRight != orbDockedLeft) {
                x = config.menuRight ? orb.getLeft() - gap - menu.getWidth() : orb.getRight() + gap;
            }
        }
        menu.setX(bound(x, getPaddingLeft() + gap, getWidth() - getPaddingRight() - menu.getWidth() - gap));
        menu.setY(bound(orb.getY(), getPaddingTop() + gap, getHeight() - getPaddingBottom() - menu.getHeight() - gap));
    }

    // Keep panels inside the safe area. The orb can dock beside the camera.
    @android.annotation.TargetApi(30)
    void setCutouts(DisplayCutout display, android.graphics.Insets safe, android.graphics.Insets pad) {
        setClipToPadding(false);
        setPadding(safe.left - pad.left, safe.top - pad.top, safe.right - pad.right, safe.bottom - pad.bottom);
        updateGamePadInsets();
        List<SessionCutout> next = new ArrayList<>();
        if (display != null) {
            int gap = ui.dp(4);
            for (Rect r : display.getBoundingRects()) {
                next.add(new SessionCutout(r.left - pad.left - gap, r.top - pad.top - gap,
                        r.right - pad.left + gap, r.bottom - pad.top + gap));
            }
        }
        if (!cutouts.equals(next)) {
            cutouts.clear();
            cutouts.addAll(next);
            requestLayout();
        }
    }

    private int orbTravel() {
        return Math.max(0, getHeight() - orb.getMeasuredHeight() - 2 * ui.dp(8));
    }
    private void layoutOrb() {
        int width = orb.getMeasuredWidth(), height = orb.getMeasuredHeight();
        int maxX = Math.max(0, getWidth() - width);
        int edge=systemBackExit()?ui.dp(9):0;
        int left = orbDragging ? Math.round(bound(orbDragX, 0, maxX)) :
                (orbDockedLeft ? Math.min(maxX,getPaddingLeft()+edge) : Math.max(0,maxX-getPaddingRight()-edge));
        int minTop = ui.dp(8), travel = orbTravel(), maxTop = minTop + travel;
        float restingY = orbFraction < 0 ? Math.max(ui.dp(12),getHeight()*.11f-height/2f) : minTop + orbFraction * travel;
        // Avoid cutouts for this layout without changing the user's saved position.
        int top = Math.round(bound(orbDragging ? orbDragY : restingY, minTop, maxTop));
        if (gameVideo != null && gameVideo.desktopMouseCaptured()) {
            // The cursor cannot enter letterbox margins. Keep the orb reachable
            // without covering the remote title bar or taskbar.
            gameVideo.visibleDesktopBounds(desktopBounds);
            if (desktopBounds.width() >= width)
                left = orbDockedLeft ? desktopBounds.left : desktopBounds.right - width;
            if (desktopBounds.height() >= 3 * height) {
                minTop = desktopBounds.top + height;
                maxTop = desktopBounds.bottom - 2 * height;
                top = Math.max(minTop, Math.min(top, maxTop));
            }
        }
        if (!cutouts.isEmpty()) {
            int free = SessionCutout.orbTop(cutouts, left, top, width, height, minTop, maxTop);
            if (free >= 0) top = free;
            else {
                left = Math.max(getPaddingLeft(), Math.min(left, maxX - getPaddingRight()));
                top = Math.max(getPaddingTop(), Math.min(top, getHeight() - height - getPaddingBottom()));
            }
        }
        orb.layout(left, top, left + width, top + height);
    }
    private void setOrbIdle(boolean idle) {
        if (orbIdle == idle) return;
        orbIdle = idle;
        float offset=(orbDockedLeft?-1:1)*Math.max(0,orb.getWidth()-ui.dp(systemBackExit()?36:25));
        orbFace.animate().translationX(idle?offset:0)
                .alpha(idle ? .64f : 1f).setDuration(160)
                .setInterpolator(new android.view.animation.DecelerateInterpolator()).start();
    }
    private void updateOrbIdleTimer() {
        removeCallbacks(hideIdleOrb);
        if (isAttachedToWindow() && hasWindowFocus() && !pictureInPicture &&
                menu == null && rail==null && !orbPressed && !orbHovered) {
            if (!orbIdle) postDelayed(hideIdleOrb, 1400);
        } else {
            setOrbIdle(false);
        }
    }
    private void finishOrbTouch(boolean released) {
        if (orbDragging) {
            // A resize or a cancelled gesture must not overwrite a deliberate placement.
            int travel = orbTravel();
            if (released && travel > 0) {
                orbDockedLeft = orb.getLeft() + orb.getWidth() / 2f < getWidth() / 2f;
                orbFraction = bound((orbDragY - ui.dp(8)) / travel, 0, 1);
                inputDefaults.edit().putBoolean(ORB_LEFT, orbDockedLeft).putFloat(ORB_FRACTION, orbFraction).apply();
            }
            orbDragging = false;
            layoutOrb();
            positionPrivacyNotice();
        }
        orbPressed = false;
        updateOrbIdleTimer();
    }
    private void updateAutoKeyboard() {
        if (gameSession == null) return;
        gameSession.cancelTextFocus();
        gameSession.autoKeyboard = !gameActive && !keyboard.isOpen() && inputDefaults.getBoolean(AUTO_KEYBOARD, false);
    }

    private boolean typing;

    private void syncTyping() {
        boolean next = gameActive && keyboard.isOpen() && !pictureInPicture;
        if (gameVideo == null || next == typing) return;
        cancelMouseInput();
        typing = next;
        gameVideo.keyboardTrackpad(next);
    }

    private void keyboardChanged() {
        syncTyping();
        updateAutoKeyboard();
        requestLayout();
        positionMouse();
    }

    void showKeyboardForTextField() {
        if (keyboard.isOpen() || gameActive || pictureInPicture || menu != null || rail!=null || gameSession == null ||
                gameSession.isViewOnly() || !gameSession.autoKeyboard) return;
        android.content.res.Configuration config = getResources().getConfiguration();
        if (config.keyboard == android.content.res.Configuration.KEYBOARD_QWERTY &&
                config.hardKeyboardHidden == android.content.res.Configuration.HARDKEYBOARDHIDDEN_NO) return;
        keyboard.bringToFront();
        keyboard.open();
    }

    boolean closeKeyboard(){return keyboard.close();}
    void resetKeyboardContext(){keyboard.resetContext();}
    void keyboardInsets(int height,boolean visible,int navigation){keyboard.updateInsets(height,visible,navigation);}
    private void toggleKeyboard() {
        keyboard.bringToFront();
        keyboard.toggle();
    }

    @android.annotation.SuppressLint(
            "ClickableViewAccessibility") // Tap dispatches performClick; dragging is an additional
                                          // action.
    private void drag(View handle, View target, Runnable tap) {
        if (tap != null) handle.setOnClickListener(v -> tap.run());
        final int orbDragThreshold = Math.max(ui.dp(10), ViewConfiguration.get(getContext()).getScaledTouchSlop());
        handle.setOnTouchListener(
                new View.OnTouchListener() {
                    float startX, startY, originX, originY;
                    boolean moved, cancelled;
                    int pointer = -1;

                    private void updateDrag(MotionEvent event, int index) {
                        // Indexed raw coordinates require API 29. Both handles use translation
                        // only.
                        float rawX = event.getRawX() + (event.getX(index) - event.getX());
                        float rawY = event.getRawY() + (event.getY(index) - event.getY());
                        float dx = rawX - startX, dy = rawY - startY;
                        double distance = Math.hypot(dx, dy);
                        if (target == orb) {
                            if (!orbPressed || cancelled) return;
                            if (!moved && distance < orbDragThreshold) return;
                            orbDragging = true;
                            orbDragX = originX + dx;
                            orbDragY = originY + dy;
                            if (menu != null) closeMenu();
                            layoutOrb();
                        } else {
                            if (!moved && distance <= ui.dp(4)) return;
                            gameVideo.dragMouseGrip(dx, dy);
                            startX = rawX;
                            startY = rawY;
                        }
                        moved = true;
                        positionPrivacyNotice();
                    }

                    @Override
                    public boolean onTouch(View v, MotionEvent event) {
                        switch (event.getActionMasked()) {
                            case MotionEvent.ACTION_DOWN:
                                if (target == orb) {
                                    cancelMouseInput(true);
                                    orbPressed = true;
                                    updateOrbIdleTimer();
                                    originX = orb.getLeft();
                                    originY = orb.getTop();
                                }
                                pointer = event.getPointerId(0);
                                startX = event.getRawX();
                                startY = event.getRawY();
                                cancelled = moved = false;
                                break;
                            case MotionEvent.ACTION_MOVE:
                                int index = event.findPointerIndex(pointer);
                                if (index >= 0) updateDrag(event, index);
                                break;
                            case MotionEvent.ACTION_POINTER_UP:
                            case MotionEvent.ACTION_UP:
                                if (event.getPointerId(event.getActionIndex()) == pointer) {
                                    boolean valid =
                                            target != orb
                                                    || (orbPressed
                                                            && !cancelled
                                                            && !(android.os.Build.VERSION.SDK_INT
                                                                            >= 33
                                                                    && (event.getFlags()
                                                                                    & MotionEvent
                                                                                            .FLAG_CANCELED)
                                                                            != 0));
                                    if (valid) updateDrag(event, event.getActionIndex());
                                    if (target == orb) finishOrbTouch(valid);
                                    pointer = -1;
                                    if (valid && !moved && tap != null) v.performClick();
                                }
                                break;
                            case MotionEvent.ACTION_POINTER_DOWN:
                                if (target == orb) cancelled = true;
                                break;
                            case MotionEvent.ACTION_CANCEL:
                                if (target == orb) finishOrbTouch(false);
                                pointer = -1;
                                break;
                        }
                        return true;
                    }
                });
    }
    void constrainPanels(){
        cancelMouseInput();
        if (menu != null && menuPage.equals("controls") && menuColumns != controlColumns())
            openMenu("controls");
        layoutOrb();
        if(menu!=null||keyboard.isOpen())requestLayout();
        positionMouse();
    }
    @Override protected void onMeasure(int widthSpec,int heightSpec){
        super.onMeasure(widthSpec,heightSpec);
        boolean resized=false;
        if(menu!=null){
            // Use this traversal's viewport, including rotation/inset changes, before drawing.
            ViewGroup.LayoutParams p=menu.getLayoutParams();int width=panelWidth(getMeasuredWidth()),height=panelHeight(getMeasuredHeight());
            // panelHeight performed an unconstrained measurement; always
            // measure again with the final cap, even when it did not change.
            p.width=width;p.height=height;resized=true;
        }
        if(keyboard.isOpen()){
            LayoutParams p=(LayoutParams)keyboard.getLayoutParams();
            int height=keyboard.preferredHeight(),inset=keyboard.bottomInset();
            if(p.height!=height||p.bottomMargin!=inset){p.height=height;p.bottomMargin=inset;resized=true;}
        }
        if(resized)super.onMeasure(widthSpec,heightSpec);
    }
    @Override protected void onLayout(boolean changed,int left,int top,int right,int bottom){
        super.onLayout(changed,left,top,right,bottom);
        // Taps beside the camera must dismiss the menu without reaching the desktop.
        if (shield != null) shield.layout(0, 0, getWidth(), getHeight());
        if(rail!=null)rail.layout(getPaddingLeft(),getPaddingTop(),getWidth()-getPaddingRight(),getHeight()-getPaddingBottom());
        keyboardInsetChanged.accept(keyboard.isOpen() ? getHeight() - keyboard.getTop() : 0);
        layoutOrb();
        // New/rebuilt menus have real dimensions now; position them in the same frame.
        positionMenu();
        positionMouse();
        positionPrivacyNotice();
    }
    @Override public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        if (!focused) { if(mouseDeck!=null)mouseDeck.cancelPresses();if(rail!=null)rail.cancelPresses();setOrbHover(false); finishOrbTouch(false); }
        else updateOrbIdleTimer();
    }
    @Override protected void onAttachedToWindow(){super.onAttachedToWindow();if(android.os.Build.VERSION.SDK_INT<30)getViewTreeObserver().addOnGlobalLayoutListener(legacyKeyboardLayout);updateOrbIdleTimer();}
    @Override protected void onDetachedFromWindow(){if(rail!=null)rail.cancelPresses();clearResizeNotice();removeCallbacks(hideIdleOrb);getViewTreeObserver().removeOnGlobalLayoutListener(legacyKeyboardLayout);cancelMouseInput();super.onDetachedFromWindow();}
    @Override protected void onSizeChanged(int width,int height,int oldWidth,int oldHeight){super.onSizeChanged(width,height,oldWidth,oldHeight);post(this::constrainPanels);}
    private static float bound(float value,float min,float max){return Math.max(min,Math.min(value,Math.max(min,max)));}
}
