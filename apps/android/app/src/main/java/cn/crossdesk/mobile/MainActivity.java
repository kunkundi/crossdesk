package cn.crossdesk.mobile;

import android.app.Activity;
import android.app.AlertDialog;
import android.app.Dialog;
import android.app.UiModeManager;
import android.content.BroadcastReceiver;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.SharedPreferences;
import android.content.pm.ActivityInfo;
import android.content.res.ColorStateList;
import android.content.res.Configuration;
import android.graphics.Color;
import android.graphics.Rect;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.InsetDrawable;
import android.hardware.input.InputManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.text.*;
import android.text.method.PasswordTransformationMethod;
import android.view.*;
import android.view.inputmethod.InputMethodManager;
import android.widget.*;
import org.json.JSONArray;
import org.json.JSONObject;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Set;

import static cn.crossdesk.mobile.MobileUi.DANGER_FILL;

public final class MainActivity extends Activity implements NativeSession.Listener {
    private MobileUi ui;
    private FrameLayout appShell;
    private PageHost pageHost;
    private LinearLayout floatingDock;
    private final FrameLayout[] dockTabs = new FrameLayout[3];
    private final MobileUi.Icon[] dockIcons = new MobileUi.Icon[3];
    private final TextView[] dockLabels = new TextView[3];
    private int dockBottomInset;
    private AboutPages aboutPages;
    private AppUpdateChecker appUpdates;
    private View settingsUpdateDot, aboutUpdateDot, settingsUpdateButton, aboutUpdateRow;
    private TextView aboutUpdateLabel;
    private boolean navigatingBack;
    private FrameLayout canvas, safeArea;
    private View buttonBar;
    // A per-app night override can mask system changes from onConfigurationChanged.
    private final BroadcastReceiver systemAppearance=new BroadcastReceiver() {
        @Override public void onReceive(Context context,Intent intent) { applySystemBars(); }
    };
    private LinearLayout root;
    private EditText remote;
    private String remoteDraft="";
    private Dialog connectSheetDialog;
    private boolean connectViewOnly;
    private TextView status, identitySummary;
    private LinearLayout signalBadge;
    private View signalDot;
    private TextView signalText;
    private LinearLayout recentTabBar;
    private Runnable beforeTabSwitch;
    private long lastClipboardTimestamp = -1L;
    private String lastClipboardTarget = "";
    private AnnouncementInbox announcementInbox;
    private AnnouncementView announcementView;
    private TextView announcementBadge;
    private View announcementRefresh;
    private String announcementServer="";
    private static final String FIXED_PICTURE = "fixedPicture";
    private static final String AUTO_PICTURE_IN_PICTURE = "autoPictureInPicture";
    private static final String RIGHT_CTRL_AS_WIN = "rightCtrlAsWin", ALT_CAPS_AS_ALT_TAB = "altCapsAsAltTab";
    private SharedPreferences preferences;
    private ThemeMode.Choice themeMode;
    private String settingsDeviceId;
    private boolean recreatingForTheme, skipThemeConsent;
    private RecentConnections history;
    private final RecentConnectionPresence recentPresence=new RecentConnectionPresence();
    private LinearLayout recentGrid;
    private TextView recentCount, recentFilterButton;
    private String recentFilter, recentFilterServer;
    private int recentColumns=2;
    private final Runnable presenceTick=new Runnable(){public void run(){
        if(!recentPresence.isConnected())return;
        recentPresence.maintain(android.os.SystemClock.elapsedRealtime());
        mainHandler.postDelayed(this,1000);
    }};
    private RemotePreviewStore previews;
    private RemotePreviewStore.Capture previewCapture;
    private boolean previewCopying,updatingPreviewSwitch;
    private int previewAttempts;
    private CompoundButton previewSwitch;
    private TextView clearPreviewsButton,previewCleanupError;
    private AlertDialog previewDialog;
    private AlertDialog clipboardDialog;
    private final java.util.List<Runnable> previewCards=new java.util.ArrayList<>();
    private final Runnable previewChanged=this::renderPreviews;
    private NativeSession session, signaling;
    private final android.net.ConnectivityManager.NetworkCallback signalingNetwork =
        new android.net.ConnectivityManager.NetworkCallback() {
            @Override public void onAvailable(android.net.Network network) {
                runOnUiThread(() -> verifySignaling());
            }
        };
    private void verifySignaling() {
        if ((signaling == null && session == null) || !hasNetworkConsent()) return;
        boolean canResume = foreground && resumed && !isInPictureInPictureMode() &&
                getSystemService(android.net.ConnectivityManager.class).getActiveNetwork() != null;
        if (signaling != null) signaling.verifySignaling(canResume);
        if (session != null && session != signaling) session.verifySignaling(canResume);
    }
    private void markSignalingBackgrounded() {
        if (signaling != null) signaling.markBackgrounded();
        if (session != null && session != signaling) session.markBackgrounded();
    }
    private String signalingServer="", localIdentity="", signalError="";
    private int signalState=-1;
    private boolean foreground, resumed;
    private boolean keyboardCaptureRequested;
    private boolean pictureInPictureUi;
    private boolean enteredPictureInPicture;
    private BackgroundSession backgroundSession;
    private int videoWidth,videoHeight;
    private final RemotePictureInPicture pictureInPicture=new RemotePictureInPicture();
    private RemoteVideoView video;
    private SessionControls controls;
    private Dialog passwordDialog, progressDialog, privacyDialog;
    private AlertDialog disconnectDialog;
    private TextView disconnectMessage, lockAction, disconnectAction, cancelDisconnect;
    private AlertDialog connectionDialog;
    private String pendingConnectionMessage="";
    private AlertDialog remoteUpdateDialog;
    private AlertDialog privacyUnlockDialog, windowsUnlockDialog;
    private RemoteVersionCheck remoteVersionCheck;
    private String host, connectedRemote="", hostPlatform="", remoteClipboard="", pendingPassword="", page="home";
    private int port,selectedDisplay;
    private JSONArray displays=new JSONArray();
    private boolean muted,ready,rememberPassword;
    private boolean remoteServiceAvailable;
    private NativeSession documentSession;
    private java.io.File documentToSave;
    // 每次选择使用独立请求号，防止旧会话的迟到结果覆盖当前正在选择的文件。
    private int documentRequest,nextDocumentRequest=1000;
    private final Runnable documentTimeout=()->{if(documentSession!=null&&!foreground)end(L10n.tr("文件选择已超时，会话已结束"));};
    private RemoteVideoSettings videoSettings=new RemoteVideoSettings(1);
    private SharedPreferences sessionDefaults;
    private final android.os.Handler mainHandler=new android.os.Handler(android.os.Looper.getMainLooper());
    private Runnable videoSettingsTimeout;
    private RemoteDisplayResolutions displayResolutions=new RemoteDisplayResolutions();
    private Runnable displayResolutionTimeout;
    private final RemotePhysicalKeyboard physicalKeyboard = new RemotePhysicalKeyboard((code, down) -> {
        if (session != null) session.key(code, down);
    }, this::sendText);
    private final InputManager.InputDeviceListener inputDevices = new InputManager.InputDeviceListener() {
        @Override public void onInputDeviceAdded(int id) {}
        @Override public void onInputDeviceChanged(int id) { physicalKeyboard.releaseDevice(id); }
        @Override public void onInputDeviceRemoved(int id) {
            physicalKeyboard.releaseDevice(id);
            if (video != null) video.inputDeviceRemoved(id);
        }
    };
    private Runnable backAction;

    @Override public void onCreate(Bundle state){
        preferences=getSharedPreferences("settings",MODE_PRIVATE);
        themeMode=ThemeMode.read(preferences);
        ThemeMode.applyToSystem(this,themeMode);
        setTheme(themeMode.isDark(getResources().getConfiguration())?R.style.AppThemeDark:R.style.AppThemeLight);
        super.onCreate(state);
        // Configure edge-to-edge before installing the decor, including on recreation.
        if (Build.VERSION.SDK_INT>=35) getWindow().setDecorFitsSystemWindows(false);
        connectViewOnly = state != null && state.getBoolean("connectViewOnly");
        getSystemService(InputManager.class).registerInputDeviceListener(inputDevices, null);
        getSystemService(android.net.ConnectivityManager.class).registerDefaultNetworkCallback(signalingNetwork);
        ui=new MobileUi(this);history=new RecentConnections(this);
        appShell=new FrameLayout(this);
        appShell.setBackgroundColor(ui.background);
        pageHost=new PageHost(ui);
        appShell.addView(pageHost,new FrameLayout.LayoutParams(-1,-1));
        floatingDock=buildPersistentFloatingDock();
        appShell.addView(floatingDock,new FrameLayout.LayoutParams(
                isTablet()?dp(400):FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.WRAP_CONTENT,
                Gravity.BOTTOM|Gravity.CENTER_HORIZONTAL));
        setContentView(appShell);
        if (Build.VERSION.SDK_INT>=35) {
            // The decor reads the theme's contrast policy during setContentView.
            getWindow().setNavigationBarContrastEnforced(false);
            registerReceiver(systemAppearance,new IntentFilter(Intent.ACTION_CONFIGURATION_CHANGED),RECEIVER_NOT_EXPORTED);
        }
        // Session menus, editors and view-only mode can change within the
        // same window. Observe the activity tree once across reconnections.
        if (Build.VERSION.SDK_INT >= 36 && Build.VERSION.SDK_INT_FULL >= Build.VERSION_CODES_FULL.BAKLAVA_1) {
            pageHost.getViewTreeObserver().addOnGlobalLayoutListener(this::syncKeyboardCapture);
            pageHost.getViewTreeObserver().addOnGlobalFocusChangeListener((old, next) -> syncKeyboardCapture());
        }
        host=preferences.getString("host","api.crossdesk.cn");port=preferences.getInt("port",9099);
        remoteDraft=formatId(preferences.getString("lastRemote",""));
        physicalKeyboard.setRightCtrlAsWin(preferences.getBoolean(RIGHT_CTRL_AS_WIN, false));
        physicalKeyboard.setAltCapsAsAltTab(preferences.getBoolean(ALT_CAPS_AS_ALT_TAB, false));
        recentPresence.sender=ids->{if(signaling!=null&&!signaling.isClosed())signaling.presenceRequest(ids);};
        recentPresence.changed=this::renderRecentConnections;
        sessionDefaults = preferences;
        remoteVersionCheck=new RemoteVersionCheck(this::showRemoteUpdate);
        appUpdates=new AppUpdateChecker(applicationVersion(),this::renderAppUpdates);
        previews=RemotePreviewStore.get(this);previews.addListener(previewChanged);previews.enforceConsent();
        if (getLastNonConfigurationInstance() instanceof AnnouncementInbox inbox
                && state != null && serverKey().equals(state.getString("themeServer"))) {
            announcementInbox=inbox;
            announcementServer=serverKey();
        } else {
            announcementInbox=new AnnouncementInbox(new java.io.File(getNoBackupFilesDir(),"AnnouncementReads"));
        }
        announcementInbox.sender=(request,id)->{if(signaling!=null&&!signaling.isClosed())signaling.announcementRequest(request,id);else announcementInbox.failed(id);};
        announcementInbox.changed=this::renderAnnouncements;
        restoreThemePage(state);
    }
    // Keep the in-memory catalog across a theme change, including paged and offline items.
    // close() detaches the old activity's callbacks before the new one binds them.
    @Override public Object onRetainNonConfigurationInstance() {
        return recreatingForTheme ? announcementInbox : null;
    }
    private void restoreThemePage(Bundle state) {
        if (state == null || !state.containsKey("themePage")) { home(""); return; }
        skipThemeConsent=state.getBoolean("skipThemeConsent");
        updateHomeOrientation();
        recentFilter=state.getString("themeRecentFilter");
        recentFilterServer=state.getString("themeServer");
        String savedPage=state.getString("themePage", "home");
        switch (savedPage) {
            case "settings" -> settings(state.getBoolean("serverExpanded"));
            case "device-settings" -> {
                JSONObject device=serverKey().equals(state.getString("themeServer"))
                        ? history.find(serverKey(),state.getString("themeDevice","")) : null;
                if (device!=null) deviceSettings(device);
                else home("");
            }
            case "privacy" -> privacyPage();
            case "privacy-policy" -> privacyPolicyPage();
            case "announcements" -> announcements();
            case "announcement-detail" -> {
                AnnouncementInbox.Item item=announcementInbox.find(state.getLong("themeAnnouncement"),
                        state.getLong("themeRevision"));
                if (item!=null) announcementDetail(item);
                else announcements();
            }
            case "home", "session" -> {
                if (state.containsKey("themeRemoteInput")) remoteDraft = state.getString("themeRemoteInput", "");
                home(state.getString("themeConnectionMessage", ""));
            }
            default -> aboutPages().restore(savedPage);
        }
    }
    private boolean themeChanged() {
        return themeMode.isDark(getResources().getConfiguration())!=ui.dark;
    }
    private void recreateForTheme() {
        if (recreatingForTheme || isFinishing()) return;
        recreatingForTheme=true;
        pageHost.finish();
        skipThemeConsent=foreground&&(privacyDialog==null||!privacyDialog.isShowing());
        recreate();
    }
    @Override protected void onSaveInstanceState(Bundle state) {
        super.onSaveInstanceState(state);
        state.putBoolean("connectViewOnly", connectViewOnly);
        if (!recreatingForTheme) return;
        state.putString("themePage",page);
        state.putString("themeServer",serverKey());
        state.putString("themeRecentFilter",recentFilter);
        if ("device-settings".equals(page)) state.putString("themeDevice",settingsDeviceId);
        if ("settings".equals(page)) {
            state.putBoolean("serverExpanded",root.findViewById(R.id.server_fields).getVisibility()==View.VISIBLE);
        }
        if ("announcement-detail".equals(page)) {
            state.putLong("themeAnnouncement",announcementView.id);
            state.putLong("themeRevision",announcementView.revision);
        }
        state.putBoolean("skipThemeConsent",skipThemeConsent);
        state.putString("themeConnectionMessage",pendingConnectionMessage);
        if ("home".equals(page)) {
            String draft = remote != null ? remote.getText().toString() : remoteDraft;
            state.putString("themeRemoteInput", draft);
        }
    }
    private int dp(float value){return ui.dp(value);}
    private LinearLayout column(){return ui.column();}
    private LinearLayout row(){return ui.row();}
    private TextView text(String title,int size,boolean bold){return ui.text(title,size,bold);}
    private String serverKey(){return host+":"+port;}
    private void toast(String value){Toast.makeText(this,value,Toast.LENGTH_SHORT).show();}
    private void hideKeyboard(){((InputMethodManager)getSystemService(INPUT_METHOD_SERVICE)).hideSoftInputFromWindow(root.getWindowToken(),0);root.clearFocus();}
    private static boolean isPrimaryTab(String name) {
        return "home".equals(name) || "announcements".equals(name) || "settings".equals(name);
    }

    // Legacy inset handling also includes the IME on non-session pages. The
    // per-page decor-fitting call below is restricted to Android 11–14.
    @SuppressWarnings("deprecation")
    private void installRoot(String nextPage,boolean sessionPage){
        PageHost.Motion motion=PageHost.Motion.NONE;
        if(canvas!=null&&foreground&&!page.equals(nextPage)){
            if(nextPage.equals("session"))motion=PageHost.Motion.SESSION_IN;
            else if(page.equals("session"))motion=PageHost.Motion.SESSION_OUT;
            else if(isPrimaryTab(page)&&isPrimaryTab(nextPage))motion=PageHost.Motion.TAB;
            else motion=navigatingBack||nextPage.equals("home")?PageHost.Motion.POP:PageHost.Motion.PUSH;
        }
        if(root!=null)hideKeyboard();page=nextPage;
        syncKeyboardCapture();
        // Remote controls own the IME inset. Android 11–14 otherwise also resize
        // the content, unlike Android 15's enforced edge-to-edge layout.
        if(Build.VERSION.SDK_INT>=30&&Build.VERSION.SDK_INT<35)getWindow().setDecorFitsSystemWindows(!sessionPage);
        signalBadge=null;signalDot=null;signalText=null;identitySummary=null;announcementView=null;announcementRefresh=null;
        aboutUpdateDot=null;aboutUpdateRow=null;aboutUpdateLabel=null;
        previewSwitch=null;clearPreviewsButton=null;previewCleanupError=null;previewCards.clear();recentGrid=null;recentTabBar=null;beforeTabSwitch=null;
        canvas=new FrameLayout(this);canvas.setBackgroundColor(sessionPage?Color.BLACK:ui.background);
        safeArea=new FrameLayout(this);canvas.addView(safeArea,new FrameLayout.LayoutParams(-1,-1));
        root=ui.pageColumn(sessionPage?0:nextPage.equals("home")?1200:720);
        safeArea.addView(root,new FrameLayout.LayoutParams(-1,-1,Gravity.TOP|Gravity.CENTER_HORIZONTAL));
        buttonBar=null;
        if (Build.VERSION.SDK_INT>=35 && !sessionPage) {
            buttonBar=new View(this);
            canvas.addView(buttonBar,new FrameLayout.LayoutParams(0,0));
        }
        safeArea.setOnApplyWindowInsetsListener((view,insets)->{
            if (view==safeArea) layoutButtonBar(insets);
            int navBottom = Build.VERSION.SDK_INT >= 30
                    ? insets.getInsets(WindowInsets.Type.navigationBars()).bottom
                    : insets.getSystemWindowInsetBottom();
            updateDockBottomInset(navBottom);
            if(sessionPage&&(pictureInPictureUi||isInPictureInPictureMode())){view.setPadding(0,0,0,0);return insets;}
            if(sessionPage&&Build.VERSION.SDK_INT>=30){
                android.graphics.Insets bars=insets.getInsets(WindowInsets.Type.systemBars()|WindowInsets.Type.displayCutout());
                view.setPadding(bars.left,bars.top,bars.right,bars.bottom);
                if(controls!=null)controls.keyboardInsets(Math.max(0,insets.getInsets(WindowInsets.Type.ime()).bottom-bars.bottom),insets.isVisible(WindowInsets.Type.ime()),bars.bottom);
            }else view.setPadding(insets.getSystemWindowInsetLeft(),insets.getSystemWindowInsetTop(),insets.getSystemWindowInsetRight(),insets.getSystemWindowInsetBottom());return insets;
        });
        root.setFocusableInTouchMode(true);pageHost.show(canvas,motion);
        syncFloatingDock(nextPage);
        applySystemBars();
    }
    // Some Android 15 taskbars tint the three buttons with the system palette even
    // when the app requests another appearance. Leave gesture insets transparent.
    private void layoutButtonBar(WindowInsets insets) {
        if (Build.VERSION.SDK_INT<35 || buttonBar==null) return;
        android.graphics.Insets buttons=android.graphics.Insets.min(
                insets.getInsets(WindowInsets.Type.navigationBars()),
                insets.getInsets(WindowInsets.Type.tappableElement()));
        int side=Math.max(buttons.left,buttons.right);
        int width=side>0?side:FrameLayout.LayoutParams.MATCH_PARENT;
        int height=side>0?FrameLayout.LayoutParams.MATCH_PARENT:buttons.bottom;
        int gravity=side==0?Gravity.BOTTOM:buttons.left>0?Gravity.LEFT:Gravity.RIGHT;
        FrameLayout.LayoutParams params=(FrameLayout.LayoutParams)buttonBar.getLayoutParams();
        if (params.width==width && params.height==height && params.gravity==gravity) return;
        buttonBar.setLayoutParams(new FrameLayout.LayoutParams(width,height,gravity));
        applySystemBars();
    }

