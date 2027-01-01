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
import cn.crossdesk.mobile.VirtualMousePreference.Mode;

import static cn.crossdesk.mobile.MobileUi.DANGER_FILL;

public final class MainActivity extends Activity implements NativeSession.Listener {
    private MobileUi ui;
    private PageHost pageHost;
    private AboutPages aboutPages;
    private AppUpdateChecker appUpdates;
    private AppUpdateInstaller appUpdateInstaller;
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
    private boolean connectViewOnly;
    private TextView status, signalBadge, identitySummary;
    private AnnouncementInbox announcementInbox;
    private AnnouncementView announcementView;
    private TextView announcementBadge;
    private View announcementRefresh;
    private String announcementServer="";
    private static final boolean SHOW_WAKE_ON_LAN = false;
    private static final String FIXED_PICTURE = "fixedPicture";
    private static final String AUTO_CAPTURE_MOUSE = "autoCaptureMouse";
    private static final String EDGE_VIDEO = "edgeVideo";
    private static final String AUTO_PICTURE_IN_PICTURE = "autoPictureInPicture";
    private static final String ALT_CAPS_AS_ALT_TAB = "altCapsAsAltTab",
            MOUSE_BACK_AS_RIGHT_CLICK = "mouseBackAsRightClick";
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
    private Switch previewSwitch;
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
    private boolean mouseBackAsRightClick;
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
    private static final String MUTED = "remoteAudioMuted";
    private static final String CLIPBOARD_SYNC = "clipboardSync";
    private boolean ready,rememberPassword;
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
    private String keyboardProfile = "";
    private final java.util.Set<Integer> mappedShortcuts = new java.util.HashSet<>();
    private final java.util.Set<Integer> mappedKeys = new java.util.HashSet<>();

    private String mappingKey(boolean device) {
        return "keyboardMapping/" + hostPlatform + (device ? "/" + serverKey() + "/" + connectedRemote : "");
    }

    private void loadKeyboardMapping() {
        String profile = preferences.getString(mappingKey(true), KeyboardMappingDialog.platformProfile(preferences, mappingKey(false)));
        if (profile.equals(keyboardProfile)) return;
        releaseKeys();
        keyboardProfile = profile;
        mappedKeys.clear();
        mappedShortcuts.clear();
        if (profile.isEmpty()) return;
        JSONObject model = KeyboardMappingDialog.model(profile, false, false, "", -1, -1);
        JSONArray keys = model.optJSONArray("typing"), shortcuts = model.optJSONArray("shortcuts");
        if (keys != null) for (int n=0; n<keys.length(); ++n) mappedKeys.add(keys.optInt(n));
        if (shortcuts != null) for (int n=0; n<shortcuts.length(); ++n) mappedShortcuts.add(shortcuts.optInt(n));
    }

    private boolean mappingEnabled() {
        return !keyboardProfile.isEmpty() && controls != null && !controls.gameModeActive();
    }

    private final RemotePhysicalKeyboard physicalKeyboard = new RemotePhysicalKeyboard((code, down) -> {
        if (session != null) session.key(code, down, mappingEnabled() ? keyboardProfile : "",
                controls != null && controls.swapMacCtrlCmd());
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
        pageHost=new PageHost(ui);setContentView(pageHost);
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
        physicalKeyboard.setAltCapsAsAltTab(preferences.getBoolean(ALT_CAPS_AS_ALT_TAB, false));
        mouseBackAsRightClick = preferences.getBoolean(MOUSE_BACK_AS_RIGHT_CLICK, false);
        recentPresence.sender=ids->{if(signaling!=null&&!signaling.isClosed())signaling.presenceRequest(ids);};
        recentPresence.changed=this::renderRecentConnections;
        sessionDefaults = preferences;
        remoteVersionCheck=new RemoteVersionCheck(this::showRemoteUpdate);
        appUpdates=new AppUpdateChecker(applicationVersion(),this::renderAppUpdates);
        appUpdateInstaller=new AppUpdateInstaller(this,this::renderAppUpdates);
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
                home(state.getString("themeConnectionMessage", ""));
                if (state.containsKey("themeRemoteInput")) remote.setText(state.getString("themeRemoteInput"));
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
        if ("home".equals(page) && remote!=null) state.putString("themeRemoteInput",remote.getText().toString());
    }
    private int dp(float value){return ui.dp(value);}
    private LinearLayout column(){return ui.column();}
    private LinearLayout row(){return ui.row();}
    private TextView text(String title,int size,boolean bold){return ui.text(title,size,bold);}
    private String serverKey(){return host+":"+port;}
    private void toast(String value){Toast.makeText(this,value,Toast.LENGTH_SHORT).show();}
    private void hideKeyboard(){((InputMethodManager)getSystemService(INPUT_METHOD_SERVICE)).hideSoftInputFromWindow(root.getWindowToken(),0);root.clearFocus();}
    // Legacy inset handling also includes the IME on non-session pages. The
    // per-page decor-fitting call below is restricted to Android 11–14.
    @SuppressWarnings("deprecation")
    private void installRoot(String nextPage,boolean sessionPage){
        PageHost.Motion motion=PageHost.Motion.NONE;
        if(canvas!=null&&foreground&&!page.equals(nextPage)){
            if(nextPage.equals("session"))motion=PageHost.Motion.SESSION_IN;
            else if(page.equals("session"))motion=PageHost.Motion.SESSION_OUT;
            else motion=navigatingBack||nextPage.equals("home")?PageHost.Motion.POP:PageHost.Motion.PUSH;
        }
        if(root!=null)hideKeyboard();
        boolean leavingAbout = page.equals("about") && !nextPage.equals("about");
        page=nextPage;
        if(leavingAbout)appUpdateInstaller.stop();
        syncKeyboardCapture();
        // Remote controls own the IME inset. Android 11–14 otherwise also resize
        // the content, unlike Android 15's enforced edge-to-edge layout.
        if(Build.VERSION.SDK_INT>=30&&Build.VERSION.SDK_INT<35)getWindow().setDecorFitsSystemWindows(!sessionPage);
        boolean edge = sessionPage && Build.VERSION.SDK_INT >= 30 && preferences.getBoolean(EDGE_VIDEO, false);
        if (Build.VERSION.SDK_INT >= 30) {
            WindowManager.LayoutParams params = getWindow().getAttributes();
            int mode = edge ? WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS
                            : WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_DEFAULT;
            if (params.layoutInDisplayCutoutMode != mode) {
                params.layoutInDisplayCutoutMode = mode;
                getWindow().setAttributes(params);
            }
        }
        signalBadge=null;identitySummary=null;announcementBadge=null;announcementView=null;announcementRefresh=null;
        settingsUpdateDot=null;aboutUpdateDot=null;settingsUpdateButton=null;aboutUpdateRow=null;aboutUpdateLabel=null;
        previewSwitch=null;clearPreviewsButton=null;previewCleanupError=null;previewCards.clear();recentGrid=null;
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
            if(sessionPage&&(pictureInPictureUi||isInPictureInPictureMode())){view.setPadding(0,0,0,0);return insets;}
            if(sessionPage&&Build.VERSION.SDK_INT>=30){
                int bars = WindowInsets.Type.systemBars();
                android.graphics.Insets safe = insets.getInsets(bars | WindowInsets.Type.displayCutout());
                boolean extend = edge && !isInMultiWindowMode();
                android.graphics.Insets pad = extend ? insets.getInsets(bars) : safe;
                view.setPadding(pad.left, pad.top, pad.right, pad.bottom);
                if (view == safeArea && controls != null && edge) {
                    controls.setCutouts(extend ? insets.getDisplayCutout() : null, safe, pad);
                }
                updateSessionKeyboardInsets(view, insets, safe.bottom);
            }else view.setPadding(insets.getSystemWindowInsetLeft(),insets.getSystemWindowInsetTop(),insets.getSystemWindowInsetRight(),insets.getSystemWindowInsetBottom());return insets;
        });
        if(sessionPage)observeSessionImeAnimation(safeArea);
        root.setFocusableInTouchMode(true);pageHost.show(canvas,motion);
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

