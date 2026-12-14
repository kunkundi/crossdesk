package cn.crossdesk.mobile;

import android.app.Activity;
import android.app.Dialog;
import android.view.Gravity;
import android.view.Window;
import android.widget.CheckBox;
import android.widget.LinearLayout;
import android.widget.TextView;

/** Explicit agreement is required; refusal dismisses only the current visit. */
final class PrivacyConsentDialog extends Dialog {
    private final Activity activity;
    private final MobileUi ui;
    PrivacyConsentDialog(Activity activity,MobileUi ui,Runnable accepted){
        this(activity,ui,new PrivacyPolicyDocument(activity),accepted);
    }
    PrivacyConsentDialog(Activity activity,MobileUi ui,PrivacyPolicyDocument policy,Runnable accepted){
        super(activity);this.activity=activity;this.ui=ui;requestWindowFeature(Window.FEATURE_NO_TITLE);setCancelable(false);setCanceledOnTouchOutside(false);
        boolean wide = activity.getResources().getConfiguration().screenWidthDp >= 600;
        LinearLayout sheet=ui.column();sheet.setBackground(wide ? ui.background(ui.background,MobileUi.SHEET_RADIUS) : ui.topRounded(ui.background,MobileUi.SHEET_RADIUS));sheet.setClipToOutline(true);
        TextView title=ui.text(L10n.tr("隐私政策"),17,true);title.setGravity(Gravity.CENTER);sheet.addView(title,ui.size(-1,52));ui.divider(sheet);
        sheet.addView(policy.view(ui),new LinearLayout.LayoutParams(-1,0,1));ui.divider(sheet);
        LinearLayout actions=ui.column();actions.setPadding(ui.dp(20),ui.dp(12),ui.dp(20),ui.dp(14));sheet.addView(actions);
        CheckBox hasReadPolicy=new CheckBox(activity);hasReadPolicy.setText(L10n.tr("我已阅读并同意《隐私政策》"));hasReadPolicy.setTextColor(ui.ink);hasReadPolicy.setTextSize(13.5f);hasReadPolicy.setMinHeight(ui.dp(40));actions.addView(hasReadPolicy,ui.size(-1,-2));ui.gap(actions,10);
        TextView agree=ui.primary(L10n.tr("同意并继续"),()->{
            if(!hasReadPolicy.isChecked()||!policy.available)return;
            dismiss();accepted.run();
        });agree.setEnabled(false);agree.setAlpha(.45f);actions.addView(agree,ui.size(-1,42));
        hasReadPolicy.setOnCheckedChangeListener((button,checked)->{boolean enabled=checked&&policy.available;agree.setEnabled(enabled);agree.setAlpha(enabled?1:.45f);});
        ui.gap(actions,8);actions.addView(ui.action(L10n.tr("暂不同意"),ui.secondary,this::dismiss),ui.size(-1,40));
        setContentView(sheet);Window window=getWindow();if(window!=null){window.setBackgroundDrawableResource(android.R.color.transparent);window.setDimAmount(.22f);}
    }
    @Override public void show(){
        super.show();updateSize();
    }
    void updateSize(){
        android.content.res.Configuration configuration=activity.getResources().getConfiguration();
        boolean wide=configuration.screenWidthDp>=600;
        Window window=getWindow();if(window!=null){
            window.setLayout(wide?ui.dp(Math.min(640,configuration.screenWidthDp-48)):-1,
                    Math.min(ui.dp(760),Math.round(ui.dp(configuration.screenHeightDp)*.9f)));
            window.setGravity(wide?Gravity.CENTER:Gravity.BOTTOM);
        }
    }
}