    // Android 8–10 require system UI flags instead of WindowInsetsController.
    @SuppressWarnings("deprecation")
    private void applySystemBars() {
        boolean sessionPage = "session".equals(page);
        boolean immersive = sessionPage && !isInMultiWindowMode();
        boolean lightBars = !sessionPage && !ui.dark;
        if (Build.VERSION.SDK_INT < 35) {
            int color = sessionPage ? Color.BLACK : ui.background;
            getWindow().setStatusBarColor(color);
            getWindow().setNavigationBarColor(color);
        }
        if (video != null) {
            video.setSessionGestureExclusion(immersive && !isInPictureInPictureMode());
        }
        if (android.os.Build.VERSION.SDK_INT >= 30) {
            WindowInsetsController controller = getWindow().getInsetsController();
            if (controller == null) return;
            int light = WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS
                    | WindowInsetsController.APPEARANCE_LIGHT_NAVIGATION_BARS;
            boolean lightNavigation=lightBars;
            if (buttonBar!=null && buttonBar.getLayoutParams().height!=0) {
                lightNavigation=switch(getSystemService(UiModeManager.class).getNightMode()) {
                    case UiModeManager.MODE_NIGHT_YES -> false;
                    case UiModeManager.MODE_NIGHT_NO -> true;
                    default -> lightBars;
                };
                buttonBar.setBackgroundColor(getColor(lightNavigation?R.color.app_background_light:R.color.app_background_dark));
            }
            int appearance=(lightBars?WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS:0)
                    | (lightNavigation?WindowInsetsController.APPEARANCE_LIGHT_NAVIGATION_BARS:0);
            controller.setSystemBarsAppearance(appearance,light);
            int bars = WindowInsets.Type.statusBars() | WindowInsets.Type.navigationBars();
            if (immersive) {
                controller.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
                controller.hide(bars);
            } else {
                controller.show(bars);
            }
        } else {
            int flags = lightBars ? View.SYSTEM_UI_FLAG_LIGHT_STATUS_BAR | View.SYSTEM_UI_FLAG_LIGHT_NAVIGATION_BAR : 0;
            if (immersive) flags |= View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                    | View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION;
            getWindow().getDecorView().setSystemUiVisibility(flags);
        }
    }
    private EditText field(String hint,int type){
        EditText v=new EditText(this);v.setHint(hint);v.setContentDescription(hint);v.setInputType(type);v.setSingleLine(true);v.setTextSize(15);v.setTextColor(ui.ink);v.setHintTextColor(ui.secondary);
        v.setPadding(dp(12),0,dp(12),0);v.setBackground(ui.fieldBackground());v.setImportantForAutofill(View.IMPORTANT_FOR_AUTOFILL_NO);return v;
    }
    private LinearLayout navigation(String title,Runnable back){
        LinearLayout bar=row();bar.setPadding(dp(14),0,dp(14),0);root.addView(bar,ui.size(-1,52));
        bar.addView(ui.iconButton("back",L10n.tr("返回"),this::navigateBack),ui.size(38,38));
        TextView label=text(title,17,true);label.setGravity(Gravity.CENTER);label.setSingleLine();label.setEllipsize(TextUtils.TruncateAt.END);bar.addView(label,new LinearLayout.LayoutParams(0,-1,1));
        bar.addView(new View(this),ui.size(38,38));backAction=back;return bar;
    }
    LinearLayout formPage(String name,String title,Runnable back){
        installRoot(name,false);navigation(title,back);ScrollView scroll=new ScrollView(this);scroll.setId(R.id.page_scroll);scroll.setFillViewport(true);scroll.setVerticalScrollBarEnabled(false);root.addView(scroll,new LinearLayout.LayoutParams(-1,0,1));
        LinearLayout content=column();content.setPadding(dp(16),dp(8),dp(16),dp(28));scroll.addView(content);return content;
    }
    LinearLayout section(LinearLayout content,String title){
        return section(content,title,MobileUi.CARD_RADIUS);
    }
    private LinearLayout section(LinearLayout content,String title,int radius){
        return section(content,title,radius,null);
    }
    private LinearLayout section(LinearLayout content,String title,int radius,String help){
        if(!title.isEmpty()){
            TextView label=text(title,12,true);label.setTextColor(ui.secondary);label.setPadding(dp(4),dp(14),0,dp(7));
            if(help!=null)label.setTooltipText(help);
            content.addView(label);
        }
        LinearLayout card=column();ui.card(card,radius);content.addView(card);return card;
    }
    void footer(LinearLayout content,String title){TextView v=text(title,12,false);v.setTextColor(ui.secondary);v.setLineSpacing(dp(3),1);v.setPadding(dp(6),dp(7),dp(6),dp(10));content.addView(v);}
    LinearLayout link(LinearLayout parent,String title,String detail,Runnable action){
        LinearLayout item=linkRow(parent,title,detail);
        item.setOnClickListener(v->action.run());
        return item;
    }
    private LinearLayout linkRow(LinearLayout parent,String title,String detail){
        LinearLayout item=row();item.setPadding(dp(14),dp(10),dp(12),dp(10));item.setMinimumHeight(dp(42));
        item.addView(text(title,13,false),new LinearLayout.LayoutParams(0,-2,1));
        TextView value=text(detail,12,false);value.setTextColor(ui.secondary);item.addView(value);
        LinearLayout.LayoutParams chevLp=ui.size(14,14);chevLp.setMarginStart(dp(6));
        item.addView(ui.icon("chevron",ui.mutedIcon),chevLp);
        item.setContentDescription(title+(detail.isEmpty()?"":"，"+detail));item.setClickable(true);item.setFocusable(true);parent.addView(item);
        return item;
    }
    private boolean isTablet(){
        boolean tablet=getResources().getConfiguration().smallestScreenWidthDp>=600;
        if(android.os.Build.VERSION.SDK_INT>=30){
            android.graphics.Rect bounds=getWindowManager().getMaximumWindowMetrics().getBounds();
            tablet|=Math.min(bounds.width(),bounds.height())>=dp(600);
        }
        return tablet;
    }
    @android.annotation.SuppressLint("SourceLockedOrientationActivity") // Phones keep the portrait home; tablets and multi-window follow user rotation settings.
    private void updateHomeOrientation(){
        int orientation=isTablet()||isInMultiWindowMode()?ActivityInfo.SCREEN_ORIENTATION_FULL_USER:ActivityInfo.SCREEN_ORIENTATION_PORTRAIT;
        if(getRequestedOrientation()!=orientation)setRequestedOrientation(orientation);
    }
    private void switchPrimaryTab(Runnable target) {
        if (beforeTabSwitch != null) {
            Runnable guard = beforeTabSwitch;
            beforeTabSwitch = null;
            guard.run();
        }
        target.run();
    }

    /** Persistent Aero Command Floating Bottom Navigation Island + Right-Thumb '+' FAB (never slides on tab switch). */
    private LinearLayout buildPersistentFloatingDock() {
        LinearLayout dock = row();
        dock.setPadding(dp(16), dp(4), dp(16), dp(12));
        dock.setClipChildren(false);
        dock.setClipToPadding(false);

        LinearLayout island = row();
        island.setPadding(dp(4), dp(4), dp(4), dp(4));
        ui.floatingCard(island, 23);
        island.setElevation(dp(8));

        island.addView(createDockTab(0, "display", L10n.tr("设备"), () -> {
            if (!"home".equals(page)) switchPrimaryTab(() -> home(""));
        }, false, false), new LinearLayout.LayoutParams(0, -1, 1));

        island.addView(createDockTab(1, "envelope", L10n.tr("公告"), () -> {
            if (!"announcements".equals(page)) switchPrimaryTab(this::announcements);
        }, true, false), new LinearLayout.LayoutParams(0, -1, 1));

        island.addView(createDockTab(2, "settings", L10n.tr("设置"), () -> {
            if (!"settings".equals(page)) switchPrimaryTab(this::settings);
        }, false, true), new LinearLayout.LayoutParams(0, -1, 1));

        dock.addView(island, new LinearLayout.LayoutParams(0, dp(46), 1));

        FrameLayout fab = new FrameLayout(this);
        fab.setBackground(new android.graphics.drawable.RippleDrawable(
                ColorStateList.valueOf(0x30FFFFFF), ui.background(ui.primaryFill, 23), null));
        fab.setElevation(dp(10));
        fab.setClickable(true);
        fab.setFocusable(true);
        fab.setContentDescription(L10n.tr("发起远程连接"));
        fab.addView(ui.icon("plus", Color.WHITE), new FrameLayout.LayoutParams(dp(20), dp(20), Gravity.CENTER));
        fab.setOnClickListener(v -> showConnectSheet());
        LinearLayout.LayoutParams fabLp = ui.size(46, 46);
        fabLp.setMarginStart(dp(10));
        dock.addView(fab, fabLp);
        return dock;
    }

    private FrameLayout createDockTab(int slot, String iconName, String label, Runnable click, boolean withUnread, boolean withUpdate) {
        FrameLayout wrap = new FrameLayout(this);
        wrap.setClipChildren(false);
        wrap.setClickable(true);
        wrap.setFocusable(true);
        wrap.setContentDescription(label);
        wrap.setOnClickListener(v -> click.run());

        LinearLayout inner = row();
        inner.setGravity(Gravity.CENTER);
        MobileUi.Icon ico = ui.icon(iconName, ui.secondary);
        inner.addView(ico, ui.size(15, 15));
        inner.addView(new View(this), ui.size(5, 1));
        TextView tv = text(label, 12, false);
        tv.setTextSize(11.5f);
        tv.setTextColor(ui.secondary);
        tv.setSingleLine(true);
        inner.addView(tv);
        wrap.addView(inner, new FrameLayout.LayoutParams(-1, -1, Gravity.CENTER));

        dockTabs[slot] = wrap;
        dockIcons[slot] = ico;
        dockLabels[slot] = tv;

        if (withUnread) {
            announcementBadge = text("", 9, true);
            announcementBadge.setTextColor(Color.WHITE);
            announcementBadge.setGravity(Gravity.CENTER);
            announcementBadge.setMinWidth(dp(14));
            announcementBadge.setPadding(dp(4), 0, dp(4), 0);
            announcementBadge.setBackground(ui.background(DANGER_FILL, 7));
            announcementBadge.setVisibility(View.GONE);
            announcementBadge.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
            FrameLayout.LayoutParams bp = new FrameLayout.LayoutParams(-2, dp(14), Gravity.TOP | Gravity.END);
            bp.topMargin = dp(2);
            bp.setMarginEnd(dp(3));
            wrap.addView(announcementBadge, bp);
        }
        if (withUpdate) {
            settingsUpdateButton = wrap;
            View dot = ui.statusDot(DANGER_FILL, 7);
            dot.setVisibility(View.GONE);
            settingsUpdateDot = dot;
            FrameLayout.LayoutParams dpPos = new FrameLayout.LayoutParams(dp(7), dp(7), Gravity.TOP | Gravity.END);
            dpPos.topMargin = dp(5);
            dpPos.setMarginEnd(dp(10));
            wrap.addView(dot, dpPos);
        }
        return wrap;
    }

    private void syncFloatingDock(String currentPage) {
        if (floatingDock == null) return;
        boolean show = isPrimaryTab(currentPage);
        floatingDock.setVisibility(show ? View.VISIBLE : View.GONE);
        if (!show) return;
        int activeSlot = "announcements".equals(currentPage) ? 1 : "settings".equals(currentPage) ? 2 : 0;
        for (int i = 0; i < 3; i++) {
            boolean active = i == activeSlot;
            dockTabs[i].setBackground(active ? ui.background(ui.accentSurface, 19) : ui.ripple(Color.TRANSPARENT, 19));
            int fg = active ? ui.accentSoftText : ui.secondary;
            dockIcons[i].setColor(fg);
            dockLabels[i].setTextColor(fg);
            dockLabels[i].setTypeface(null, active ? Typeface.BOLD : Typeface.NORMAL);
        }
        renderAnnouncements();
        renderAppUpdates();
    }

    private void updateDockBottomInset(int bottom) {
        if (floatingDock == null || dockBottomInset == bottom) return;
        dockBottomInset = bottom;
        floatingDock.setPadding(dp(16), dp(4), dp(16), dp(12) + bottom);
    }

    private String detectTargetMode(String val) {
        String v = val == null ? "" : val.trim();
        if (v.isEmpty()) return L10n.tr("自动识别");
        return (v.contains(".") || v.contains(":")) ? L10n.tr("IP 直连") : L10n.tr("ID 连接");
    }

    private String detectClipboardTarget() {
        try {
            ClipboardManager cm = getSystemService(ClipboardManager.class);
            if (cm == null || !cm.hasPrimaryClip()) return "";
            android.content.ClipDescription desc = cm.getPrimaryClipDescription();
            if (desc == null || (!desc.hasMimeType(android.content.ClipDescription.MIMETYPE_TEXT_PLAIN)
                    && !desc.hasMimeType(android.content.ClipDescription.MIMETYPE_TEXT_HTML))) return "";
            long ts = Build.VERSION.SDK_INT >= 26 ? desc.getTimestamp() : 0L;
            if (ts > 0 && ts == lastClipboardTimestamp) return lastClipboardTarget;
            ClipData clip = cm.getPrimaryClip();
            String detected = "";
            if (clip != null && clip.getItemCount() > 0) {
                CharSequence raw = clip.getItemAt(0).getText();
                if (!TextUtils.isEmpty(raw)) {
                    String text = raw.toString().trim();
                    String digits = text.replace(" ", "");
                    if (digits.matches("[0-9]{9}")) detected = formatId(digits);
                    else {
                        String endpoint = NativeSession.directEndpoint(text);
                        if (!endpoint.isEmpty()) detected = endpoint;
                    }
                }
            }
            if (ts > 0) { lastClipboardTimestamp = ts; lastClipboardTarget = detected; }
            return detected;
        } catch (SecurityException ignored) {
            // Android clipboard access can be restricted before window focus settles.
        }
        return "";
    }

    /** Smart Connect Bottom Sheet triggered from the right-thumb '+' FAB. */
    private void showConnectSheet() {
        if (session != null || (connectSheetDialog != null && connectSheetDialog.isShowing())) return;
        Dialog dialog = new Dialog(this);
        connectSheetDialog = dialog;

        LinearLayout sheet = column();
        sheet.setPadding(dp(20), dp(10), dp(20), dp(24));
        sheet.setBackground(isTablet()
                ? ui.background(ui.background, MobileUi.SHEET_RADIUS)
                : ui.topRounded(ui.background, MobileUi.SHEET_RADIUS));

        View handle = new View(this);
        handle.setBackground(ui.background(ui.borderStrong, 3));
        LinearLayout.LayoutParams hp = ui.size(36, 4);
        hp.gravity = Gravity.CENTER_HORIZONTAL;
        sheet.addView(handle, hp);
        ui.gap(sheet, 14);

        LinearLayout header = row();
        header.addView(text(L10n.tr("发起远程连接"), 16, true), new LinearLayout.LayoutParams(0, -2, 1));
        header.addView(ui.iconButton("close", L10n.tr("关闭"), dialog::dismiss), ui.size(30, 30));
        sheet.addView(header);
        ui.gap(sheet, 12);

        // Input row + live mode auto-detection badge
        LinearLayout inputBox = row();
        inputBox.setPadding(dp(12), 0, dp(8), 0);
        inputBox.setBackground(ui.outlined(ui.input, ui.blue, 1.5f, MobileUi.CONTROL_RADIUS));

        EditText input = new EditText(this);
        remote = input;
        input.setHint(L10n.tr("设备 ID、IP 或域名"));
        input.setContentDescription(L10n.tr("设备 ID、IP 或域名"));
        input.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
        input.setImeOptions(android.view.inputmethod.EditorInfo.IME_ACTION_GO | android.view.inputmethod.EditorInfo.IME_FLAG_FORCE_ASCII);
        input.setSingleLine(true);
        input.setTextSize(15.5f);
        input.setTextColor(ui.ink);
        input.setHintTextColor(ui.secondary);
        input.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        input.setBackgroundColor(Color.TRANSPARENT);
        input.setImportantForAutofill(View.IMPORTANT_FOR_AUTOFILL_NO);
        if (!remoteDraft.isEmpty()) {
            input.setText(remoteDraft);
            input.setSelection(remoteDraft.length());
        }
        inputBox.addView(input, new LinearLayout.LayoutParams(0, dp(44), 1));

        TextView modeBadge = text(detectTargetMode(remoteDraft), 11, true);
        modeBadge.setTextColor(ui.accentSoftText);
        modeBadge.setBackground(ui.background(ui.accentSurface, 12));
        modeBadge.setPadding(dp(8), dp(3), dp(8), dp(3));
        modeBadge.setSingleLine(true);
        LinearLayout.LayoutParams mbLp = ui.size(-2, -2);
        mbLp.setMarginStart(dp(6));
        inputBox.addView(modeBadge, mbLp);

        // Optional Smart Clipboard Auto-Detect Pill above input
        String clipTarget = detectClipboardTarget();
        if (!clipTarget.isEmpty() && !clipTarget.equals(remoteDraft.trim())) {
            LinearLayout clipPill = row();
            clipPill.setPadding(dp(11), 0, dp(11), 0);
            clipPill.setBackground(ui.ripple(ui.accentSurface, MobileUi.CONTROL_RADIUS));
            clipPill.setClickable(true);
            clipPill.setFocusable(true);
            clipPill.addView(ui.icon("clipboard", ui.accentSoftText), ui.size(14, 14));
            clipPill.addView(new View(this), ui.size(7, 1));
            TextView clipInfo = text(L10n.tr("剪贴板") + "  " + clipTarget, 12, true);
            clipInfo.setTextColor(ui.accentSoftText);
            clipInfo.setSingleLine(true);
            clipInfo.setEllipsize(TextUtils.TruncateAt.END);
            clipPill.addView(clipInfo, new LinearLayout.LayoutParams(0, -2, 1));
            TextView fillLabel = text(L10n.tr("一键填入"), 11, true);
            fillLabel.setTextColor(ui.blue);
            clipPill.addView(fillLabel);
            clipPill.setOnClickListener(v -> {
                input.setText(clipTarget);
                input.setSelection(clipTarget.length());
            });
            sheet.addView(clipPill, ui.size(-1, 36));
            ui.gap(sheet, 10);
        }

        sheet.addView(inputBox, ui.size(-1, 44));
        ui.gap(sheet, 12);

        LinearLayout viewOnlyRow = row();
        TextView voLabel = text(L10n.tr("仅观看模式（不发送触控输入）"), 13, false);
        voLabel.setTextColor(ui.secondary);
        viewOnlyRow.addView(voLabel, new LinearLayout.LayoutParams(0, -2, 1));
        CompoundButton viewOnly = ui.aeroSwitch();
        viewOnly.setContentDescription(L10n.tr("仅观看"));
        viewOnly.setChecked(connectViewOnly);
        viewOnly.setOnCheckedChangeListener((button, checked) -> connectViewOnly = checked);
        viewOnlyRow.addView(viewOnly);
        sheet.addView(viewOnlyRow, ui.size(-1, 40));
        ui.gap(sheet, 14);

        Runnable submit = () -> {
            String target = id();
            remoteDraft = input.getText().toString();
            if (target.isEmpty()) {
                input.setError(L10n.tr("请输入设备 ID、IP 或域名"));
                input.requestFocus();
                return;
            }
            dialog.dismiss();
            promptConnection(target);
        };

        LinearLayout connectBtn = row();
        connectBtn.setGravity(Gravity.CENTER);
        connectBtn.setBackground(new android.graphics.drawable.RippleDrawable(
                ColorStateList.valueOf(0x28FFFFFF), ui.background(ui.primaryFill, MobileUi.CONTROL_RADIUS), null));
        connectBtn.setClickable(true);
        connectBtn.setFocusable(true);
        connectBtn.setContentDescription(L10n.tr("连接"));
        TextView connectLabel = text(L10n.tr("立即连接"), 14, true);
        connectLabel.setTextColor(Color.WHITE);
        connectBtn.addView(connectLabel);
        connectBtn.addView(new View(this), ui.size(6, 1));
        connectBtn.addView(ui.icon("arrow", Color.WHITE), ui.size(15, 15));
        connectBtn.setOnClickListener(v -> submit.run());
        sheet.addView(connectBtn, ui.size(-1, 40));

        Runnable updateBtn = () -> {
            String cur = input.getText().toString();
            remoteDraft = cur;
            modeBadge.setText(detectTargetMode(cur));
            boolean ok = !cur.trim().isEmpty();
            connectBtn.setEnabled(ok);
            connectBtn.setAlpha(ok ? 1f : .45f);
        };
        updateBtn.run();

        input.addTextChangedListener(new TextWatcher() {
            boolean editing;
            public void beforeTextChanged(CharSequence s, int start, int count, int after) {}
            public void onTextChanged(CharSequence s, int start, int before, int count) { updateBtn.run(); }
            public void afterTextChanged(Editable value) {
                if (editing) return;
                String formatted = formatId(value.toString());
                if (!formatted.equals(value.toString())) {
                    editing = true;
                    int cursor = input.getSelectionStart();
                    int digits = value.subSequence(0, Math.max(0, cursor)).toString().replaceAll("[^0-9]", "").length();
                    input.setText(formatted);
                    input.setSelection(Math.min(formatted.length(), digits + Math.max(0, digits - 1) / 3));
                    editing = false;
                }
            }
        });
        input.setOnEditorActionListener((v, actionId, event) -> {
            if (actionId == android.view.inputmethod.EditorInfo.IME_ACTION_GO
                    || actionId == android.view.inputmethod.EditorInfo.IME_ACTION_DONE) {
                submit.run();
                return true;
            }
            return false;
        });

        ScrollView scroll = new ScrollView(this);
        scroll.addView(sheet);
        @SuppressWarnings("deprecation") int resizeMode = WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE;
        dialog.setContentView(scroll);
        Window window = dialog.getWindow();
        if (window != null) {
            window.setBackgroundDrawableResource(android.R.color.transparent);
            window.setSoftInputMode(resizeMode);
            window.setDimAmount(.28f);
        }
        dialog.setOnDismissListener(d -> {
            if (remote == input) remote = null;
            if (connectSheetDialog == dialog) connectSheetDialog = null;
        });
        dialog.show();
        sizeConnectDialog();
        input.requestFocus();
    }

    private void sizeConnectDialog() {
        if (connectSheetDialog == null || connectSheetDialog.getWindow() == null) return;
        int width = getResources().getConfiguration().screenWidthDp;
        Window window = connectSheetDialog.getWindow();
        window.setLayout(width >= 600 ? dp(Math.min(480, width - 48)) : -1, -2);
        window.setGravity(width >= 600 ? Gravity.CENTER : Gravity.BOTTOM);
    }

