package cn.crossdesk.mobile;

import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.net.Uri;
import android.view.Gravity;
import android.view.View;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.TextView;
import android.widget.Toast;
import java.util.List;

/** Mirrors the iOS About / component / source / document navigation. */
final class AboutPages {
    private final MainActivity activity;
    private final MobileUi ui;
    private final Runnable settings;
    private final LicenseCatalog catalog;
    private final AppUpdateChecker updates;
    private final AppUpdateInstaller installer;
    private TextView updateStatus, updateLink, checkButton, downloadButton, cancelDownload;
    private LinearLayout updateRow;
    private ProgressBar updateProgress;

    AboutPages(MainActivity activity,MobileUi ui,Runnable settings,AppUpdateChecker updates,AppUpdateInstaller installer){
        this.activity=activity;this.ui=ui;this.settings=settings;this.updates=updates;this.installer=installer;
        LicenseCatalog loaded;try{loaded=new LicenseCatalog(activity);}catch(Exception error){loaded=null;}catalog=loaded;
    }
    // A document route stores its parent and catalog asset, never the document body.
    void restore(String route) {
        if (catalog==null || route.equals("about")) { show(); return; }
        String[] parts=route.split("#",2);
        String parent=parts[0];
        if (parent.equals("open-source")) { components(); return; }
        if (parent.equals("source")) {
            if (parts.length==2 && catalog.source!=null) {
                try {
                    for (LicenseCatalog.Document doc:LicenseCatalog.documents(catalog.source.optJSONArray("buildDocuments"))) {
                        if (doc.asset.equals(parts[1])) { document(parent,L10n.tr("构建说明"),doc,this::source); return; }
                    }
                } catch (org.json.JSONException ignored) {
                    // The source page below displays the catalog error.
                }
            }
            source();
            return;
        }
        LicenseCatalog.Component item=catalog.find(parent.substring(parent.indexOf(':')+1));
        if (item==null) { show(); return; }
        boolean build=parent.startsWith("build:");
        Runnable back=item.id.equals("crossdesk")?this::show:this::components;
        Runnable openParent=build?()->buildSources(item,back):()->component(item,back);
        if (parts.length==2) {
            for (LicenseCatalog.Document doc:build?item.buildDocuments:item.documents) {
                if (doc.asset.equals(parts[1])) {
                    document(parent,build?doc.title:item.documentTitle(doc),doc,openParent);
                    return;
                }
            }
        }
        openParent.run();
    }
    void show(){
        LinearLayout content=activity.formPage("about",L10n.tr("关于 CrossDesk"),settings);
        LinearLayout version=activity.section(content,"");value(version,L10n.tr("版本"),applicationVersion());
        updateRow=ui.row();updateRow.setPadding(ui.dp(16),0,ui.dp(16),0);updateRow.addView(activity.updateDot(),ui.size(8,8));
        updateLink=ui.action("",ui.blue,()->open("https://crossdesk.cn"));updateLink.setGravity(Gravity.START|Gravity.CENTER_VERTICAL);updateLink.setPadding(ui.dp(8),ui.dp(12),0,ui.dp(12));updateRow.addView(updateLink,new LinearLayout.LayoutParams(0,-2,1));version.addView(updateRow);
        updateStatus=ui.text("",13,false);updateStatus.setPadding(ui.dp(16),ui.dp(8),ui.dp(16),ui.dp(8));version.addView(updateStatus);
        updateProgress = new ProgressBar(activity, null, android.R.attr.progressBarStyleHorizontal);
        updateProgress.setPadding(ui.dp(16), 0, ui.dp(16), 0);
        version.addView(updateProgress, new LinearLayout.LayoutParams(-1, ui.dp(12)));
        downloadButton = ui.action(L10n.tr("下载并安装更新"), ui.blue, activity::downloadAppUpdate);
        version.addView(downloadButton);
        cancelDownload = ui.action(L10n.tr("取消"), ui.blue, installer::cancelDownload);
        version.addView(cancelDownload);
        checkButton=ui.action(L10n.tr("检查更新"),ui.blue,activity::checkAppUpdates);version.addView(checkButton);renderUpdates();ui.gap(content,28);
        actionLink(version,L10n.tr("复制诊断 ID"),()->activity.copyDiagnostics(false));
        actionLink(version,L10n.tr("复制最近故障信息"),()->activity.copyDiagnostics(true));
        if(catalog==null){unavailable(content);return;}
        LinearLayout links=activity.section(content,"");
        activity.link(links,L10n.tr("软件许可"),"",()->component(catalog.find("crossdesk"),this::show));ui.divider(links);
        activity.link(links,L10n.tr("开源组件"),"",this::components);ui.divider(links);
        activity.link(links,L10n.tr("源码与构建说明"),"",this::source);
        activity.footer(content,L10n.tr("许可与版权声明可离线查阅。"));
    }
    private String applicationVersion(){
        return activity.applicationVersion();
    }
    void renderUpdates(){
        if(updateStatus==null)return;
        updateRow.setVisibility(updates.updateAvailable()?View.VISIBLE:View.GONE);
        updateLink.setText(L10n.format("新版本可用：v{0}",updates.availableVersion));
        boolean consent = activity.hasNetworkConsent();
        boolean downloading = installer.status == AppUpdateInstaller.Status.DOWNLOADING;
        boolean busy = downloading || installer.status == AppUpdateInstaller.Status.INSTALLING;
        downloadButton.setVisibility(consent && !busy && updates.updatePackage != null ? View.VISIBLE : View.GONE);
        cancelDownload.setVisibility(downloading ? View.VISIBLE : View.GONE);
        updateProgress.setVisibility(downloading ? View.VISIBLE : View.GONE);
        updateProgress.setProgress(installer.progress);
        String checkStatus=switch(updates.status){
            case CHECKING -> L10n.tr("正在检查更新…");
            case UP_TO_DATE -> L10n.tr("当前已是最新版本");
            case FAILED -> L10n.tr("检查失败，请稍后重试");
            default -> "";
        };
        String status = !consent ? L10n.tr("完成隐私授权后可检查更新") : switch (installer.status) {
            case DOWNLOADING -> installer.progress < 100 ? L10n.tr("正在下载更新…") : L10n.tr("正在准备安装…");
            case INSTALLING -> L10n.tr("正在准备安装…");
            case DOWNLOAD_FAILED -> L10n.tr("下载失败，请重试");
            case INVALID_PACKAGE -> L10n.tr("更新包校验失败。请从官网下载安装。");
            case INSTALL_FAILED -> L10n.tr("更新未完成，可重试或手动安装。");
            case IDLE -> checkStatus;
        };
        updateStatus.setText(status);updateStatus.setVisibility(status.isEmpty()?View.GONE:View.VISIBLE);
        boolean error = switch (installer.status) {
            case DOWNLOAD_FAILED, INVALID_PACKAGE, INSTALL_FAILED -> true;
            case IDLE -> updates.status == AppUpdateChecker.Status.FAILED;
            default -> false;
        };
        updateStatus.setTextColor(consent && error ? ui.red : ui.secondary);
        checkButton.setEnabled(!busy && updates.status!=AppUpdateChecker.Status.CHECKING);
        checkButton.setAlpha(checkButton.isEnabled()?1f:.5f);
    }
    private void components(){
        LinearLayout content=activity.formPage("open-source",L10n.tr("开源组件"),this::show);
        LinearLayout notice=activity.section(content,L10n.tr("OpenFEC 告知"));
        paragraph(notice,L10n.tr("本应用使用 OpenFEC 提供前向纠错功能，遵循 CeCILL-C 1.0 许可。该许可规定了有限保证及责任限制，详情见许可全文。"),ui.secondary);
        ui.divider(notice);paragraph(notice,"(c) Copyright 2009 - 2012 INRIA - All rights reserved",ui.ink);ui.divider(notice);
        activity.link(notice,L10n.tr("OpenFEC 许可与源码"),"",()->component(catalog.find("openfec"),this::components));ui.gap(content,28);
        LinearLayout list=activity.section(content,"");boolean first=true;
        for(LicenseCatalog.Component item:catalog.components){
            if(item.id.equals("crossdesk")||item.id.equals("openfec"))continue;
            if(!first)ui.divider(list);first=false;
            LinearLayout row=ui.row();row.setPadding(ui.dp(16),ui.dp(12),ui.dp(12),ui.dp(12));
            LinearLayout labels=ui.column();labels.addView(ui.text(item.name,16,false));ui.gap(labels,4);
            TextView license=ui.text(item.license,12,false);license.setTextColor(ui.secondary);labels.addView(license);
            row.addView(labels,new LinearLayout.LayoutParams(0,-2,1));TextView chevron=ui.text(" ›",23,false);chevron.setTextColor(ui.mutedIcon);row.addView(chevron);
            row.setContentDescription(item.name+"，"+item.license);row.setClickable(true);row.setFocusable(true);row.setOnClickListener(v->component(item,this::components));list.addView(row);
        }
        activity.footer(content,L10n.tr("各组件遵循所列开源许可证，其授予的权利不受本应用普通使用条款限制。查看源码需要网络连接。"));
    }
    private void component(LicenseCatalog.Component item,Runnable back){
        LinearLayout content=activity.formPage("license:"+item.id,item.name,back);LinearLayout info=activity.section(content,"");
        String version=item.id.equals("crossdesk")?applicationVersion():item.version.length()==40?item.version.substring(0,12):item.version;
        value(info,L10n.tr("版本"),version);ui.divider(info);value(info,L10n.tr("许可"),item.license);ui.divider(info);
        external(info,L10n.tr("查看源码"),item.sourceURL);
        if(!item.buildDocuments.isEmpty()||!item.buildSourceURL.isEmpty()){
            ui.divider(info);
            if(!item.buildDocuments.isEmpty())activity.link(info,L10n.tr("构建配方与项目补丁"),"",()->buildSources(item,back));
            else external(info,L10n.tr("构建配方与项目补丁"),item.buildSourceURL);
        }
        ui.gap(content,16);LinearLayout docs=activity.section(content,L10n.tr("许可与版权声明"));
        for(int i=0;i<item.documents.size();i++){
            if(i>0)ui.divider(docs);LicenseCatalog.Document document=item.documents.get(i);
            activity.link(docs,item.documentTitle(document),"",()->document("license:"+item.id,item.documentTitle(document),document,()->component(item,back)));
        }
    }
    private void source(){
        LinearLayout content=activity.formPage("source",L10n.tr("源码与构建说明"),this::show);
        LinearLayout info=activity.section(content,L10n.tr("本版本源码与构建说明"));
        if(catalog.source==null){paragraph(info,L10n.tr("本版本源码信息暂不可用。"),ui.secondary);ui.divider(info);external(info,L10n.tr("项目主页"),"https://github.com/kunkundi/crossdesk");return;}
        String revision=catalog.source.optString("revision","");String tag=catalog.source.isNull("tag")?"":catalog.source.optString("tag","");
        value(info,L10n.tr("源码版本"),tag.isEmpty()?revision.substring(0,Math.min(12,revision.length())):tag);ui.divider(info);
        if(catalog.source.optBoolean("isModified")){paragraph(info,L10n.tr("开发版本包含尚未发布的修改，以下链接为基础版本源码。"),ui.secondary);ui.divider(info);}
        external(info,L10n.tr("查看源码"),catalog.source.optString("sourceURL",catalog.find("crossdesk").sourceURL));ui.divider(info);
        try{
            List<LicenseCatalog.Document> documents=LicenseCatalog.documents(catalog.source.optJSONArray("buildDocuments"));
            if(!documents.isEmpty())actionLink(info,L10n.tr("构建说明"),()->document("source",L10n.tr("构建说明"),documents.get(0),this::source));
            else external(info,L10n.tr("构建说明"),catalog.source.optString("buildInstructionsURL","https://github.com/kunkundi/crossdesk"));
        }catch(org.json.JSONException error){paragraph(info,L10n.tr("本版本源码信息暂不可用。"),ui.secondary);}
    }
    private void buildSources(LicenseCatalog.Component item,Runnable back){
        LinearLayout content=activity.formPage("build:"+item.id,L10n.tr("构建配方与项目补丁"),()->component(item,back));
        if(!item.buildSourceURL.isEmpty()){LinearLayout upstream=activity.section(content,"");external(upstream,L10n.tr("查看源码"),item.buildSourceURL);ui.gap(content,28);}
        LinearLayout docs=activity.section(content,"");
        for(int i=0;i<item.buildDocuments.size();i++){
            if(i>0)ui.divider(docs);LicenseCatalog.Document document=item.buildDocuments.get(i);
            activity.link(docs,document.title,"",()->document("build:"+item.id,document.title,document,()->buildSources(item,back)));
        }
    }
    private void document(String parent,String title,LicenseCatalog.Document document,Runnable back){
        try{activity.licenseDocument(parent+"#"+document.asset,title,LicenseCatalog.read(activity,document.asset),back);}catch(java.io.IOException error){unavailable(activity.formPage(parent+"#"+document.asset,title,back));}
    }
    private void value(LinearLayout parent,String label,String value){
        LinearLayout row=ui.row();row.setPadding(ui.dp(16),ui.dp(14),ui.dp(16),ui.dp(14));
        TextView key=ui.text(label,16,false);key.setPadding(0,0,ui.dp(16),0);row.addView(key);
        TextView content=ui.text(value,16,false);content.setTextColor(ui.secondary);content.setGravity(Gravity.END);content.setTextIsSelectable(true);row.addView(content,new LinearLayout.LayoutParams(0,-2,1));parent.addView(row);
    }
    private void paragraph(LinearLayout parent,String text,int color){TextView view=ui.text(text,13,false);view.setTextColor(color);view.setPadding(ui.dp(16),ui.dp(12),ui.dp(16),ui.dp(12));view.setLineSpacing(ui.dp(3),1);parent.addView(view);}
    private void external(LinearLayout parent,String title,String url){
        actionLink(parent,title,()->open(url));
    }
    private void actionLink(LinearLayout parent,String title,Runnable action){TextView link=ui.action(title,ui.blue,action);link.setTypeface(android.graphics.Typeface.DEFAULT);link.setGravity(Gravity.START|Gravity.CENTER_VERTICAL);link.setPadding(ui.dp(16),ui.dp(12),ui.dp(16),ui.dp(12));parent.addView(link);}
    private void open(String url){
        Uri uri=Uri.parse(url);if(!"https".equals(uri.getScheme())&&!"http".equals(uri.getScheme()))return;
        try{activity.startActivity(new Intent(Intent.ACTION_VIEW,uri).addCategory(Intent.CATEGORY_BROWSABLE));}catch(ActivityNotFoundException error){Toast.makeText(activity,L10n.tr("未找到可打开链接的浏览器"),Toast.LENGTH_SHORT).show();}
    }
    private void unavailable(LinearLayout content){
        content.setGravity(Gravity.CENTER);ui.gap(content,32);TextView icon=ui.text("▤",36,false);icon.setTextColor(ui.secondary);content.addView(icon);ui.gap(content,12);
        content.addView(ui.text(L10n.tr("无法读取开源许可"),17,true));TextView message=ui.text(L10n.tr("应用中的许可文件缺失或损坏，请重新安装应用。"),14,false);message.setGravity(Gravity.CENTER);message.setTextColor(ui.secondary);content.addView(message);
    }
}