    private void updateSessionKeyboardInsets(View view,WindowInsets insets,int navigationBottom){
        if(android.os.Build.VERSION.SDK_INT<30||view!=safeArea||controls==null||pictureInPictureUi||isInPictureInPictureMode())return;
        int ime=WindowInsets.Type.ime();
        controls.keyboardInsets(Math.max(0,insets.getInsets(ime).bottom-navigationBottom),insets.isVisible(ime),navigationBottom);
    }
    private void observeSessionImeAnimation(View view){
        if(android.os.Build.VERSION.SDK_INT<30)return;
        view.setWindowInsetsAnimationCallback(new WindowInsetsAnimation.Callback(WindowInsetsAnimation.Callback.DISPATCH_MODE_CONTINUE_ON_SUBTREE){
            @Override public WindowInsets onProgress(WindowInsets insets,List<WindowInsetsAnimation> running){return insets;}
            @Override public void onEnd(WindowInsetsAnimation animation){
                if((animation.getTypeMask()&WindowInsets.Type.ime())==0||view!=safeArea||
                        controls==null||pictureInPictureUi||isInPictureInPictureMode())return;
                // Pick up a missed child dispatch now and refresh the root's cached insets next layout.
                view.requestApplyInsets();
                WindowInsets insets=view.getRootWindowInsets();
                if(insets!=null)updateSessionKeyboardInsets(view,insets,insets.getInsets(
                        WindowInsets.Type.systemBars()|WindowInsets.Type.displayCutout()).bottom);
            }
        });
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
            video.setImmersiveSession(immersive && !isInPictureInPictureMode());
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
        EditText v=new EditText(this);v.setHint(hint);v.setContentDescription(hint);v.setInputType(type);v.setSingleLine(true);v.setTextSize(17);v.setTextColor(ui.ink);v.setHintTextColor(ui.secondary);
        v.setPadding(dp(14),0,dp(14),0);v.setBackground(ui.fieldBackground());v.setImportantForAutofill(View.IMPORTANT_FOR_AUTOFILL_NO);return v;
    }
    private LinearLayout navigation(String title,Runnable back){
        LinearLayout bar=row();bar.setPadding(dp(12),0,dp(12),0);root.addView(bar,ui.size(-1,56));
        bar.addView(ui.iconButton("back",L10n.tr("返回"),this::navigateBack),ui.size(44,44));
        TextView label=text(title,17,true);label.setGravity(Gravity.CENTER);label.setSingleLine();label.setEllipsize(TextUtils.TruncateAt.END);bar.addView(label,new LinearLayout.LayoutParams(0,-1,1));
        bar.addView(new View(this),ui.size(44,44));backAction=back;return bar;
    }
    LinearLayout formPage(String name,String title,Runnable back){
        installRoot(name,false);navigation(title,back);ScrollView scroll=new ScrollView(this);scroll.setId(R.id.page_scroll);scroll.setFillViewport(true);root.addView(scroll,new LinearLayout.LayoutParams(-1,0,1));
        LinearLayout content=column();content.setPadding(dp(20),dp(16),dp(20),dp(28));scroll.addView(content);return content;
    }
    LinearLayout section(LinearLayout content,String title){
        return section(content,title,12);
    }
    private LinearLayout section(LinearLayout content,String title,int radius){
        return section(content,title,radius,null);
    }
    private LinearLayout section(LinearLayout content,String title,int radius,String help){
        if(!title.isEmpty()){
            TextView label=text(title,13,false);label.setTextColor(ui.secondary);label.setPadding(dp(16),dp(12),0,dp(8));
            if(help!=null)label.setTooltipText(help);
            content.addView(label);
        }
        LinearLayout card=column();ui.card(card,radius);content.addView(card);return card;
    }
    void footer(LinearLayout content,String title){TextView v=text(title,12,false);v.setTextColor(ui.secondary);v.setLineSpacing(dp(3),1);v.setPadding(dp(16),dp(8),dp(16),dp(16));content.addView(v);}
    LinearLayout link(LinearLayout parent,String title,String detail,Runnable action){
        LinearLayout item=linkRow(parent,title,detail);
        item.setOnClickListener(v->action.run());
        return item;
    }
    private LinearLayout linkRow(LinearLayout parent,String title,String detail){
        LinearLayout item=row();item.setPadding(dp(16),dp(14),dp(12),dp(14));item.setMinimumHeight(dp(48));
        item.addView(text(title,16,false),new LinearLayout.LayoutParams(0,-2,1));TextView value=text(detail,15,false);value.setTextColor(ui.secondary);item.addView(value);
        TextView chevron=text(" ›",23,false);chevron.setTextColor(ui.mutedIcon);item.addView(chevron);item.setContentDescription(title+(detail.isEmpty()?"":"，"+detail));item.setClickable(true);item.setFocusable(true);parent.addView(item);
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
    private void home(String message){
        backAction=null;updateHomeOrientation();installRoot("home",false);
        LinearLayout toolbar=row();toolbar.setPadding(dp(20),0,dp(20),0);root.addView(toolbar,ui.size(-1,56));
        signalBadge=text("",12,true);signalBadge.setGravity(Gravity.CENTER);signalBadge.setPadding(dp(11),0,dp(11),0);signalBadge.setSingleLine(true);
        signalBadge.setOnClickListener(v->{
            if(!preferences.getBoolean("networkConsent",false))consent(this::renderSignaling);
            else if(signalState==1)toast(L10n.tr("已连接 ")+serverKey());
            else {stopSignaling();ensureSignaling();}
        });renderSignaling();toolbar.addView(signalBadge,ui.size(-2,34));toolbar.addView(new View(this),new LinearLayout.LayoutParams(0,1,1));
        TextView testMapping = text("按键试用", 14, true);
        testMapping.setTextColor(ui.blue);
        testMapping.setGravity(Gravity.CENTER);
        testMapping.setPadding(dp(6),0,dp(6),0);
        testMapping.setOnClickListener(v -> startActivity(new Intent(this, MapPreview.class)));
        toolbar.addView(testMapping,ui.size(-2,44));
        FrameLayout announcementButton=(FrameLayout)ui.iconButton("envelope",L10n.tr("通知公告"),this::announcements);announcementButton.setClipChildren(false);toolbar.setClipChildren(false);toolbar.setClipToPadding(false);
        announcementBadge=text("",10,true);announcementBadge.setTextColor(Color.WHITE);announcementBadge.setGravity(Gravity.CENTER);announcementBadge.setMinWidth(dp(16));announcementBadge.setPadding(dp(4),0,dp(4),0);announcementBadge.setBackground(ui.background(DANGER_FILL,12));announcementBadge.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        FrameLayout.LayoutParams badgePosition=new FrameLayout.LayoutParams(-2,dp(16),Gravity.TOP|Gravity.END);badgePosition.topMargin=-dp(3);badgePosition.setMarginEnd(-dp(5));announcementButton.addView(announcementBadge,badgePosition);renderAnnouncements();
        toolbar.addView(announcementButton,ui.size(40,40));View spacer=new View(this);toolbar.addView(spacer,ui.size(12,1));
        FrameLayout settingsButton=(FrameLayout)ui.iconButton("settings",L10n.tr("设置"),this::settings);settingsButton.setClipChildren(false);settingsUpdateButton=settingsButton;
        TextView updateBadge=text("!",10,true);updateBadge.setTextColor(Color.WHITE);updateBadge.setGravity(Gravity.CENTER);updateBadge.setIncludeFontPadding(false);updateBadge.setBackground(ui.background(DANGER_FILL,8));updateBadge.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);settingsUpdateDot=updateBadge;
        FrameLayout.LayoutParams updatePosition=new FrameLayout.LayoutParams(dp(16),dp(16),Gravity.TOP|Gravity.END);updatePosition.topMargin=-dp(3);updatePosition.setMarginEnd(-dp(5));settingsButton.addView(settingsUpdateDot,updatePosition);
        toolbar.addView(settingsButton,ui.size(40,40));renderAppUpdates();
        HomeLayout layout=new HomeLayout(ui);root.addView(layout,new LinearLayout.LayoutParams(-1,0,1));LinearLayout content=layout.panels;
        LinearLayout connection=column();connection.setPadding(dp(18),dp(18),dp(18),dp(18));content.addView(ui.shadowCard(connection,20));
        LinearLayout connectionHeader = row();
        connectionHeader.addView(text(L10n.tr("远程桌面"), 20, true), new LinearLayout.LayoutParams(0, -2, 1));
        Switch viewOnly = new Switch(this);
        viewOnly.setText(L10n.tr("仅观看"));
        viewOnly.setTextSize(14);
        viewOnly.setTextColor(ui.secondary);
        viewOnly.setSwitchPadding(dp(6));
        viewOnly.setTrackTintList(new ColorStateList(
            new int[][] { {android.R.attr.state_checked}, {} },
            new int[] { ui.dark ? ui.primaryFill : 0xFF69696E, ui.dark ? ui.line : 0xFFD2D2D7 }));
        viewOnly.setThumbTintList(ColorStateList.valueOf(Color.WHITE));
        viewOnly.setChecked(connectViewOnly);
        viewOnly.setOnCheckedChangeListener((button, checked) -> connectViewOnly = checked);
        connectionHeader.addView(viewOnly, ui.size(-2, 48));
        connection.addView(connectionHeader, ui.size(-1, -2));
        ui.gap(connection, 12);
        LinearLayout entry=row();connection.addView(entry,ui.size(-1,54));
        remote=field(L10n.tr("设备 ID、IP 或域名"), InputType.TYPE_CLASS_TEXT
                | InputType.TYPE_TEXT_VARIATION_URI | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
        remote.setImeOptions(remote.getImeOptions() | android.view.inputmethod.EditorInfo.IME_FLAG_FORCE_ASCII);
        remote.setTextSize(20);remote.setTypeface(Typeface.create("sans-serif-medium",Typeface.NORMAL));
        if(!ui.dark)remote.setOnFocusChangeListener((view,focused)->{GradientDrawable shape=ui.background(ui.background,12);shape.setStroke(dp(focused?2:1),focused?ui.blue:ui.line);remote.setBackground(shape);});
        remote.setText(formatId(preferences.getString("lastRemote","")));
        entry.addView(remote,new LinearLayout.LayoutParams(0,-1,1));
        TextView connect=ui.primary(L10n.tr("连接"),()->promptConnection(id()));connect.setContentDescription(L10n.tr("连接"));LinearLayout.LayoutParams buttonParams=ui.size(96,54);buttonParams.leftMargin=dp(10);entry.addView(connect,buttonParams);
        Runnable update=()->{connect.setEnabled(!id().isEmpty());connect.setAlpha(id().isEmpty()?.45f:1);};update.run();
        remote.addTextChangedListener(new TextWatcher(){boolean editing;public void beforeTextChanged(CharSequence s,int start,int count,int after){}public void onTextChanged(CharSequence s,int start,int before,int count){update.run();}public void afterTextChanged(Editable value){if(editing)return;String formatted=formatId(value.toString());if(!formatted.equals(value.toString())){editing=true;int cursor=remote.getSelectionStart(),digits=value.subSequence(0,Math.max(0,cursor)).toString().replaceAll("[^0-9]","").length();remote.setText(formatted);remote.setSelection(Math.min(formatted.length(),digits+Math.max(0,digits-1)/3));editing=false;}}});
        int panelInset = dp(16);
        int scrollGutter = dp(8);
        LinearLayout recent = column();
        recent.setPadding(panelInset - scrollGutter, panelInset, panelInset - scrollGutter, panelInset);
        ui.card(recent,18);LinearLayout.LayoutParams p=new LinearLayout.LayoutParams(-1,0,1);p.topMargin=dp(20);content.addView(recent,p);
        JSONArray records=history.list(serverKey());recentPresence.watch(records,android.os.SystemClock.elapsedRealtime());LinearLayout heading=row();heading.addView(text(L10n.tr("最近连接"),20,true),new LinearLayout.LayoutParams(0,-2,1));
        if(!serverKey().equals(recentFilterServer)){recentFilter=null;recentFilterServer=serverKey();}
        if(records.length()>0){
            recentCount=text("",12,false);recentCount.setTextColor(ui.secondary);heading.addView(recentCount);
            recentFilterButton=text("",13,true);recentFilterButton.setTextColor(ui.blue);
            recentFilterButton.setSingleLine();recentFilterButton.setEllipsize(TextUtils.TruncateAt.END);
            recentFilterButton.setMaxWidth(dp(120));recentFilterButton.setPadding(dp(8),0,0,0);
            recentFilterButton.setGravity(Gravity.CENTER);recentFilterButton.setOnClickListener(v->showRecentFilter());
            heading.addView(recentFilterButton,ui.size(-2,44));
        }
        heading.setPadding(scrollGutter, 0, scrollGutter, 0);
        recent.addView(heading);
        if(records.length()==0){
            LinearLayout empty = column();
            empty.setPadding(scrollGutter, 0, scrollGutter, 0);
            empty.setGravity(Gravity.CENTER);recent.addView(empty,new LinearLayout.LayoutParams(-1,0,1));empty.addView(ui.icon("history",ui.mutedIcon),ui.size(34,34));ui.gap(empty,12);
            TextView emptyTitle=text(L10n.tr("还没有连接记录"),17,true);emptyTitle.setGravity(Gravity.CENTER);empty.addView(emptyTitle);ui.gap(empty,8);TextView hint=text(L10n.tr("成功连接后，这里会显示最近的远程设备。"),13,false);hint.setTextColor(ui.secondary);hint.setGravity(Gravity.CENTER);empty.addView(hint);
        }else{
            ui.gap(recent,14);
            ScrollView scroll = new ScrollView(this);
            scroll.setPadding(scrollGutter, 0, scrollGutter, 0);
            scroll.setScrollBarStyle(View.SCROLLBARS_OUTSIDE_OVERLAY);
            recent.addView(scroll, new LinearLayout.LayoutParams(-1, 0, 1));
            recentGrid = column();
            scroll.addView(recentGrid);
            recentGrid.addOnLayoutChangeListener((view,left,top,right,bottom,oldLeft,oldTop,oldRight,oldBottom)->{
                int width=right-left;if(width<=0)return;
                int columns=width<dp(300)?1:Math.max(2,Math.min(4,(width+dp(12))/dp(192)));
                if(columns!=recentColumns){recentColumns=columns;view.post(()->{if(view==recentGrid)renderRecentConnections();});}
            });renderRecentConnections();
        }
        if(!message.isEmpty())pendingConnectionMessage=message;
        showConnectionMessage();
    }
    private void showConnectionMessage(){
        if(pendingConnectionMessage.isEmpty()||!foreground||isFinishing()||isDestroyed())return;
        if(connectionDialog!=null)connectionDialog.dismiss();
        connectionDialog=new AlertDialog.Builder(this).setTitle(L10n.tr("连接提示")).setMessage(pendingConnectionMessage)
                .setNeutralButton(L10n.tr("复制最近故障信息"),(d,w)->copyDiagnostics(true)).setPositiveButton(L10n.tr("确定"),null).create();
        connectionDialog.setOnDismissListener(dialog->connectionDialog=null);
        pendingConnectionMessage="";connectionDialog.show();
    }
    private String id(){String value=remote.getText().toString().trim();return value.matches("[0-9 ]+")?value.replace(" ",""):value;}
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
        recentCount.setText(L10n.format("{0} 台设备",records.length()));
        recentFilterButton.setText(recentGroupLabel(recentFilter)+" ▾");
        recentFilterButton.setContentDescription(L10n.tr("分组")+" · "+recentGroupLabel(recentFilter));
        recentGrid.removeAllViews();previewCards.clear();
        if(records.length()==0){
            TextView empty=text(L10n.tr("该分组暂无近期连接"),14,false);
            empty.setGravity(Gravity.CENTER);empty.setTextColor(ui.secondary);recentGrid.addView(empty,ui.size(-1,72));
        }
        for(int i=0;i<records.length();i+=recentColumns){LinearLayout line=row();line.setGravity(Gravity.TOP);recentGrid.addView(line);for(int j=i;j<i+recentColumns;j++){View card=j<records.length()?recentCard(records.optJSONObject(j)):new View(this);LinearLayout.LayoutParams cell=new LinearLayout.LayoutParams(0,-2,1);if(j>i)cell.setMarginStart(dp(12));line.addView(card,cell);}ui.gap(recentGrid,12);}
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
    private View recentCard(JSONObject item){
        if(item==null)return new View(this);String id=item.optString("id"),platform=item.optString("platform");
        LinearLayout card=column();ui.card(card,14);FrameLayout preview=new FrameLayout(this){@Override protected void onMeasure(int w,int h){super.onMeasure(w,MeasureSpec.makeMeasureSpec(MeasureSpec.getSize(w)*9/16,MeasureSpec.EXACTLY));}};
        int color=platform.equals("windows")?0xFF316AB7:platform.equals("macos")?0xFF8057B9:platform.equals("linux")?0xFFAE642B:0xFF677587;preview.setBackgroundColor(color);
        TextView label=text(platform.equals("windows")?"Windows":platform.equals("macos")?"macOS":platform.equals("linux")?"Linux":L10n.tr("远程电脑"),19,true);label.setGravity(Gravity.CENTER);label.setTextColor(Color.WHITE);preview.addView(label,new FrameLayout.LayoutParams(-1,-1));card.addView(preview,ui.size(-1,80));
        ImageView image=new ImageView(this);image.setScaleType(ImageView.ScaleType.CENTER_CROP);image.setVisibility(View.GONE);image.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);preview.addView(image,new FrameLayout.LayoutParams(-1,-1));
        String server=serverKey();Runnable load=()->{if(!image.isAttachedToWindow())return;Object binding=new Object();image.setTag(binding);image.setImageDrawable(null);image.setVisibility(View.GONE);label.setVisibility(View.VISIBLE);
            previews.load(server,id,bitmap->{if(image.getTag()!=binding||!image.isAttachedToWindow()){if(bitmap!=null)bitmap.recycle();return;}if(bitmap!=null){image.setImageBitmap(bitmap);image.setVisibility(View.VISIBLE);label.setVisibility(View.GONE);}});};previewCards.add(load);image.addOnAttachStateChangeListener(new View.OnAttachStateChangeListener(){public void onViewAttachedToWindow(View view){load.run();}public void onViewDetachedFromWindow(View view){image.setTag(null);}});if(image.isAttachedToWindow())load.run();
        Runnable actions=()->showRecentActions(server,item);
        GradientDrawable capsule = ui.background(ui.background, 9);
        capsule.setStroke(Math.max(1, dp(0.75f)), ui.line);
        ImageButton more = new ImageButton(this);
        more.setImageResource(R.drawable.ic_more_horizontal);
        more.setScaleType(ImageView.ScaleType.CENTER);
        more.setBackground(new InsetDrawable(capsule, dp(9), dp(13.5f), dp(9), dp(13.5f)));
        more.setPadding(0, 0, 0, 0);
        more.setColorFilter(ui.ink);
        more.setContentDescription(L10n.tr("更多操作"));
        more.setOnClickListener(v -> actions.run());
        preview.addView(more, new FrameLayout.LayoutParams(dp(44), dp(44), Gravity.TOP | Gravity.END));
        String title=RecentConnections.displayName(item);
        LinearLayout caption=column();caption.setPadding(dp(9),dp(9),dp(9),dp(9));TextView name=text(title,12,true);name.setSingleLine();name.setEllipsize(TextUtils.TruncateAt.END);caption.addView(name);ui.gap(caption,4);
        Set<String> groups=RecentConnections.groups(item);
        if(!groups.isEmpty()){
            TextView groupNames=text(TextUtils.join(" · ",groups),10,false);groupNames.setTextColor(ui.secondary);
            groupNames.setSingleLine();groupNames.setEllipsize(TextUtils.TruncateAt.END);caption.addView(groupNames);
        }
        LinearLayout details=row();TextView detail=text(id.contains(":") ? id : "ID "+id,10,false);detail.setTypeface(Typeface.create("sans-serif",Typeface.NORMAL));detail.setTextColor(ui.secondary);detail.setSingleLine();detail.setEllipsize(TextUtils.TruncateAt.END);details.addView(detail,new LinearLayout.LayoutParams(0,-2,1));
        boolean hasPassword = RecentConnections.canUseSavedPassword(item);
        if(hasPassword){View key=ui.icon("key",ui.secondary);key.setContentDescription(L10n.tr("已保存密码"));LinearLayout.LayoutParams keySize=ui.size(10,10);keySize.leftMargin=dp(4);details.addView(key,keySize);}
        boolean online=recentPresence.isOnline(id,android.os.SystemClock.elapsedRealtime());String availability=id.contains(":")?"IP":online?L10n.tr("在线"):L10n.tr("离线");TextView presence=text(availability,10,true);presence.setSingleLine();presence.setTextColor(online?ui.green:ui.secondary);LinearLayout.LayoutParams presenceSize=ui.size(-2,-2);presenceSize.leftMargin=dp(5);details.addView(presence,presenceSize);caption.addView(details);card.addView(caption);
        card.setContentDescription(L10n.tr("连接 ")+title+"，ID "+id+(hasPassword?L10n.tr("，已保存密码"):"")+"，"+availability);card.setClickable(true);card.setFocusable(true);card.setOnClickListener(v->promptConnection(id));
        card.setOnLongClickListener(v->{actions.run();return true;});return card;
    }
    private void showRecentActions(String server, JSONObject item) {
        String id = item.optString("id");
        List<String> actions = new ArrayList<>(Arrays.asList("仅观看", "修改名称", "修改分组", "修改连接密码"));
        if (SHOW_WAKE_ON_LAN) actions.add(1, "远程开机");
        if (RecentConnections.supportsWindowsUnlock(item)) actions.add("修改锁屏密码");
        actions.add("删除记录");
        String[] labels = actions.stream().map(L10n::tr).toArray(String[]::new);
        new AlertDialog.Builder(this).setTitle(RecentConnections.displayName(item)).setItems(labels, (dialog, index) -> {
            switch (actions.get(index)) {
                case "仅观看": promptConnection(id, true); break;
                case "远程开机": showWake(server, id); break;
                case "修改名称": editRecentDevice(server, item, false); break;
                case "修改分组": editRecentDevice(server, item, true); break;
                case "修改连接密码": editRecentPassword(server, item, false); break;
                case "修改锁屏密码": editRecentPassword(server, item, true); break;
                case "删除记录": history.delete(server, id); home(""); break;
            }
        }).show();
    }
    private AlertDialog wakeDialog;
    private JSONObject wakeOffer;