    private void home(String message) {
        backAction = null;
        updateHomeOrientation();
        installRoot("home", false);

        // 1. Clean Aero Command Top Brand + Status Pill Bar (46dp, matching H5)
        LinearLayout toolbar = row();
        toolbar.setPadding(dp(18), dp(2), dp(18), dp(2));
        root.addView(toolbar, ui.size(-1, 46));

        ImageView brandIcon = new ImageView(this);
        brandIcon.setImageResource(R.drawable.mobile_brand);
        brandIcon.setScaleType(ImageView.ScaleType.CENTER_CROP);
        brandIcon.setBackground(ui.background(Color.WHITE, 6));
        brandIcon.setClipToOutline(true);
        brandIcon.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        toolbar.addView(brandIcon, ui.size(23, 23));
        toolbar.addView(new View(this), ui.size(8, 1));

        TextView brandTitle = text("CrossDesk", 17, true);
        brandTitle.setLetterSpacing(-0.02f);
        toolbar.addView(brandTitle, new LinearLayout.LayoutParams(0, -2, 1));

        signalBadge = row();
        signalBadge.setGravity(Gravity.CENTER_VERTICAL);
        signalBadge.setPadding(dp(9), 0, dp(9), 0);
        signalBadge.setClickable(true);
        signalBadge.setFocusable(true);
        signalDot = ui.statusDot(ui.green, 6);
        signalBadge.addView(signalDot, ui.size(6, 6));
        signalBadge.addView(new View(this), ui.size(5, 1));
        signalText = text("", 11, true);
        signalText.setTextSize(10.5f);
        signalText.setSingleLine(true);
        signalBadge.addView(signalText);
        signalBadge.setOnClickListener(v -> {
            if (!preferences.getBoolean("networkConsent", false)) consent(this::renderSignaling);
            else if (signalState == 1) toast(L10n.tr("已连接 ") + serverKey());
            else { stopSignaling(); ensureSignaling(); }
        });
        renderSignaling();
        toolbar.addView(signalBadge, ui.size(-2, 26));

        // 2. Minimal Underline Group Tabs Strip
        JSONArray records = history.list(serverKey());
        recentPresence.watch(records, android.os.SystemClock.elapsedRealtime());
        if (!serverKey().equals(recentFilterServer)) { recentFilter = null; recentFilterServer = serverKey(); }

        if (records.length() > 0) {
            HorizontalScrollView tabScroll = new HorizontalScrollView(this);
            tabScroll.setHorizontalScrollBarEnabled(false);
            tabScroll.setPadding(dp(18), 0, dp(18), 0);
            tabScroll.setClipToPadding(false);
            recentTabBar = row();
            tabScroll.addView(recentTabBar, new ViewGroup.LayoutParams(-2, -2));
            root.addView(tabScroll, ui.size(-1, -2));

            View tabDivider = new View(this);
            tabDivider.setBackgroundColor(ui.separator);
            root.addView(tabDivider, new LinearLayout.LayoutParams(-1, Math.max(1, dp(.5f))));
        }

        // 3. Full-Bleed Pure Device Gallery Feed on #FFFFFF / #212121
        ScrollView feedScroll = new ScrollView(this);
        feedScroll.setId(R.id.page_scroll);
        feedScroll.setFillViewport(true);
        feedScroll.setClipToPadding(false);
        feedScroll.setVerticalScrollBarEnabled(false);
        root.addView(feedScroll, new LinearLayout.LayoutParams(-1, 0, 1));

        LinearLayout feed = column();
        feed.setPadding(dp(16), dp(12), dp(16), dp(86));
        feedScroll.addView(feed, new ScrollView.LayoutParams(-1, -2));

        if (records.length() == 0) {
            LinearLayout empty = column();
            empty.setGravity(Gravity.CENTER);
            empty.setPadding(dp(24), dp(72), dp(24), dp(40));
            FrameLayout iconCircle = new FrameLayout(this);
            iconCircle.setBackground(ui.background(ui.accentSurface, 26));
            iconCircle.addView(ui.icon("display", ui.blue), new FrameLayout.LayoutParams(dp(24), dp(24), Gravity.CENTER));
            empty.addView(iconCircle, ui.size(52, 52));
            ui.gap(empty, 14);
            TextView emptyTitle = text(L10n.tr("还没有连接记录"), 16, true);
            emptyTitle.setGravity(Gravity.CENTER);
            empty.addView(emptyTitle);
            ui.gap(empty, 6);
            TextView hint = text(L10n.tr("点右下角蓝色 + 按钮输入设备 ID 或 IP，自动识别剪贴板内容。"), 12, false);
            hint.setTextColor(ui.secondary);
            hint.setGravity(Gravity.CENTER);
            hint.setLineSpacing(dp(3), 1);
            empty.addView(hint);
            ui.gap(empty, 18);
            TextView startBtn = ui.primary(L10n.tr("发起远程连接"), this::showConnectSheet);
            startBtn.setPadding(dp(20), 0, dp(20), 0);
            empty.addView(startBtn, ui.size(-2, 40));
            feed.addView(empty, new LinearLayout.LayoutParams(-1, -2));
        } else {
            recentGrid = column();
            feed.addView(recentGrid, ui.size(-1, -2));
            recentGrid.addOnLayoutChangeListener((view, left, top, right, bottom, oldLeft, oldTop, oldRight, oldBottom) -> {
                int width = right - left;
                if (width <= 0) return;
                int columns = width < dp(290) ? 1 : Math.max(2, Math.min(4, (width + dp(12)) / dp(176)));
                if (columns != recentColumns) {
                    recentColumns = columns;
                    view.post(() -> { if (view == recentGrid) renderRecentConnections(); });
                }
            });
            renderRecentConnections();

            // Subtle Aero Quick-Connect Hint Card below device gallery
            ui.gap(feed, 2);
            LinearLayout quickCard = row();
            quickCard.setPadding(dp(13), dp(11), dp(13), dp(11));
            quickCard.setBackground(ui.ripple(ui.surface, 12));
            quickCard.setClickable(true);
            quickCard.setFocusable(true);
            quickCard.setOnClickListener(v -> showConnectSheet());
            LinearLayout quickText = column();
            TextView quickTitle = text(L10n.tr("连接陌生设备？"), 12, true);
            quickTitle.setTextSize(12.5f);
            quickText.addView(quickTitle);
            ui.gap(quickText, 2);
            TextView quickSub = text(L10n.tr("点右下角蓝色 + 按钮，自动识别剪贴板 ID"), 11, false);
            quickSub.setTextColor(ui.secondary);
            quickText.addView(quickSub);
            quickCard.addView(quickText, new LinearLayout.LayoutParams(0, -2, 1));
            quickCard.addView(ui.icon("arrow", ui.blue), ui.size(15, 15));
            feed.addView(quickCard, ui.size(-1, -2));
        }

        if (!message.isEmpty()) pendingConnectionMessage = message;
        showConnectionMessage();
    }

    private void renderUnderlineTabs(JSONArray all) {
        if (recentTabBar == null) return;
        recentTabBar.removeAllViews();
        Set<String> groups = RecentConnections.availableGroups(all);
        boolean hasUngrouped = false;
        for (int i = 0; i < all.length(); i++) {
            JSONObject item = all.optJSONObject(i);
            if (item != null && RecentConnections.groups(item).isEmpty()) { hasUngrouped = true; break; }
        }

        List<String> keys = new ArrayList<>();
        List<String> labels = new ArrayList<>();
        keys.add(null);
        labels.add(L10n.tr("全部"));
        for (String g : groups) {
            keys.add(g);
            labels.add(g);
        }
        if (hasUngrouped && !groups.isEmpty()) {
            keys.add("");
            labels.add(L10n.tr("未分组"));
        }

        for (int i = 0; i < keys.size(); i++) {
            final String filterKey = keys.get(i);
            boolean active = filterKey == null ? recentFilter == null : filterKey.equals(recentFilter);
            LinearLayout tab = column();
            tab.setPadding(0, dp(6), 0, 0);
            tab.setClickable(true);
            tab.setFocusable(true);
            TextView tv = text(labels.get(i), 12, active);
            tv.setTextSize(12.5f);
            tv.setTextColor(active ? ui.blue : ui.secondary);
            tv.setSingleLine(true);
            tab.addView(tv);
            View bar = new View(this);
            bar.setBackground(ui.background(active ? ui.blue : Color.TRANSPARENT, 2));
            LinearLayout.LayoutParams bp = new LinearLayout.LayoutParams(-1, dp(2));
            bp.topMargin = dp(6);
            tab.addView(bar, bp);
            tab.setOnClickListener(v -> {
                if (active) return;
                recentFilter = filterKey;
                renderRecentConnections();
            });
            LinearLayout.LayoutParams tp = ui.size(-2, -2);
            tp.setMarginEnd(dp(16));
            recentTabBar.addView(tab, tp);
        }

        if (!groups.isEmpty()) {
            TextView manage = text(L10n.tr("管理"), 12, false);
            manage.setTextColor(ui.mutedIcon);
            manage.setPadding(dp(4), dp(6), dp(4), dp(8));
            manage.setClickable(true);
            manage.setFocusable(true);
            manage.setOnClickListener(v -> showRecentFilter());
            recentTabBar.addView(manage);
        }
    }
    private void showConnectionMessage(){
        if(pendingConnectionMessage.isEmpty()||!foreground||isFinishing()||isDestroyed())return;
        if(connectionDialog!=null)connectionDialog.dismiss();
        connectionDialog=new AlertDialog.Builder(this).setTitle(L10n.tr("连接提示")).setMessage(pendingConnectionMessage)
                .setNeutralButton(L10n.tr("复制最近故障信息"),(d,w)->copyDiagnostics(true)).setPositiveButton(L10n.tr("确定"),null).create();
        connectionDialog.setOnDismissListener(dialog->connectionDialog=null);
        pendingConnectionMessage="";connectionDialog.show();
    }
    private String id(){String value=(remote!=null?remote.getText().toString():remoteDraft).trim();return value.matches("[0-9 ]+")?value.replace(" ",""):value;}
    static String formatId(String value) {
        String target = value.replace(" ", "");
        return target.matches("[0-9]{1,9}") ? target.replaceAll("(.{3})(?=.)", "$1 ") : value;
    }
    private void renderRecentConnections(){
        if(recentGrid==null)return;
        JSONArray all = history.list(serverKey());
        if (recentFilter != null && !recentFilter.isEmpty() && !RecentConnections.availableGroups(all).contains(recentFilter)) {
            recentFilter = null;
        }
        renderUnderlineTabs(all);
        JSONArray records = recentPresence.ordered(all, android.os.SystemClock.elapsedRealtime());
        if (recentFilter != null) {
            JSONArray filtered = new JSONArray();
            for (int i = 0; i < records.length(); i++) {
                JSONObject item = records.optJSONObject(i);
                Set<String> groups = RecentConnections.groups(item);
                if (recentFilter.isEmpty() ? groups.isEmpty() : groups.contains(recentFilter)) filtered.put(item);
            }
            records = filtered;
        }
        recentGrid.removeAllViews();previewCards.clear();
        if(records.length()==0){
            TextView empty=text(L10n.tr("该分组暂无近期连接"),13,false);
            empty.setGravity(Gravity.CENTER);empty.setTextColor(ui.secondary);recentGrid.addView(empty,ui.size(-1,72));
        }
        for(int i=0;i<records.length();i+=recentColumns){LinearLayout line=row();line.setGravity(Gravity.TOP);recentGrid.addView(line);for(int j=i;j<i+recentColumns;j++){View card=j<records.length()?recentCard(records.optJSONObject(j)):new View(this);LinearLayout.LayoutParams cell=new LinearLayout.LayoutParams(0,-2,1);if(j>i)cell.setMarginStart(dp(12));line.addView(card,cell);}ui.gap(recentGrid,14);}
    }
    private String recentGroupLabel(String filter) {
        if (filter == null) return L10n.tr("全部设备");
        return filter.isEmpty() ? L10n.tr("未分组") : filter;
    }
    private void showRecentFilter() {
        String server = serverKey();
        List<String> filters = new ArrayList<>();
        filters.add(null);
        filters.add("");
        String[] groups = RecentConnections.availableGroups(history.list(server)).toArray(new String[0]);
        java.util.Collections.addAll(filters, groups);
        String[] labels = new String[filters.size()];
        for (int i = 0; i < labels.length; i++) labels[i] = recentGroupLabel(filters.get(i));
        AlertDialog.Builder picker = new AlertDialog.Builder(this).setTitle(L10n.tr("分组"))
            .setSingleChoiceItems(labels, filters.indexOf(recentFilter), (dialog, index) -> {
                if (!server.equals(serverKey())) return;
                recentFilter = filters.get(index);
                dialog.dismiss();
                renderRecentConnections();
            });
        if (groups.length > 0) {
            picker.setNeutralButton(L10n.tr("删除分组"), (dialog, which) ->
                new AlertDialog.Builder(this).setTitle(L10n.tr("删除分组"))
                    .setItems(groups, (list, index) -> confirmDeleteGroup(server, groups[index]))
                    .setNegativeButton(L10n.tr("取消"), null).show());
        }
        picker.show();
    }
    private void confirmDeleteGroup(String server, String group) {
        new AlertDialog.Builder(this).setTitle(group).setMessage(L10n.tr("组内设备和连接记录将保留。"))
            .setNegativeButton(L10n.tr("取消"), null)
            .setPositiveButton(L10n.tr("删除分组"), (dialog, which) -> {
                if (!server.equals(serverKey())) return;
                if (!history.deleteGroup(server, group)) toast(L10n.tr("保存失败，请重试"));
                renderRecentConnections();
            }).show();
    }
    private View recentCard(JSONObject item) {
        if (item == null) return new View(this);
        String id = item.optString("id"), platform = item.optString("platform");
        boolean direct = id.contains(":");
        boolean online = recentPresence.isOnline(id, android.os.SystemClock.elapsedRealtime());
        String availability = direct ? "LAN" : online ? L10n.tr("在线") : L10n.tr("离线");

        LinearLayout card = column();
        card.setBackground(ui.ripple(Color.TRANSPARENT, MobileUi.CARD_RADIUS));

        // Borderless 16:11 rounded thumbnail with floating status pill & overflow pill
        FrameLayout preview = new FrameLayout(this) {
            @Override protected void onMeasure(int w, int h) {
                super.onMeasure(w, MeasureSpec.makeMeasureSpec(MeasureSpec.getSize(w) * 11 / 16, MeasureSpec.EXACTLY));
            }
        };
        int osFill = platform.equals("windows") ? (ui.dark ? 0xFF1F3554 : 0xFF285596)
                : platform.equals("macos") ? (ui.dark ? 0xFF2D3347 : 0xFF3E4A66)
                : platform.equals("linux") ? (ui.dark ? 0xFF203A39 : 0xFF295854)
                : (ui.dark ? 0xFF2D323B : 0xFF475569);
        preview.setBackground(ui.background(osFill, 12));
        preview.setClipToOutline(true);

        LinearLayout placeholder = column();
        placeholder.setGravity(Gravity.CENTER);
        placeholder.addView(ui.icon("display", 0xCCFFFFFF), ui.size(20, 20));
        ui.gap(placeholder, 4);
        TextView osLabel = text(platform.equals("windows") ? "Windows" : platform.equals("macos") ? "macOS"
                : platform.equals("linux") ? "Linux" : L10n.tr("远程电脑"), 12, true);
        osLabel.setTextColor(0xE6FFFFFF);
        osLabel.setGravity(Gravity.CENTER);
        placeholder.addView(osLabel);
        preview.addView(placeholder, new FrameLayout.LayoutParams(-1, -1));

        ImageView image = new ImageView(this);
        image.setScaleType(ImageView.ScaleType.CENTER_CROP);
        image.setVisibility(View.GONE);
        image.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        if (!online && !direct) image.setAlpha(0.55f);
        preview.addView(image, new FrameLayout.LayoutParams(-1, -1));

        String server = serverKey();
        Runnable load = () -> {
            if (!image.isAttachedToWindow()) return;
            Object binding = new Object();
            image.setTag(binding);
            image.setImageDrawable(null);
            image.setVisibility(View.GONE);
            placeholder.setVisibility(View.VISIBLE);
            previews.load(server, id, bitmap -> {
                if (image.getTag() != binding || !image.isAttachedToWindow()) {
                    if (bitmap != null) bitmap.recycle();
                    return;
                }
                if (bitmap != null) {
                    image.setImageBitmap(bitmap);
                    image.setVisibility(View.VISIBLE);
                    placeholder.setVisibility(View.GONE);
                }
            });
        };
        previewCards.add(load);
        image.addOnAttachStateChangeListener(new View.OnAttachStateChangeListener() {
            public void onViewAttachedToWindow(View view) { load.run(); }
            public void onViewDetachedFromWindow(View view) { image.setTag(null); }
        });
        if (image.isAttachedToWindow()) load.run();

        // Top-left floating micro status pill
        LinearLayout statusPill = row();
        statusPill.setPadding(dp(6), dp(2), dp(6), dp(2));
        int pillBg = (ui.floatingBg & 0x00FFFFFF) | 0xF0000000;
        statusPill.setBackground(ui.outlined(pillBg, ui.floatingBorder, 0.75f, 9));
        int dotColor = direct ? ui.blue : online ? ui.green : ui.mutedIcon;
        statusPill.addView(ui.statusDot(dotColor, 5), ui.size(5, 5));
        statusPill.addView(new View(this), ui.size(4, 1));
        TextView presence = text(availability, 10, true);
        presence.setTextSize(9.5f);
        presence.setSingleLine(true);
        presence.setTextColor(direct ? ui.accentSoftText : online ? ui.green : ui.secondary);
        statusPill.addView(presence);
        FrameLayout.LayoutParams statusLp = new FrameLayout.LayoutParams(-2, -2, Gravity.TOP | Gravity.START);
        statusLp.setMargins(dp(6), dp(6), 0, 0);
        preview.addView(statusPill, statusLp);

        // Top-right minimal overflow button opening anchored Aero dropdown menu
        FrameLayout moreWrap = new FrameLayout(this);
        Runnable actions = () -> showRecentActions(moreWrap, server, item);
        moreWrap.setContentDescription(L10n.tr("更多操作"));
        moreWrap.setClickable(true);
        moreWrap.setFocusable(true);
        moreWrap.setOnClickListener(v -> actions.run());
        FrameLayout moreVisual = new FrameLayout(this);
        moreVisual.setBackground(ui.outlined(pillBg, ui.floatingBorder, 0.75f, 11));
        moreVisual.addView(ui.icon("more", ui.ink), new FrameLayout.LayoutParams(dp(13), dp(13), Gravity.CENTER));
        moreWrap.addView(moreVisual, new FrameLayout.LayoutParams(dp(22), dp(22), Gravity.TOP | Gravity.END));
        moreWrap.setPadding(0, dp(6), dp(6), 0);
        preview.addView(moreWrap, new FrameLayout.LayoutParams(dp(38), dp(38), Gravity.TOP | Gravity.END));

        card.addView(preview, ui.size(-1, -2));

        // Clean borderless metadata caption underneath thumbnail
        String title = RecentConnections.displayName(item);
        LinearLayout caption = column();
        caption.setPadding(dp(2), dp(6), dp(2), dp(2));

        LinearLayout nameRow = row();
        TextView name = text(title, 12, true);
        name.setTextSize(12.5f);
        name.setSingleLine();
        name.setEllipsize(TextUtils.TruncateAt.END);
        nameRow.addView(name, new LinearLayout.LayoutParams(0, -2, 1));
        if (item.optBoolean("remember")) {
            View key = ui.icon("key", ui.mutedIcon);
            key.setContentDescription(L10n.tr("已保存密码"));
            LinearLayout.LayoutParams keySize = ui.size(12, 12);
            keySize.setMarginStart(dp(4));
            nameRow.addView(key, keySize);
        }
        caption.addView(nameRow);
        ui.gap(caption, 2);

        TextView detail = text(direct ? id : formatId(id), 10, false);
        detail.setTextSize(10.5f);
        detail.setFontFeatureSettings("tnum");
        detail.setTextColor(ui.secondary);
        detail.setSingleLine();
        detail.setEllipsize(TextUtils.TruncateAt.END);
        caption.addView(detail);
        card.addView(caption);

        card.setContentDescription(L10n.tr("连接 ") + title + "，ID " + id + (item.optBoolean("remember") ? L10n.tr("，已保存密码") : "") + "，" + availability);
        card.setClickable(true);
        card.setFocusable(true);
        card.setOnClickListener(v -> promptConnection(id));
        card.setOnLongClickListener(v -> { actions.run(); return true; });
        return card;
    }
    private void showRecentActions(View anchor, String server, JSONObject item) {
        String id = item.optString("id");
        List<String> actions = new ArrayList<>(Arrays.asList("仅观看", "修改名称", "修改分组", "修改连接密码"));
        if (RecentConnections.supportsWindowsUnlock(item)) actions.add("修改锁屏密码");
        actions.add("删除记录");
        String[] labels = actions.stream().map(L10n::tr).toArray(String[]::new);
        boolean[] destructive = new boolean[labels.length];
        destructive[labels.length - 1] = true;
        ui.showDropdown(anchor, labels, null, -1, destructive, index -> {
            switch (actions.get(index)) {
                case "仅观看": promptConnection(id, true); break;
                case "修改名称": editRecentDevice(server, item, false); break;
                case "修改分组": editRecentDevice(server, item, true); break;
                case "修改连接密码": editRecentPassword(server, item, false); break;
                case "修改锁屏密码": editRecentPassword(server, item, true); break;
                case "删除记录": history.delete(server, id); home(""); break;
            }
        });
    }
    private void editRecentPassword(String server, JSONObject item, boolean lock) {
        String id = item.optString("id");
        LinearLayout fields = column();
        fields.setPadding(dp(22), dp(12), dp(22), dp(4));
        fields.addView(text(RecentConnections.displayName(item) + " · " + id, 13, false));
        ui.gap(fields, 12);
        EditText password = field(lock ? L10n.tr("Windows 账号密码") : L10n.tr("访问密码"),
                InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD);
        password.setSaveEnabled(false);
        fields.addView(password, ui.size(-1, 48));
        CheckBox blank = blankAccountOption(password);
        if (lock && "windows".equals(item.optString("platform"))) fields.addView(blank);
        ui.gap(fields, 8);
        String hint = lock ? (item.optBoolean("remember") ? L10n.tr("保存在本机，供解锁此设备上的账号时使用。")
                : L10n.tr("下次连接时请勾选「保存密码」，才能使用锁屏密码。"))
                : (id.contains(":") ? L10n.tr("访问密码必须为 6 位英文字母或数字，区分大小写。")
                : L10n.tr("请输入 1–6 位英文字母或数字密码"));
        fields.addView(text(hint, 13, false));
        ScrollView scroll = new ScrollView(this);
        scroll.addView(fields);
        AlertDialog dialog = new AlertDialog.Builder(this)
                .setTitle(lock ? L10n.tr("修改锁屏密码") : L10n.tr("修改连接密码"))
                .setView(scroll).setNegativeButton(L10n.tr("取消"), null)
                .setPositiveButton(L10n.tr("保存"), null).create();
        dialog.setOnDismissListener(d -> password.setText(""));
        if (dialog.getWindow() != null) dialog.getWindow().addFlags(WindowManager.LayoutParams.FLAG_SECURE);
        dialog.show();
        dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener(button -> {
            if (!server.equals(serverKey())) { dialog.dismiss(); return; }
            String error = history.editPassword(server, id, lock, password.getText().toString(), blank.isChecked());
            if (!error.isEmpty()) { toast(error); return; }
            dialog.dismiss();
            renderRecentConnections();
        });
    }
    private CheckBox blankAccountOption(EditText password) {
        CheckBox blank = new CheckBox(this);
        blank.setText(L10n.tr("此账号未设置密码"));
        blank.setOnCheckedChangeListener((button, checked) -> {
            password.setEnabled(!checked);
            if (checked) password.setText("");
        });
        return blank;
    }
    private void editRecentDevice(String server, JSONObject item, boolean editGroups) {
        String id = item.optString("id");
        String title = RecentConnections.displayName(item);
        LinearLayout fields = column();
        fields.setPadding(dp(22), dp(12), dp(22), 0);
        fields.addView(text(editGroups ? title + " · ID " + id : "ID " + id, 13, false));
        EditText input = field(editGroups ? L10n.tr("新建分组（可选）") : item.optString("name", id), InputType.TYPE_CLASS_TEXT);
        Set<String> selected = RecentConnections.groups(item);
        if (editGroups) {
            addGroupChoices(fields, input, selected, RecentConnections.availableGroups(history.list(server)));
        } else {
            input.setText(title);
            input.setSelectAllOnFocus(true);
        }
        fields.addView(input, ui.size(-1, 48));
        ScrollView scroll = new ScrollView(this);
        scroll.addView(fields);
        new AlertDialog.Builder(this).setTitle(editGroups ? L10n.tr("修改分组") : L10n.tr("修改名称"))
            .setView(scroll).setNegativeButton(L10n.tr("取消"), null)
            .setPositiveButton(L10n.tr("保存"), (dialog, which) -> {
                String value = input.getText().toString().trim();
                if (editGroups) {
                    if (!value.isEmpty()) selected.add(value);
                    history.edit(server, id, null, selected);
                } else {
                    history.edit(server, id, value, null);
                }
                renderRecentConnections();
            }).show();
    }
    private void addGroupChoices(LinearLayout fields, EditText input, Set<String> selected, Set<String> groups) {
        CheckBox ungrouped = new CheckBox(this);
        ungrouped.setText(L10n.tr("未分组"));
        fields.addView(ungrouped);
        Runnable updateUngrouped = () -> ungrouped.setChecked(selected.isEmpty() && input.getText().toString().trim().isEmpty());
        List<CheckBox> choices = new ArrayList<>();
        for (String group : groups) {
            CheckBox choice = new CheckBox(this);
            choice.setText(group);
            choice.setChecked(selected.contains(group));
            choice.setOnClickListener(v -> {
                if (choice.isChecked()) selected.add(group);
                else selected.remove(group);
                updateUngrouped.run();
            });
            fields.addView(choice);
            choices.add(choice);
        }
        ungrouped.setOnClickListener(v -> {
            selected.clear();
            for (CheckBox choice : choices) choice.setChecked(false);
            input.setText("");
            updateUngrouped.run();
        });
        input.addTextChangedListener(new TextWatcher() {
            public void beforeTextChanged(CharSequence s, int start, int count, int after) {}
            public void onTextChanged(CharSequence s, int start, int before, int count) { updateUngrouped.run(); }
            public void afterTextChanged(Editable s) {}
        });
        updateUngrouped.run();
    }
    private void promptConnection(String id){
        promptConnection(id, connectViewOnly);
    }
    private void promptConnection(String id, boolean viewOnly){
        if (session != null || (passwordDialog != null && passwordDialog.isShowing()) ||
                (privacyDialog != null && privacyDialog.isShowing())) return;
        hideKeyboard();
        final String target = id.matches("[0-9]{9}") ? id : NativeSession.directEndpoint(id);
        if (target.isEmpty()) {
            if (remote != null) { remote.setError(L10n.tr("请输入设备 ID、IP 或域名")); remote.requestFocus(); }
            else showConnectSheet();
            return;
        }
        remoteDraft = formatId(target);
        if (remote != null && !target.equals(id())) remote.setText(remoteDraft);
        if(!preferences.getBoolean("networkConsent",false)){consent(()->connectOrPrompt(target, viewOnly));return;}connectOrPrompt(target, viewOnly);
    }
    private void connectOrPrompt(String id, boolean viewOnly){
        expectedHostKey=history.fingerprint(serverKey(),id);
        String stored;
        try{stored=history.password(serverKey(),id);}catch(Exception error){passwordSheet(id,L10n.tr("已保存密码无法读取，请重新输入"),true,viewOnly);return;}
        if(!stored.isEmpty()){rememberPassword=true;begin(id,stored,true,viewOnly);return;}
        boolean remember=history.remembersPassword(serverKey(),id);
        passwordSheet(id,remember?L10n.tr("已保存的密码未能保留，请重新输入一次"):"",remember,viewOnly);
    }
    private void consent(Runnable accepted){
        if(privacyDialog!=null&&privacyDialog.isShowing())return;
        Dialog dialog=new PrivacyConsentDialog(this,ui,()->{
            preferences.edit().putBoolean("networkConsent",true).apply();appUpdates.setEnabled(foreground);renderSignaling();ensureSignaling();accepted.run();
        });
        privacyDialog=dialog;dialog.setOnDismissListener(d->{if(privacyDialog==dialog)privacyDialog=null;});dialog.show();
    }
    private void passwordSheet(String id,String error,boolean rememberDefault,boolean viewOnly){
        Dialog dialog=new Dialog(this);passwordDialog=dialog;LinearLayout sheet=column();sheet.setPadding(dp(20),dp(10),dp(20),dp(24));sheet.setBackground(isTablet()?ui.background(ui.background,MobileUi.SHEET_RADIUS):ui.topRounded(ui.background,MobileUi.SHEET_RADIUS));
        View handle=new View(this);handle.setBackground(ui.background(ui.borderStrong,3));LinearLayout.LayoutParams hp=ui.size(36,4);hp.gravity=Gravity.CENTER;sheet.addView(handle,hp);ui.gap(sheet,14);
        LinearLayout header=row(),titles=column();titles.addView(text(L10n.tr("连接远程桌面"),17,true));ui.gap(titles,3);TextView subtitle=text(id.contains(":") ? id : L10n.format("对端 ID  {0}",formatId(id)),13,false);subtitle.setFontFeatureSettings("tnum");subtitle.setTextColor(ui.secondary);titles.addView(subtitle);header.addView(titles,new LinearLayout.LayoutParams(0,-2,1));header.addView(ui.iconButton("close",L10n.tr("关闭"),dialog::dismiss),ui.size(32,32));sheet.addView(header);ui.gap(sheet,14);
        if(!error.isEmpty()&&!id.contains(":"))sheet.addView(ui.action(L10n.tr("复制最近故障信息"),ui.blue,()->copyDiagnostics(true)));
        LinearLayout passwordRow=row();passwordRow.setBackground(ui.outlined(ui.input,ui.line,1f,MobileUi.CONTROL_RADIUS));EditText password=field(L10n.tr(id.contains(":") ? "IP 直连密码" : "访问密码"),InputType.TYPE_CLASS_TEXT|InputType.TYPE_TEXT_VARIATION_PASSWORD);password.setBackgroundColor(Color.TRANSPARENT);passwordRow.addView(password,new LinearLayout.LayoutParams(0,dp(44),1));
        View eye=ui.iconButton("eye",L10n.tr("显示密码"),()->{boolean hidden=password.getTransformationMethod()!=null;password.setTransformationMethod(hidden?null:PasswordTransformationMethod.getInstance());password.setSelection(password.length());});eye.setBackgroundColor(Color.TRANSPARENT);passwordRow.addView(eye,ui.size(40,40));sheet.addView(passwordRow);ui.gap(sheet,14);
        LinearLayout save=row(),saveText=column();saveText.addView(text(L10n.tr("保存密码"),14,true));ui.gap(saveText,2);TextView security=text(L10n.tr("密码将加密保存在本机 Android Keystore 中"),11,false);security.setTextColor(ui.secondary);saveText.addView(security);save.addView(saveText,new LinearLayout.LayoutParams(0,-2,1));CompoundButton remember=ui.aeroSwitch();remember.setContentDescription(L10n.tr("保存密码"));save.addView(remember);sheet.addView(save);
        remember.setChecked(rememberDefault);
        ui.gap(sheet,16);TextView connect=ui.primary(L10n.tr("连接"),()->{
            if (!dialog.isShowing() || session != null) return;
            String secret=password.getText().toString();if(secret.isEmpty()||secret.length()>128||secret.contains("@")||(id.contains(":")&&!secret.matches("[a-zA-Z0-9]{6}"))){password.setError(L10n.tr("请输入有效访问密码"));return;}
            rememberPassword=remember.isChecked();password.setText("");dialog.dismiss();begin(id,secret,false,viewOnly);
        });connect.setContentDescription(L10n.tr("确认连接"));sheet.addView(connect,ui.size(-1,42));
        ScrollView scroll=new ScrollView(this);scroll.addView(sheet);
        // This floating dialog uses window-managed IME resizing on all supported APIs.
        @SuppressWarnings("deprecation") int resizeMode=WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE;
        dialog.setContentView(scroll);Window window=dialog.getWindow();if(window!=null){window.setBackgroundDrawableResource(android.R.color.transparent);window.setSoftInputMode(resizeMode);window.setDimAmount(.28f);}dialog.show();sizePasswordDialog();password.requestFocus();if(!error.isEmpty())password.setError(error);
        dialog.setOnDismissListener(d->{password.setText("");if(passwordDialog==dialog)passwordDialog=null;});
    }
    private void sizePasswordDialog(){
        if(passwordDialog==null||passwordDialog.getWindow()==null)return;
        int width=getResources().getConfiguration().screenWidthDp;
        Window window=passwordDialog.getWindow();window.setLayout(width>=600?dp(Math.min(520,width-48)):-1,-2);
        window.setGravity(width>=600?Gravity.CENTER:Gravity.BOTTOM);
    }
    private String expectedHostKey = "";
    private void begin(String id,String secret,boolean saved,boolean viewOnly){
        if (session != null) return;
        videoWidth=videoHeight=0;enteredPictureInPicture=false;
        pictureInPicture.disconnect();updatePictureInPicture();
        remoteServiceAvailable=false;
        resetRemoteVersionCheck();
        sessionDefaults = defaultsForDevice(id);
        resetVideoSettings();
        previewCapture=previews.begin(serverKey(),id);previewCopying=false;previewAttempts=0;
        connectedRemote=id;pendingPassword=rememberPassword?secret:"";ready=false;muted=false;selectedDisplay=0;hostPlatform="";remoteClipboard="";displays=new JSONArray();preferences.edit().putString("lastRemote",id).apply();
        if (!id.contains(":")) {
            ensureSignaling();
            if(signaling==null){pendingPassword="";toast(L10n.tr("请先完成联网授权"));return;}
        }
        session=new NativeSession(this,host,port,id,secret,this);
        session.setViewOnly(viewOnly);
        session.windowsUnlockEnabled = rememberPassword;
        session.setUnlockForeground(foreground && resumed);
        session.expectedKey=expectedHostKey;session.savedCredential=saved;
        showProgress();
        session.start();
        if(signalState==1)session.connectAs(localIdentity);
    }
    private void showProgress(){
        Dialog dialog=new Dialog(this);progressDialog=dialog;LinearLayout card=column();ui.floatingCard(card,18);card.setGravity(Gravity.CENTER_HORIZONTAL);LinearLayout body=column();body.setGravity(Gravity.CENTER);body.setPadding(dp(24),dp(22),dp(24),dp(18));
        ProgressBar spinner=new ProgressBar(this);spinner.setIndeterminateTintList(ColorStateList.valueOf(ui.blue));body.addView(spinner,ui.size(32,32));ui.gap(body,12);TextView title=text(L10n.tr("正在连接"),17,true);title.setGravity(Gravity.CENTER);body.addView(title);ui.gap(body,5);status=text(L10n.tr(connectedRemote.contains(":") ? "正在建立安全连接…" : "正在连接信令服务器…"),13,false);status.setGravity(Gravity.CENTER);status.setTextColor(ui.secondary);status.setMinHeight(dp(32));body.addView(status);card.addView(body,ui.size(-1,-2));ui.divider(card);card.addView(ui.action(L10n.tr("取消连接"),ui.red,()->end("")),ui.size(-1,44));
        dialog.setContentView(card);dialog.setCanceledOnTouchOutside(false);dialog.setOnCancelListener(d->end(""));Window w=dialog.getWindow();if(w!=null){w.setBackgroundDrawableResource(android.R.color.transparent);w.setDimAmount(.16f);}dialog.show();if(w!=null)w.setLayout(dp(286),-2);
    }
    private void applySessionOrientation() {
        RemoteOrientation.apply(this, sessionDefaults, preferences, !isTablet() && !isInMultiWindowMode());
    }

