package cn.crossdesk.mobile;

import android.content.Context;
import android.content.SharedPreferences;
import android.graphics.Color;
import android.view.*;
import android.widget.*;
import java.util.function.IntConsumer;
import static cn.crossdesk.mobile.MobileUi.*;

/** Safe-area overlay: a draggable 54 dp orb, an adaptive menu and a docked keyboard. */
@android.annotation.SuppressLint("ViewConstructor")
final class SessionControls extends FrameLayout {
    interface Actions {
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
        default void displayResolution(RemoteDisplayResolutions.Mode mode) { }
        void sendFile(); void saveFile(); void secureAttention();
        default void releasePhysicalKeys() { }
        default void togglePrivacy() { }
        /** 横屏常驻竖栏占用的右侧宽度，宿主据此让远端画面让位；0 表示画面回到全宽。 */
        default void railInset(int width) { }
    }
    private final MobileUi ui;
    private final Actions actions;
    private final FrameLayout orb, orbFace;
    private final LinearLayout waiting;
    private View shield;
    private LinearLayout menu;
    private final RemoteKeyboard keyboard;
    private final IntConsumer keyboardInsetChanged;
    private VirtualMouseBar mouseBar;
    private boolean mouseVisible = true, pictureInPicture;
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
    private RemoteDisplayResolutions resolutions=new RemoteDisplayResolutions();
    private int resolutionDisplay;
    private android.app.AlertDialog resolutionDialog;
    private RemotePrivacyScreen privacy=new RemotePrivacyScreen();
    private final LinearLayout privacyNotice;
    private final TextView privacyNoticeText;
    private int videoBottom;
    private View privacyButton;
    private MobileUi.Icon privacyIcon;
    private TextView privacyFeedback,privacyCaption;
    private TextView transferLabel,saveFileButton;
    private String transferStatus="";
    private boolean hasReceivedFile;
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
    private boolean orbDockedLeft, orbDragging, orbPressed, orbHovered, orbIdle;
    private float orbDragX, orbY;
    // 常驻栏：横屏右侧竖栏、竖屏底部横栏，四个入口顺序固定，收起后整组折成悬浮球。
    private static final int BAR_HEIGHT_DP=54, RAIL_MAX_DP=62;
    // 深色半透明底，压在远端画面上仍能看清栏内文字。
    private static final int BAR_BG=0xF21D1F24, BAR_TEXT=0xFFF2F3F5, BAR_TEXT_DIM=0xFFB7BDC8;
    private static final String[] BAR_LABELS={"操作","键盘","显示桌面","展示所有窗口"};
    private static final String[] BAR_ICONS={"sliders","keyboard","display","grid"};
    private static final int BAR_OPERATE=0, BAR_KEYBOARD=1, BAR_DESKTOP=2, BAR_TASK_VIEW=3;
    private LinearLayout bar;
    private final View[] barButtons=new View[BAR_LABELS.length];
    private View barCollapse;
    private boolean barCollapsed, barLandscape;
    private int railInset;
    private String hostPlatform="";
    private final Runnable hideIdleOrb = () -> setOrbIdle(true);
    SessionControls(Context context,MobileUi ui,IntConsumer keyboardInsetChanged,Actions actions){
        super(context);this.ui=ui;this.actions=actions;
        this.keyboardInsetChanged = keyboardInsetChanged;
        keyboard=new RemoteKeyboard(context,ui,actions,()->{requestLayout();positionMouse();});
        addView(keyboard,new LayoutParams(-1,ui.dp(44),Gravity.BOTTOM));
        // This container must remain transparent to remote touch outside its controls.
        waiting=ui.column();waiting.setMinimumWidth(ui.dp(200));waiting.setGravity(Gravity.CENTER);waiting.setPadding(ui.dp(20),ui.dp(20),ui.dp(20),ui.dp(20));waiting.setBackground(ui.background(0xB0202024,14));
        ProgressBar progress=new ProgressBar(context);progress.setIndeterminateTintList(android.content.res.ColorStateList.valueOf(Color.WHITE));waiting.addView(progress,ui.size(28,28));ui.gap(waiting,12);TextView message=ui.text(L10n.tr("等待远端画面…"),14,false);message.setTextColor(Color.WHITE);message.setGravity(Gravity.CENTER);waiting.addView(message);addView(waiting,new LayoutParams(-2,-2,Gravity.CENTER));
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
        dismissNotice.setOnClickListener(v -> privacyNotice.setVisibility(GONE));
        privacyNotice.addView(dismissNotice, ui.size(48, 48));
        LayoutParams noticeLayout = new LayoutParams(-2, -2, Gravity.TOP | Gravity.CENTER_HORIZONTAL);
        noticeLayout.setMargins(ui.dp(12), 0, ui.dp(12), 0);
        privacyNotice.setVisibility(GONE);
        addView(privacyNotice, noticeLayout);
        orb = new FrameLayout(context);
        orb.setContentDescription(L10n.tr("展开远程控制菜单"));
        orb.setFocusable(true);
        orb.setClipChildren(false);
        orb.setElevation(ui.dp(7));
        addView(orb, new LayoutParams(ui.dp(54), ui.dp(54)));
        // The face retracts at idle while the full button stays available for input.
        orbFace = new FrameLayout(context);
        orbFace.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS);
        orbFace.setBackground(ui.background(0xFFF5F5F7, 27));
        orbFace.setElevation(ui.dp(7));
        orb.addView(orbFace, new LayoutParams(-1, -1));
        ImageView brand=new ImageView(context);brand.setImageResource(R.drawable.mobile_brand);brand.setScaleType(ImageView.ScaleType.CENTER_CROP);brand.setBackground(ui.background(Color.WHITE,23));brand.setClipToOutline(true);brand.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
        orbFace.addView(brand, new LayoutParams(ui.dp(46), ui.dp(46), Gravity.CENTER));
        drag(orb,orb,this::onOrbTap);
        orbY = ui.dp(17);
        orb.setOnHoverListener((v, event) -> {
            if (event.getActionMasked() == MotionEvent.ACTION_HOVER_ENTER ||
                    event.getActionMasked() == MotionEvent.ACTION_HOVER_EXIT) {
                orbHovered = event.getActionMasked() == MotionEvent.ACTION_HOVER_ENTER;
                updateOrbIdleTimer();
            }
            return false;
        });
        createBar();
        // 栏是默认入口，悬浮球只在整组收起后出现。
        orb.setVisibility(GONE);
    }
    /** 球只负责把栏找回来，不直接弹出面板，避免收起后误触打开整块面板。 */
    private void onOrbTap(){
        if(barCollapsed){expandBar();return;}
        if(menu==null)openMenu("controls");else closeMenu();
    }
    private void createBar(){
        bar=ui.row();
        bar.setGravity(Gravity.CENTER);
        bar.setLayoutDirection(LAYOUT_DIRECTION_LTR);
        bar.setBackgroundColor(BAR_BG);
        // 栏本身可点击，横屏竖栏空白处的触摸不会穿透到远端画面。
        bar.setClickable(true);
        for(int i=0;i<BAR_LABELS.length;i++){
            String label=L10n.tr(BAR_LABELS[i]);
            LinearLayout button=ui.column();
            button.setGravity(Gravity.CENTER);
            button.setPadding(ui.dp(2),0,ui.dp(2),0);
            button.addView(ui.icon(BAR_ICONS[i],BAR_TEXT),ui.size(19,19));
            ui.gap(button,2);
            TextView caption=ui.text(label,11,false);
            caption.setTextColor(BAR_TEXT);
            caption.setGravity(Gravity.CENTER);
            caption.setSingleLine();
            caption.setAutoSizeTextTypeUniformWithConfiguration(8,11,1,android.util.TypedValue.COMPLEX_UNIT_SP);
            button.addView(caption,ui.size(-1,24));
            button.setFocusable(true);
            button.setContentDescription(label);
            int index=i;
            // 不可用时仍可点按查看原因，只是不会发送动作。
            button.setOnClickListener(v->{
                String reason=barReason(index);
                if(reason!=null)Toast.makeText(getContext(),reason,Toast.LENGTH_SHORT).show();
                else barAction(index);
            });
            barButtons[i]=button;
            bar.addView(button);
        }
        TextView collapse=ui.action(L10n.tr("收起"),BAR_TEXT_DIM,this::collapseBar);
        collapse.setTextSize(12);
        collapse.setMinWidth(0);collapse.setMinHeight(0);
        collapse.setPadding(ui.dp(4),0,ui.dp(4),0);
        collapse.setContentDescription(L10n.tr("收起"));
        barCollapse=collapse;
        bar.addView(collapse);
        addView(bar,new LayoutParams(-1,ui.dp(BAR_HEIGHT_DP)));
        updateBarAvailability();
    }
    private void barAction(int index){
        switch(index){
            case BAR_OPERATE -> {if(menu==null)openMenu("controls");else closeMenu();}
            case BAR_KEYBOARD -> {closeMenu();toggleKeyboard();}
            case BAR_DESKTOP -> {closeMenu();actions.chord(0x44,new int[]{0x5B});}
            case BAR_TASK_VIEW -> {closeMenu();actions.chord(0x09,new int[]{0x5B});}
        }
    }
    private String barReason(int index){
        if(index==BAR_OPERATE)return null;
        // 游戏模式和面板一致：只留「操作」，其余入口先退出游戏模式再用。
        if(gameActive)return L10n.tr("游戏模式中不可用");
        if(index>=BAR_DESKTOP&&!"windows".equals(hostPlatform))return L10n.tr("设备不支持");
        return null;
    }
    private void updateBarAvailability(){
        for(int i=0;i<barButtons.length;i++){
            String reason=barReason(i);
            barButtons[i].setAlpha(reason==null?1f:.5f);
            barButtons[i].setContentDescription(L10n.tr(BAR_LABELS[i])+(reason==null?"":" — "+reason));
        }
    }
    /** 栏上的「收起」：面板和栏一起消失，只剩右下角悬浮球。 */
    private void collapseBar(){
        closeMenu();
        if(barCollapsed)return;
        barCollapsed=true;
        bar.setVisibility(GONE);
        orb.setVisibility(VISIBLE);
        syncRail();requestLayout();positionMouse();updateOrbIdleTimer();
    }
    /** 点球只恢复原来的栏，不默认弹出操作面板。 */
    private void expandBar(){
        if(!barCollapsed)return;
        barCollapsed=false;
        bar.setVisibility(VISIBLE);
        orb.setVisibility(GONE);
        setOrbIdle(false);
        syncRail();requestLayout();positionMouse();updateOrbIdleTimer();
    }
    /** 横屏竖栏独立占位，宿主据此把画面和触摸一起缩到栏左沿。 */
    private void syncRail(){
        boolean landscape=getWidth()>getHeight();
        int inset=!barCollapsed&&landscape&&!pictureInPicture
                ?Math.min(ui.dp(RAIL_MAX_DP),getWidth()/4):0;
        railInset=inset;
        actions.railInset(inset);
    }
    /** 横屏为右侧竖栏，竖屏为底部横栏；按钮顺序两边一致。 */
    private void syncBarLayout(boolean landscape,int width){
        int rail=Math.min(ui.dp(RAIL_MAX_DP),width/4);
        LayoutParams p=(LayoutParams)bar.getLayoutParams();
        int wantedWidth=landscape?rail:-1, wantedHeight=landscape?-1:ui.dp(BAR_HEIGHT_DP);
        if(barLandscape==landscape&&p.width==wantedWidth&&p.height==wantedHeight)return;
        barLandscape=landscape;
        p.width=wantedWidth;p.height=wantedHeight;
        p.gravity=landscape?(Gravity.END|Gravity.FILL_VERTICAL):(Gravity.BOTTOM|Gravity.FILL_HORIZONTAL);
        bar.setLayoutParams(p);
        bar.setOrientation(landscape?LinearLayout.VERTICAL:LinearLayout.HORIZONTAL);
        for(View button:barButtons)
            button.setLayoutParams(landscape?new LinearLayout.LayoutParams(-1,0,1):new LinearLayout.LayoutParams(0,-1,1));
        barCollapse.setLayoutParams(landscape?new LinearLayout.LayoutParams(-1,ui.dp(40)):new LinearLayout.LayoutParams(ui.dp(52),-1));
    }
    void setRelative(boolean value){relative=value;if(menu!=null&&menuPage.equals("controls"))openMenu("controls");}
    void setHostPlatform(String platform){
        keyboard.setPlatform(platform);
        // 栏上的「显示桌面 / 展示所有窗口」只对被控 Windows 有意义。
        hostPlatform=platform;
        updateBarAvailability();
    }
    private NativeSession gameSession;
    private RemoteVideoView gameVideo;
    private GamePadView gamePad;
    private boolean gameActive;
    private static final int EDIT_GAME_CONTROLS = 14;
    boolean gameModeActive() { return gameActive; }
    private SharedPreferences inputDefaults;

    void attachGamePad(NativeSession session, RemoteVideoView video, SharedPreferences defaults) {
        gameSession = session;
        gameVideo = video;
        inputDefaults = defaults;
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
        gameVideo.setNativeTouch(!gameSession.isViewOnly() && inputDefaults.getBoolean("nativeTouch", false));
        positionMouse();
        if (menu != null && menuPage.equals("controls")) openMenu("controls");
    }
    private void toggleViewOnly() {
        if (gameSession == null) return;
        boolean enable = !gameSession.isViewOnly();
        actions.releasePhysicalKeys();
        if (enable) closeMenu();
        closeKeyboard();
        cancelMouseInput();
        gameSession.setViewOnly(enable);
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
        gameVideo.setGameMode(gameActive);
        if (gamePad == null) {
            gamePad = new GamePadView(getContext(), gameSession, gameVideo);
            addView(gamePad, 0, new LayoutParams(-1, -1));
        }
        if (!active) gamePad.setEditing(false);
        gamePad.setVisibility(gameActive && waiting.getVisibility() == GONE ? VISIBLE : GONE);
        // 游戏模式只保留「操作」入口，其余栏按钮改为提示不可用。
        updateBarAvailability();
    }
    void attachMouseBar(FrameLayout safeArea, int controlsIndex, VirtualMouseBar bar) {
        mouseBar=bar;
        // Keep the bar above the video for split touch, and below the orb and menu.
        safeArea.addView(bar,controlsIndex,new FrameLayout.LayoutParams(ui.dp(VirtualMouseBar.WIDTH_DP),ui.dp(VirtualMouseBar.HEIGHT_DP),Gravity.TOP|Gravity.LEFT));
        drag(bar.dragHandle,bar,null);
        bar.setVisibility(GONE);
    }
    void cancelMouseInput(){if(gameVideo!=null)gameVideo.releaseMouse();if(mouseBar!=null)mouseBar.cancelInput(); if(gameActive)gamePad.release();}
    void setPictureInPicture(boolean value){
        pictureInPicture=value;
        if(value){cancelMouseInput();closeMenu();closeKeyboard();}
        setVisibility(value?GONE:VISIBLE);positionMouse();syncRail();updateOrbIdleTimer();
    }
    private void toggleMouse(){cancelMouseInput();closeMenu();actions.virtualMouse();}
    /** The preference is owned by the activity so the settings page shares it. */
    void setVirtualMouseVisible(boolean value){if(mouseVisible==value)return;mouseVisible=value;positionMouse();}
    private void positionMouse(){
        if(mouseBar==null)return;
        boolean visible = gameSession != null && !gameSession.isViewOnly() &&
                VirtualMousePreference.shown(mouseVisible, gameActive, pictureInPicture, waiting.getVisibility() != GONE);
        if (!visible) {
            if (mouseBar.getVisibility() == VISIBLE) cancelMouseInput();
            mouseBar.setVisibility(GONE);
            gameVideo.positionMouseBar(null, 0, 0);
            return;
        }
        float height = ui.dp(VirtualMouseBar.HEIGHT_DP);
        float maxY = getHeight() - height - ui.dp(8);
        gameVideo.positionMouseBar(mouseBar, getWidth() - railInset - ui.dp(VirtualMouseBar.WIDTH_DP + 8), maxY);
        // Keep the pointer and viewport geometry while the panel temporarily hides the bar.
        mouseBar.setVisibility(menu == null ? VISIBLE : INVISIBLE);
    }
    void setMuted(boolean value){muted=value;if(menu!=null&&menuPage.equals("controls"))openMenu("controls");}
    boolean acceptsTouchpadScroll() { return menu == null && waiting.getVisibility() == GONE; }
    boolean acceptsRemappedMouseButton() {
        return acceptsTouchpadScroll() && !keyboard.isOpen() && !gameActive;
    }
    boolean menuOpen() { return menu != null; }
    void dismissPanelOnBack() {
        if (menuOpen()) closeMenu();
        else closeKeyboard();
    }
    void videoSize(int width,int height){waiting.setVisibility(GONE);if(gameActive)gamePad.setVisibility(VISIBLE);positionMouse();}
    void resetVideoStatistics(){statistics(new RemoteNetworkStatistics.Snapshot(network.report,0,0,0,Double.NaN,network.rtt,network.remoteEncoder,network.localDecoder));}
    void statistics(RemoteNetworkStatistics.Snapshot value){network=value;renderNetwork();}
    void videoSettings(RemoteVideoSettings value){
        settings=value;
        if(gameVideo!=null)gameVideo.setStreamFrameRate(value.applied.frameRate);
        renderVideoSettings();
    }
    void displayResolutions(RemoteDisplayResolutions value,int display){resolutions=value;resolutionDisplay=display;renderResolutions();}
    void privacyScreen(RemotePrivacyScreen value){privacy=value;renderPrivacy();}
    void videoBottomChanged(int bottom) {
        if (bottom == videoBottom) return;
        videoBottom = bottom;
        positionPrivacyNotice();
    }

    private void positionPrivacyNotice() {
        if (privacyNotice.getVisibility() != VISIBLE || privacyNotice.getHeight() == 0) return;
        int gap = ui.dp(12);
        int limit = keyboard.isOpen() ? keyboard.getTop() : getHeight();
        int lowestTop = limit - privacyNotice.getHeight() - gap;
        // Use the letterbox below the video when available, or overlay its lower edge.
        float y = videoBottom > 0 ? Math.min(videoBottom + gap, lowestTop) : lowestTop;
        y = aboveOverlappingControl(y, mouseBar, gap);
        y = aboveOverlappingControl(y, orb, gap);
        privacyNotice.setY(Math.max(0, y));
    }

    private float aboveOverlappingControl(float y, View control, int gap) {
        if (control != null && control.getVisibility() == VISIBLE &&
                privacyNotice.getRight() > control.getX() && privacyNotice.getLeft() < control.getX() + control.getWidth() &&
                y + privacyNotice.getHeight() > control.getY() && y < control.getY() + control.getHeight()) {
            return control.getY() - privacyNotice.getHeight() - gap;
        }
        return y;
    }
    void fileStatus(String status,boolean received){transferStatus=status;hasReceivedFile=received;renderFileStatus();}
    private void renderFileStatus(){
        if(transferLabel!=null){transferLabel.setText(transferStatus);transferLabel.setVisibility(transferStatus.isEmpty()?GONE:VISIBLE);}
        if(saveFileButton!=null)saveFileButton.setVisibility(hasReceivedFile?VISIBLE:GONE);
    }
    private void closeMenu(){closeMenu(true);}
    private void closeMenu(boolean restoreMouse){if(resolutionDialog!=null){resolutionDialog.dismiss();resolutionDialog=null;}resolutionButton=resolutionFeedback=null;if(menu!=null){removeView(menu);menu=null;menuScroll=null;}if(shield!=null){removeView(shield);shield=null;}videoFeedback=transferLabel=saveFileButton=null;privacyFeedback=privacyCaption=null;privacyButton=null;privacyIcon=null;trafficCells=null;trafficRows=null;networkDetails=null;encryptionLock=encryptionOpen=null;settingRows.clear();orb.setContentDescription(L10n.tr("展开远程控制菜单"));if(restoreMouse)positionMouse();updateOrbIdleTimer();}
    private void openMenu(String page){
        cancelMouseInput();
        closeMenu(false);menuPage=page;
        shield=new View(getContext());
        shield.setOnClickListener(v->closeMenu());addView(shield,new LayoutParams(-1,-1));
        menu=ui.column();menu.setPadding(ui.dp(12),ui.dp(12),ui.dp(12),ui.dp(12));ui.card(menu,18);menu.setElevation(ui.dp(12));
        menu.setClickable(true);
        menu.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
        LinearLayout header=ui.row();
        if(!page.equals("controls"))header.addView(ui.iconButton("back",L10n.tr("返回控制栏"),()->openMenu("controls")),ui.size(28,32));
        TextView title=ui.text(page.equals("controls")?L10n.tr("●  已连接"):page.equals("video")?L10n.tr("画面设置"):L10n.tr("网络状态"),14,true);
        header.addView(title,new LinearLayout.LayoutParams(0,-2,1));header.addView(ui.iconButton("close",L10n.tr("关闭控制栏"),this::closeMenu),ui.size(30,32));menu.addView(header);ui.gap(menu,9);
        if(page.equals("video")){videoFeedback=ui.text("",12,false);videoFeedback.setOnClickListener(v -> actions.retryVideoSettings());videoFeedback.setPadding(0,0,0,ui.dp(9));menu.addView(videoFeedback);}
        ScrollView scroll=new ScrollView(getContext());menuScroll=scroll;menu.addView(scroll,new LinearLayout.LayoutParams(-1,0,1));LinearLayout body=ui.column();scroll.addView(body);
        if(page.equals("network")){
            // Reserve the scrollbar's width plus a gap before right-aligned statistics.
            scroll.setScrollBarStyle(View.SCROLLBARS_OUTSIDE_INSET);body.setPadding(0,0,ui.dp(6),0);
        }
        if(page.equals("controls")){
            String[] labels={L10n.tr("键盘"),mouseVisible?L10n.tr("收起鼠标"):L10n.tr("虚拟鼠标"),relative?L10n.tr("相对鼠标"):L10n.tr("绝对鼠标"),L10n.tr("显示器"),L10n.tr("画面设置"),muted?L10n.tr("静音"):L10n.tr("声音"),L10n.tr("发送文件"),L10n.tr("网络状态"),L10n.tr("剪贴板"),L10n.tr("隐私屏"),L10n.tr(gameActive?"退出游戏模式":"游戏模式"),L10n.tr("原生触控"),L10n.tr("仅观看"),L10n.tr("自动旋转屏幕"),L10n.tr("编辑游戏按键")};
            String[] icons={"keyboard","mouse","mouse","display","sliders","audio","folder","chart","clipboard","eye","gamepad","mouse","monitor_eye","rotate","settings"};
            Runnable[] clicks={()->{closeMenu();toggleKeyboard();},this::toggleMouse,actions::mouse,actions::display,()->openMenu("video"),actions::mute,actions::sendFile,()->openMenu("network"),actions::clipboard,actions::togglePrivacy,this::toggleGame,this::toggleNativeTouch,this::toggleViewOnly,
                    () -> { actions.setAutoRotate(!actions.autoRotate()); openMenu("controls"); },
                    () -> { closeMenu(); gamePad.setEditing(true); }};
            menuColumns=controlColumns();
            java.util.List<Integer> visibleControls=new java.util.ArrayList<>();
            int[] controlOrder = {12, 10, EDIT_GAME_CONTROLS, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 11, 13};
            for (int index : controlOrder) {
                if (index == EDIT_GAME_CONTROLS && !gameActive) continue;
                if (index == 12 && gameSession == null) continue;
                if (gameSession != null && gameSession.isViewOnly() &&
                        index != 3 && index != 4 && index != 5 && index != 7 && index != 12 && index != 13) continue;
                if (index == 11 && (gameSession == null || !gameSession.supportsNativeTouch())) continue;
                if (index == 2 && gameVideo != null && gameVideo.nativeTouchEnabled()) continue;
                if(gameActive&&index<=2)continue;
                if (index == 9 && !privacy.desktopAvailable) continue;
                visibleControls.add(index);
            }
            int controlCount=visibleControls.size();
            for(int row=0;row<(controlCount+menuColumns-1)/menuColumns;row++){LinearLayout line=ui.row();for(int col=0;col<menuColumns;col++){int position=row*menuColumns+col;if(position>=controlCount){View spacer=new View(getContext());LinearLayout.LayoutParams p=new LinearLayout.LayoutParams(0,ui.dp(52),1);if(col>0)p.leftMargin=ui.dp(7);line.addView(spacer,p);continue;}int index=visibleControls.get(position);LinearLayout control=ui.column();control.setGravity(Gravity.CENTER);control.setBackground(ui.background(0xFFF0F0F2,10));MobileUi.Icon icon=ui.icon(icons[index],INK);control.addView(icon,ui.size(19,19));ui.gap(control,4);TextView caption=ui.text(labels[index],10,false);caption.setMaxLines(2);caption.setAutoSizeTextTypeUniformWithConfiguration(8,10,1,android.util.TypedValue.COMPLEX_UNIT_SP);caption.setGravity(Gravity.CENTER);control.addView(caption);control.setContentDescription(labels[index]);control.setClickable(true);control.setFocusable(true);control.setOnClickListener(v->clicks[index].run());
                    if ((index == 11 && gameVideo.nativeTouchEnabled()) || (index == 12 && gameSession.isViewOnly())
                            || (index == 13 && actions.autoRotate())) {
                        control.setSelected(true);
                        control.setBackground(ui.background(0xFFD5E7FF, 10));
                    }
                    if(index==9){privacyButton=control;privacyIcon=icon;privacyCaption=caption;}
                    LinearLayout.LayoutParams p=new LinearLayout.LayoutParams(0,ui.dp(52),1);if(col>0)p.leftMargin=ui.dp(7);line.addView(control,p);
                }body.addView(line);if((row+1)*menuColumns<controlCount)ui.gap(body,7);}
            privacyFeedback=ui.text("",11,false);privacyFeedback.setTextColor(SECONDARY);privacyFeedback.setPadding(0,ui.dp(7),0,0);privacyFeedback.setAccessibilityLiveRegion(ACCESSIBILITY_LIVE_REGION_POLITE);body.addView(privacyFeedback);renderPrivacy();
            ui.gap(body,7);transferLabel=ui.text(transferStatus,11,false);transferLabel.setTextColor(SECONDARY);transferLabel.setAccessibilityLiveRegion(ACCESSIBILITY_LIVE_REGION_POLITE);body.addView(transferLabel);
            saveFileButton=ui.action(L10n.tr("保存收到的文件"),BLUE,actions::saveFile);body.addView(saveFileButton);renderFileStatus();
        }else if(page.equals("network")){
            networkPage(body);
        }else{
            TextView resolutionTitle=ui.text(L10n.tr("被控端分辨率"),12,false);resolutionTitle.setTextColor(SECONDARY);body.addView(resolutionTitle);ui.gap(body,5);
            resolutionButton=ui.action("",INK,this::chooseResolution);resolutionButton.setTextSize(13);resolutionButton.setBackground(ui.background(0xFFF0F0F2,7));body.addView(resolutionButton,ui.size(-1,34));
            resolutionFeedback=ui.text("",12,false);resolutionFeedback.setTextColor(SECONDARY);resolutionFeedback.setAccessibilityLiveRegion(ACCESSIBILITY_LIVE_REGION_POLITE);body.addView(resolutionFeedback);ui.gap(body,12);renderResolutions();
            settingRows.add(new SettingRow(body,0,L10n.tr("画面质量"),new String[]{L10n.tr("低"),L10n.tr("中"),L10n.tr("高")},new int[]{0,1,2}));ui.gap(body,12);
            settingRows.add(new SettingRow(body,1,L10n.tr("画面采集帧率"),new String[]{"30 fps","60 fps","120 fps","144 fps"},new int[]{30,60,120,144}));ui.gap(body,12);
            settingRows.add(new SettingRow(body,2,L10n.tr("画面偏好"),RemoteVideoSettings.preferences(),new int[]{0,1,2}));renderVideoSettings();
        }
        ui.gap(menu,9);TextView disconnect=ui.action(L10n.tr("断开连接"),Color.WHITE,()->{closeMenu();closeKeyboard();actions.disconnect();});disconnect.setMinHeight(ui.dp(34));disconnect.setTextSize(14);disconnect.setBackground(ui.background(RED,8));menu.addView(disconnect,ui.size(-1,34));
        addView(menu,new LayoutParams(panelWidth(getWidth()),panelHeight(getHeight())));
        // 栏与面板同屏，栏压在最上层，不被面板或遮罩盖住。
        if(bar.getVisibility()==VISIBLE)bar.bringToFront();
        orb.bringToFront();orb.setContentDescription(L10n.tr("收起远程控制菜单"));
        positionMouse();
        updateOrbIdleTimer();
    }
    private void renderPrivacy(){
        boolean showPrivacy = privacy.desktopAvailable && (gameSession == null || !gameSession.isViewOnly());
        if (menu != null && menuPage.equals("controls") && (privacyButton != null) != showPrivacy) {
            openMenu("controls");return;
        }
        long now=android.os.SystemClock.elapsedRealtime();privacy.tick(now);
        String warning = privacy.sessionWarning(now);
        // Acknowledging a warning hides it until the privacy state changes.
        if (!android.text.TextUtils.equals(privacyNoticeText.getText(), warning)) {
            privacyNotice.setVisibility(warning.isEmpty() ? GONE : VISIBLE);
            privacyNoticeText.setText(warning);
        }
        if (privacyFeedback != null) {
            String feedback = privacy.feedback(now);
            if (!android.text.TextUtils.equals(privacyFeedback.getText(), feedback)) privacyFeedback.setText(feedback);
            privacyFeedback.setVisibility(feedback.isEmpty() ? GONE : VISIBLE);
        }
        if(privacyButton==null)return;
        boolean enabled=privacy.enabled(now);String action=privacy.active()?L10n.tr("关闭隐私屏"):L10n.tr("开启隐私屏");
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
            TextView label=ui.text(title,12,false);label.setTextColor(SECONDARY);body.addView(label);ui.gap(body,5);
            group=new SegmentedControl(ui,labels,selectionIndex(),settings.supported,index->actions.videoSettings(field,values[index]));
            group.setPadding(ui.dp(2),ui.dp(2),ui.dp(2),ui.dp(2));body.addView(group);
            for(int i=0;i<labels.length;i++){
                TextView button=(TextView)group.getChildAt(i);button.setTextSize(12);button.setMinHeight(ui.dp(28));button.setSingleLine();button.setAutoSizeTextTypeUniformWithConfiguration(9,12,1,android.util.TypedValue.COMPLEX_UNIT_SP);button.setContentDescription(title+"，"+labels[i]);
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
    private void renderResolutions(){
        if(resolutionButton==null)return;
        RemoteDisplayResolutions.Display display=resolutions.display(resolutionDisplay);
        boolean enabled=(gameSession == null || !gameSession.isViewOnly()) && display!=null&&!display.modes.isEmpty()&&!resolutions.pending;
        resolutionButton.setText(display==null?L10n.tr("设备不支持"):display.current.label()+" ▾");
        resolutionButton.setEnabled(enabled);resolutionButton.setAlpha(enabled?1f:.45f);
        String feedback=resolutions.feedback();resolutionFeedback.setText(feedback);resolutionFeedback.setVisibility(feedback.isEmpty()?GONE:VISIBLE);
    }
    private void chooseResolution(){
        RemoteDisplayResolutions.Display display=resolutions.display(resolutionDisplay);
        if(display==null||resolutions.pending||display.modes.isEmpty())return;
        String[] labels=new String[display.modes.size()];int selected=-1;
        for(int i=0;i<labels.length;i++){labels[i]=display.modes.get(i).label();if(display.current.same(display.modes.get(i)))selected=i;}
        resolutionDialog=new android.app.AlertDialog.Builder(getContext()).setTitle(L10n.tr("被控端分辨率"))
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
            videoFeedback.setTextColor(settings.failed ? BLUE : SECONDARY);
            videoFeedback.setVisibility(feedback.isEmpty() ? GONE : VISIBLE);
        }
        for(SettingRow row:settingRows)row.render();
    }
    private void networkPage(LinearLayout body){
        endpointsExpanded = false;
        trafficCells=new TextView[4][3];trafficRows=new LinearLayout[4];String[] names={L10n.tr("视频"),L10n.tr("音频"),L10n.tr("数据"),L10n.tr("合计")};
        LinearLayout heading=trafficRow(body,"",new TextView[3],false);((TextView)heading.getChildAt(1)).setText(L10n.tr("接收"));((TextView)heading.getChildAt(2)).setText(L10n.tr("发送"));((TextView)heading.getChildAt(3)).setText(L10n.tr("丢包率"));
        for(int i=0;i<heading.getChildCount();i++)((TextView)heading.getChildAt(i)).setTextColor(SECONDARY);
        for(int i=0;i<4;i++)trafficRows[i]=trafficRow(body,names[i],trafficCells[i],i==3);
        ui.gap(body,10);ui.divider(body);ui.gap(body,10);
        String[] titles={L10n.tr("帧率"),L10n.tr("分辨率"),L10n.tr("画面延时"),L10n.tr("连接延时（RTT）"),L10n.tr("连接方式"),L10n.tr("本端地址"),L10n.tr("对端地址"),L10n.tr("媒体加密"),L10n.tr("被控端编码器"),L10n.tr("控制端解码器")};networkDetails=new TextView[titles.length];
        for(int i=0;i<titles.length;i++){LinearLayout row=ui.row();
            boolean longValue=i>=LOCAL_ENDPOINT && i!=ENCRYPTION;
            TextView title=ui.text(titles[i],12,false);title.setTextColor(SECONDARY);row.addView(title,longValue?new LinearLayout.LayoutParams(-2,-2):new LinearLayout.LayoutParams(0,-2,1));
            if(i==ENCRYPTION){encryptionLock=ui.icon("lock",GREEN);encryptionOpen=ui.icon("unlock",SECONDARY);for(View icon:new View[]{encryptionLock,encryptionOpen}){LinearLayout.LayoutParams p=ui.size(14,14);p.rightMargin=ui.dp(4);row.addView(icon,p);}}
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
        LinearLayout row=ui.row();row.setPadding(ui.dp(4),ui.dp(5),ui.dp(4),ui.dp(5));body.addView(row);if(total)row.setBackground(ui.background(0x122E7ADB,5));
        TextView label=ui.text(title,11,total);row.addView(label,ui.size(28,-2));
        for(int i=0;i<3;i++){TextView cell=ui.text("—",11,total);cell.setGravity(Gravity.END);cell.setSingleLine();cell.setFontFeatureSettings("tnum");cell.setAutoSizeTextTypeUniformWithConfiguration(8,11,1,android.util.TypedValue.COMPLEX_UNIT_SP);
            LinearLayout.LayoutParams p=i==2?ui.size(46,16):new LinearLayout.LayoutParams(0,ui.dp(16),1);p.leftMargin=ui.dp(4);row.addView(cell,p);cells[i]=cell;}
        return row;
    }
    private void renderNetwork(){
        if(trafficCells==null)return;
        String[] names={L10n.tr("视频"),L10n.tr("音频"),L10n.tr("数据"),L10n.tr("合计")};
        for(int i=0;i<4;i++){
            RemoteNetworkStatistics.Traffic traffic=network.report==null?null:network.report.traffic[i];
            String in=RemoteNetworkStatistics.bitrate(traffic==null?-1:traffic.inbound),out=RemoteNetworkStatistics.bitrate(traffic==null?-1:traffic.outbound),loss=RemoteNetworkStatistics.loss(traffic==null?Double.NaN:traffic.loss);
            trafficCells[i][0].setText(in);trafficCells[i][1].setText(out);trafficCells[i][2].setText(loss);trafficRows[i].setContentDescription(L10n.format("{0}，接收 {1}，发送 {2}，丢包率 {3}",names[i],in,out,loss));
        }
        boolean direct=network.report!=null && network.report.mode==0
                && !network.report.localEndpoint.isEmpty() && !network.report.remoteEndpoint.isEmpty();
        if(!direct) endpointsExpanded=false;
        View modeRow=(View)networkDetails[CONNECTION_MODE].getParent();
        modeRow.setClickable(direct);
        modeRow.setFocusable(direct);
        String mode=network.mode();
        if(direct) mode+=endpointsExpanded?"  ▾":"  ▸";
        String[] values={network.fps+" FPS",network.resolution(),RemoteNetworkStatistics.latency(network.latency),
                RemoteNetworkStatistics.latency(network.rtt),mode,direct?network.report.localEndpoint:"",
                direct?network.report.remoteEndpoint:"",network.report==null?"—":network.report.srtp?L10n.tr("SRTP 已启用"):L10n.tr("未启用"),
                network.remoteEncoder.isEmpty()?"—":network.remoteEncoder,network.localDecoder.isEmpty()?"—":network.localDecoder};
        for(int i=LOCAL_ENDPOINT;i<=REMOTE_ENDPOINT;i++)
            ((View)networkDetails[i].getParent()).setVisibility(endpointsExpanded?VISIBLE:GONE);
        // Reassigning identical text every statistics tick restarts the marquee.
        for(int i=0;i<values.length;i++)if(!android.text.TextUtils.equals(networkDetails[i].getText(),values[i]))networkDetails[i].setText(values[i]);
        networkDetails[CONNECTION_MODE].setTextColor(direct?BLUE:INK);
        networkDetails[ENCRYPTION].setTextColor(network.report!=null&&network.report.srtp?GREEN:SECONDARY);
        encryptionLock.setVisibility(network.report!=null&&network.report.srtp?VISIBLE:GONE);encryptionOpen.setVisibility(network.report!=null&&!network.report.srtp?VISIBLE:GONE);
    }
    private int controlColumns(){return getMeasuredHeight()<ui.dp(400)&&getMeasuredWidth()>=ui.dp(400)?4:3;}
    private int panelWidth(int width){return Math.max(1,Math.min(width-ui.dp(16),controlColumns()==4?ui.dp(380):Math.max(ui.dp(280),Math.min(ui.dp(340),width-ui.dp(160)))));}
    private int panelHeight(int height){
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
    private void positionMenu(){
        if(menu==null)return;
        int gap=ui.dp(12);
        if(bar.getVisibility()==VISIBLE){
            // 面板贴着栏展开：横屏在竖栏左侧，竖屏在横栏上方，栏始终留在原位。
            float x=barLandscape?bar.getLeft()-gap-menu.getWidth():bar.getLeft()+gap;
            float y=barLandscape?ui.dp(8):bar.getTop()-gap-menu.getHeight();
            menu.setX(bound(x,ui.dp(8),getWidth()-menu.getWidth()-ui.dp(8)));
            menu.setY(bound(y,ui.dp(8),getHeight()-menu.getHeight()-ui.dp(8)));
            return;
        }
        float x=orbDockedLeft?orb.getRight()+ui.dp(12):orb.getLeft()-ui.dp(12)-menu.getWidth();menu.setX(bound(x,ui.dp(8),getWidth()-menu.getWidth()-ui.dp(8)));menu.setY(bound(orb.getY(),ui.dp(8),getHeight()-menu.getHeight()-ui.dp(8)));}
    private void layoutOrb() {
        int width = orb.getMeasuredWidth(), height = orb.getMeasuredHeight();
        int maxX = Math.max(0, getWidth() - width);
        int left = orbDragging ? Math.round(bound(orbDragX, 0, maxX)) : (orbDockedLeft ? 0 : maxX);
        int top = Math.round(bound(orbY, ui.dp(8), getHeight() - height - ui.dp(8)));
        orb.layout(left, top, left + width, top + height);
    }
    private void setOrbIdle(boolean idle) {
        if (orbIdle == idle) return;
        orbIdle = idle;
        float halfWidth = orb.getWidth() / 2f;
        orbFace.animate().translationX(idle ? (orbDockedLeft ? -halfWidth : halfWidth) : 0)
                .alpha(idle ? 0.5f : 1f).setDuration(160)
                .setInterpolator(new android.view.animation.DecelerateInterpolator()).start();
    }
    private void updateOrbIdleTimer() {
        removeCallbacks(hideIdleOrb);
        if (isAttachedToWindow() && hasWindowFocus() && !pictureInPicture &&
                menu == null && !orbPressed && !orbHovered) {
            if (!orbIdle) postDelayed(hideIdleOrb, 3000);
        } else {
            setOrbIdle(false);
        }
    }
    private void finishOrbTouch() {
        if (orbDragging) {
            orbDockedLeft = orb.getLeft() + orb.getWidth() / 2f < getWidth() / 2f;
            orbDragging = false;
            layoutOrb();
            positionPrivacyNotice();
        }
        orbPressed = false;
        updateOrbIdleTimer();
    }
    boolean closeKeyboard(){return keyboard.close();}
    void resetKeyboardContext(){keyboard.resetContext();}
    void keyboardInsets(int height,boolean visible,int navigation){keyboard.updateInsets(height,visible,navigation);}
    private void toggleKeyboard(){keyboard.bringToFront();keyboard.toggle();}
    @android.annotation.SuppressLint("ClickableViewAccessibility") // Tap dispatches performClick; dragging is an additional action.
    private void drag(View handle,View target,Runnable tap){
        if (tap != null) handle.setOnClickListener(v -> tap.run());
        final int orbDragThreshold = Math.max(ui.dp(10), ViewConfiguration.get(getContext()).getScaledTouchSlop());
        handle.setOnTouchListener(new View.OnTouchListener() {
            float startX, startY, originX, originY;
            boolean moved;
            int pointer = -1;

            private void updateDrag(MotionEvent event, int index) {
                // Indexed raw coordinates require API 29. Both handles use translation only.
                float rawX = event.getRawX() + (event.getX(index) - event.getX());
                float rawY = event.getRawY() + (event.getY(index) - event.getY());
                float dx = rawX - startX, dy = rawY - startY;
                double distance = Math.hypot(dx, dy);
                if (target == orb) {
                    if (!orbPressed || (!moved && distance < orbDragThreshold)) return;
                    orbDragging = true;
                    orbDragX = originX + dx;
                    orbY = bound(originY + dy, ui.dp(8), getHeight() - orb.getHeight() - ui.dp(8));
                    if (menu != null) closeMenu();
                    layoutOrb();
                } else {
                    if (!moved && distance <= ui.dp(4)) return;
                    gameVideo.dragMouseGrip(dx, dy);
                    startX = rawX; startY = rawY;
                }
                moved = true;
                positionPrivacyNotice();
            }

            @Override public boolean onTouch(View v, MotionEvent event) {
                switch (event.getActionMasked()) {
                    case MotionEvent.ACTION_DOWN:
                        if (target == orb) {
                            cancelMouseInput();
                            orbPressed = true;
                            updateOrbIdleTimer();
                            originX = orb.getLeft(); originY = orb.getTop();
                        }
                        pointer = event.getPointerId(0);
                        startX = event.getRawX(); startY = event.getRawY();
                        moved = false;
                        break;
                    case MotionEvent.ACTION_MOVE:
                        int index = event.findPointerIndex(pointer);
                        if (index >= 0) updateDrag(event, index);
                        break;
                    case MotionEvent.ACTION_POINTER_UP:
                    case MotionEvent.ACTION_UP:
                        if (event.getPointerId(event.getActionIndex()) == pointer) {
                            updateDrag(event, event.getActionIndex());
                            if (!moved && tap != null && (target != orb || orbPressed)) v.performClick();
                            if (target == orb) finishOrbTouch();
                            pointer = -1;
                        }
                        break;
                    case MotionEvent.ACTION_CANCEL:
                        if (target == orb) finishOrbTouch();
                        pointer = -1;
                        break;
                }
                return true;
            }
        });
    }
    void constrainPanels(){
        cancelMouseInput();
        if(menu!=null&&menuPage.equals("controls")&&menuColumns!=controlColumns())openMenu("controls");
        layoutOrb();
        if(menu!=null||keyboard.isOpen())requestLayout();
        positionMouse();
        syncRail();
    }
    @Override protected void onMeasure(int widthSpec,int heightSpec){
        // 栏的朝向和占宽要在测量前定下来，横屏竖栏据此拿到右侧占位。
        int specWidth=MeasureSpec.getSize(widthSpec), specHeight=MeasureSpec.getSize(heightSpec);
        if(bar!=null)syncBarLayout(specWidth>specHeight,specWidth);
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
            // 横屏竖栏占着右侧一条，全宽键盘要避让它，右下角才不会被栏压住。
            int sideMargin=railInset;
            // 竖屏底栏也在屏幕底部，键盘改成落在栏上方。
            int lift=!barLandscape&&bar.getVisibility()==VISIBLE?ui.dp(BAR_HEIGHT_DP):0;
            if(p.height!=height||p.bottomMargin!=inset+lift||p.rightMargin!=sideMargin){p.height=height;p.bottomMargin=inset+lift;p.rightMargin=sideMargin;resized=true;}
        }
        if(resized)super.onMeasure(widthSpec,heightSpec);
    }
    @Override protected void onLayout(boolean changed,int left,int top,int right,int bottom){
        super.onLayout(changed,left,top,right,bottom);
        keyboardInsetChanged.accept(keyboard.isOpen() ? getHeight() - keyboard.getTop() : 0);
        layoutOrb();
        // 先定栏的占位，面板和鼠标条再按栏的内沿定位。
        syncRail();
        // New/rebuilt menus have real dimensions now; position them in the same frame.
        positionMenu();
        positionMouse();
        positionPrivacyNotice();
    }
    @Override public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        if (!focused) { orbHovered = false; finishOrbTouch(); }
        else updateOrbIdleTimer();
    }
    @Override protected void onAttachedToWindow(){super.onAttachedToWindow();if(android.os.Build.VERSION.SDK_INT<30)getViewTreeObserver().addOnGlobalLayoutListener(legacyKeyboardLayout);updateOrbIdleTimer();}
    @Override protected void onDetachedFromWindow(){removeCallbacks(hideIdleOrb);getViewTreeObserver().removeOnGlobalLayoutListener(legacyKeyboardLayout);cancelMouseInput();super.onDetachedFromWindow();}
    @Override protected void onSizeChanged(int width,int height,int oldWidth,int oldHeight){super.onSizeChanged(width,height,oldWidth,oldHeight);post(this::constrainPanels);}
    private static float bound(float value,float min,float max){return Math.max(min,Math.min(value,Math.max(min,max)));}
}