    private void showWake(String server, String id) {
        if (!hasNetworkConsent()) { consent(() -> showWake(server, id)); return; }
        if (!foreground || !server.equals(serverKey())) return;
        JSONObject item = history.find(server, id);
        if (item == null) return;
        if (!id.contains(":")) ensureSignaling();
        LinearLayout fields = column();
        fields.setPadding(dp(22), dp(12), dp(22), dp(4));
        fields.addView(text(RecentConnections.displayName(item) + " · " + id, 14, true));
        EditText mac = field("MAC", InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
        EditText ip = field("IPv4", InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
        EditText proxy = field("ID", InputType.TYPE_CLASS_NUMBER);
        mac.setText(item.optString("wakeMac"));
        ip.setText(item.optString("wakeIp"));
        proxy.setText(item.optString("wakeProxy"));
        ui.gap(fields, 12);
        fields.addView(mac, ui.size(-1, 48));
        ui.gap(fields, 8);
        fields.addView(ip, ui.size(-1, 48));
        if (!id.contains(":")) {
            ui.gap(fields, 12);
            fields.addView(text(L10n.tr("唤醒代理 ID（留空则本地发送）"), 13, false));
            fields.addView(proxy, ui.size(-1, 48));
        }
        TextView status = text("", 14, false);
        fields.addView(status);
        ScrollView scroll = new ScrollView(this);
        scroll.addView(fields);
        AlertDialog dialog = new AlertDialog.Builder(this).setTitle(L10n.tr("远程开机"))
                .setView(scroll).setNegativeButton(L10n.tr("取消"), null)
                .setNeutralButton(L10n.tr("保存"), null)
                .setPositiveButton(L10n.tr("远程开机"), null).create();
        wakeDialog = dialog;
        dialog.setOnDismissListener(d -> { if (wakeDialog == dialog) wakeDialog = null; });
        dialog.show();
        class Request {
            long wakeToken;
            void busy(boolean value) {
                for (View input : new View[]{mac, ip, proxy, dialog.getButton(AlertDialog.BUTTON_POSITIVE),
                        dialog.getButton(AlertDialog.BUTTON_NEUTRAL)}) input.setEnabled(!value);
            }
            void run(String action) {
                if (wakeDialog != dialog || !dialog.isShowing()) return;
                if (!foreground || !hasNetworkConsent() || !server.equals(serverKey())) { dialog.dismiss(); return; }
                if (!action.equals("poll")) wakeToken = android.os.SystemClock.elapsedRealtimeNanos();
                busy(true);
                JSONObject command = new JSONObject();
                try {
                    command.put("action", action).put("id", id).put("token", wakeToken)
                            .put("mac", mac.getText().toString().trim()).put("ip", ip.getText().toString().trim())
                            .put("proxy", proxy.getText().toString().trim())
                            .put("online", recentPresence.isOnline(id, android.os.SystemClock.elapsedRealtime()));
                } catch (org.json.JSONException ignored) { busy(false); return; }
                NativeSession.wake(signaling, mainHandler, command, result -> {
                    if (wakeDialog != dialog || !dialog.isShowing() || !foreground || !server.equals(serverKey())) return;
                    if (result.optLong("token", -1) != wakeToken) { dialog.dismiss(); return; }
                    if (result.optBoolean("saved")) {
                        history.wakeProfile(server, id, result, false);
                        if (action.equals("save")) { dialog.dismiss(); renderRecentConnections(); return; }
                        if (result.optBoolean("busy")) recentPresence.refreshAfterWake(id, android.os.SystemClock.elapsedRealtime());
                    }
                    status.setText(L10n.tr(result.optString("status")));
                    if (result.optBoolean("busy")) mainHandler.postDelayed(() -> run("poll"), 1000);
                    else busy(false);
                });
            }
        }
        Request request = new Request();
        dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener(v -> request.run("start"));
        dialog.getButton(AlertDialog.BUTTON_NEUTRAL).setOnClickListener(v -> request.run("save"));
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
        if (target.isEmpty()) { remote.setError(L10n.tr("请输入设备 ID、IP 或域名")); remote.requestFocus(); return; }
        if (!target.equals(id())) remote.setText(formatId(target));
        if(!preferences.getBoolean("networkConsent",false)){consent(()->connectOrPrompt(target, viewOnly));return;}connectOrPrompt(target, viewOnly);
    }
    private void connectOrPrompt(String id, boolean viewOnly){
        String server = serverKey();
        JSONObject item = history.find(server, id);
        expectedHostKey = RecentConnections.fingerprint(item);
        String stored;
        try{stored=history.password(server,item);}catch(Exception error){passwordSheet(id,L10n.tr("已保存密码无法读取，请重新输入"),true,viewOnly);return;}
        if(!stored.isEmpty()){rememberPassword=true;begin(id,stored,true,viewOnly);return;}
        boolean remember = item != null && item.optBoolean("remember");
        String error = RecentConnections.canUseSavedPassword(item) ? L10n.tr("已保存的密码未能保留，请重新输入一次") : "";
        passwordSheet(id, error, remember, viewOnly);
    }
    private void consent(Runnable accepted){
        if(privacyDialog!=null&&privacyDialog.isShowing())return;
        Dialog dialog=new PrivacyConsentDialog(this,ui,()->{
            preferences.edit().putBoolean("networkConsent",true).apply();appUpdates.setEnabled(foreground);renderSignaling();ensureSignaling();accepted.run();
        });
        privacyDialog=dialog;dialog.setOnDismissListener(d->{if(privacyDialog==dialog)privacyDialog=null;});dialog.show();
    }
    private void passwordSheet(String id,String error,boolean rememberDefault,boolean viewOnly){
        Dialog dialog=new Dialog(this);passwordDialog=dialog;LinearLayout sheet=column();sheet.setPadding(dp(22),dp(10),dp(22),dp(22));sheet.setBackground(ui.background(ui.background,24));
        View handle=new View(this);handle.setBackground(ui.background(ui.mutedIcon,3));LinearLayout.LayoutParams hp=ui.size(36,5);hp.gravity=Gravity.CENTER;sheet.addView(handle,hp);ui.gap(sheet,20);
        LinearLayout header=row(),titles=column();titles.addView(text(L10n.tr("连接远程桌面"),22,true));ui.gap(titles,5);TextView subtitle=text(id.contains(":") ? id : L10n.format("对端 ID  {0}",id),15,false);subtitle.setTextColor(ui.secondary);titles.addView(subtitle);header.addView(titles,new LinearLayout.LayoutParams(0,-2,1));header.addView(ui.iconButton("close",L10n.tr("关闭"),dialog::dismiss),ui.size(36,36));sheet.addView(header);ui.gap(sheet,18);
        if(!error.isEmpty()&&!id.contains(":"))sheet.addView(ui.action(L10n.tr("复制最近故障信息"),ui.blue,()->copyDiagnostics(true)));
        LinearLayout passwordRow=row();ui.card(passwordRow,10);EditText password=field(L10n.tr(id.contains(":") ? "IP 直连密码" : "访问密码"),InputType.TYPE_CLASS_TEXT|InputType.TYPE_TEXT_VARIATION_PASSWORD);password.setBackgroundColor(Color.TRANSPARENT);passwordRow.addView(password,new LinearLayout.LayoutParams(0,dp(50),1));
        View eye=ui.iconButton("eye",L10n.tr("显示密码"),()->{boolean hidden=password.getTransformationMethod()!=null;password.setTransformationMethod(hidden?null:PasswordTransformationMethod.getInstance());password.setSelection(password.length());});passwordRow.addView(eye,ui.size(44,44));sheet.addView(passwordRow);ui.gap(sheet,18);
        LinearLayout save=row(),saveText=column();saveText.addView(text(L10n.tr("保存密码"),15,true));ui.gap(saveText,3);TextView security=text(L10n.tr("密码将加密保存在本机 Android Keystore 中"),11,false);security.setTextColor(ui.secondary);saveText.addView(security);save.addView(saveText,new LinearLayout.LayoutParams(0,-2,1));Switch remember=new Switch(this);remember.setContentDescription(L10n.tr("保存密码"));save.addView(remember);sheet.addView(save);
        remember.setChecked(rememberDefault);
        ui.gap(sheet,18);TextView connect=ui.primary(L10n.tr("连接"),()->{
            if (!dialog.isShowing() || session != null) return;
            String secret=password.getText().toString();if(secret.isEmpty()||secret.length()>128||secret.contains("@")||(id.contains(":")&&!secret.matches("[a-zA-Z0-9]{6}"))){password.setError(L10n.tr("请输入有效访问密码"));return;}
            rememberPassword=remember.isChecked();password.setText("");dialog.dismiss();begin(id,secret,false,viewOnly);
        });connect.setContentDescription(L10n.tr("确认连接"));sheet.addView(connect,ui.size(-1,48));
        ScrollView scroll=new ScrollView(this);scroll.addView(sheet);
        // This floating dialog uses window-managed IME resizing on all supported APIs.
        @SuppressWarnings("deprecation") int resizeMode=WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE;
        dialog.setContentView(scroll);Window window=dialog.getWindow();if(window!=null){window.setBackgroundDrawableResource(android.R.color.transparent);window.setSoftInputMode(resizeMode);window.setDimAmount(.22f);}dialog.show();sizePasswordDialog();password.requestFocus();if(!error.isEmpty())password.setError(error);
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
        wakeOffer=null;
        connectedRemote=id;pendingPassword=rememberPassword?secret:"";ready=false;selectedDisplay=0;hostPlatform="";keyboardProfile="";mappedKeys.clear();mappedShortcuts.clear();remoteClipboard="";displays=new JSONArray();preferences.edit().putString("lastRemote",id).apply();
        if (!id.contains(":")) {
            ensureSignaling();
            if(signaling==null){pendingPassword="";toast(L10n.tr("请先完成联网授权"));return;}
        }
        session=new NativeSession(this,host,port,id,secret,this);
        session.setMuted(sessionDefaults.getBoolean(MUTED, false));
        session.loadDisplayResolutions(displayResolutions);
        session.setViewOnly(viewOnly);
        session.windowsUnlockEnabled = rememberPassword;
        session.setUnlockForeground(foreground && resumed);
        session.expectedKey=expectedHostKey;session.savedCredential=saved;
        showProgress();
        session.start();
        if(signalState==1)session.connectAs(localIdentity);
    }
    private void showProgress(){
        Dialog dialog=new Dialog(this);progressDialog=dialog;LinearLayout card=column();ui.card(card,24);card.setGravity(Gravity.CENTER_HORIZONTAL);LinearLayout body=column();body.setGravity(Gravity.CENTER);body.setPadding(dp(26),dp(24),dp(26),dp(20));
        ProgressBar spinner=new ProgressBar(this);spinner.setIndeterminateTintList(ColorStateList.valueOf(ui.blue));body.addView(spinner,ui.size(34,34));ui.gap(body,14);TextView title=text(L10n.tr("正在连接"),20,true);title.setGravity(Gravity.CENTER);body.addView(title);ui.gap(body,6);status=text(L10n.tr(connectedRemote.contains(":") ? "正在建立安全连接…" : "正在连接信令服务器…"),14,false);status.setGravity(Gravity.CENTER);status.setTextColor(ui.secondary);status.setMinHeight(dp(36));body.addView(status);card.addView(body,ui.size(-1,-2));ui.divider(card);card.addView(ui.action(L10n.tr("取消连接"),ui.red,()->end("")),ui.size(-1,46));
        dialog.setContentView(card);dialog.setCanceledOnTouchOutside(false);dialog.setOnCancelListener(d->end(""));Window w=dialog.getWindow();if(w!=null){w.setBackgroundDrawableResource(android.R.color.transparent);w.setDimAmount(.08f);}dialog.show();if(w!=null)w.setLayout(dp(292),-2);
    }
    private void applySessionOrientation() {
        RemoteOrientation.apply(this, sessionDefaults, preferences, !isTablet() && !isInMultiWindowMode());
    }

    private void sessionScreen(){
        installRoot("session",true);
        applySessionOrientation();
        video=new RemoteVideoView(this,session);
        cursorChanged(session.cursorShape, session.cursorBitmap, true);
        video.setImmersiveSession(!isInMultiWindowMode() && !isInPictureInPictureMode());
        video.setAutoCaptureDesktopMouse(sessionDefaults.getBoolean(AUTO_CAPTURE_MOUSE, false));
        video.setRelative(sessionDefaults.getBoolean("relativeMouse",true));
        VirtualMousePreference virtualMousePreference = new VirtualMousePreference(sessionDefaults);
        video.setMouseBarMode(virtualMousePreference.mode());
        video.setInvertWheel(sessionDefaults.getBoolean(VirtualMousePreference.INVERT_WHEEL_KEY, false));
        video.setFixedPicture(sessionDefaults.getBoolean(FIXED_PICTURE, false));
        // Video, cursor and touch input share the same session coordinates.
        safeArea.addView(video,0,new FrameLayout.LayoutParams(-1,-1));
        controls=new SessionControls(this,ui,video::setKeyboardInset,new SessionControls.Actions(){
            public void disconnect(){confirmDisconnect();}public void display(){selectDisplay();}
            public void cycleDisplay(int direction){cycleRemoteDisplay(direction);}
            public void clipboard(){MainActivity.this.clipboard();}
            public void sendFile(){chooseFile();}public void saveFile(java.io.File file){saveReceivedFile(file);}public void secureAttention(){MainActivity.this.secureAttention();}
            public boolean layoutTextEnabled(){
                return useLayoutText() && !session.prefersImeKeys() && !physicalKeyboard.hasShortcutModifier();
            }
            public void releasePhysicalKeys(){ releaseKeys(); }
            public void keyboardMapping() {
                new KeyboardMappingDialog(MainActivity.this, preferences, mappingKey(false), mappingKey(true),
                        "macos".equals(hostPlatform), controls.swapMacCtrlCmd(), MainActivity.this::loadKeyboardMapping).show();
            }
            public boolean preImeKey(KeyEvent event){ return forwardRemoteKey(event, true); }
            public void toggleMicrophone(){MainActivity.this.toggleMicrophone();}
            public void togglePrivacy(){if(ready&&session!=null)session.togglePrivacy();}
            public void key(int code){sendKeyChord(code);}
            public boolean textEdit(int count,String value){return sendTextEdit(count,value);}
            public void chord(int code,int[] modifiers){sendKeyChord(code,modifiers);}public void shortcut(int code){MainActivity.this.shortcut(code);}public void text(String value){sendText(value);}
            public void mute() {
                if (session == null) return;
                session.setMuted(!session.isMuted());
                sessionDefaults.edit().putBoolean(MUTED, session.isMuted()).apply();
                controls.setMuted(session.isMuted());
            }
            public void mouse(){boolean relative=!sessionDefaults.getBoolean("relativeMouse",true);sessionDefaults.edit().putBoolean("relativeMouse",relative).apply();video.setRelative(relative);controls.setRelative(relative);}
            public void virtualMouse(){controls.setVirtualMouseVisible(virtualMousePreference.toggle());}
            public boolean autoRotate() { return RemoteOrientation.enabled(sessionDefaults, preferences); }
            public void setAutoRotate(boolean enabled) {
                RemoteOrientation.setEnabled(MainActivity.this, sessionDefaults, enabled);
                applySessionOrientation();
            }
            public void followScreen(boolean enabled) { updateDisplayResolution(enabled, null); }
            public void displayResolution(RemoteDisplayResolutions.Mode mode) { updateDisplayResolution(false, mode); }
            public void displayScale(int percent) {
                if (!ready || session == null || session.isViewOnly() || !hasNetworkConsent()
                        || !session.privacyScreen.isUserDesktop() || session.privacyScreen.unlockNotice) return;
                sendDisplayResolution(displayResolutions.beginScale(selectedDisplay, percent, false));
            }
            public void viewOnlyChanged(boolean viewOnly) {
                updateClipboardFocus();
                if (!viewOnly) scheduleDisplayFollow();
            }
            public void videoSettings(int field, int value) {
                if (field < 0 || field > 2) return;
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
        });controls.setHostPlatform(hostPlatform);controls.setRelative(sessionDefaults.getBoolean("relativeMouse",true));controls.setMuted(session.isMuted());controls.videoSettings(videoSettings);controls.displayResolutions(displayResolutions,selectedDisplay);root.addView(controls,new LinearLayout.LayoutParams(-1,-1));getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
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
            scheduleDisplayFollow();
        });
        pictureInPicture.connected();updatePictureInPicture();
        updateClipboardFocus();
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

    private void showProfileSelector(LinearLayout content, JSONObject device) {
        JSONArray recent = history.list(serverKey());
        if (recent.length() == 0) return;
        LinearLayout section = section(content, L10n.tr("会话设置"));
        String global = L10n.tr("全局默认设置");
        String label = device == null ? global : RecentConnections.displayName(device);
        section.addView(ui.action(label, ui.blue, () -> {
            List<String> labels = new ArrayList<>();
            List<JSONObject> devices = new ArrayList<>();
            labels.add(global);
            devices.add(null);
            for (int index = 0; index < recent.length(); index++) {
                JSONObject item = recent.optJSONObject(index);
                if (item == null || item.optString("id").isEmpty()) continue;
                String id = item.optString("id"), name = RecentConnections.displayName(item);
                labels.add(name.equals(id) ? id : name + " · " + id);
                devices.add(item);
            }
            new AlertDialog.Builder(this).setTitle(L10n.tr("会话设置"))
                    .setItems(labels.toArray(new String[0]), (dialog, index) -> {
                        if (index == 0) settings(); else deviceSettings(devices.get(index));
                    }).show();
        }));
    }

    private void deviceSettings(JSONObject device) {
        LinearLayout content = formPage("device-settings", L10n.tr("会话设置"), this::settings);
        showProfileSelector(content, device);
        settingsDeviceId = device.optString("id");
        SharedPreferences profile = history.deviceProfile(serverKey(), settingsDeviceId);
        Switch custom = new Switch(this);
        custom.setText(L10n.tr("使用设备专属设置"));
        custom.setChecked(profile.getBoolean("enabled", false));
        section(content, "").addView(custom);
        if (custom.isChecked()) sessionSettings(content, profile);
        custom.setOnCheckedChangeListener((button, enabled) -> {
            SharedPreferences.Editor edit = profile.edit().clear();
            if (enabled) {
                edit.putBoolean("enabled", true);
                RemoteOrientation.copyDefaults(preferences, edit);
                SessionControls.copyOrbPlacement(preferences, edit);
                for (String key : new String[]{"relativeMouse", VirtualMousePreference.KEY, VirtualMousePreference.FIXED_POINTER_KEY,
                        VirtualMousePreference.GAME_KEY, VirtualMousePreference.FOLLOW_POINTER_KEY, VirtualMousePreference.INVERT_WHEEL_KEY,
                        AUTO_CAPTURE_MOUSE, SessionControls.SWAP_MAC_CTRL_CMD_KEY, SessionControls.AUTO_KEYBOARD,
                        "gameMode", "nativeTouch", FIXED_PICTURE, MUTED, CLIPBOARD_SYNC}) {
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

    private Switch addModeSwitch(LinearLayout section, String label, boolean checked) {
        Switch toggle = new Switch(this);
        toggle.setText(label);
        toggle.setChecked(checked);
        toggle.setMinHeight(dp(44));
        section.addView(toggle, ui.size(-1, -2));
        return toggle;
    }

    private void addModeSwitch(LinearLayout section, String label, SharedPreferences defaults, String key, boolean defaultValue) {
        addModeSwitch(section, label, defaults.getBoolean(key, defaultValue))
                .setOnCheckedChangeListener((button, checked) -> defaults.edit().putBoolean(key, checked).apply());
    }

    private void sessionSettings(LinearLayout content, SharedPreferences defaults) {
        VirtualMousePreference virtualMousePreference = new VirtualMousePreference(defaults);
        LinearLayout mouse=section(content,L10n.tr("鼠标控制"),MobileUi.SETTINGS_CARD_RADIUS);mouse.setPadding(dp(12),dp(12),dp(12),dp(12));boolean relative=defaults.getBoolean("relativeMouse",true);
        mouse.addView(text(L10n.tr("控制模式"),14,false));
        ui.gap(mouse,5);
        mouse.addView(segments(new String[]{L10n.tr("相对位置"),L10n.tr("绝对位置")},relative?0:1,true,index->defaults.edit().putBoolean("relativeMouse",index==0).apply()));
        mouse.addView(text(L10n.tr("单指轻点左击，滑动移动光标，长按后拖动。双指轻点右击，滑动滚动，捏合缩放。放大后三指平移画面。"), 12, false));
        ui.gap(mouse,12);
        mouse.addView(text(L10n.tr("虚拟鼠标"),14,false));
        ui.gap(mouse,5);
        mouse.addView(segments(new String[]{L10n.tr("显示"),L10n.tr("隐藏")},virtualMousePreference.visible()?0:1,true,
                index->virtualMousePreference.setVisible(index==0)));
        Mode mode = virtualMousePreference.mode();
        Switch pin = addModeSwitch(mouse, L10n.tr("固定虚拟鼠标指针"), mode == Mode.PINNED);
        Switch follow = addModeSwitch(mouse, L10n.tr("虚拟鼠标按键跟随指针"), mode == Mode.FOLLOW);
        CompoundButton.OnCheckedChangeListener changeMode = (button, checked) -> {
            Switch other = button == pin ? follow : pin;
            if (!checked && other.isChecked()) return;
            if (checked) other.setChecked(false);
            virtualMousePreference.setMode(!checked ? Mode.MANUAL : button == pin ? Mode.PINNED : Mode.FOLLOW);
        };
        pin.setOnCheckedChangeListener(changeMode);
        follow.setOnCheckedChangeListener(changeMode);
        addModeSwitch(mouse, L10n.tr("翻转滚轮方向"), defaults, VirtualMousePreference.INVERT_WHEEL_KEY, false);
        addModeSwitch(mouse, L10n.tr("游戏模式"), defaults, "gameMode", false);
        addModeSwitch(mouse, L10n.tr("原生触控"), defaults, "nativeTouch", false);
        addModeSwitch(mouse, L10n.tr("全屏时自动捕获外接鼠标"), defaults, AUTO_CAPTURE_MOUSE, false);
        mouse.addView(text(L10n.tr("捕获后更容易点击桌面边缘，但鼠标速度可能改变。按 Ctrl+Alt+Enter 可切换捕获。"), 12, false));
        LinearLayout keyboard = section(content, L10n.tr("键盘"), MobileUi.SETTINGS_CARD_RADIUS);
        keyboard.setPadding(dp(12), dp(12), dp(12), dp(12));
        addModeSwitch(keyboard, L10n.tr("点击输入框自动弹出键盘"), defaults, SessionControls.AUTO_KEYBOARD, false);
        LinearLayout clipboard = section(content, L10n.tr("剪贴板"), MobileUi.SETTINGS_CARD_RADIUS);
        clipboard.setPadding(dp(12), dp(12), dp(12), dp(12));
        Switch sync = clipboardSwitch(clipboard, defaults.getBoolean(CLIPBOARD_SYNC, true));
        sync.setOnCheckedChangeListener((button, checked) -> defaults.edit().putBoolean(CLIPBOARD_SYNC, checked).apply());
        LinearLayout panning = section(content, L10n.tr("光标贴边时画面行为"), MobileUi.SETTINGS_CARD_RADIUS,
                L10n.tr("放大后可用三指拖动画面。"));
        panning.setPadding(dp(12), dp(12), dp(12), dp(12));
        SegmentedControl edgeMode = segments(new String[]{L10n.tr("自动平移"), L10n.tr("保持原位")},
                defaults.getBoolean(FIXED_PICTURE, false) ? 1 : 0, true,
                index -> defaults.edit().putBoolean(FIXED_PICTURE, index == 1).apply());
        edgeMode.enableSliding();
        panning.addView(edgeMode);
        LinearLayout picture = section(content, L10n.tr("画面偏好"), MobileUi.SETTINGS_CARD_RADIUS);
        picture.setPadding(dp(12), dp(12), dp(12), dp(12));
        RemoteVideoSettings videoDefaults = loadVideoDefaults(defaults);
        picture.addView(text(L10n.tr("偏好模式"), 14, false));
        picture.addView(segments(RemoteVideoSettings.preferences(), videoDefaults.selection.preference, true,
                index -> defaults.edit().putInt("videoPreference", index).apply()));
        ui.gap(picture, 12);
        picture.addView(text(L10n.tr("画面质量"), 14, false));
        String[] qualities = {L10n.tr("低"), L10n.tr("中"), L10n.tr("高")};
        int recommended = videoDefaults.recommendedQuality;
        qualities[recommended] = L10n.format("{0}（推荐）", qualities[recommended]);
        SegmentedControl qualityPicker = segments(qualities, videoDefaults.selection.quality, true,
                index -> defaults.edit().putInt(RemoteVideoSettings.DEFAULT_QUALITY, index).apply());
        TextView recommendedChoice = (TextView) qualityPicker.getChildAt(recommended);
        recommendedChoice.setSingleLine(false);
        recommendedChoice.setMaxLines(2);
        picture.addView(qualityPicker);
        ui.gap(picture, 12);
        picture.addView(text(L10n.tr("画面采集帧率"), 14, false));
        List<Integer> rates = Arrays.asList(30, 60, 120, 144);
        picture.addView(segments(new String[]{"30 fps", "60 fps", "120 fps", "144 fps"},
                rates.indexOf(videoDefaults.selection.frameRate), true,
                index -> defaults.edit().putInt(RemoteVideoSettings.DEFAULT_FRAME_RATE, rates.get(index)).apply()));
        ui.gap(content, 28);
        LinearLayout direction = section(content, L10n.tr("屏幕方向"), MobileUi.SETTINGS_CARD_RADIUS);
        Switch autoRotate = new Switch(this);
        autoRotate.setText(L10n.tr("自动旋转屏幕"));
        autoRotate.setPadding(dp(16), dp(8), dp(16), dp(8));
        autoRotate.setTooltipText(L10n.tr("手机全屏会话中，开启后画面随手机旋转，不受系统方向锁定影响。关闭后锁定当前方向。"));
        autoRotate.setChecked(RemoteOrientation.enabled(defaults, preferences));
        autoRotate.setOnCheckedChangeListener((button, checked) ->
                RemoteOrientation.setEnabled(this, defaults, checked));
        direction.addView(autoRotate, ui.size(-1, 48));
        ui.gap(content, 28);
    }

    private void settings(){ settings(false); }
    private void settings(boolean serverExpanded){
        LinearLayout content=formPage("settings",L10n.tr("设置"),()->home(""));
        LinearLayout appearance=section(content,L10n.tr("主题模式"),MobileUi.SETTINGS_CARD_RADIUS);
        appearance.setPadding(dp(12),dp(8),dp(12),dp(8));
        appearance.addView(segments(ThemeMode.labels(),themeMode.ordinal(),true,index->{
            themeMode=ThemeMode.CHOICES[index];
            ThemeMode.save(preferences,themeMode);
            ThemeMode.applyToSystem(this,themeMode);
            if(themeChanged())recreateForTheme();
        }));
        ui.gap(content,12);
        showProfileSelector(content, null);
        sessionSettings(content, preferences);
        LinearLayout background = section(content, "", MobileUi.SETTINGS_CARD_RADIUS);
        if (Build.VERSION.SDK_INT >= 30) {
            preferenceSwitch(background, L10n.tr("使用摄像头挖孔区域"), EDGE_VIDEO, false, checked -> {});
            ui.divider(background);
        }
        preferenceSwitch(background, L10n.tr("切换应用时进入画中画"), AUTO_PICTURE_IN_PICTURE, true,
                checked -> updatePictureInPicture());
        ui.gap(content, 28);
        LinearLayout hardwareKeys = section(content, L10n.tr("实体按键替代"), MobileUi.SETTINGS_CARD_RADIUS);
        preferenceSwitch(hardwareKeys, L10n.tr("Alt+Caps Lock → 远端 Alt+Tab"), ALT_CAPS_AS_ALT_TAB, false, physicalKeyboard::setAltCapsAsAltTab);
        ui.divider(hardwareKeys);
        preferenceSwitch(hardwareKeys, L10n.tr("鼠标返回键 → 远端右键"), MOUSE_BACK_AS_RIGHT_CLICK, false,
                checked -> mouseBackAsRightClick = checked);
        footer(content, L10n.tr("仅在前台远控时替代应用收到的实体按键，不拦截系统保留键。本机 Caps Lock 状态仍可能改变。"));
        ui.gap(content, 12);
        LinearLayout relay = section(content, "", MobileUi.SETTINGS_CARD_RADIUS);
        preferenceSwitch(relay, L10n.tr("强制中继连接"), NativeSession.FORCE_RELAY_PREFERENCE, false, checked -> {});
        ui.gap(content, 12);
        serverSettings(content, serverExpanded);
        identitySummary=text("",12,false);identitySummary.setTextColor(ui.secondary);identitySummary.setGravity(Gravity.CENTER);identitySummary.setPadding(dp(16),dp(12),dp(16),0);identitySummary.setTextIsSelectable(true);content.addView(identitySummary);renderSignaling();
        TextView accessHint = text(L10n.tr("本设备仅作为控制端使用，无访问密码"), 12, false);
        accessHint.setTextColor(ui.secondary);
        accessHint.setGravity(Gravity.CENTER);
        accessHint.setPadding(dp(16), dp(4), dp(16), dp(16));
        content.addView(accessHint);
        LinearLayout trust=section(content,L10n.tr("本机配对信息"),MobileUi.SETTINGS_CARD_RADIUS);
        link(trust,L10n.tr("查看指纹"),"",this::showPairingInfo);ui.gap(content,28);
        LinearLayout privacy=section(content,L10n.tr("隐私"),MobileUi.SETTINGS_CARD_RADIUS);link(privacy,L10n.tr("隐私与授权"),preferences.getBoolean("networkConsent",false)?L10n.tr("已授权"):L10n.tr("未授权"),this::privacyPage);ui.divider(privacy);
        LinearLayout preview=row();preview.setPadding(dp(16),dp(10),dp(16),dp(10));preview.addView(text(L10n.tr("保存远程画面预览"),16,false),new LinearLayout.LayoutParams(0,-2,1));previewSwitch=new Switch(this);previewSwitch.setContentDescription(L10n.tr("保存远程画面预览"));preview.addView(previewSwitch);privacy.addView(preview);
        previewSwitch.setOnCheckedChangeListener((button,checked)->{if(updatingPreviewSwitch)return;if(checked){renderPreviews();confirmPreviewSaving();}else previews.setEnabled(false);});
        ui.divider(privacy);clearPreviewsButton=ui.action(L10n.tr("清除预览图"),ui.red,this::confirmClearPreviews);clearPreviewsButton.setGravity(Gravity.START|Gravity.CENTER_VERTICAL);clearPreviewsButton.setTypeface(Typeface.DEFAULT);clearPreviewsButton.setPadding(dp(16),0,dp(16),0);privacy.addView(clearPreviewsButton,ui.size(-1,48));
        previewCleanupError=text("",12,false);previewCleanupError.setTextColor(ui.red);previewCleanupError.setPadding(dp(16),dp(8),dp(16),dp(12));privacy.addView(previewCleanupError);renderPreviews();
        ui.gap(content,28);LinearLayout about=section(content,"",MobileUi.SETTINGS_CARD_RADIUS);LinearLayout aboutLink=link(about,L10n.tr("关于"),L10n.tr("新版本"),this::about);aboutUpdateRow=aboutLink;
        aboutUpdateLabel=(TextView)aboutLink.getChildAt(1);aboutUpdateLabel.setPadding(0,0,dp(8),0);
        aboutUpdateDot=updateDot();LinearLayout.LayoutParams dotPosition=new LinearLayout.LayoutParams(dp(8),dp(8));dotPosition.setMarginEnd(dp(8));aboutLink.addView(aboutUpdateDot,2,dotPosition);renderAppUpdates();
    }
    private EditText serverField(LinearLayout parent, int id, String title, String hint, int inputType) {
        TextView label = text(title, 14, false);
        parent.addView(label);
        ui.gap(parent, 6);
        EditText input = field(hint, inputType);
        input.setId(id);
        label.setLabelFor(input.getId());
        input.setContentDescription(title);
        input.setPaddingRelative(dp(14), dp(8), dp(14), dp(8));
        input.setMinHeight(dp(48));
        parent.addView(input, ui.size(-1, -2));
        return input;
    }

    private void serverSettings(LinearLayout content, boolean expanded) {
        boolean custom = !host.equals("api.crossdesk.cn") || port != 9099;
        LinearLayout card = section(content, "", MobileUi.SETTINGS_CARD_RADIUS);
        String title = L10n.tr("服务器");
        LinearLayout header = linkRow(card, title, custom ? L10n.tr("自定义") : L10n.tr("默认"));
        TextView detail = (TextView) header.getChildAt(1);
        TextView arrow = (TextView) header.getChildAt(2);
        arrow.setText("›");
        arrow.setGravity(Gravity.CENTER);
        arrow.setMinWidth(dp(16));

        LinearLayout fields = column();
        fields.setId(R.id.server_fields);
        fields.setVisibility(expanded ? View.VISIBLE : View.GONE);
        arrow.setRotation(expanded ? 90 : 0);
        card.addView(fields);
        ui.divider(fields);
        LinearLayout form = column();
        form.setPaddingRelative(dp(16), 0, dp(16), dp(12));
        fields.addView(form);
        Switch toggle = new Switch(this);
        toggle.setId(R.id.custom_server);
        toggle.setText(L10n.tr("使用自定义服务器"));
        toggle.setTextSize(16);
        toggle.setTextColor(ui.ink);
        toggle.setSwitchPadding(dp(12));
        toggle.setMinimumHeight(dp(48));
        toggle.setChecked(custom);
        form.addView(toggle, ui.size(-1, -2));

        LinearLayout endpoint = column();
        form.addView(endpoint);
        int addressType = InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI;
        EditText address = serverField(endpoint, R.id.server_address, L10n.tr("服务器地址"), "server.example.com", addressType);
        address.setText(custom ? host : "");
        ui.gap(endpoint, 12);
        EditText number = serverField(endpoint, R.id.server_port, L10n.tr("服务器端口"), "9099", InputType.TYPE_CLASS_NUMBER);
        number.setText(custom ? String.valueOf(port) : "");
        ui.gap(endpoint, 12);
        endpoint.setVisibility(custom ? View.VISIBLE : View.GONE);
        toggle.setOnCheckedChangeListener((button, checked) -> {
            endpoint.setVisibility(checked ? View.VISIBLE : View.GONE);
            String value = checked ? L10n.tr("自定义") : L10n.tr("默认");
            detail.setText(value);
            header.setContentDescription(title + "，" + value);
        });

        EditText proxy = serverField(form, R.id.network_proxy, L10n.tr("网络代理"), "proxy:8080", addressType);
        proxy.setText(preferences.getString(NativeSession.PROXY_PREFERENCE, ""));
        ui.gap(form, 6);
        TextView hint = text(L10n.tr("留空时直接连接。"), 13, false);
        hint.setTextColor(ui.secondary);
        form.addView(hint);

        Switch sessionProxy = new Switch(this);
        sessionProxy.setId(R.id.session_proxy);
        sessionProxy.setText(L10n.tr("远控数据也使用代理"));
        sessionProxy.setChecked(preferences.getBoolean(NativeSession.SESSION_PROXY_PREFERENCE, false));
        form.addView(sessionProxy);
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
        item.setPadding(dp(16), dp(10), dp(16), dp(10));
        item.addView(text(label, 16, false), new LinearLayout.LayoutParams(0, -2, 1));
        Switch toggle = new Switch(this);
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
        installRoot("announcements",false);LinearLayout bar=navigation(L10n.tr("通知公告"),()->home(""));
        bar.removeViewAt(bar.getChildCount()-1);announcementRefresh=ui.iconButton("refresh",L10n.tr("刷新公告"),announcementInbox::refresh);bar.addView(announcementRefresh,ui.size(44,44));
        announcementView=new AnnouncementView(ui,announcementInbox,null,this::announcementDetail,this::connectAnnouncements);
        root.addView(announcementView,new LinearLayout.LayoutParams(-1,0,1));announcementInbox.refresh();renderAnnouncements();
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
        if(consent)content.addView(ui.action(L10n.tr("撤回联网授权"),ui.red,()->new AlertDialog.Builder(this).setTitle(L10n.tr("撤回联网授权？")).setMessage(L10n.tr("撤回后将停止远程连接、关闭画面预览保存并清除已有预览。连接记录和密码会保留，重新连接前需再次授权。")).setNegativeButton(L10n.tr("取消"),null).setPositiveButton(L10n.tr("撤回"),(d,w)->{preferences.edit().putBoolean("networkConsent",false).apply();appUpdateInstaller.stop();appUpdates.setEnabled(false);previews.setEnabled(false);stopSignaling();announcementInbox.reset();privacyPage();}).show()));else content.addView(ui.primary(L10n.tr("阅读并授权"),()->consent(this::privacyPage)));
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
        appUpdateInstaller.resetFailure();
        if(hasNetworkConsent())appUpdates.checkNow();
        else consent(appUpdates::checkNow);
    }
    void downloadAppUpdate(){
        if(foreground&&hasNetworkConsent())appUpdateInstaller.start(appUpdates.updatePackage);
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
        if(aboutPages==null)aboutPages=new AboutPages(this,ui,this::settings,appUpdates,appUpdateInstaller);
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
        // Native nKey checks the keys held after mapping, including shared targets.
        session.chord(code, RemoteShortcuts.normalize(modifiers));
    }
    private void shortcut(int code){sendKeyChord(code, hostPlatform.equals("macos") ? 0x5B : 0x11);}
    private void cycleRemoteDisplay(int direction) {
        if (!ready || session == null || session.isClosed() || displays.length() == 0) {
            toast("等待远端屏幕信息");
            return;
        }
        if (session.displayFixed) {
            toast("当前会话已固定显示器");
            return;
        }
        java.util.List<Integer> slots = ScreenCycle.slots(displays, "linux".equals(hostPlatform));
        if (slots.size() < 2) {
            toast(slots.isEmpty() ? "等待远端屏幕信息" : "远端只有一台可用显示器");
            return;
        }
        int slot = ScreenCycle.next(slots, selectedDisplay, direction);
        if (slot >= 0) switchRemoteDisplay(slot);
    }

    private void switchRemoteDisplay(int slot) {
        if (!ready
                || session == null
                || session.isClosed()
                || session.displayFixed
                || slot < 0
                || slot >= displays.length()) return;
        if (controls != null) controls.cancelMouseInput();
        releaseKeys();
        session.control(4, slot);
        if (session.displayUpdates) return;
        showDisplay(slot);
        JSONObject info = displays.optJSONObject(slot);
        String name = info == null ? "" : info.optString("name", "").trim();
        toast("显示器 " + (slot + 1) + (name.isEmpty() ? "" : "  ·  " + name));
    }

    private void selectDisplay() {
        if (!ready || session == null || session.displayFixed) return;
        NativeSession current = session;
        JSONArray outputs = displays;
        java.util.List<Integer> slots=ScreenCycle.slots(outputs,"linux".equals(hostPlatform));
        java.util.List<String> labels=new java.util.ArrayList<>();
        for (int i : slots)
            labels.add(
                    (i == selectedDisplay ? "✓  " : "")
                            + (i + 1)
                            + " · "
                            + outputs.optJSONObject(i).optString("name", L10n.tr("显示器")));
        if (slots.isEmpty()) { toast(L10n.tr("等待远端屏幕信息")); return; }
        new AlertDialog.Builder(this).setTitle(L10n.tr("显示器"))
                .setItems(labels.toArray(new String[0]), (dialog, which) -> {
                    if (session != current || current.displayFixed || displays != outputs) return;
                    int slot = slots.get(which);
                    switchRemoteDisplay(slot);
                }).show();
    }
    private void showDisplay(int slot) {
        if (slot != selectedDisplay && video != null) video.resetViewport();
        if (session != null) session.cancelTextFocus();
        selectedDisplay = slot;
        if (controls != null) {
            controls.displayResolutions(displayResolutions, slot);
            controls.resetVideoStatistics();
        }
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
        if(appUpdateInstaller.onActivityResult(request,data))return;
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
                !session.isClosed() && !session.isViewOnly(), sessionDefaults.getBoolean(CLIPBOARD_SYNC, true));
    }

    private Switch clipboardSwitch(LinearLayout panel, boolean enabled) {
        Switch sync = new Switch(this);
        sync.setText(L10n.tr("双向自动同步文本剪贴板"));
        sync.setTextColor(ui.ink);
        sync.setSingleLine(false);
        sync.setMinHeight(dp(48));
        sync.setSwitchPadding(dp(8));
        sync.setChecked(enabled);
        panel.addView(sync);
        TextView hint = text(L10n.tr("默认开启。返回前台时会发送新复制的文本。远端复制的文本会覆盖本机剪贴板。"), 12, false);
        hint.setTextColor(ui.secondary);
        panel.addView(hint);
        return sync;
    }

    private void clipboard() {
        NativeSession target = session;
        if (!ready || target == null || target.isViewOnly()) return;
        java.util.function.BooleanSupplier active = () -> ready && session == target && !target.isClosed() && !target.isViewOnly();
        LinearLayout panel = column();
        panel.setPadding(dp(16), dp(8), dp(16), 0);
        Switch sync = clipboardSwitch(panel, target.clipboardSync.enabled());
        sync.setOnCheckedChangeListener((button, checked) -> {
            if (!active.getAsBoolean()) return;
            if (checked) updateClipboardFocus();
            target.clipboardSync.setEnabled(checked);
            if (checked == target.clipboardSync.enabled())
                sessionDefaults.edit().putBoolean(CLIPBOARD_SYNC, checked).apply();
            button.setChecked(target.clipboardSync.enabled());
            if (controls != null) controls.refreshSessionControls();
        });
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
        String label;int tint=ui.warning,background=ui.warningSurface;
        if(!consent)label=L10n.tr("等待隐私授权");
        else if(!signalError.isEmpty()){label=signalError.contains("TLS")?L10n.tr("证书校验失败 · 点击重试"):L10n.tr("连接失败 · 点击重试");tint=ui.red;background=ui.errorSurface;}
        else if(connected){label=L10n.tr("已连接服务器");tint=ui.green;background=ui.successSurface;}
        else if(signalState==7)label=L10n.tr("服务器升级中");
        else label=signalState==0?L10n.tr("正在连接服务器…"):signalState==4?L10n.tr("正在重连服务器…"):L10n.tr("未连接服务器 · 点击重试");
        if(signalBadge!=null){
            android.graphics.drawable.Drawable icon=connected?getDrawable(R.drawable.ic_check_circle):null;
            if(icon!=null){int size=dp(14);icon.setBounds(0,0,size,size);icon.setTint(tint);}
            signalBadge.setCompoundDrawablesRelative(icon,null,null,null);signalBadge.setCompoundDrawablePadding(dp(6));
            signalBadge.setText(label);signalBadge.setTextColor(tint);signalBadge.setBackground(ui.background(background,20));signalBadge.setContentDescription(signalError.isEmpty()?label:signalError+L10n.tr("，点击重试"));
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
        try{history.save(serverKey(),connectedRemote,connectedRemote,hostPlatform,rememberPassword,pendingPassword,session.verifiedKey);}catch(Exception error){toast(L10n.tr("密码保存失败，本次连接仍可使用"));}pendingPassword="";
        history.wakeProfile(serverKey(), connectedRemote, wakeOffer, true);
        sessionScreen();
        windowsUnlockChanged();
        if (session.isViewOnly()) controls.showViewOnlyNotice();
        restoreMicrophoneIfReady();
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
        if (!ready && session.savedCredential && !history.rejectSavedPassword(serverKey(), id))
            toast(L10n.tr("保存失败，请重试"));
        end("");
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
    private final Runnable matchDisplay = () -> {
        if (!ready || !foreground || !resumed || session == null || video == null || session.isViewOnly()
                || session.otherControllersConnected || session.frameDisplay != selectedDisplay
                || pictureInPictureUi || isInPictureInPictureMode() || !hasNetworkConsent()
                || !session.privacyScreen.isUserDesktop() || session.privacyScreen.unlockNotice || !"session".equals(page)) return;
        if (Build.VERSION.SDK_INT < 30) {
            Rect visible = new Rect();
            video.getWindowVisibleDisplayFrame(visible);
            if (video.getRootView().getHeight() - visible.bottom > dp(80)) return;
        }
        RemoteDisplayResolutions.Display display = displayResolutions.display(selectedDisplay);
        if (display == null) return;
        RemoteDisplayResolutions.Request request = displayResolutions.match(display, video.getWidth(),
                video.getHeight(), "macos".equals(hostPlatform), session.privacyScreen.active());
        // Match first so a temporary output gets its own saved DPI.
        if (request == null && displayResolutions.needsScaleCheck(display))
            request = displayResolutions.beginScale(selectedDisplay, session.savedDisplayScale(display), true);
        sendDisplayResolution(request);
    };
    private void scheduleDisplayFollow() {
        mainHandler.removeCallbacks(matchDisplay);
        RemoteDisplayResolutions.Display display = displayResolutions.display(selectedDisplay);
        if (!displayResolutions.pending && display != null &&
                (displayResolutions.follows(display) || displayResolutions.needsScaleCheck(display)))
            mainHandler.postDelayed(matchDisplay, displayResolutions.retryingResize() ? 1000 : 350);
    }
    private void updateDisplayResolution(boolean follow, RemoteDisplayResolutions.Mode mode) {
        if (!ready || session == null || session.isViewOnly() || !hasNetworkConsent() || displayResolutions.pending
                || !session.privacyScreen.isUserDesktop() || session.privacyScreen.unlockNotice) return;
        RemoteDisplayResolutions.Display display = displayResolutions.display(selectedDisplay);
        if (display == null || display.modes.isEmpty()) return;
        if (!follow) {
            if (mode == null) mode = displayResolutions.fixedMode(display);
            if (mode == null || !display.supports(mode)) return;
            if (display.virtualFollow || !display.current.same(mode)) {
                sendDisplayResolution(displayResolutions.begin(selectedDisplay, mode));
                return;
            }
        }
        displayResolutions.select(display, follow);
        session.rememberDisplayResolution(display, follow);
        if (controls != null) controls.displayResolutions(displayResolutions, selectedDisplay);
        scheduleDisplayFollow();
    }
    private void sendDisplayResolution(RemoteDisplayResolutions.Request request) {
        if (request != null) {
            cancelDisplayResolutionTimeout();
            session.displayResolution(request);
            displayResolutionTimeout = () -> displayResolutionFailed(request.id);
            mainHandler.postDelayed(displayResolutionTimeout,
                    request.scalePercent == 0 && (request.virtualFollow || request.fixedOnVirtualDisplay) ? 30000 : 10000);
        }
        if (controls != null) controls.displayResolutions(displayResolutions, selectedDisplay);
    }
    @Override public void displayResolutionFailed(long requestId) {
        displayResolutions.expire(requestId);
        if (!displayResolutions.pending) cancelDisplayResolutionTimeout();
        if (controls != null) controls.displayResolutions(displayResolutions, selectedDisplay);
        scheduleDisplayFollow();
    }
    private RemoteVideoSettings loadVideoDefaults(SharedPreferences defaults) {
        android.util.DisplayMetrics metrics = getResources().getDisplayMetrics();
        return new RemoteVideoSettings(defaults, Math.max(metrics.widthPixels, metrics.heightPixels));
    }
    private void resetVideoSettings(){
        mainHandler.removeCallbacks(matchDisplay);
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
        if (controls != null) controls.refreshMappingPointer();
        if (positionUpdate) video.setHostCursor(session.cursorDisplay, session.cursorX, session.cursorY);
    }
    @Override public void data(JSONObject message){
        if(session==null)return;
        if (message.optInt("type", -1) == 24) {
            JSONObject focus = message.optJSONObject("text_focus");
            if (session.consumeTextFocus(focus, selectedDisplay) && controls != null && acceptsRemoteKeys())
                controls.showKeyboardForTextField();
            return;
        }
        if(message.optInt("type",-1)==3||message.optInt("type",-1)==16){
            session.receiveDisplayResolutions(displayResolutions, message);
            if(!displayResolutions.pending)cancelDisplayResolutionTimeout();
            if(controls!=null)controls.displayResolutions(displayResolutions,selectedDisplay);
            scheduleDisplayFollow();
            if(message.optInt("type",-1)==16)return;
        }
        if(message.optInt("type",-1)==5){
            JSONObject service=message.optJSONObject("service_status");
            remoteServiceAvailable=service!=null&&service.optBoolean("available",false);
            boolean available = session.privacyScreen.isUserDesktop();
            if (available != displayResolutions.desktopAvailable) {
                displayResolutions.desktopAvailable = available;
                displayResolutions.invalidateViewport();
                if (controls != null) controls.displayResolutions(displayResolutions, selectedDisplay);
                scheduleDisplayFollow();
            }
            return;
        }
        if(message.optInt("type",-1)==12){if(!ready)return;videoSettings.receive(message);if(!videoSettings.pending)cancelVideoSettingsTimeout();if(controls!=null)controls.videoSettings(videoSettings);return;}
        JSONObject info=message.optJSONObject("host_info");
        if(info!=null){
            if (selectedDisplay != session.selectedDisplay) showDisplay(session.selectedDisplay);
            hostPlatform=info.optString("platform","");loadKeyboardMapping();JSONArray list=info.optJSONArray("displays");if(list!=null)displays=list;history.metadata(serverKey(),connectedRemote,info.optString("host_name"),hostPlatform);
            wakeOffer = info.optJSONObject("wake_on_lan");
            if (ready) history.wakeProfile(serverKey(), connectedRemote, wakeOffer, true);
            if(controls!=null)controls.setHostPlatform(hostPlatform);
            syncKeyboardCapture();
            if(video!=null)video.refreshCursorVisibility();
            if(controls!=null)controls.refreshTouchCapability();
            boolean wasSupported=videoSettings.supported;videoSettings.setSupported(info.optBoolean("supports_video_settings", false), info.optBoolean("supports_high_frame_rate", false));
            if(!videoSettings.supported)cancelVideoSettingsTimeout();
            if(controls!=null)controls.videoSettings(videoSettings);
            if(videoSettings.supported&&!wasSupported)updateVideoSettings(videoSettings.selection, 0);
            if(foreground&&preferences.getBoolean("networkConsent",false))remoteVersionCheck.hostInfo(info);
            restoreMicrophoneIfReady();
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
    private void restoreMicrophoneIfReady() {
        if (session != null && ready && foreground && !pictureInPictureUi && !isInPictureInPictureMode() &&
                !isFinishing() && hasNetworkConsent()) session.restoreMicrophoneIfReady();
    }
    private void toggleMicrophone() {
        if (session == null || !ready || !foreground || pictureInPictureUi) return;
        if (session.microphonePending()) { session.disableMicrophone(); return; }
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
                    scheduleDisplayFollow();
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
        scheduleDisplayFollow();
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
        return forwardRemoteKey(event, false) || super.dispatchKeyEvent(event);
    }

    private boolean forwardRemoteKey(KeyEvent event, boolean preIme) {
        int keyCode = event.getKeyCode(), deviceId = event.getDeviceId();
        if (preIme && keyCode == KeyEvent.KEYCODE_BACK) return false;
        if (event.getAction() == KeyEvent.ACTION_UP) {
            // Release the original route even if the modifier state or focused view changed.
            if (keyCode == KeyEvent.KEYCODE_BACK && !RemotePhysicalKeyboard.isEscBack(event) &&
                    video != null && video.mouseInput.backButtonUp(deviceId)) return true;
            return physicalKeyboard.up(deviceId, keyCode);
        }
        if (event.getAction() != KeyEvent.ACTION_DOWN || !acceptsRemoteKeys() ||
                (controls != null && controls.menuOpen())) {
            return false;
        }
        InputDevice device = event.getDevice();
        boolean hardware = device != null && !device.isVirtual() && (event.getFlags() & KeyEvent.FLAG_SOFT_KEYBOARD) == 0
                && event.isFromSource(InputDevice.SOURCE_KEYBOARD);
        if (preIme && !hardware) return false;
        if (hardware && (keyCode == KeyEvent.KEYCODE_ENTER || keyCode == KeyEvent.KEYCODE_NUMPAD_ENTER)
                && event.hasModifiers(KeyEvent.META_CTRL_ON | KeyEvent.META_ALT_ON)
                && event.getRepeatCount() == 0 && controls != null && controls.toggleMouseCapture()) {
            physicalKeyboard.consumeLocally(event);
            return true;
        }
        View focus = getCurrentFocus();
        boolean remoteEditor = focus instanceof RemoteKeyboardInput;
        // IME key events belong to the editor, even if the same physical key is remapped.
        if (remoteEditor && (event.getFlags() & KeyEvent.FLAG_SOFT_KEYBOARD) != 0) return false;
        if (keyCode == KeyEvent.KEYCODE_BACK) {
            if (controls == null || controls.menuOpen() || (focus instanceof EditText && !remoteEditor))
                return false;
            if (video != null && controls.acceptsRemappedMouseButton() &&
                    RemoteMouseInput.isRightButtonBack(event, mouseBackAsRightClick)) {
                video.mouseInput.backButtonDown(deviceId, event.getRepeatCount());
                return true;
            }
            if (!RemotePhysicalKeyboard.isEscBack(event)) return false;
        }
        boolean shortcut = event.isCtrlPressed() || event.isAltPressed() || event.isMetaPressed() ||
                (hardware && physicalKeyboard.hasShortcutModifier());
        boolean custom = hardware && mappingEnabled();
        int vk = custom ? KeyMap.physicalCode(keyCode) : KeyMap.windowsCode(keyCode);
        if (keyCode == KeyEvent.KEYCODE_BACK) vk = 0x1B; // Only a physical Esc reaches here.
        boolean mapped = custom && (mappedKeys.contains(vk) || mappedShortcuts.stream().anyMatch(physicalKeyboard::isHeld) ||
                mappedKeys.contains(vk | (KeyboardMappingDialog.modifiers(event) << 16)));
        boolean layoutText = hardware && !mapped && useLayoutText();
        if (layoutText && physicalKeyboard.layoutChord(event)) shortcut = false;
        final boolean forwardShortcut = shortcut;
        boolean preferImeKeys = session.prefersImeKeys();
        boolean swap = hardware && !custom && controls != null && controls.swapMacCtrlCmd();
        return physicalKeyboard.down(event, hardware, layoutText, preferImeKeys, swap, vk, mapped, code -> {
            if (!(focus instanceof EditText)) return true;
            if (!remoteEditor) return false;
            RemoteKeyboardInput editor = (RemoteKeyboardInput) focus;
            if (!editor.isAcceptingInput()) return true;
            boolean forward = mapped || (hardware && preferImeKeys) || forwardShortcut ||
                    code == 17 || code == 18 || code == 91 || code == 27 || code == 9 ||
                    (code >= 33 && code <= 40) || code == 45 || code == 46 || (code >= 112 && code <= 123);
            return forward && editor.prepareRemoteKey();
        });
    }

    private void releaseKeys() { physicalKeyboard.releaseAll(); }
    private void navigateBack(){if(backAction==null)return;navigatingBack=true;try{backAction.run();}finally{navigatingBack=false;}}
    private boolean isAndroidTv() {
        return (getResources().getConfiguration().uiMode & Configuration.UI_MODE_TYPE_MASK)
                == Configuration.UI_MODE_TYPE_TELEVISION;
    }
    private void back() {
        if (session != null && ready) {
            if (controls != null && !controls.dismissPanelOnBack() &&
                    !pictureInPictureUi && !isInPictureInPictureMode()) {
                if (controls.systemBackExit()) {
                    controls.cancelMouseInput();
                    releaseKeys();
                    confirmDisconnect();
                } else if (isAndroidTv()) controls.showControlsMenu();
            }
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
        sizePasswordDialog();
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
        retained.selectedDisplay=selectedDisplay;retained.remoteServiceAvailable=remoteServiceAvailable;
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
        hostPlatform=retained.platform;loadKeyboardMapping();displays=retained.displays;selectedDisplay=retained.selectedDisplay;
        remoteServiceAvailable=retained.remoteServiceAvailable;remoteClipboard=retained.clipboard;
        videoSettings=retained.videoSettings;displayResolutions=retained.displayResolutions;ready=true;retained.attach(this);
        if(rebuild)sessionScreen();
        if(videoSettings.supported && videoSettings.requestId == 0) updateVideoSettings(videoSettings.selection, 0);
        if(retained.width>0&&retained.height>0)videoSize(retained.width,retained.height);
        if(controls!=null){controls.setHostPlatform(hostPlatform);controls.setMuted(session.isMuted());controls.videoSettings(videoSettings);controls.displayResolutions(displayResolutions,selectedDisplay);}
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
        scheduleDisplayFollow();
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
    @Override protected void onPause(){resumed=false;if(session!=null)session.cancelTextFocus();updateClipboardFocus();dismissWindowsUnlock();if(session!=null)session.setUnlockForeground(false);syncKeyboardCapture();releaseKeys();if(controls!=null)controls.cancelMouseInput();if(video!=null)video.releaseMouse();super.onPause();}
    @Override protected void onStart(){super.onStart();foreground=true;restoreBackgroundSession();appUpdates.setEnabled(hasNetworkConsent());if(!skipThemeConsent&&!hasNetworkConsent())consent(this::renderSignaling);skipThemeConsent=false;ensureSignaling();showConnectionMessage();}
    @Override protected void onStop(){if(wakeDialog!=null)wakeDialog.dismiss();if(session!=null)session.stopMicrophone();dismissPrivacyUnlockDialog();if(controls!=null)controls.closeKeyboard();foreground=false;appUpdateInstaller.stop();appUpdates.setEnabled(false);if(privacyDialog!=null)privacyDialog.dismiss();pageHost.finish();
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
        appUpdateInstaller.close();
        if (clipboardDialog != null) clipboardDialog.dismiss();
        if (Build.VERSION.SDK_INT>=35) unregisterReceiver(systemAppearance);
        releaseKeys();
        getSystemService(InputManager.class).unregisterInputDeviceListener(inputDevices);
        getSystemService(android.net.ConnectivityManager.class).unregisterNetworkCallback(signalingNetwork);dismissPrivacyUnlockDialog();mainHandler.removeCallbacks(documentTimeout);documentSession=null;documentToSave=null;appUpdates.setEnabled(false);pageHost.finish();resetRemoteVersionCheck();cancelVideoSettingsTimeout();cancelDisplayResolutionTimeout();previews.removeListener(previewChanged);if(privacyDialog!=null)privacyDialog.dismiss();if(previewDialog!=null)previewDialog.dismiss();announcementInbox.close();if(disconnectDialog!=null)disconnectDialog.dismiss();if(passwordDialog!=null)passwordDialog.dismiss();if(progressDialog!=null)progressDialog.dismiss();
        if(connectionDialog!=null)connectionDialog.dismiss();
        boolean retained=!isFinishing()&&backgroundSession!=null&&!backgroundSession.ended&&RemoteSessionService.current()==backgroundSession;
        if(backgroundSession!=null){
            backgroundSession.detach(this);
            if(!retained)backgroundSession.finish("");
        }
        if(!retained){if(session!=null)session.close();stopSignaling();}else{mainHandler.removeCallbacks(presenceTick);session=signaling=null;}
        super.onDestroy();}
}