    private void sessionScreen(){
        installRoot("session",true);
        applySessionOrientation();
        video=new RemoteVideoView(this,session);
        cursorChanged(session.cursorShape, session.cursorBitmap, true);
        video.setSessionGestureExclusion(!isInMultiWindowMode() && !isInPictureInPictureMode());
        video.setRelative(sessionDefaults.getBoolean("relativeMouse",true));
        video.setFixedMousePointer(sessionDefaults.getBoolean(VirtualMousePreference.FIXED_POINTER_KEY, false));
        video.setInvertWheel(sessionDefaults.getBoolean(VirtualMousePreference.INVERT_WHEEL_KEY, false));
        video.setFixedPicture(sessionDefaults.getBoolean(FIXED_PICTURE, false));
        VirtualMousePreference virtualMousePreference = new VirtualMousePreference(sessionDefaults);
        // Video, cursor and touch input must share the area inside system bars
        // and display cutouts; fitting to the outer canvas hides image edges.
        safeArea.addView(video,0,new FrameLayout.LayoutParams(-1,-1));
        controls=new SessionControls(this,ui,video::setKeyboardInset,new SessionControls.Actions(){
            public void disconnect(){confirmDisconnect();}public void display(){selectDisplay();}public void clipboard(){MainActivity.this.clipboard();}
            public void sendFile(){chooseFile();}public void saveFile(java.io.File file){saveReceivedFile(file);}public void secureAttention(){MainActivity.this.secureAttention();}
            public boolean layoutTextEnabled(){return useLayoutText() && !physicalKeyboard.hasShortcutModifier();}
            public void releasePhysicalKeys(){ releaseKeys(); }
            public void toggleMicrophone(){MainActivity.this.toggleMicrophone();}
            public void togglePrivacy(){if(ready&&session!=null)session.togglePrivacy();}
            public void key(int code){sendKeyChord(code);}
            public boolean textEdit(int count,String value){return sendTextEdit(count,value);}
            public void chord(int code,int[] modifiers){sendKeyChord(code,modifiers);}public void shortcut(int code){MainActivity.this.shortcut(code);}public void text(String value){sendText(value);}
            public void mute(){muted=!muted;if(session!=null)session.control(2,muted?0:1);controls.setMuted(muted);}
            public void mouse(){boolean relative=!sessionDefaults.getBoolean("relativeMouse",true);sessionDefaults.edit().putBoolean("relativeMouse",relative).apply();video.setRelative(relative);controls.setRelative(relative);}
            public void virtualMouse(){controls.setVirtualMouseVisible(virtualMousePreference.toggle());}
            public boolean autoRotate() { return RemoteOrientation.enabled(sessionDefaults, preferences); }
            public void setAutoRotate(boolean enabled) {
                RemoteOrientation.setEnabled(MainActivity.this, sessionDefaults, enabled);
                applySessionOrientation();
            }
            public void displayResolution(RemoteDisplayResolutions.Mode mode){updateDisplayResolution(mode);}
            public void videoSettings(int field, int value) {
                RemoteVideoSettings.Values old = MainActivity.this.videoSettings.selection;
                RemoteVideoSettings.Values requested = new RemoteVideoSettings.Values(
                        field == 0 ? value : old.quality, field == 1 ? value : old.frameRate,
                        field == 2 ? value : old.preference);
                int saveFields = field == 0 ? RemoteVideoSettings.SAVE_QUALITY
                        : field == 1 ? RemoteVideoSettings.SAVE_FRAME_RATE : RemoteVideoSettings.SAVE_PREFERENCE;
                updateVideoSettings(requested, saveFields);
            }
            public void retryVideoSettings() {
                if (videoSettings.failed) updateVideoSettings(videoSettings.lastRequested, videoSettings.lastSaveFields);
            }
        });controls.setHostPlatform(hostPlatform);controls.setRelative(sessionDefaults.getBoolean("relativeMouse",true));controls.setMuted(muted);controls.videoSettings(videoSettings);controls.displayResolutions(displayResolutions,selectedDisplay);root.addView(controls,new LinearLayout.LayoutParams(-1,-1));getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        controls.setVirtualMouseVisible(virtualMousePreference.visible());
        controls.attachGamePad(session,video,sessionDefaults);
        video.videoBottomChanged = controls::videoBottomChanged;
        controls.attachMouseBar(safeArea,safeArea.indexOfChild(root),new VirtualMouseBar(ui,video.mouseInput));
        privacyChanged();
        video.remoteFocusChanged = () -> {
            physicalKeyboard.resetTextContext();
            if (controls != null) controls.resetKeyboardContext();
        };
        controls.requestApplyInsets();
        video.addOnLayoutChangeListener((view,left,top,right,bottom,oldLeft,oldTop,oldRight,oldBottom)->{
            if(!pictureInPictureUi&&!isInPictureInPictureMode())updatePictureInPicture();
        });
        pictureInPicture.connected();updatePictureInPicture();
        syncKeyboardCapture();
    }
    private void confirmDisconnect() {
        if (!ready || session == null || disconnectDialog != null) return;
        session.disconnectLockFailed = false;
        LinearLayout body = ui.column();
        body.setPadding(dp(24), dp(12), dp(24), dp(8));
        disconnectMessage = ui.text("", 15, false);
        disconnectMessage.setTextColor(ui.secondary);
        disconnectMessage.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
        body.addView(disconnectMessage);
        ui.gap(body, 12);
        disconnectAction = ui.action(L10n.tr("断开连接"), ui.red, () -> end(""));
        lockAction = ui.action(L10n.tr("锁屏并断开"), ui.blue, () -> session.requestDisconnectLock());
        cancelDisconnect = ui.action(L10n.tr("取消"), ui.blue, () -> disconnectDialog.dismiss());
        body.addView(disconnectAction);
        body.addView(lockAction);
        ui.divider(body);
        body.addView(cancelDisconnect);
        ScrollView scroll = new ScrollView(this);
        scroll.addView(body);
        disconnectDialog = new AlertDialog.Builder(this)
                .setTitle(L10n.tr("断开远程连接？")).setView(scroll).create();
        disconnectDialog.setOnDismissListener(d -> {
            disconnectDialog = null;
            disconnectMessage = lockAction = disconnectAction = cancelDisconnect = null;
        });
        disconnectLockChanged();
        disconnectDialog.show();
    }
    @Override public void disconnectLockChanged() {
        if (disconnectDialog == null || session == null) return;
        boolean pending = session.lockPending();
        boolean manual = Boolean.FALSE.equals(session.lockOnDisconnect) && !session.isViewOnly();
        disconnectMessage.setText(pending ? L10n.tr("正在请求锁屏…")
                : session.disconnectLockFailed ? L10n.tr("锁屏未成功，请手动锁屏后再断开连接。")
                : Boolean.TRUE.equals(session.lockOnDisconnect) ? L10n.tr("所有控制端断开后锁屏")
                : manual && session.otherControllersConnected ? L10n.tr("其他控制端正在使用此设备")
                : L10n.tr("断开后将返回首页"));
        lockAction.setVisibility(manual ? View.VISIBLE : View.GONE);
        lockAction.setEnabled(!pending && !session.otherControllersConnected);
        lockAction.setAlpha(lockAction.isEnabled() ? 1f : .45f);
        disconnectAction.setEnabled(!pending);
        cancelDisconnect.setEnabled(!pending);
        disconnectAction.setAlpha(pending ? .45f : 1f);
        cancelDisconnect.setAlpha(pending ? .45f : 1f);
        disconnectDialog.setCancelable(!pending);
    }
    private void end(String reason){
        if (disconnectDialog != null) disconnectDialog.dismiss();
        releaseKeys();
        dismissWindowsUnlock();
        dismissPrivacyUnlockDialog();
        if (clipboardDialog != null) clipboardDialog.dismiss();
        if(backgroundSession!=null){BackgroundSession retained=backgroundSession;backgroundSession=null;retained.detach(this);retained.finish(reason);}
        boolean closeWindow=isInPictureInPictureMode();
        pictureInPicture.disconnect();updatePictureInPicture();
        if(controls!=null)controls.cancelMouseInput();if(video!=null)video.releaseMouse();
        mainHandler.removeCallbacks(documentTimeout);documentSession=null;documentToSave=null;remoteServiceAvailable=false;
        resetRemoteVersionCheck();
        sessionDefaults = preferences;
        resetVideoSettings();
        previewCapture=null;previewCopying=false;
        if(progressDialog!=null){progressDialog.dismiss();progressDialog=null;}
        if(session!=null){session.close();session=null;}
        if(!foreground)stopSignaling();
        pendingPassword="";remoteClipboard="";hostPlatform="";displays=new JSONArray();ready=false;video=null;controls=null;getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        if(closeWindow){finish();return;}
        if(themeChanged()&&!isFinishing()){
            pendingConnectionMessage=reason;
            recreateForTheme();
            return;
        }
        home(reason);
        appUpdates.checkNow();
    }
    private SharedPreferences defaultsForDevice(String id) {
        SharedPreferences profile = history.deviceProfile(serverKey(), id);
        return profile.getBoolean("enabled", false) ? profile : preferences;
    }

    private void openProfilePicker(View anchor, JSONObject currentDevice) {
        JSONArray recent = history.list(serverKey());
        if (recent.length() == 0) return;
        String global = L10n.tr("全局默认");
        List<String> labels = new ArrayList<>();
        List<String> subtitles = new ArrayList<>();
        List<JSONObject> devices = new ArrayList<>();
        labels.add(global);
        subtitles.add(L10n.tr("适用于所有设备"));
        devices.add(null);
        int selected = 0;
        String curId = currentDevice == null ? "" : currentDevice.optString("id");
        for (int index = 0; index < recent.length(); index++) {
            JSONObject item = recent.optJSONObject(index);
            if (item == null || item.optString("id").isEmpty()) continue;
            String id = item.optString("id"), name = RecentConnections.displayName(item);
            if (id.equals(curId)) selected = devices.size();
            labels.add(name);
            subtitles.add(id.contains(":") ? id : formatId(id));
            devices.add(item);
        }
        ui.showDropdown(anchor, labels.toArray(new String[0]), subtitles.toArray(new String[0]), selected, null, index -> {
            if (index == 0) settings(); else deviceSettings(devices.get(index));
        });
    }

    private void showProfileSelector(LinearLayout content, JSONObject device) {
        JSONArray recent = history.list(serverKey());
        if (recent.length() == 0) return;
        LinearLayout section = section(content, L10n.tr("会话设置"));
        String global = L10n.tr("全局默认");
        String label = device == null ? global : RecentConnections.displayName(device);
        LinearLayout row = linkRow(section, L10n.tr("当前生效范围"), label);
        row.setOnClickListener(v -> openProfilePicker(row, device));
    }

    private void deviceSettings(JSONObject device) {
        LinearLayout content = formPage("device-settings", L10n.tr("会话设置"), this::settings);
        showProfileSelector(content, device);
        settingsDeviceId = device.optString("id");
        SharedPreferences profile = history.deviceProfile(serverKey(), settingsDeviceId);
        LinearLayout customCard = section(content, "");
        LinearLayout customRow = row();
        customRow.setPadding(dp(14), dp(8), dp(14), dp(8));
        customRow.addView(text(L10n.tr("使用设备专属设置"), 13, false), new LinearLayout.LayoutParams(0, -2, 1));
        CompoundButton custom = ui.aeroSwitch();
        custom.setContentDescription(L10n.tr("使用设备专属设置"));
        custom.setChecked(profile.getBoolean("enabled", false));
        customRow.addView(custom);
        customCard.addView(customRow, ui.size(-1, 42));
        if (custom.isChecked()) sessionSettings(content, profile);
        custom.setOnCheckedChangeListener((button, enabled) -> {
            SharedPreferences.Editor edit = profile.edit().clear();
            if (enabled) {
                edit.putBoolean("enabled", true);
                RemoteOrientation.copyDefaults(preferences, edit);
                for (String key : new String[]{"relativeMouse", VirtualMousePreference.KEY, VirtualMousePreference.FIXED_POINTER_KEY,
                        VirtualMousePreference.INVERT_WHEEL_KEY, "gameMode", "nativeTouch", FIXED_PICTURE}) {
                    if (preferences.contains(key)) edit.putBoolean(key, preferences.getBoolean(key, false));
                }
                for (String key : new String[]{"videoPreference", RemoteVideoSettings.DEFAULT_QUALITY,
                        RemoteVideoSettings.DEFAULT_FRAME_RATE}) {
                    if (preferences.contains(key)) edit.putInt(key, preferences.getInt(key, 0));
                }
            }
            edit.apply();
            deviceSettings(device);
        });
    }

    private void addModeSwitch(LinearLayout section, String label, SharedPreferences defaults, String key, boolean defaultValue) {
        if (section.getChildCount() > 0) ui.divider(section);
        LinearLayout item = row();
        item.setPadding(dp(14), dp(8), dp(14), dp(8));
        item.setMinimumHeight(dp(42));
        item.addView(text(label, 13, false), new LinearLayout.LayoutParams(0, -2, 1));
        CompoundButton toggle = ui.aeroSwitch();
        toggle.setContentDescription(label);
        toggle.setChecked(defaults.getBoolean(key, defaultValue));
        toggle.setOnCheckedChangeListener((button, checked) -> defaults.edit().putBoolean(key, checked).apply());
        item.addView(toggle);
        section.addView(item, ui.size(-1, -2));
    }

    /** Visual 3-card miniature UI preview selector for Light (#FFFFFF) / Dark (#212121) / System theme. */
    private View visualThemePicker() {
        LinearLayout grid = row();
        ThemeMode.Choice[] order = {ThemeMode.Choice.LIGHT, ThemeMode.Choice.DARK, ThemeMode.Choice.SYSTEM};
        String[] shortLabels = {L10n.tr("亮色"), L10n.tr("暗色"), L10n.tr("自动")};
        for (int i = 0; i < order.length; i++) {
            final ThemeMode.Choice choice = order[i];
            boolean active = themeMode == choice;
            LinearLayout card = column();
            card.setPadding(dp(7), dp(7), dp(7), dp(8));
            card.setGravity(Gravity.CENTER_HORIZONTAL);
            card.setBackground(active
                    ? ui.outlined(ui.accentSurface, ui.blue, 1.5f, 11)
                    : ui.outlined(ui.background, ui.line, 1f, 11));
            card.setClickable(true);
            card.setFocusable(true);
            card.setContentDescription(L10n.tr(choice.label));
            card.setOnClickListener(v -> {
                if (themeMode == choice) return;
                themeMode = choice;
                ThemeMode.save(preferences, themeMode);
                ThemeMode.applyToSystem(this, themeMode);
                if (themeChanged()) recreateForTheme();
                else settings();
            });

            View preview;
            if (choice == ThemeMode.Choice.SYSTEM) {
                LinearLayout split = row();
                split.setBackground(ui.outlined(0xFFFFFFFF, ui.borderStrong, 0.75f, 7));
                split.setClipToOutline(true);
                LinearLayout leftHalf = column();
                leftHalf.setBackgroundColor(0xFFFFFFFF);
                leftHalf.setPadding(dp(5), dp(5), dp(3), dp(5));
                View lBar = new View(this);
                lBar.setBackground(ui.background(0xFF1A73E8, 2));
                leftHalf.addView(lBar, ui.size(14, 4));
                ui.gap(leftHalf, 4);
                View lBox = new View(this);
                lBox.setBackground(ui.background(0xFFF3F6FA, 3));
                leftHalf.addView(lBox, new LinearLayout.LayoutParams(-1, dp(14)));
                split.addView(leftHalf, new LinearLayout.LayoutParams(0, -1, 1));

                LinearLayout rightHalf = column();
                rightHalf.setBackgroundColor(0xFF212121);
                rightHalf.setPadding(dp(3), dp(5), dp(5), dp(5));
                View rBar = new View(this);
                rBar.setBackground(ui.background(0xFF4D9BFF, 2));
                rightHalf.addView(rBar, ui.size(14, 4));
                ui.gap(rightHalf, 4);
                View rBox = new View(this);
                rBox.setBackground(ui.background(0xFF2C2D31, 3));
                rightHalf.addView(rBox, new LinearLayout.LayoutParams(-1, dp(14)));
                split.addView(rightHalf, new LinearLayout.LayoutParams(0, -1, 1));
                preview = split;
            } else {
                boolean isDarkCard = choice == ThemeMode.Choice.DARK;
                LinearLayout mini = column();
                mini.setPadding(dp(6), dp(5), dp(6), dp(5));
                mini.setBackground(ui.outlined(isDarkCard ? 0xFF212121 : 0xFFFFFFFF,
                        isDarkCard ? 0xFF3A3C42 : 0xFFE2E8F0, 0.75f, 7));
                LinearLayout topRow = row();
                View accentBar = new View(this);
                accentBar.setBackground(ui.background(isDarkCard ? 0xFF4D9BFF : 0xFF1A73E8, 2));
                topRow.addView(accentBar, ui.size(16, 4));
                topRow.addView(new View(this), ui.size(4, 1));
                View mutedBar = new View(this);
                mutedBar.setBackground(ui.background(isDarkCard ? 0xFF35373C : 0xFFE5ECF4, 2));
                topRow.addView(mutedBar, ui.size(20, 4));
                mini.addView(topRow);
                ui.gap(mini, 4);
                LinearLayout tiles = row();
                View t1 = new View(this);
                t1.setBackground(ui.background(isDarkCard ? 0xFF2C2D31 : 0xFFF4F7FB, 3));
                tiles.addView(t1, new LinearLayout.LayoutParams(0, dp(14), 1));
                tiles.addView(new View(this), ui.size(4, 1));
                View t2 = new View(this);
                t2.setBackground(ui.background(isDarkCard ? 0xFF2C2D31 : 0xFFF4F7FB, 3));
                tiles.addView(t2, new LinearLayout.LayoutParams(0, dp(14), 1));
                mini.addView(tiles);
                preview = mini;
            }
            card.addView(preview, ui.size(-1, 34));
            ui.gap(card, 6);

            TextView name = text(shortLabels[i], 11, active);
            name.setTextSize(11.5f);
            name.setTextColor(active ? ui.accentSoftText : ui.ink);
            name.setGravity(Gravity.CENTER);
            name.setSingleLine(true);
            card.addView(name);

            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, -2, 1);
            if (i > 0) lp.setMarginStart(dp(8));
            grid.addView(card, lp);
        }
        return grid;
    }

    /** Visual 3-card selector for default video streaming preference (FPS / Quality / Balanced). */
    private View visualVideoPreferencePicker(SharedPreferences defaults) {
        String[] titles = RemoteVideoSettings.preferences();
        String[] subs = {"120fps", L10n.tr("推荐"), L10n.tr("省流")};
        final int[] current = {Math.max(0, Math.min(2, defaults.getInt("videoPreference", 1)))};
        LinearLayout grid = row();
        LinearLayout[] cards = new LinearLayout[3];
        TextView[] titleViews = new TextView[3];
        Runnable refresh = () -> {
            for (int i = 0; i < 3; i++) {
                boolean active = i == current[0];
                cards[i].setBackground(active
                        ? ui.outlined(ui.accentSurface, ui.blue, 1.5f, 11)
                        : ui.outlined(ui.background, ui.line, 1f, 11));
                titleViews[i].setTextColor(active ? ui.accentSoftText : ui.ink);
                titleViews[i].setTypeface(null, active ? Typeface.BOLD : Typeface.NORMAL);
            }
        };
        for (int i = 0; i < 3; i++) {
            final int idx = i;
            LinearLayout card = column();
            card.setPadding(dp(8), dp(8), dp(8), dp(8));
            card.setGravity(Gravity.CENTER_HORIZONTAL);
            card.setClickable(true);
            card.setFocusable(true);
            TextView tv = text(titles[i], 12, i == current[0]);
            tv.setGravity(Gravity.CENTER);
            tv.setSingleLine(true);
            tv.setAutoSizeTextTypeUniformWithConfiguration(10, 12, 1, android.util.TypedValue.COMPLEX_UNIT_SP);
            card.addView(tv, ui.size(-1, 17));
            ui.gap(card, 2);
            TextView sub = text(subs[i], 10, false);
            sub.setTextColor(ui.secondary);
            sub.setGravity(Gravity.CENTER);
            card.addView(sub);
            card.setOnClickListener(v -> {
                current[0] = idx;
                defaults.edit().putInt("videoPreference", idx).apply();
                refresh.run();
            });
            cards[i] = card;
            titleViews[i] = tv;
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, -2, 1);
            if (i > 0) lp.setMarginStart(dp(7));
            grid.addView(card, lp);
        }
        refresh.run();
        return grid;
    }

    private void sessionSettings(LinearLayout content, SharedPreferences defaults) {
        VirtualMousePreference virtualMousePreference = new VirtualMousePreference(defaults);

        // 1. Touch & Pointer (Unified sleek tonal card with Aero Dropdowns + slim switches)
        LinearLayout mouse = section(content, L10n.tr("触控与指针"), 12);
        boolean relative = defaults.getBoolean("relativeMouse", true);
        ui.dropdownRow(mouse, L10n.tr("控制模式"), null,
                new String[]{L10n.tr("相对位置"), L10n.tr("绝对位置")},
                new String[]{L10n.tr("触控板滑动移动光标"), L10n.tr("直点屏幕定位光标")},
                relative ? 0 : 1, true,
                index -> defaults.edit().putBoolean("relativeMouse", index == 0).apply());
        ui.divider(mouse);
        ui.dropdownRow(mouse, L10n.tr("光标贴边行为"), null,
                new String[]{L10n.tr("自动平移"), L10n.tr("保持原位")},
                new String[]{L10n.tr("放大后跟随光标移动视野"), L10n.tr("保持画面不动，三指平移")},
                defaults.getBoolean(FIXED_PICTURE, false) ? 1 : 0, true,
                index -> defaults.edit().putBoolean(FIXED_PICTURE, index == 1).apply());
        ui.divider(mouse);
        LinearLayout vmRow = row();
        vmRow.setPadding(dp(14), dp(8), dp(14), dp(8));
        vmRow.setMinimumHeight(dp(42));
        vmRow.addView(text(L10n.tr("显示虚拟鼠标"), 13, false), new LinearLayout.LayoutParams(0, -2, 1));
        CompoundButton vmSwitch = ui.aeroSwitch();
        vmSwitch.setContentDescription(L10n.tr("虚拟鼠标"));
        vmSwitch.setChecked(virtualMousePreference.visible());
        vmSwitch.setOnCheckedChangeListener((button, checked) -> virtualMousePreference.setVisible(checked));
        vmRow.addView(vmSwitch);
        mouse.addView(vmRow, ui.size(-1, -2));
        addModeSwitch(mouse, L10n.tr("固定虚拟鼠标指针"), defaults, VirtualMousePreference.FIXED_POINTER_KEY, false);
        addModeSwitch(mouse, L10n.tr("翻转滚轮方向"), defaults, VirtualMousePreference.INVERT_WHEEL_KEY, false);
        addModeSwitch(mouse, L10n.tr("游戏模式"), defaults, "gameMode", false);
        addModeSwitch(mouse, L10n.tr("原生触控"), defaults, "nativeTouch", false);

        // 2. Default Video Policy (Visual 3-card picker + sleek Aero Dropdowns for quality & FPS)
        TextView picLabel = text(L10n.tr("默认画质策略"), 12, true);
        picLabel.setTextColor(ui.secondary);
        picLabel.setPadding(dp(4), dp(14), 0, dp(7));
        content.addView(picLabel);
        content.addView(visualVideoPreferencePicker(defaults), ui.size(-1, -2));
        ui.gap(content, 8);

        LinearLayout picture = section(content, "", 12);
        RemoteVideoSettings videoDefaults = loadVideoDefaults(defaults);
        String[] qualities = {L10n.tr("低"), L10n.tr("中"), L10n.tr("高")};
        int recommended = videoDefaults.recommendedQuality;
        qualities[recommended] = L10n.format("{0}（推荐）", qualities[recommended]);
        ui.dropdownRow(picture, L10n.tr("画面质量"), null, qualities, null,
                videoDefaults.selection.quality, true,
                index -> defaults.edit().putInt(RemoteVideoSettings.DEFAULT_QUALITY, index).apply());
        ui.divider(picture);
        List<Integer> rates = Arrays.asList(30, 60, 120, 144);
        int rateIdx = Math.max(0, rates.indexOf(videoDefaults.selection.frameRate));
        ui.dropdownRow(picture, L10n.tr("画面采集帧率"), null,
                new String[]{"30 fps", "60 fps", "120 fps", "144 fps"}, null,
                rateIdx, true,
                index -> defaults.edit().putInt(RemoteVideoSettings.DEFAULT_FRAME_RATE, rates.get(index)).apply());
        ui.divider(picture);
        LinearLayout rotRow = row();
        rotRow.setPadding(dp(14), dp(8), dp(14), dp(8));
        rotRow.setMinimumHeight(dp(42));
        TextView rotLabel = text(L10n.tr("自动旋转屏幕"), 13, false);
        rotLabel.setTooltipText(L10n.tr("手机全屏会话中，开启后遵循系统旋转设置，关闭后锁定当前屏幕方向。"));
        rotRow.addView(rotLabel, new LinearLayout.LayoutParams(0, -2, 1));
        CompoundButton autoRotate = ui.aeroSwitch();
        autoRotate.setContentDescription(L10n.tr("自动旋转屏幕"));
        autoRotate.setChecked(RemoteOrientation.enabled(defaults, preferences));
        autoRotate.setOnCheckedChangeListener((button, checked) ->
                RemoteOrientation.setEnabled(this, defaults, checked));
        rotRow.addView(autoRotate);
        picture.addView(rotRow, ui.size(-1, -2));
    }

    private void settings(){ settings(false); }
    private void settings(boolean serverExpanded){
        backAction = () -> home("");
        installRoot("settings", false);

        LinearLayout topBar = row();
        topBar.setPadding(dp(18), dp(2), dp(18), dp(2));
        TextView title = text(L10n.tr("设置"), 18, true);
        title.setLetterSpacing(-0.02f);
        topBar.addView(title, new LinearLayout.LayoutParams(0, -2, 1));
        if (history.list(serverKey()).length() > 0) {
            LinearLayout scopePill = ui.dropdownTrigger(L10n.tr("全局默认"), true);
            scopePill.setOnClickListener(v -> openProfilePicker(scopePill, null));
            topBar.addView(scopePill, ui.size(-2, 28));
        }
        root.addView(topBar, ui.size(-1, 46));

        ScrollView scroll = new ScrollView(this);
        scroll.setId(R.id.page_scroll);
        scroll.setFillViewport(true);
        scroll.setClipToPadding(false);
        scroll.setVerticalScrollBarEnabled(false);
        root.addView(scroll, new LinearLayout.LayoutParams(-1, 0, 1));

        LinearLayout content = column();
        content.setPadding(dp(16), dp(4), dp(16), dp(88));
        scroll.addView(content);

        TextView themeLabel = text(L10n.tr("外观模式"), 12, true);
        themeLabel.setTextColor(ui.secondary);
        themeLabel.setPadding(dp(4), dp(4), 0, dp(7));
        content.addView(themeLabel);
        content.addView(visualThemePicker(), ui.size(-1, -2));

        sessionSettings(content, preferences);

        ui.gap(content, 10);
        LinearLayout background = section(content, "", 12);
        preferenceSwitch(background, L10n.tr("切换应用时进入画中画"), AUTO_PICTURE_IN_PICTURE, true,
                checked -> updatePictureInPicture());

        LinearLayout hardwareKeys = section(content, L10n.tr("实体按键替代"), 12);
        preferenceSwitch(hardwareKeys, L10n.tr("右 Ctrl → 远端 Win"), RIGHT_CTRL_AS_WIN, false, physicalKeyboard::setRightCtrlAsWin);
        ui.divider(hardwareKeys);
        preferenceSwitch(hardwareKeys, L10n.tr("Alt+Caps Lock → 远端 Alt+Tab"), ALT_CAPS_AS_ALT_TAB, false, physicalKeyboard::setAltCapsAsAltTab);
        footer(content, L10n.tr("仅在前台远控时替代应用收到的实体按键，不拦截系统保留键。本机 Caps Lock 状态仍可能改变。"));

        LinearLayout relay = section(content, L10n.tr("服务器、隐私与关于"), 12);
        preferenceSwitch(relay, L10n.tr("强制中继连接"), NativeSession.FORCE_RELAY_PREFERENCE, false, checked -> {});
        ui.gap(content, 8);
        serverSettings(content, serverExpanded);

        identitySummary = text("", 11, false);
        identitySummary.setFontFeatureSettings("tnum");
        identitySummary.setTextColor(ui.secondary);
        identitySummary.setGravity(Gravity.CENTER);
        identitySummary.setPadding(dp(14), dp(10), dp(14), 0);
        identitySummary.setTextIsSelectable(true);
        content.addView(identitySummary);
        renderSignaling();

        TextView accessHint = text(L10n.tr("本设备仅作为控制端使用，无访问密码"), 11, false);
        accessHint.setTextColor(ui.mutedIcon);
        accessHint.setGravity(Gravity.CENTER);
        accessHint.setPadding(dp(14), dp(3), dp(14), dp(8));
        content.addView(accessHint);

        LinearLayout trustAndPrivacy = section(content, "", 12);
        link(trustAndPrivacy, L10n.tr("本机配对指纹"), L10n.tr("查看"), this::showPairingInfo);
        ui.divider(trustAndPrivacy);
        link(trustAndPrivacy, L10n.tr("隐私与授权"), preferences.getBoolean("networkConsent", false) ? L10n.tr("已授权") : L10n.tr("未授权"), this::privacyPage);
        ui.divider(trustAndPrivacy);
        LinearLayout preview = row();
        preview.setPadding(dp(14), dp(8), dp(14), dp(8));
        preview.setMinimumHeight(dp(42));
        preview.addView(text(L10n.tr("保存远程画面预览"), 13, false), new LinearLayout.LayoutParams(0, -2, 1));
        previewSwitch = ui.aeroSwitch();
        previewSwitch.setContentDescription(L10n.tr("保存远程画面预览"));
        preview.addView(previewSwitch);
        trustAndPrivacy.addView(preview, ui.size(-1, -2));
        previewSwitch.setOnCheckedChangeListener((button, checked) -> { if (updatingPreviewSwitch) return; if (checked) { renderPreviews(); confirmPreviewSaving(); } else previews.setEnabled(false); });
        ui.divider(trustAndPrivacy);
        clearPreviewsButton = ui.action(L10n.tr("清除预览图"), ui.red, this::confirmClearPreviews);
        clearPreviewsButton.setTextSize(13);
        clearPreviewsButton.setGravity(Gravity.START | Gravity.CENTER_VERTICAL);
        clearPreviewsButton.setTypeface(Typeface.DEFAULT);
        clearPreviewsButton.setPadding(dp(14), 0, dp(14), 0);
        trustAndPrivacy.addView(clearPreviewsButton, ui.size(-1, 42));
        previewCleanupError = text("", 11, false);
        previewCleanupError.setTextColor(ui.red);
        previewCleanupError.setPadding(dp(14), dp(4), dp(14), dp(8));
        trustAndPrivacy.addView(previewCleanupError);
        renderPreviews();

        ui.gap(content, 10);
        LinearLayout about = section(content, "", 12);
        LinearLayout aboutLink = link(about, L10n.tr("关于"), L10n.tr("新版本"), this::about);
        aboutUpdateRow = aboutLink;
        aboutUpdateLabel = (TextView) aboutLink.getChildAt(1);
        aboutUpdateLabel.setPadding(0, 0, dp(8), 0);
        aboutUpdateDot = updateDot();
        LinearLayout.LayoutParams dotPosition = new LinearLayout.LayoutParams(dp(8), dp(8));
        dotPosition.setMarginEnd(dp(8));
        aboutLink.addView(aboutUpdateDot, 2, dotPosition);
        renderAppUpdates();
    }
    private EditText serverField(LinearLayout parent, int id, String title, String hint, int inputType) {
        TextView label = text(title, 13, false);
        label.setTextColor(ui.secondary);
        parent.addView(label);
        ui.gap(parent, 5);
        EditText input = field(hint, inputType);
        input.setId(id);
        label.setLabelFor(input.getId());
        input.setContentDescription(title);
        input.setPaddingRelative(dp(12), dp(8), dp(12), dp(8));
        input.setMinHeight(dp(42));
        parent.addView(input, ui.size(-1, -2));
        return input;
    }

    private void serverSettings(LinearLayout content, boolean expanded) {
        boolean custom = !host.equals("api.crossdesk.cn") || port != 9099;
        LinearLayout card = section(content, "", 12);
        String title = L10n.tr("服务器");
        LinearLayout header = linkRow(card, title, custom ? L10n.tr("自定义") : L10n.tr("默认"));
        TextView detail = (TextView) header.getChildAt(1);
        View arrow = header.getChildAt(2);

        LinearLayout fields = column();
        fields.setId(R.id.server_fields);
        fields.setVisibility(expanded ? View.VISIBLE : View.GONE);
        arrow.setRotation(expanded ? 90 : 0);
        card.addView(fields);
        ui.divider(fields);
        LinearLayout form = column();
        form.setPaddingRelative(dp(14), dp(4), dp(14), dp(10));
        fields.addView(form);
        CompoundButton toggle = ui.aeroSwitch();
        toggle.setId(R.id.custom_server);
        toggle.setText(L10n.tr("使用自定义服务器"));
        toggle.setTextSize(13);
        toggle.setMinimumHeight(dp(42));
        toggle.setChecked(custom);
        form.addView(toggle, ui.size(-1, -2));

        LinearLayout endpoint = column();
        form.addView(endpoint);
        int addressType = InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI;
        EditText address = serverField(endpoint, R.id.server_address, L10n.tr("服务器地址"), "server.example.com", addressType);
        address.setText(custom ? host : "");
        ui.gap(endpoint, 10);
        EditText number = serverField(endpoint, R.id.server_port, L10n.tr("服务器端口"), "9099", InputType.TYPE_CLASS_NUMBER);
        number.setText(custom ? String.valueOf(port) : "");
        ui.gap(endpoint, 10);
        endpoint.setVisibility(custom ? View.VISIBLE : View.GONE);
        toggle.setOnCheckedChangeListener((button, checked) -> {
            endpoint.setVisibility(checked ? View.VISIBLE : View.GONE);
            String value = checked ? L10n.tr("自定义") : L10n.tr("默认");
            detail.setText(value);
            header.setContentDescription(title + "，" + value);
        });

        EditText proxy = serverField(form, R.id.network_proxy, L10n.tr("网络代理"), "proxy:8080", addressType);
        proxy.setText(preferences.getString(NativeSession.PROXY_PREFERENCE, ""));
        ui.gap(form, 5);
        TextView hint = text(L10n.tr("留空时直接连接。"), 12, false);
        hint.setTextColor(ui.secondary);
        form.addView(hint);

        CompoundButton sessionProxy = ui.aeroSwitch();
        sessionProxy.setId(R.id.session_proxy);
        sessionProxy.setText(L10n.tr("远控数据也使用代理"));
        sessionProxy.setTextSize(13);
        sessionProxy.setMinimumHeight(dp(42));
        sessionProxy.setChecked(preferences.getBoolean(NativeSession.SESSION_PROXY_PREFERENCE, false));
        form.addView(sessionProxy, ui.size(-1, -2));
        Runnable saveAndCollapse = () -> {
            if (!saveNetworkSettings(toggle.isChecked(), address, number, proxy, sessionProxy.isChecked())) return;
            hideKeyboard();
            fields.setVisibility(View.GONE);
            arrow.setRotation(0);
            boolean savedCustom = !host.equals("api.crossdesk.cn") || port != 9099;
            toggle.setChecked(savedCustom);
            address.setText(savedCustom ? host : "");
            number.setText(savedCustom ? String.valueOf(port) : "");
            proxy.setText(preferences.getString(NativeSession.PROXY_PREFERENCE, ""));
        };
        ui.divider(fields);
        fields.addView(ui.action(L10n.tr("完成"), ui.blue, saveAndCollapse));
        header.setOnClickListener(v -> {
            if (fields.getVisibility() == View.VISIBLE) saveAndCollapse.run();
            else {
                fields.setVisibility(View.VISIBLE);
                arrow.setRotation(90);
            }
        });
        beforeTabSwitch = () -> {
            if (fields.getVisibility() == View.VISIBLE) {
                saveNetworkSettings(toggle.isChecked(), address, number, proxy, sessionProxy.isChecked());
            }
        };
        backAction = () -> {
            if (fields.getVisibility() != View.VISIBLE || saveNetworkSettings(toggle.isChecked(), address, number, proxy, sessionProxy.isChecked())) {
                hideKeyboard();
                home("");
            }
        };
    }
    private void preferenceSwitch(LinearLayout card, String label, String preference, boolean defaultValue,
                                  java.util.function.Consumer<Boolean> update) {
        LinearLayout item = row();
        item.setGravity(Gravity.CENTER_VERTICAL);
        item.setPadding(dp(14), dp(8), dp(14), dp(8));
        item.setMinimumHeight(dp(42));
        item.addView(text(label, 13, false), new LinearLayout.LayoutParams(0, -2, 1));
        CompoundButton toggle = ui.aeroSwitch();
        toggle.setContentDescription(label);
        toggle.setChecked(preferences.getBoolean(preference, defaultValue));
        toggle.setOnCheckedChangeListener((button, checked) -> {
            preferences.edit().putBoolean(preference, checked).apply();
            update.accept(checked);
        });
        item.addView(toggle);
        card.addView(item);
    }
    private void showPairingInfo(){
        NativeSession.pairingInfo(this,localIdentity,info->{
            if(isFinishing()||isDestroyed()||!page.equals("settings"))return;
            if(info==null){toast(L10n.tr("安全存储不可用，请解锁设备后重试"));return;}
            TextView fingerprint=text(info.optString("fingerprint").replaceAll("(.{4})(?!$)","$1 "),14,false);
            fingerprint.setTypeface(android.graphics.Typeface.MONOSPACE);fingerprint.setTextIsSelectable(true);fingerprint.setPadding(dp(24),dp(16),dp(24),dp(16));
            new AlertDialog.Builder(this).setTitle(L10n.tr("本机配对信息"))
                .setMessage(L10n.tr("将配对信息添加到被控端的可信设备列表，并核对指纹。"))
                .setView(fingerprint).setNegativeButton(L10n.tr("取消"),null)
                .setPositiveButton(L10n.tr("复制配对信息"),(dialog,which)->{
                    try{((ClipboardManager)getSystemService(CLIPBOARD_SERVICE)).setPrimaryClip(ClipData.newPlainText("CrossDesk",info.getString("pairing")));toast(L10n.tr("配对信息已复制。"));}
                    catch(Exception error){toast(L10n.tr("无法复制配对信息，请重试。"));}
                }).show();
        });
    }
    private void confirmPreviewSaving(){
        previewDialog=new AlertDialog.Builder(this).setTitle(L10n.tr("保存远程画面预览？"))
            .setMessage(L10n.tr("预览可能包含远程电脑上的个人或工作信息。开启后，每次连接会自动将一张画面保存在本机并显示在最近连接中。你可以随时关闭并清除。"))
            .setNegativeButton(L10n.tr("取消"),null).setPositiveButton(L10n.tr("开启保存"),(d,w)->previews.setEnabled(true)).show();
        previewDialog.setOnDismissListener(d->{previewDialog=null;renderPreviews();});
    }
    private void confirmClearPreviews(){
        previewDialog=new AlertDialog.Builder(this).setTitle(L10n.tr("清除预览图？"))
            .setMessage(L10n.tr("将删除本机保存的所有远程预览图，保留连接记录和密码。")+(previews.enabled()?L10n.tr("后续连接仍会保存新的预览图。"):""))
            .setNegativeButton(L10n.tr("取消"),null).setPositiveButton(L10n.tr("清除"),(d,w)->previews.clear()).show();
        previewDialog.setOnDismissListener(d->previewDialog=null);
    }
    private void renderPreviews(){
        if(previews==null)return;
        if(!previews.enabled()||previews.cleaning)previewCapture=null;
        if(previewSwitch!=null){updatingPreviewSwitch=true;previewSwitch.setChecked(previews.enabled());previewSwitch.setEnabled(preferences.getBoolean("networkConsent",false)&&!previews.cleaning);updatingPreviewSwitch=false;}
        if(clearPreviewsButton!=null){clearPreviewsButton.setText(previews.cleaning?L10n.tr("正在清除…"):L10n.tr("清除预览图"));clearPreviewsButton.setEnabled(!previews.cleaning);}
        if(previewCleanupError!=null){previewCleanupError.setText(previews.cleanupError);previewCleanupError.setVisibility(previews.cleanupError.isEmpty()?View.GONE:View.VISIBLE);}
        for(Runnable card:previewCards)card.run();
    }
    private void capturePreviewIfNeeded(){
        if(!ready||video==null||previewCapture==null||previewCopying||!previews.current(previewCapture))return;
        if(!history.contains(serverKey(),connectedRemote)){previewCapture=null;return;}
        RemotePreviewStore.Capture capture=previewCapture;NativeSession source=session;previewCopying=true;
        video.capturePreview(bitmap->{
            if(session!=source||previewCapture!=capture||!previews.current(capture)){if(bitmap!=null)bitmap.recycle();return;}
            previewCopying=false;
            if(bitmap!=null){previewCapture=null;previews.save(capture,bitmap);}
            else if(++previewAttempts>=3)previewCapture=null;
        });
    }
    private SegmentedControl segments(String[] titles,int selected,boolean enabled,java.util.function.IntConsumer changed){
        return new SegmentedControl(ui,titles,selected,enabled,changed);
    }
    private boolean saveNetworkSettings(boolean custom, EditText address, EditText number, EditText proxy, boolean full) {
        String name = "api.crossdesk.cn";
        int value = 9099;
        if (custom) {
            name = address.getText().toString().trim();
            if (name.length() > 253 || !name.matches("[A-Za-z0-9.-]+") || name.startsWith(".") || name.endsWith(".")) {
                address.setError(L10n.tr("填写主机名或 IPv4 地址，不含协议和路径"));
                return false;
            }
            try { value = Integer.parseInt(number.getText().toString()); }
            catch (NumberFormatException e) { number.setError(L10n.tr("请输入 1–65535 范围内的端口")); return false; }
            if (value < 1 || value > 65535) { number.setError(L10n.tr("端口范围为 1–65535")); return false; }
        }
        String normalized = NativeSession.normalizeProxy(proxy.getText().toString(), full);
        if (normalized == null) {
            proxy.setError(L10n.tr("请检查代理地址和账号设置。"));
            return false;
        }
        host = name;
        port = value;
        preferences.edit().putString("host", host).putInt("port", port)
                .putString(NativeSession.PROXY_PREFERENCE, normalized)
                .putBoolean(NativeSession.SESSION_PROXY_PREFERENCE, full && !normalized.isEmpty()).apply();
        ensureSignaling();
        return true;
    }
    private void announcements(){
        backAction = () -> home("");
        installRoot("announcements", false);
        LinearLayout topBar = row();
        topBar.setPadding(dp(18), dp(2), dp(18), dp(2));
        TextView title = text(L10n.tr("通知公告"), 18, true);
        title.setLetterSpacing(-0.02f);
        topBar.addView(title, new LinearLayout.LayoutParams(0, -2, 1));
        announcementRefresh = ui.iconButton("refresh", L10n.tr("刷新公告"), announcementInbox::refresh);
        topBar.addView(announcementRefresh, ui.size(34, 34));
        root.addView(topBar, ui.size(-1, 46));
        announcementView = new AnnouncementView(ui, announcementInbox, null, this::announcementDetail, this::connectAnnouncements);
        root.addView(announcementView, new LinearLayout.LayoutParams(-1, 0, 1));
        announcementInbox.refresh();
        renderAnnouncements();
    }
    private void announcementDetail(AnnouncementInbox.Item item){
        installRoot("announcement-detail",false);navigation(L10n.tr("公告详情"),this::announcements);
        announcementView=new AnnouncementView(ui,announcementInbox,item,this::announcementDetail,this::connectAnnouncements);
        root.addView(announcementView,new LinearLayout.LayoutParams(-1,0,1));announcementInbox.markRead(item);
    }
    private void connectAnnouncements(){
        if(!preferences.getBoolean("networkConsent",false))consent(()->{ensureSignaling();renderAnnouncements();});
        else{stopSignaling();ensureSignaling();}
    }
    private void renderAnnouncements(){
        if(announcementBadge!=null){int unread=announcementInbox.unread;announcementBadge.setText(unread>99?"99+":String.valueOf(unread));announcementBadge.setVisibility(unread>0?View.VISIBLE:View.GONE);
            if(android.os.Build.VERSION.SDK_INT>=30)((View)announcementBadge.getParent()).setStateDescription(unread>0?L10n.format("{0} 条未读",unread):L10n.tr("无未读公告"));}
        if(announcementRefresh!=null){boolean enabled=announcementInbox.isConnected()&&!announcementInbox.loading;announcementRefresh.setEnabled(enabled);announcementRefresh.setAlpha(enabled?1:.4f);}
        if(announcementView!=null)announcementView.render();
    }
    @Override public void announcement(JSONObject message){
        if(!preferences.getBoolean("networkConsent",false)||signalState!=1)return;
        if("announcements_changed".equals(message.optString("type")))announcementInbox.catalogChanged(message.optBoolean("reset_pages"));else announcementInbox.receive(message);
    }
    @Override public void announcementFailed(String requestId){announcementInbox.failed(requestId);}
    private void privacyPage(){
        LinearLayout content=formPage("privacy",L10n.tr("隐私与授权"),this::settings);LinearLayout card=section(content,"");boolean consent=preferences.getBoolean("networkConsent",false);link(card,L10n.tr("授权状态"),consent?L10n.tr("已授权"):L10n.tr("未授权"),()->{});ui.divider(card);link(card,L10n.tr("隐私政策"),"",this::privacyPolicyPage);
        footer(content,L10n.tr("设备身份及选择保存的访问密码使用 Android Keystore 加密。连接记录仅保存在本机，不纳入设备备份。会话结束时清除应用内缓存的远端剪贴板文本。离开应用后通过画中画或连接通知保持会话，可在应用或通知中断开。"));
        if(consent)content.addView(ui.action(L10n.tr("撤回联网授权"),ui.red,()->new AlertDialog.Builder(this).setTitle(L10n.tr("撤回联网授权？")).setMessage(L10n.tr("撤回后将停止远程连接、关闭画面预览保存并清除已有预览。连接记录和密码会保留，重新连接前需再次授权。")).setNegativeButton(L10n.tr("取消"),null).setPositiveButton(L10n.tr("撤回"),(d,w)->{preferences.edit().putBoolean("networkConsent",false).apply();appUpdates.setEnabled(false);previews.setEnabled(false);stopSignaling();announcementInbox.reset();privacyPage();}).show()));else content.addView(ui.primary(L10n.tr("阅读并授权"),()->consent(this::privacyPage)));
    }
    private void privacyPolicyPage(){
        installRoot("privacy-policy",false);navigation(L10n.tr("隐私政策"),this::privacyPage);
        root.addView(new PrivacyPolicyDocument(this).view(ui),new LinearLayout.LayoutParams(-1,0,1));
    }
    String applicationVersion(){
        try{return getPackageManager().getPackageInfo(getPackageName(),0).versionName;}catch(android.content.pm.PackageManager.NameNotFoundException error){return "";}
    }
    View updateDot(){View dot=new View(this);dot.setBackground(ui.background(DANGER_FILL,4));dot.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);return dot;}
    boolean hasNetworkConsent(){return preferences.getBoolean("networkConsent",false);}
    void checkAppUpdates(){
        if(hasNetworkConsent())appUpdates.checkNow();
        else consent(appUpdates::checkNow);
    }
    private void renderAppUpdates(){
        boolean available=appUpdates.updateAvailable();
        if(settingsUpdateDot!=null)settingsUpdateDot.setVisibility(available?View.VISIBLE:View.GONE);
        if(aboutUpdateDot!=null)aboutUpdateDot.setVisibility(available?View.VISIBLE:View.GONE);
        if(aboutUpdateLabel!=null)aboutUpdateLabel.setVisibility(available?View.VISIBLE:View.GONE);
        if(settingsUpdateButton!=null)settingsUpdateButton.setContentDescription(available?L10n.tr("设置，有新版本"):L10n.tr("设置"));
        if(aboutUpdateRow!=null)aboutUpdateRow.setContentDescription(available?L10n.tr("关于，有新版本"):L10n.tr("关于"));
        if(aboutPages!=null&&page.equals("about"))aboutPages.renderUpdates();
    }
    private AboutPages aboutPages(){
        if(aboutPages==null)aboutPages=new AboutPages(this,ui,this::settings,appUpdates);
        return aboutPages;
    }
    private void about(){ aboutPages().show(); }
    private void sendText(String value){sendTextEdit(0,value);}
    private boolean sendTextEdit(int count,String value){
        if(session==null)return false;
        if(session.textEdit(count,value))return true;
        toast(L10n.tr("当前远端不支持直接输入此文本，请使用支持文本输入的被控端版本，或通过剪贴板发送"));return false;
    }
    private void sendKeyChord(int code, int... modifiers) {
        if (!ready || session == null) return;
        // Capture ownership on the input thread before queuing the chord on RTC.
        int[] addedModifiers = Arrays.stream(RemoteShortcuts.normalize(modifiers))
                .filter(modifier -> !physicalKeyboard.isHeld(modifier)).toArray();
        session.chord(code, addedModifiers, !physicalKeyboard.isHeld(code));
    }
    private void shortcut(int code){sendKeyChord(code, hostPlatform.equals("macos") ? 0x5B : 0x11);}
    private void selectDisplay(){
        if(!ready)return;int count=Math.min(displays.length(),8);if(count==0){toast(L10n.tr("等待远端屏幕信息"));return;}String[] labels=new String[count];for(int i=0;i<count;i++){JSONObject display=displays.optJSONObject(i);labels[i]=(i+1)+" · "+(display==null?L10n.tr("显示器"):display.optString("name",L10n.tr("显示器")));}new AlertDialog.Builder(this).setTitle(L10n.tr("显示器")).setItems(labels,(d,w)->{if(session!=null){if(w!=selectedDisplay&&video!=null)video.resetViewport();selectedDisplay=w;session.control(4,w);if(controls!=null)controls.displayResolutions(displayResolutions,selectedDisplay);if(controls!=null)controls.resetVideoStatistics();}}).show();
    }
    private void secureAttention(){
        if(!ready||session==null||!hostPlatform.equals("windows"))return;
        if(!remoteServiceAvailable){controlFeedback(L10n.tr("请在远端启用 CrossDesk 系统服务后重试"));return;}
        session.secureAttention();
    }
    private void chooseFile(){
        if(!ready||session==null)return;
        openDocument(new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE)
                .setType("*/*").putExtra(Intent.EXTRA_ALLOW_MULTIPLE,true),null);
    }
    private void saveReceivedFile(java.io.File file){
        if(session==null||!session.files.canSave(file))return;
        openDocument(new Intent(Intent.ACTION_CREATE_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE)
                .setType("application/octet-stream").putExtra(Intent.EXTRA_TITLE,file.getName()),file);
    }
    private void openDocument(Intent intent,java.io.File toSave){
        if(!ready||session==null||documentSession!=null)return;
        documentSession=session;documentToSave=toSave;releaseKeys();
        // 使用独立请求号，防止旧会话的迟到结果覆盖当前正在选择的文件。
        documentRequest=nextDocumentRequest++;
        if (nextDocumentRequest > 0xffff) nextDocumentRequest = 1000;
        pictureInPicture.choosingDocument(true);updatePictureInPicture();
        try{startActivityForResult(intent,documentRequest);mainHandler.postDelayed(documentTimeout,5*60*1000);}
        catch(android.content.ActivityNotFoundException error){documentSession=null;documentToSave=null;pictureInPicture.choosingDocument(false);updatePictureInPicture();controlFeedback(L10n.tr("此设备没有可用的文件选择器"));}
    }
    @Override protected void onActivityResult(int request,int result,Intent data){
        super.onActivityResult(request,result,data);
        if(documentSession==null||request!=documentRequest)return;
        NativeSession source=documentSession;java.io.File saved=documentToSave;
        documentSession=null;documentToSave=null;mainHandler.removeCallbacks(documentTimeout);
        pictureInPicture.choosingDocument(false);updatePictureInPicture();
        if(source!=session||!ready||result!=RESULT_OK||data==null)return;
        if(saved==null)source.sendFiles(pickedFiles(data));
        else if(isDocumentUri(data.getData()))source.saveFile(saved,data.getData());
    }
    static Set<Uri> pickedFiles(Intent data){
        Set<Uri> uris=new LinkedHashSet<>();
        ClipData clip=data.getClipData();
        if(clip!=null)for(int i=0;i<clip.getItemCount();i++){
            Uri uri=clip.getItemAt(i).getUri();
            if(isDocumentUri(uri))uris.add(uri);
        }
        // 单选提供者可能只返回 data，多选时也有提供者在两处返回同一个 URI。
        if(isDocumentUri(data.getData()))uris.add(data.getData());
        return uris;
    }
    private static boolean isDocumentUri(Uri uri){
        // 只接受系统文档提供者返回的授权 URI，避免读取或覆盖任意本地路径。
        return uri!=null&&"content".equals(uri.getScheme())&&!TextUtils.isEmpty(uri.getAuthority());
    }
    @Override public void fileBrowserChanged(JSONObject event) {
        if (ready && controls != null) controls.fileBrowserChanged(event);
    }
    @Override public void filesChanged(String feedback){
        if(!ready||session==null)return;
        if (controls != null) controls.filesChanged();
        if(!feedback.isEmpty())toast(feedback);
    }
    @Override public void controlFeedback(String message){
        toast(message);
    }
    private void updateClipboardFocus() {
        if (session == null) return;
        boolean focused = hasWindowFocus() || (clipboardDialog != null &&
                clipboardDialog.isShowing() && clipboardDialog.getWindow().getDecorView().hasWindowFocus());
        session.clipboardSync.setFocused(focused && foreground && resumed && ready && hasNetworkConsent() &&
                "session".equals(page) && !pictureInPictureUi && !isInPictureInPictureMode() &&
                !session.isClosed() && !session.isViewOnly());
    }

    private void clipboard() {
        NativeSession target = session;
        if (!ready || target == null || target.isViewOnly()) return;
        java.util.function.BooleanSupplier active = () -> ready && session == target && !target.isClosed() && !target.isViewOnly();
        LinearLayout panel = column();
        panel.setPadding(dp(16), dp(8), dp(16), 0);
        Switch sync = new Switch(this);
        sync.setText(L10n.tr("双向自动同步文本剪贴板"));
        sync.setTextColor(ui.ink);
        sync.setSingleLine(false);
        sync.setMinHeight(dp(48));
        sync.setSwitchPadding(dp(8));
        sync.setChecked(target.clipboardSync.enabled());
        sync.setOnCheckedChangeListener((button, checked) -> {
            if (!active.getAsBoolean()) return;
            if (checked) updateClipboardFocus();
            target.clipboardSync.setEnabled(checked);
            button.setChecked(target.clipboardSync.enabled());
            if (controls != null) controls.refreshSessionControls();
        });
        panel.addView(sync);
        TextView hint = text(L10n.tr("仅本次会话。返回前台时会发送新复制的文本。远端复制的文本会覆盖本机剪贴板。"), 12, false);
        hint.setTextColor(ui.secondary);
        panel.addView(hint);
        ui.gap(panel, 8);
        EditText input = field(L10n.tr("要发送到远端的文本"),
                InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_MULTI_LINE);
        input.setSingleLine(false);
        input.setMinLines(2);
        panel.addView(input);
        TextView feedback = text("", 13, false);
        feedback.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
        LinearLayout first = row(), second = row();
        panel.addView(first);
        panel.addView(second);
        panel.addView(feedback);
        clipboardAction(first, L10n.tr("从本机粘贴"), () -> {
            if (!active.getAsBoolean()) return;
            try {
                String value = ClipboardSync.text(getSystemService(ClipboardManager.class).getPrimaryClip());
                if (!value.isEmpty()) {
                    input.setText(value);
                    feedback.setText("");
                } else {
                    feedback.setText(L10n.tr("剪贴板中没有文本"));
                }
            } catch (SecurityException denied) {
                feedback.setText(L10n.tr("无法访问剪贴板，请重试。"));
            }
        });
        clipboardAction(first, L10n.tr("发送文本"), () -> {
            if (!active.getAsBoolean()) return;
            target.sendClipboard(input.getText().toString(), error -> {
                if (active.getAsBoolean()) feedback.setText(error.isEmpty() ? L10n.tr("已发送，请在远端粘贴") : error);
            });
        });
        clipboardAction(second, L10n.tr("粘贴到远端"), () -> { if (active.getAsBoolean()) shortcut(86); });
        clipboardAction(second, L10n.tr("复制到本机"), () -> {
            if (!active.getAsBoolean()) return;
            if (remoteClipboard.isEmpty()) { feedback.setText(L10n.tr("尚未收到远端文本")); return; }
            try {
                target.clipboardSync.copy(remoteClipboard);
                feedback.setText(L10n.tr("已复制远端文本"));
            } catch (SecurityException denied) {
                feedback.setText(L10n.tr("复制失败，请重试"));
            }
        });
        ScrollView scroll = new ScrollView(this);
        scroll.addView(panel);
        clipboardDialog = new AlertDialog.Builder(this).setTitle(L10n.tr("剪贴板")).setView(scroll)
                .setNegativeButton(L10n.tr("关闭"), null).show();
        scroll.getViewTreeObserver().addOnWindowFocusChangeListener(focused -> updateClipboardFocus());
        clipboardDialog.setOnDismissListener(dialog -> {
            if (clipboardDialog == dialog) clipboardDialog = null;
            updateClipboardFocus();
        });
    }

    private void clipboardAction(LinearLayout row, String label, Runnable action) {
        Button button = new Button(this);
        button.setText(label);
        button.setOnClickListener(v -> action.run());
        row.addView(button, new LinearLayout.LayoutParams(0, -2, 1));
    }
    void licenseDocument(String route,String title,String value,Runnable back){
        installRoot(route,false);navigation(title,back);
        // Bound each selectable accessibility node while keeping every character of long notices.
        java.util.List<String> chunks=new java.util.ArrayList<>();
        for(int start=0;start<value.length();){int end=Math.min(start+4000,value.length());if(end<value.length()){int newline=value.lastIndexOf('\n',end-1);if(newline>start)end=newline+1;else if(Character.isHighSurrogate(value.charAt(end-1)))end--;}chunks.add(value.substring(start,end));start=end;}
        ListView paragraphs=new ListView(this);paragraphs.setId(R.id.page_scroll);paragraphs.setBackgroundColor(ui.surface);paragraphs.setDivider(null);paragraphs.setClipToPadding(false);paragraphs.setPadding(0,dp(8),0,dp(8));
        paragraphs.setAdapter(new ArrayAdapter<String>(this,android.R.layout.simple_list_item_1,chunks){
            @Override public View getView(int position,View reuse,ViewGroup parent){
                TextView item=(TextView)super.getView(position,reuse,parent);item.setTextColor(ui.ink);item.setTextSize(16);item.setAutoLinkMask(android.text.util.Linkify.WEB_URLS);item.setText(getItem(position));item.setTextIsSelectable(true);item.setLinksClickable(true);item.setLinkTextColor(ui.blue);item.setPadding(dp(16),dp(8),dp(16),dp(8));return item;
            }
        });root.addView(paragraphs,new LinearLayout.LayoutParams(-1,0,1));
    }
    private void ensureSignaling(){
        if(!foreground||!preferences.getBoolean("networkConsent",false))return;
        if(signaling!=null&&!signaling.isClosed()&&signalingServer.equals(serverKey())
                && signaling.proxyRemoteSession == preferences.getBoolean(NativeSession.SESSION_PROXY_PREFERENCE, false)
                && signaling.signalingProxy.equals(preferences.getString(NativeSession.PROXY_PREFERENCE, ""))) return;
        if(!announcementServer.equals(serverKey())){announcementInbox.reset();announcementServer=serverKey();}
        stopSignaling();signalState=0;signalError="";signalingServer=serverKey();
        signaling=new NativeSession(this,host,port,"","",this);
        renderSignaling();signaling.start();
    }
    private void stopSignaling(){
        mainHandler.removeCallbacks(presenceTick);recentPresence.setConnected(false,android.os.SystemClock.elapsedRealtime());
        announcementInbox.setConnected(false);
        if(signaling!=null)signaling.close();
        signaling=null;signalingServer="";localIdentity="";signalState=-1;signalError="";renderSignaling();
    }
    private void renderSignaling(){
        boolean consent=preferences.getBoolean("networkConsent",false);
        boolean connected=consent&&signalError.isEmpty()&&signalState==1;
        String label, fullLabel;int tint=ui.warning,background=ui.warningSurface;
        if(!consent){label=L10n.tr("待授权");fullLabel=L10n.tr("等待隐私授权");}
        else if(!signalError.isEmpty()){label=L10n.tr("点击重试");fullLabel=signalError.contains("TLS")?L10n.tr("证书校验失败 · 点击重试"):L10n.tr("连接失败 · 点击重试");tint=ui.red;background=ui.errorSurface;}
        else if(connected){label=L10n.tr("在线");fullLabel=L10n.tr("已连接服务器");tint=ui.green;background=ui.successSurface;}
        else if(signalState==7){label=L10n.tr("升级中");fullLabel=L10n.tr("服务器升级中");}
        else{label=signalState==0?L10n.tr("连接中…"):signalState==4?L10n.tr("重连中…"):L10n.tr("点击重试");fullLabel=signalState==0?L10n.tr("正在连接服务器…"):signalState==4?L10n.tr("正在重连服务器…"):L10n.tr("未连接服务器 · 点击重试");}
        if(signalBadge!=null&&signalText!=null&&signalDot!=null){
            signalDot.setBackground(ui.background(tint,4));
            signalText.setText(label);
            signalText.setTextColor(tint);
            signalBadge.setBackground(ui.background(background,15));
            signalBadge.setContentDescription(signalError.isEmpty()?fullLabel:signalError+L10n.tr("，点击重试"));
        }
        if(identitySummary!=null)identitySummary.setText(!consent?L10n.tr("完成隐私授权后登记本机身份"):!localIdentity.isEmpty()?L10n.format("本机 ID  {0}",localIdentity):!signalError.isEmpty()?signalError:L10n.tr("正在获取本机 ID…"));
    }
    @Override public void signaling(int state,String deviceId){
        signalState=state;localIdentity=deviceId;signalError="";renderSignaling();
        if(state==1&&session!=null&&!ready)session.connectAs(deviceId);
        long now=android.os.SystemClock.elapsedRealtime();recentPresence.watch(history.list(serverKey()),now);
        recentPresence.setConnected(foreground&&preferences.getBoolean("networkConsent",false)&&state==1&&!deviceId.isEmpty(),now);
        mainHandler.removeCallbacks(presenceTick);if(recentPresence.isConnected())mainHandler.postDelayed(presenceTick,1000);
        if(preferences.getBoolean("networkConsent",false)){announcementInbox.configure(host,port,deviceId);announcementInbox.setConnected(state==1);}
    }
    @Override public void presence(JSONObject message){recentPresence.receive(message,android.os.SystemClock.elapsedRealtime());}
    @Override public void status(String value){if(session!=null&&status!=null)status.setText(value);}
    @Override public void connected(){
        // Transport readiness can be reported again after ICE changes its selected path.
        // The first success consumes pendingPassword; a duplicate must not save it again.
        if(session==null||ready)return;ready=true;if(progressDialog!=null){progressDialog.dismiss();progressDialog=null;}
        try{history.save(serverKey(),connectedRemote,connectedRemote,hostPlatform,rememberPassword,pendingPassword,session.verifiedKey);}catch(Exception error){toast(L10n.tr("密码保存失败，本次连接仍可使用"));}pendingPassword="";sessionScreen();
        windowsUnlockChanged();
        if (session.isViewOnly()) controls.showViewOnlyNotice();
        if(!canUsePictureInPicture())prepareBackgroundSession(true);
        if(videoSettings.supported&&videoSettings.requestId==0)updateVideoSettings(videoSettings.selection, 0);
        if(foreground&&preferences.getBoolean("networkConsent",false))remoteVersionCheck.connected();
    }
    @Override public void ended(String reason){
        if(session!=null)end(reason);
    }
    void copyDiagnostics(boolean failure) {
        String directory = new java.io.File(getNoBackupFilesDir(), "diagnostics").getAbsolutePath();
        String report = NativeSession.diagnosticReport(directory, host, port, failure);
        if (report.isEmpty()) { toast(L10n.tr("复制失败，请重试")); return; }
        getSystemService(ClipboardManager.class).setPrimaryClip(ClipData.newPlainText("CrossDesk",
                "CrossDesk " + applicationVersion() + " (Android)\n" + report));
        toast(L10n.tr("已复制到剪贴板"));
    }

    @Override public void signalingEnded(String reason){
        stopSignaling();signalError=reason;renderSignaling();
        if(session!=null&&!ready&&!connectedRemote.contains(":"))end(reason);
    }
    @Override public void hostKeyChanged(String oldKey,String newKey){
        if(session==null)return;
        boolean viewOnly=session.isViewOnly();
        String id=connectedRemote;
        end("");
        if(!foreground || !newKey.matches("[0-9a-f]{64}"))return;
        String keys=oldKey+"\n↓\n"+newKey;
        new AlertDialog.Builder(this).setMessage(L10n.tr("设备身份已变化。核对以下公钥指纹后，重新输入密码。")+"\n"+keys)
            .setNegativeButton(L10n.tr("取消"),null)
            .setNeutralButton(L10n.tr("复制指纹"),(d,w)->getSystemService(ClipboardManager.class).setPrimaryClip(ClipData.newPlainText("CrossDesk",keys)))
            .setPositiveButton(L10n.tr("连接新设备"),(d,w)->{expectedHostKey=newKey;passwordSheet(id,"",true,viewOnly);}).show();
    }
    @Override public void passwordRejected(){
        if(session==null)return;
        String id=connectedRemote;boolean remember=rememberPassword;
        boolean viewOnly=session.isViewOnly();
        end("");
        // Let the user replace an expired credential; never retry it automatically.
        if(foreground)passwordSheet(id,L10n.tr("访问密码错误，请重新输入"),remember,viewOnly);
    }
    private void cancelVideoSettingsTimeout(){if(videoSettingsTimeout!=null)mainHandler.removeCallbacks(videoSettingsTimeout);videoSettingsTimeout=null;}
    private void showRemoteUpdate(){
        if(!ready||session==null||!foreground||pictureInPictureUi||isInPictureInPictureMode()||isFinishing()||!preferences.getBoolean("networkConsent",false))return;
        remoteUpdateDialog=new AlertDialog.Builder(this).setTitle(L10n.tr("升级提示")).setMessage(L10n.tr(RemoteVersionCheck.NOTICE)).setPositiveButton(L10n.tr("知道了"),null).create();
        remoteUpdateDialog.setOnDismissListener(dialog->remoteUpdateDialog=null);
        remoteUpdateDialog.setCanceledOnTouchOutside(false);
        remoteUpdateDialog.show();
    }
    private void resetRemoteVersionCheck(){
        remoteVersionCheck.reset();
        if(remoteUpdateDialog!=null){remoteUpdateDialog.dismiss();remoteUpdateDialog=null;}
    }
    private void cancelDisplayResolutionTimeout(){if(displayResolutionTimeout!=null)mainHandler.removeCallbacks(displayResolutionTimeout);displayResolutionTimeout=null;}
    private void updateDisplayResolution(RemoteDisplayResolutions.Mode mode){
        if(!ready||session==null||!hasNetworkConsent())return;
        RemoteDisplayResolutions.Display display=displayResolutions.display(selectedDisplay);
        if(!displayResolutions.pending&&display!=null&&display.supports(mode)&&display.current.same(mode)){
            session.rememberDisplayResolution(display);return;
        }
        RemoteDisplayResolutions.Request request=displayResolutions.begin(selectedDisplay,mode);if(request==null)return;
        cancelDisplayResolutionTimeout();session.displayResolution(request);
        if(controls!=null)controls.displayResolutions(displayResolutions,selectedDisplay);
        displayResolutionTimeout=()->{displayResolutions.expire(request.id);if(controls!=null)controls.displayResolutions(displayResolutions,selectedDisplay);};
        mainHandler.postDelayed(displayResolutionTimeout,10000);
    }
    @Override public void displayResolutionFailed(long requestId){
        displayResolutions.expire(requestId);
        if(!displayResolutions.pending)cancelDisplayResolutionTimeout();
        if(controls!=null)controls.displayResolutions(displayResolutions,selectedDisplay);
    }
    private RemoteVideoSettings loadVideoDefaults(SharedPreferences defaults) {
        android.util.DisplayMetrics metrics = getResources().getDisplayMetrics();
        return new RemoteVideoSettings(defaults, Math.max(metrics.widthPixels, metrics.heightPixels));
    }
    private void resetVideoSettings(){
        cancelDisplayResolutionTimeout();displayResolutions=new RemoteDisplayResolutions();
        cancelVideoSettingsTimeout();
        videoSettings = loadVideoDefaults(sessionDefaults);
    }
    private void updateVideoSettings(RemoteVideoSettings.Values value, int saveFields){
        if(!ready||session==null||!hasNetworkConsent())return;
        long request=videoSettings.begin(value, saveFields);if(request<0)return;
        cancelVideoSettingsTimeout();if(controls!=null)controls.videoSettings(videoSettings);session.videoSettings(value,request);
        videoSettingsTimeout=()->{videoSettings.expire(request);if(controls!=null)controls.videoSettings(videoSettings);};mainHandler.postDelayed(videoSettingsTimeout,5000);
    }
    @Override public void cursorChanged(int shape, RemoteCursorBitmap bitmap, boolean positionUpdate) {
        if (video == null || session == null) return;
        video.setCursor(shape, bitmap);
        if (positionUpdate) video.setHostCursor(session.cursorDisplay, session.cursorX, session.cursorY);
    }
    @Override public void data(JSONObject message){
        if(session==null)return;
        if(message.optInt("type",-1)==3||message.optInt("type",-1)==16){
            RemoteDisplayResolutions.Display confirmed=displayResolutions.receive(message);
            if(confirmed!=null&&session!=null)session.rememberDisplayResolution(confirmed);
            if(!displayResolutions.pending)cancelDisplayResolutionTimeout();
            if(controls!=null)controls.displayResolutions(displayResolutions,selectedDisplay);
            if(message.optInt("type",-1)==16)return;
        }
        if(message.optInt("type",-1)==5){JSONObject service=message.optJSONObject("service_status");remoteServiceAvailable=service!=null&&service.optBoolean("available",false);return;}
        if(message.optInt("type",-1)==12){if(!ready)return;videoSettings.receive(message);if(!videoSettings.pending)cancelVideoSettingsTimeout();if(controls!=null)controls.videoSettings(videoSettings);return;}
        JSONObject info=message.optJSONObject("host_info");
        if(info!=null){
            hostPlatform=info.optString("platform","");JSONArray list=info.optJSONArray("displays");if(list!=null)displays=list;history.metadata(serverKey(),connectedRemote,info.optString("host_name"),hostPlatform);
            if(controls!=null)controls.setHostPlatform(hostPlatform);
            syncKeyboardCapture();
            if(video!=null)video.refreshCursorVisibility();
            if(controls!=null)controls.refreshTouchCapability();
            boolean wasSupported=videoSettings.supported;videoSettings.setSupported(info.optBoolean("supports_video_settings", false), info.optBoolean("supports_high_frame_rate", false));
            if(!videoSettings.supported)cancelVideoSettingsTimeout();
            if(controls!=null)controls.videoSettings(videoSettings);
            if(videoSettings.supported&&!wasSupported)updateVideoSettings(videoSettings.selection, 0);
            if(foreground&&preferences.getBoolean("networkConsent",false))remoteVersionCheck.hostInfo(info);
        }
    }
    private void dismissWindowsUnlock() {
        if (windowsUnlockDialog != null) windowsUnlockDialog.dismiss();
        windowsUnlockDialog = null;
    }
    @Override public void windowsUnlockChanged() {
        NativeSession current = session;
        if (current == null || !current.hasWindowsUnlockOffer()) { dismissWindowsUnlock(); return; }
        if (windowsUnlockDialog != null || !ready || !foreground || !resumed || pictureInPictureUi ||
                isInPictureInPictureMode() || current.isViewOnly() || !hasNetworkConsent() || isFinishing()) return;
        if (current.trySavedWindowsUnlock()) return;
        releaseKeys();
        if (controls != null) { controls.closeKeyboard(); controls.cancelMouseInput(); }
        if (video != null) video.releaseMouse();
        LinearLayout content = column();
        content.setPadding(dp(24), dp(12), dp(24), dp(4));
        EditText password = field(L10n.tr("Windows 账号密码"),
                InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD);
        password.setSaveEnabled(false);
        password.setImportantForAutofill(View.IMPORTANT_FOR_AUTOFILL_NO);
        content.addView(password, ui.size(-1, 48));
        CheckBox blank = blankAccountOption(password);
        if (current.unlockAllowsBlank) content.addView(blank);
        blank.setChecked(current.hasBlankUnlockDraft());
        CheckBox useDraft = new CheckBox(this);
        if (current.hasUnlockDraft() && !current.hasBlankUnlockDraft()) {
            useDraft.setText(L10n.tr("确认使用已填写的密码解锁此 Windows 账号"));
            useDraft.setOnCheckedChangeListener((button, checked) -> {
                if (checked) { blank.setChecked(false); password.setText(""); }
                password.setVisibility(checked ? View.GONE : View.VISIBLE);
                blank.setVisibility(checked ? View.GONE : View.VISIBLE);
            });
            useDraft.setChecked(true);
            content.addView(useDraft, 0);
        }
        CheckBox remember = new CheckBox(this);
        remember.setText(L10n.tr("下次直接登录"));
        remember.setChecked(current.hasUnlockDraft());
        content.addView(remember);
        content.addView(text(L10n.tr("保存在本机，供解锁此设备上的账号时使用。"), 12, false));
        content.addView(ui.action(L10n.tr("在 Windows 登录界面使用 PIN"), ui.blue, this::dismissWindowsUnlock));
        ScrollView scroll = new ScrollView(this);
        scroll.addView(content);
        AlertDialog dialog = new AlertDialog.Builder(this).setTitle(L10n.tr("远端 Windows 已锁屏"))
                .setView(scroll).setNegativeButton(L10n.tr("取消"), null)
                .setPositiveButton(L10n.tr("解锁"), null).create();
        windowsUnlockDialog = dialog;
        dialog.setOnDismissListener(d -> {
            password.setText("");
            if (current.hasWindowsUnlockOffer()) current.cancelWindowsUnlock();
            if (windowsUnlockDialog == dialog) windowsUnlockDialog = null;
            syncKeyboardCapture();
        });
        if (dialog.getWindow() != null) dialog.getWindow().addFlags(WindowManager.LayoutParams.FLAG_SECURE);
        dialog.show();
        dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener(button -> {
            if (current == session && current.confirmWindowsUnlock(password.getText().toString(),
                    blank.isChecked(), remember.isChecked(), useDraft.isChecked())) dialog.dismiss();
            else toast(L10n.tr("无法提交 Windows 密码。"));
        });
    }

    private void dismissPrivacyUnlockDialog() {
        if (privacyUnlockDialog != null) { privacyUnlockDialog.dismiss(); privacyUnlockDialog = null; }
    }
    private static final int MICROPHONE_PERMISSION = 44;
    private NativeSession microphonePermissionSession;
    private long microphonePermissionRequest;
    private void toggleMicrophone() {
        if (session == null || !ready || !foreground || pictureInPictureUi) return;
        if (session.microphonePending()) { session.stopMicrophone(); return; }
        long request = session.beginMicrophone();
        if (request == 0) return;
        if (checkSelfPermission(android.Manifest.permission.RECORD_AUDIO) == android.content.pm.PackageManager.PERMISSION_GRANTED) {
            session.microphonePermission(request, true);
        } else {
            microphonePermissionSession = session;
            microphonePermissionRequest = request;
            requestPermissions(new String[]{android.Manifest.permission.RECORD_AUDIO}, MICROPHONE_PERMISSION);
        }
    }
    @Override public void onRequestPermissionsResult(int code, String[] permissions, int[] results) {
        super.onRequestPermissionsResult(code, permissions, results);
        if (code != MICROPHONE_PERMISSION) return;
        if (session != null && session == microphonePermissionSession && foreground && !pictureInPictureUi)
            session.microphonePermission(microphonePermissionRequest,
                    results.length > 0 && results[0] == android.content.pm.PackageManager.PERMISSION_GRANTED);
        microphonePermissionSession = null;
    }
    @Override public void microphoneChanged() {
        if (controls != null) controls.refreshSessionControls();
    }
    @Override public void privacyChanged() {
        if (controls != null && session != null) controls.privacyScreen(session.privacyScreen);
        if (!ready || session == null || !session.privacyScreen.unlockNotice) {
            dismissPrivacyUnlockDialog(); return;
        }
        if (!foreground || pictureInPictureUi || isInPictureInPictureMode() || isFinishing()) return;
        if (privacyUnlockDialog == null) {
            releaseKeys();
            if (controls != null) { controls.closeKeyboard(); controls.cancelMouseInput(); }
            if (video != null) video.releaseMouse();
            privacyUnlockDialog = new AlertDialog.Builder(this).setTitle(L10n.tr("隐私屏已被解锁"))
                .setMessage(L10n.tr("被控端已通过组合键解除隐私屏。点击“锁定”将重新开启隐私屏，并禁止本机使用组合键解锁。"))
                .setNegativeButton(L10n.tr("确认"), (dialog, which) -> {
                    if (session != null) session.privacyScreen.unlockNotice = false;
                    dismissPrivacyUnlockDialog();
                }).setPositiveButton(L10n.tr("锁定"), null).create();
            privacyUnlockDialog.setCancelable(false);
            privacyUnlockDialog.show();
            privacyUnlockDialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener(view -> {
                if (session != null) session.lockPrivacy();
            });
        }
        String feedback = session.privacyScreen.feedback(android.os.SystemClock.elapsedRealtime());
        privacyUnlockDialog.setMessage(L10n.tr("被控端已通过组合键解除隐私屏。点击“锁定”将重新开启隐私屏，并禁止本机使用组合键解锁。")
            + (feedback.isEmpty() ? "" : "\n\n" + feedback));
        privacyUnlockDialog.getButton(AlertDialog.BUTTON_POSITIVE).setEnabled(
            !session.isViewOnly() && session.privacyScreen.canLock(android.os.SystemClock.elapsedRealtime()));
    }
    @Override public void videoSize(int width, int height) {
        videoWidth = width;
        videoHeight = height;
        if (video != null) video.videoSize(width, height,
                session != null && session.frameDisplay == selectedDisplay ? selectedDisplay : -1);
        if (controls != null) controls.videoSize(width, height);
        pictureInPicture.videoSize(width, height);
        updatePictureInPicture();
    }
    @Override public void clipboard(String value) {
        remoteClipboard = value;
        if (session != null) session.clipboardSync.receive(value);
    }
    @Override public void statistics(RemoteNetworkStatistics.Snapshot value){if(controls!=null)controls.statistics(value);if(value.fps>0)capturePreviewIfNeeded();}
    @Override public boolean onGenericMotionEvent(MotionEvent event) {
        // Position-class touchpad wheels follow keyboard focus. Give local controls first refusal.
        if (resumed && "session".equals(page) && video != null && controls != null && controls.acceptsTouchpadScroll()
                && video.forwardRawTouchpadScroll(event)) return true;
        return super.onGenericMotionEvent(event);
    }

    private boolean acceptsRemoteKeys() {
        return foreground && resumed && ready && session != null && !session.isClosed() &&
                !session.isViewOnly() && "session".equals(page) && !pictureInPictureUi &&
                !isInPictureInPictureMode() && privacyUnlockDialog == null && windowsUnlockDialog == null && hasWindowFocus();
    }

    private void syncKeyboardCapture() {
        if (Build.VERSION.SDK_INT < 36 || Build.VERSION.SDK_INT_FULL < Build.VERSION_CODES_FULL.BAKLAVA_1) return;
        View focus = getCurrentFocus();
        boolean capture = acceptsRemoteKeys() && "windows".equals(hostPlatform) &&
                controls != null && !controls.menuOpen() &&
                (!(focus instanceof EditText) || focus instanceof RemoteKeyboardInput);
        if (keyboardCaptureRequested == capture) return;
        keyboardCaptureRequested = capture;
        if (!capture) releaseKeys();
        Window window = getWindow();
        WindowManager.LayoutParams attrs = window.getAttributes();
        attrs.setKeyboardCaptureEnabled(capture);
        window.setAttributes(attrs);
    }

    private boolean useLayoutText() {
        return session != null && session.supportsTextInput() && controls != null && !controls.gameModeActive();
    }

    @Override public boolean dispatchKeyEvent(KeyEvent event) {
        int keyCode = event.getKeyCode(), deviceId = event.getDeviceId();
        if (event.getAction() == KeyEvent.ACTION_UP) {
            // Release the original route even if the modifier state or focused view changed.
            if (keyCode == KeyEvent.KEYCODE_BACK && !RemotePhysicalKeyboard.isEscBack(event) &&
                    video != null && video.mouseInput.backButtonUp(deviceId)) return true;
            return physicalKeyboard.up(deviceId, keyCode) || super.dispatchKeyEvent(event);
        }
        if (event.getAction() != KeyEvent.ACTION_DOWN || !acceptsRemoteKeys() ||
                (controls != null && controls.menuOpen())) {
            return super.dispatchKeyEvent(event);
        }
        InputDevice device = event.getDevice();
        boolean hardware = device != null && !device.isVirtual() && (event.getFlags() & KeyEvent.FLAG_SOFT_KEYBOARD) == 0
                && event.isFromSource(InputDevice.SOURCE_KEYBOARD);
        if (hardware && (keyCode == KeyEvent.KEYCODE_ENTER || keyCode == KeyEvent.KEYCODE_NUMPAD_ENTER)
                && event.hasModifiers(KeyEvent.META_CTRL_ON | KeyEvent.META_ALT_ON)
                && event.getRepeatCount() == 0 && controls != null && controls.toggleGameMouse()) {
            physicalKeyboard.consumeLocally(event);
            return true;
        }
        View focus = getCurrentFocus();
        boolean remoteEditor = focus instanceof RemoteKeyboardInput;
        if (keyCode == KeyEvent.KEYCODE_BACK) {
            if (controls == null || controls.menuOpen() || (focus instanceof EditText && !remoteEditor))
                return super.dispatchKeyEvent(event);
            if (video != null && controls.acceptsRemappedMouseButton() && RemoteMouseInput.isRightButtonBack(event)) {
                video.mouseInput.backButtonDown(deviceId, event.getRepeatCount());
                return true;
            }
            if (!RemotePhysicalKeyboard.isEscBack(event)) return super.dispatchKeyEvent(event);
        }
        boolean shortcut = event.isCtrlPressed() || event.isAltPressed() || event.isMetaPressed() ||
                (hardware && physicalKeyboard.hasShortcutModifier());
        boolean layoutText = hardware && useLayoutText();
        if (layoutText && physicalKeyboard.layoutChord(event)) shortcut = false;
        final boolean forwardShortcut = shortcut;
        boolean forwarded = physicalKeyboard.down(event, hardware, layoutText, "windows".equals(hostPlatform), code -> {
            if (!(focus instanceof EditText)) return true;
            if (!remoteEditor) return false;
            return !((RemoteKeyboardInput) focus).isAcceptingInput() || forwardShortcut ||
                    code == 17 || code == 18 || code == 91 || code == 27 || code == 9 ||
                    (code >= 33 && code <= 40) || code == 45 || code == 46 || (code >= 112 && code <= 123);
        });
        if (!forwarded) return super.dispatchKeyEvent(event);
        if (remoteEditor && controls != null) controls.resetKeyboardContext();
        return true;
    }

    private void releaseKeys() { physicalKeyboard.releaseAll(); }
    private void navigateBack(){if(backAction==null)return;navigatingBack=true;try{backAction.run();}finally{navigatingBack=false;}}
    private void back() {
        if (session != null && ready) {
            if (controls != null) controls.dismissPanelOnBack();
            return;
        }
        pageHost.finish();
        if (session != null) end("");
        else if (backAction != null) navigateBack();
        else finish();
    }
    @Override public void onWindowFocusChanged(boolean focus) {
        super.onWindowFocusChanged(focus);
        updateClipboardFocus();
        syncKeyboardCapture();
        if (focus) {
            applySystemBars();
        } else {
            releaseKeys();
            if (video != null) video.releaseMouse();
        }
    }
    @Override public void onMultiWindowModeChanged(boolean multiWindow, Configuration config) {
        super.onMultiWindowModeChanged(multiWindow, config);
        applySystemBars();
        updateWindowOrientation();
    }
    private void updateWindowOrientation() {
        if (!page.equals("session")) updateHomeOrientation();
        else if (!isInPictureInPictureMode()) applySessionOrientation();
    }
    // The manifest keeps key dispatch enabled so hardware Back events retain their source.
    @SuppressWarnings("deprecation")
    @android.annotation.SuppressLint("GestureBackNavigation") @Override public void onBackPressed(){back();}
    @Override public void onConfigurationChanged(Configuration config){
        super.onConfigurationChanged(config);
        // 会话结束后再应用新主题，避免系统切换外观时重建视频窗口。
        if(session==null&&themeChanged()){recreateForTheme();return;}
        releaseKeys();
        updateWindowOrientation();
        if (floatingDock != null) {
            FrameLayout.LayoutParams lp = (FrameLayout.LayoutParams) floatingDock.getLayoutParams();
            int targetW = isTablet() ? dp(400) : FrameLayout.LayoutParams.MATCH_PARENT;
            if (lp.width != targetW) { lp.width = targetW; floatingDock.setLayoutParams(lp); }
        }
        sizePasswordDialog();
        sizeConnectDialog();
        if(privacyDialog instanceof PrivacyConsentDialog)((PrivacyConsentDialog)privacyDialog).updateSize();
        if(controls!=null&&!pictureInPictureUi)controls.post(controls::constrainPanels);
        if(video!=null)video.post(this::updatePictureInPicture);
    }
    private boolean supportsPictureInPicture(){return getPackageManager().hasSystemFeature(android.content.pm.PackageManager.FEATURE_PICTURE_IN_PICTURE);}
    private boolean canUsePictureInPicture(){
        if(!preferences.getBoolean(AUTO_PICTURE_IN_PICTURE, true) || !supportsPictureInPicture())return false;
        android.app.AppOpsManager ops=getSystemService(android.app.AppOpsManager.class);
        int mode=ops.checkOpNoThrow(android.app.AppOpsManager.OPSTR_PICTURE_IN_PICTURE,android.os.Process.myUid(),getPackageName());
        return mode==android.app.AppOpsManager.MODE_ALLOWED||mode==android.app.AppOpsManager.MODE_DEFAULT;
    }
    private void captureBackgroundSession(){
        BackgroundSession retained=backgroundSession;if(retained==null)return;
        retained.identity=localIdentity;retained.signalState=signalState;retained.platform=hostPlatform;retained.displays=displays;
        retained.muted=muted;retained.selectedDisplay=selectedDisplay;retained.remoteServiceAvailable=remoteServiceAvailable;
        retained.clipboard=remoteClipboard;retained.videoSettings=videoSettings;retained.displayResolutions=displayResolutions;
        retained.width=videoWidth;retained.height=videoHeight;
    }
    private boolean prepareBackgroundSession(boolean inform){
        if(!ready||session==null||session.isClosed()||isFinishing()||!hasNetworkConsent())return false;
        if(backgroundSession!=null&&!backgroundSession.ended)return RemoteSessionService.current()==backgroundSession;
        BackgroundSession retained=new BackgroundSession(this,session,host,port,connectedRemote);
        backgroundSession=retained;captureBackgroundSession();retained.attach(this);session.setListener(retained);
        if(!RemoteSessionService.retain(this,retained)){
            session.setListener(this);retained.detach(this);backgroundSession=null;
            if(inform)toast(L10n.tr("后台保活未能启动，请保持应用在前台"));return false;
        }
        if(inform){
            toast(L10n.tr("已启用后台保活，可从连接通知返回或断开"));
            requestBackgroundNotifications();
        }
        return true;
    }
    private void requestBackgroundNotifications(){
        if(android.os.Build.VERSION.SDK_INT>=33&&checkSelfPermission(android.Manifest.permission.POST_NOTIFICATIONS)!=android.content.pm.PackageManager.PERMISSION_GRANTED&&!preferences.getBoolean("notificationPermissionAsked",false)){
            preferences.edit().putBoolean("notificationPermissionAsked",true).apply();
            requestPermissions(new String[]{android.Manifest.permission.POST_NOTIFICATIONS},43);
        }
    }
    private boolean restoreBackgroundSession(){
        BackgroundSession retained=backgroundSession!=null?backgroundSession:RemoteSessionService.current();
        if(retained==null)return false;
        if(retained.ended||retained.session.isClosed()||!hasNetworkConsent()||!host.equals(retained.host)||port!=retained.port){
            retained.detach(this);retained.finish(L10n.tr("后台连接已结束，请重新连接"));backgroundSession=null;
            if(session==retained.session)end(retained.endReason);return false;
        }
        boolean rebuild=session!=retained.session||video==null||!page.equals("session");
        backgroundSession=retained;session=retained.session;
        if(retained.signaling!=null){
            signaling=retained.signaling;retained.signaling=null;signaling.setListener(this);
            signalingServer=serverKey();localIdentity=retained.identity;signalState=retained.signalState;
        }
        connectedRemote=retained.remote;
        sessionDefaults = defaultsForDevice(connectedRemote);
        hostPlatform=retained.platform;displays=retained.displays;muted=retained.muted;selectedDisplay=retained.selectedDisplay;
        remoteServiceAvailable=retained.remoteServiceAvailable;remoteClipboard=retained.clipboard;
        videoSettings=retained.videoSettings;displayResolutions=retained.displayResolutions;ready=true;retained.attach(this);
        if(rebuild)sessionScreen();
        if(videoSettings.supported && videoSettings.requestId == 0) updateVideoSettings(videoSettings.selection, 0);
        if(retained.width>0&&retained.height>0)videoSize(retained.width,retained.height);
        if(controls!=null){controls.setHostPlatform(hostPlatform);controls.setMuted(muted);controls.videoSettings(videoSettings);controls.displayResolutions(displayResolutions,selectedDisplay);}
        filesChanged("");
        retained.setBackground(false);signaling(signalState,localIdentity);
        return true;
    }
    private android.app.PictureInPictureParams pictureInPictureParams(){
        Rect source = video==null||pictureInPictureUi||isInPictureInPictureMode()?null:video.pictureInPictureBounds();
        return pictureInPicture.parameters(source, canUsePictureInPicture());
    }
    private void updatePictureInPicture(){
        if(!supportsPictureInPicture()||isDestroyed())return;
        try{setPictureInPictureParams(pictureInPictureParams());}
        catch(IllegalArgumentException|IllegalStateException error){android.util.Log.w("CrossDesk","Picture in Picture parameters unavailable",error);}
    }
    private void enterRemotePictureInPicture(){
        if(isInPictureInPictureMode())return;
        if(!canUsePictureInPicture()){
            prepareBackgroundSession(false);return;
        }
        if(!pictureInPicture.canEnter()||session==null||session.isClosed()||isFinishing())return;
        android.app.PictureInPictureParams params=pictureInPictureParams();
        setPictureInPictureUi(true);
        boolean entered=false;
        try{entered=enterPictureInPictureMode(params);}
        catch(IllegalArgumentException|IllegalStateException error){android.util.Log.w("CrossDesk","Picture in Picture could not start",error);}
        if(!entered){setPictureInPictureUi(false);prepareBackgroundSession(false);}
    }
    private void setPictureInPictureUi(boolean value){
        pictureInPictureUi=value;
        updateClipboardFocus();
        if (value) dismissWindowsUnlock();
        if (session != null) session.setUnlockForeground(!value && foreground && resumed);
        if (value && session != null) session.stopMicrophone();
        syncKeyboardCapture();
        if(value){releaseKeys();hideKeyboard();pageHost.finish();if(disconnectDialog!=null)disconnectDialog.dismiss();if(remoteUpdateDialog!=null)remoteUpdateDialog.dismiss();}
        if(controls!=null)controls.setPictureInPicture(value);
        if(video!=null)video.setPictureInPicture(value);
        if(safeArea!=null)safeArea.requestApplyInsets();
    }
    @Override protected void onUserLeaveHint(){
        super.onUserLeaveHint();
        if(documentSession!=null)return;
        if(!canUsePictureInPicture()||!pictureInPicture.canEnter())prepareBackgroundSession(false);
        else if(android.os.Build.VERSION.SDK_INT<31)enterRemotePictureInPicture();
    }
    @Override public void onPictureInPictureModeChanged(boolean active,Configuration config){
        super.onPictureInPictureModeChanged(active,config);
        if(active){enteredPictureInPicture=true;markSignalingBackgrounded();}
        else if(resumed)verifySignaling();
        setPictureInPictureUi(active);
        if(!active&&video!=null)video.post(this::updatePictureInPicture);
    }
    @android.annotation.TargetApi(31)
    @Override public void onPictureInPictureUiStateChanged(android.app.PictureInPictureUiState state){
        super.onPictureInPictureUiStateChanged(state);
        if(android.os.Build.VERSION.SDK_INT>=35&&state.isTransitioningToPip())setPictureInPictureUi(true);
    }
    @Override protected void onResume(){super.onResume();resumed=true;verifySignaling();privacyChanged();if(!isInPictureInPictureMode())enteredPictureInPicture=false;setPictureInPictureUi(isInPictureInPictureMode());updatePictureInPicture();if(ready&&!canUsePictureInPicture())prepareBackgroundSession(true);if(backgroundSession!=null)requestBackgroundNotifications();}
    // onStart marks a new visit; focus/resume callbacks must not reopen a refused notice.
    @Override protected void onPause(){resumed=false;updateClipboardFocus();dismissWindowsUnlock();if(session!=null)session.setUnlockForeground(false);syncKeyboardCapture();releaseKeys();if(controls!=null)controls.cancelMouseInput();if(video!=null)video.releaseMouse();super.onPause();}
    @Override protected void onStart(){super.onStart();foreground=true;restoreBackgroundSession();appUpdates.setEnabled(hasNetworkConsent());if(!skipThemeConsent&&!hasNetworkConsent())consent(this::renderSignaling);skipThemeConsent=false;ensureSignaling();showConnectionMessage();}
    @Override protected void onStop(){if(session!=null)session.stopMicrophone();dismissPrivacyUnlockDialog();if(controls!=null)controls.closeKeyboard();foreground=false;appUpdates.setEnabled(false);if(privacyDialog!=null)privacyDialog.dismiss();pageHost.finish();
        markSignalingBackgrounded();
        if(connectionDialog!=null)connectionDialog.dismiss();
        // Closing native PiP is an explicit end, not a request for invisible
        // fallback. An unavailable/failed PiP can hand its live session off.
        if(!isFinishing()&&!enteredPictureInPicture&&ready&&(backgroundSession!=null||documentSession==null)&&prepareBackgroundSession(false)){
            if (controls != null) controls.closeFileBrowser();
            captureBackgroundSession();backgroundSession.detach(this);backgroundSession.setBackground(true);
            backgroundSession.signaling=signaling;
            if(signaling!=null){signaling.setListener(backgroundSession);signaling=null;}
            mainHandler.removeCallbacks(presenceTick);recentPresence.setConnected(false,android.os.SystemClock.elapsedRealtime());announcementInbox.setConnected(false);
            cancelDisplayResolutionTimeout();if(displayResolutions.pending)displayResolutions.expire(displayResolutions.requested.id);
            cancelVideoSettingsTimeout();if(videoSettings.pending)videoSettings.expire(videoSettings.requestId);
            resetRemoteVersionCheck();if(disconnectDialog!=null)disconnectDialog.dismiss();
        }else if(documentSession==null||documentSession!=session||isFinishing()){if(session!=null)end(isFinishing()?"":L10n.tr("远程窗口已关闭，或后台保活未能启动，会话已结束"));stopSignaling();}
        super.onStop();}
    @Override protected void onDestroy(){
        if (clipboardDialog != null) clipboardDialog.dismiss();
        if (Build.VERSION.SDK_INT>=35) unregisterReceiver(systemAppearance);
        releaseKeys();
        getSystemService(InputManager.class).unregisterInputDeviceListener(inputDevices);
        getSystemService(android.net.ConnectivityManager.class).unregisterNetworkCallback(signalingNetwork);dismissPrivacyUnlockDialog();mainHandler.removeCallbacks(documentTimeout);documentSession=null;documentToSave=null;appUpdates.setEnabled(false);pageHost.finish();resetRemoteVersionCheck();cancelVideoSettingsTimeout();cancelDisplayResolutionTimeout();previews.removeListener(previewChanged);if(privacyDialog!=null)privacyDialog.dismiss();if(previewDialog!=null)previewDialog.dismiss();announcementInbox.close();if(disconnectDialog!=null)disconnectDialog.dismiss();if(connectSheetDialog!=null)connectSheetDialog.dismiss();if(passwordDialog!=null)passwordDialog.dismiss();if(progressDialog!=null)progressDialog.dismiss();
        if(connectionDialog!=null)connectionDialog.dismiss();
        boolean retained=!isFinishing()&&backgroundSession!=null&&!backgroundSession.ended&&RemoteSessionService.current()==backgroundSession;
        if(backgroundSession!=null){
            backgroundSession.detach(this);
            if(!retained)backgroundSession.finish("");
        }
        if(!retained){if(session!=null)session.close();stopSignaling();}else{mainHandler.removeCallbacks(presenceTick);session=signaling=null;}
        super.onDestroy();}
}
