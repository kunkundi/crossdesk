import { tr, currentLanguage } from '../mobile/Localization';
import { common } from '@kit.AbilityKit';
import { MobileController, MobileState, RemoteDisplay } from '../mobile/MobileController';
import { MobileRemoteView } from '../mobile/MobileRemoteView';
import { MobileTheme, MobileAppearance } from '../mobile/MobileTheme';
import { MobileSegment, MobileIcon, MobileIconButton, MobilePrimaryButton } from '../mobile/MobileWidgets';
import { videoFrameRates } from '../mobile/ControllerModels';
import { MobileStore, RecentDevice } from '../mobile/MobileStore';
import { AnnouncementItem } from '../mobile/AnnouncementInbox';
import { AnnouncementSpan, announcementSpans } from '../mobile/AnnouncementText';
import { util } from '@kit.ArkTS';
import { ColorMetrics, KeyboardAvoidMode, LengthMetrics, SegmentButtonV2Items, TabSegmentButtonV2 } from '@kit.ArkUI';

const SHOW_WAKE_ON_LAN: boolean = false;

interface LicenseDocument { title: string; asset: string; sha256?: string; }
interface LicenseComponent { id: string; name: string; license: string; version: string; sourceURL: string; documents: LicenseDocument[]; }
interface LicenseCatalog { components: LicenseComponent[]; }
interface SourceMetadata { revision: string; miniRTCRevision: string; isModified: boolean; sourceURL: string; buildDocuments: LicenseDocument[]; }
interface SettingsRowOptions { label: string; detail: string; expanded: boolean; action: () => void; }

@Entry
@Component
struct Mobile {
  @StorageProp('mobileTheme') private theme: MobileTheme = new MobileTheme();
  @State private state: MobileState = new MobileState();
  @State private viewWidth: number = 400;
  @State private viewHeight: number = 720;
  @State private idFocused: boolean = false;
  @State private serverExpanded: boolean = false;
  @State private customServer: boolean = false;
  @State private previewToggle: boolean = false;
  @State private privacyText: string = '';
  @State private editingServer: string = '';
  @State private proxyRemoteSession: boolean = false;
  @State private editingProxy: string = '';
  @State private editingPort: string = '';
  @State private showPassword: boolean = false;
  @State private accepted: boolean = false;
  @State private recentId: string = '';
  @State private recentDraft: string = '';
  @State private editedPassword: string = '';
  @State private editedBlank: boolean = false;
  @State private savingPassword: boolean = false;
  private recentScope: string = '';
  @State private selectedGroups: string[] = [];
  @State private groupToDelete: string = '';
  private groupDeleteScope: string = '';
  @State private refreshing: boolean = false;
  @State private licenses: LicenseComponent[] = [];
  @State private component: LicenseComponent | undefined = undefined;
  @State private source: SourceMetadata | undefined = undefined;
  private controller?: MobileController;
  aboutToAppear(): void {
    // Keep the entire password/clipboard sheet above the software keyboard.
    this.getUIContext().setKeyboardAvoidMode(KeyboardAvoidMode.RESIZE);
    const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
    this.controller = new MobileController(context); this.state = this.controller.state;
    try {
      const decoder = util.TextDecoder.create('utf-8');
      this.privacyText = decoder.decodeWithStream(context.resourceManager.getRawFileContentSync('PRIVACY.md'));
      this.licenses = (JSON.parse(decoder.decodeWithStream(context.resourceManager.getRawFileContentSync('ThirdPartyLicenses.json'))) as LicenseCatalog).components;
      this.source = JSON.parse(decoder.decodeWithStream(context.resourceManager.getRawFileContentSync('SourceMetadata.json'))) as SourceMetadata;
    } catch { /* The package verification rejects missing legal resources. */ }
  }
  private changeTheme(index: number): void {
    const mode = MobileAppearance.modes[index];
    if (!mode || mode === this.theme.mode || !this.controller) return;
    this.controller.store.put(MobileAppearance.preference, mode);
    MobileAppearance.apply(this.getUIContext().getHostContext() as common.UIAbilityContext, mode);
  }
  onBackPress(): boolean {
    if (this.state.modal === 'connecting') { this.controller?.end(''); return true; }
    if (this.state.modal) { if (this.state.modal !== 'consent') this.dismissModal(); return true; }
    if (this.state.ready) { this.controller?.dismissSessionPanel(); return true; }
    if (this.state.page === 'home') return false;
    this.back(); return true;
  }
  private navigate(page: string): void {
    if (page === 'settings') {
      this.editingProxy = this.state.signalingProxy;
      this.proxyRemoteSession = this.state.proxyRemoteSession;
      this.editingServer = this.state.server; this.editingPort = this.state.port;
      this.customServer = this.state.server !== 'api.crossdesk.cn' || this.state.port !== '9099';
      this.previewToggle = this.state.previews;
    }
    this.getUIContext().animateTo({ duration: 200, curve: Curve.EaseInOut }, () => this.controller?.navigate(page));
  }
  private back(): void {
    const page = this.state.page;
    if (page === 'settings' && !this.state.profileDevice && this.serverExpanded && !this.saveServer()) return;
    this.navigate(page === 'document' ? this.state.documentBack : page === 'announcement' ? 'announcements' :
      page === 'component' ? 'licenses' : page === 'licenses' || page === 'source' ? 'about' : page === 'privacy' || page === 'about' ? 'settings' : 'home');
    if (this.state.page === 'home' && !this.state.consent) this.state.modal = 'consent';
  }
  private title(): string {
    switch (this.state.page) {
      case 'settings': return tr("设置"); case 'privacy': return tr("隐私与授权");
      case 'about': return tr("关于 CrossDesk"); case 'licenses': return tr("开源组件"); case 'component': return this.component?.name ?? '';
      case 'source': return tr("源码与构建说明"); case 'announcements': return tr("通知公告"); case 'announcement': return tr("公告详情");
      case 'document': return this.state.documentTitle; default: return '';
    }
  }
  private deviceId(value: string): string { return /^[0-9 ]+$/.test(value) ? value.replace(/ /g, '') : value; }
  private formatId(value: string): string { return /^[0-9]{1,9}$/.test(value) ? value.replace(/(.{3})(?=.)/g, '$1 ') : value; }
  private policyParagraphs(body: string): string[] {
    const text = body.replace(/\r\n/g, '\n');
    const start = text.indexOf('## 中文\n'), end = start < 0 ? -1 : text.indexOf('## English', start);
    const chinese = currentLanguage() === 0 || currentLanguage() === 3;
    const localized = chinese && start >= 0 && end > start ? text.substring(start + '## 中文\n'.length, end) :
      !chinese && end >= 0 ? text.substring(end + '## English'.length) : text;
    return localized.split(/\n\s*\n/).map((paragraph: string) => paragraph.trim()).filter((paragraph: string) => !!paragraph && paragraph !== '---');
  }
  private openAnnouncement(item: AnnouncementItem): void { this.controller?.inbox.markRead(item); this.state.announcement = item; this.navigate('announcement'); }
  private saveServer(): boolean {
    const saved = this.controller?.saveSettings(this.editingServer, this.editingPort, this.editingProxy, this.proxyRemoteSession) ?? false;
    if (saved) {
      this.editingProxy = this.state.signalingProxy;
      this.proxyRemoteSession = this.state.proxyRemoteSession;
      this.serverExpanded = false;
    }
    return saved;
  }
  private dismissModal(): void {
    if (this.savingPassword) return;
    this.editedPassword = '';
    this.editedBlank = false;
    if (this.state.modal === 'disconnect') {
      if (this.state.disconnectLockRequest !== 0) return;
      this.state.disconnectLockFailed = false;
    }
    if (this.state.modal === 'windowsUnlock') this.controller?.cancelWindowsUnlock();
    if (this.state.modal === 'privacyUnlock') this.controller?.dismissPrivacyUnlock();
    if (this.state.modal === 'password') { this.state.password = ''; this.showPassword = false; }
    this.previewToggle = this.state.previews; this.state.modal = '';
  }
  private confirmModal(): void {
    const modal = this.state.modal; this.state.modal = '';
    if (modal === 'revoke') this.controller?.revoke();
    if (modal === 'previews') { this.controller?.setPreviews(true); this.previewToggle = true; }
    if (modal === 'clearPreviews') this.controller?.clearPreviews();
    if (modal === 'delete') this.controller?.deleteRecent(this.recentId);
    if (modal === 'deleteGroup') this.controller?.deleteGroup(this.groupDeleteScope, this.groupToDelete);
    if (modal === 'deleteAnnouncement' && this.state.announcement) { this.controller?.inbox.dismiss(this.state.announcement); this.navigate('announcements'); }
  }
  @Builder
  SectionTitle(label: string) {
    Text(label).fontSize(13).fontColor(this.theme.secondary).width('100%').padding({ left: 16, top: 12, bottom: 8 })
  }
  @Builder
  Footer(label: string) {
    Text(label).fontSize(12).lineHeight(18).fontColor(this.theme.secondary).width('100%')
      .padding({ left: 16, right: 16, top: 8, bottom: 16 })
  }
  @Builder
  Rule() { Divider().strokeWidth(0.5).color(this.theme.line) }
  @Builder
  ValueRow(label: string, value: string) {
    Row({ space: 16 }) {
      Text(label).fontSize(16).fontColor(this.theme.ink)
      Text(value).fontSize(15).fontColor(this.theme.secondary).layoutWeight(1).textAlign(TextAlign.End).copyOption(CopyOptions.LocalDevice)
    }.constraintSize({ minHeight: 52 }).width('100%').padding({ left: 16, right: 16, top: 14, bottom: 14 })
  }
  @Builder
  Action(label: string, action: () => void, danger: boolean = false) {
    Button(label, { type: ButtonType.Normal, stateEffect: true }).fontSize(16).fontWeight(500)
      .fontColor(danger ? this.theme.red : this.theme.blue).backgroundColor(this.theme.surface)
      .height(48).width('100%').borderRadius(12).onClick(action)
  }
  @Builder
  SettingRow(label: string, detail: string, action: () => void) {
    this.SettingsRowButton({ label: label, detail: detail, action: action, expanded: false })
  }
  @Builder
  SettingsRowButton($$: SettingsRowOptions) {
    Button({ type: ButtonType.Normal, stateEffect: true }) {
      Row({ space: 8 }) {
        Text($$.label).fontSize(16).fontColor(this.theme.ink).layoutWeight(1).textAlign(TextAlign.Start)
        if ($$.detail) { Text($$.detail).fontSize(15).fontColor(this.theme.secondary).maxLines(1).constraintSize({ maxWidth: '46%' }).textOverflow({ overflow: TextOverflow.Ellipsis }) }
        MobileIcon({ name: 'chevron', iconExtent: 16, color: this.theme.mutedIcon }).rotate({ angle: $$.expanded ? 90 : 0 })
      }.width('100%').constraintSize({ minHeight: 52 }).padding({ left: 16, right: 12, top: 12, bottom: 12 })
    }.width('100%').padding(0).backgroundColor(this.theme.surface).borderRadius(0).onClick($$.action).accessibilityText(`${$$.label} ${$$.detail}`)
  }
  @Builder
  ConnectionCard() {
    Column({ space: 16 }) {
      Row({ space: 8 }) {
        Text(tr("远程桌面")).fontSize(20).fontWeight(600).fontColor(this.theme.ink).layoutWeight(1)
        Text(tr("仅观看")).fontSize(14).fontWeight(500).fontColor(this.theme.secondary)
          .onClick(() => { this.state.connectViewOnly = !this.state.connectViewOnly; }).accessibilityLevel('no')
        Toggle({ type: ToggleType.Switch, isOn: this.state.connectViewOnly }).width(36).height(22)
          .selectedColor(this.theme.dark ? this.theme.primary : '#69696E').responseRegion({ x: -4, y: -11, width: 44, height: 44 })
          .onChange((value: boolean) => { this.state.connectViewOnly = value; }).accessibilityText(tr("仅观看"))
      }.width('100%').constraintSize({ minHeight: 44 })
      Row({ space: 10 }) {
        TextInput({ text: this.formatId(this.state.remote), placeholder: tr("设备 ID、IP 或域名") }).type(InputType.Normal)
          .fontSize(20).fontWeight(500).fontColor(this.theme.ink).placeholderColor(this.theme.secondary)
          .height(54).layoutWeight(1).backgroundColor(this.idFocused ? this.theme.focusedInput : this.theme.input).borderRadius(12)
          .border({ width: this.idFocused ? 2 : 1, color: this.idFocused ? this.theme.blue : this.theme.line })
          .padding({ left: 14, right: 14 }).onFocus(() => this.idFocused = true).onBlur(() => this.idFocused = false)
          .onChange((value: string) => this.state.remote = this.deviceId(value)).onSubmit(() => this.controller?.requestConnection(this.state.remote))
        Column() {
          MobilePrimaryButton({ label: tr("连接"), buttonHeight: 54, available: this.state.remote.length > 0,
            action: () => this.controller?.requestConnection(this.state.remote) })
        }.width(96)
      }.width('100%')
    }.padding(18).width('100%').backgroundColor(this.theme.surface).borderRadius(20)
      .border({ width: 0.5, color: this.theme.line }).shadow({ radius: 14, color: '#0E000000', offsetY: 5 })
  }
  private recentActions(id: string): void {
    this.recentScope = this.controller?.scope() ?? '';
    this.recentId = id;
    this.state.modal = 'recentActions';
  }
  private recentDevice(): RecentDevice | undefined {
    return this.state.recent.find((d: RecentDevice) => d.id === this.recentId);
  }
  private recentTitle(): string {
    const device = this.recentDevice();
    return device?.alias || device?.name || this.recentId;
  }
  private async saveRecentPassword(): Promise<void> {
    const controller = this.controller, modal = this.state.modal;
    if (this.savingPassword || !controller || (modal !== 'editConnection' && modal !== 'editUnlock')) return;
    if (controller.scope() !== this.recentScope) { this.dismissModal(); return; }
    this.savingPassword = true;
    let error = '';
    try {
      error = await controller.store.editPassword(this.recentScope, this.recentId, modal === 'editUnlock',
        this.editedPassword, this.editedBlank);
      if (!error) controller.history();
    } catch { error = tr("无法保存密码，请检查系统凭据库后重试。"); }
    this.savingPassword = false;
    if (this.state.modal !== modal) { this.editedPassword = ''; this.editedBlank = false; return; }
    if (error) controller.toast(error);
    else this.dismissModal();
  }
  private editRecent(groups: boolean): void {
    const device = this.state.recent.find((d: RecentDevice) => d.id === this.recentId);
    if (!device) { this.dismissModal(); return; }
    this.selectedGroups = device.groups.slice();
    this.recentDraft = groups ? '' : this.recentTitle();
    this.state.modal = groups ? 'recentGroups' : 'recentName';
  }
  private saveRecentEdit(): void {
    const draft = this.recentDraft.trim();
    if (this.state.modal === 'recentName') this.controller?.editRecent(this.recentId, draft);
    else this.controller?.editRecent(this.recentId, undefined, draft ? this.selectedGroups.concat(draft) : this.selectedGroups);
    this.dismissModal();
  }
  private visibleRecent(): RecentDevice[] {
    const filter = this.state.recentFilter;
    if (filter === undefined) return this.state.recent;
    return this.state.recent.filter((d: RecentDevice) => filter ? d.groups.includes(filter) : d.groups.length === 0);
  }
  private groupFilterLabel(): string {
    return this.state.recentFilter === undefined ? tr("全部设备") : this.state.recentFilter || tr("未分组");
  }
  @Builder
  DeleteGroupMenu() {
    Menu() {
      ForEach(this.state.recentGroups, (name: string) => {
        MenuItem({ content: name }).onClick(() => {
          this.groupDeleteScope = this.controller?.scope() ?? '';
          this.groupToDelete = name;
          this.state.modal = 'deleteGroup';
        })
      }, (name: string) => name)
    }
  }
  @Builder
  WakeEditor() {
    Column({ space: 12 }) {
      this.SheetHeader(tr("远程开机"), this.recentTitle() + ' · ' + this.recentId)
      TextInput({ text: this.state.wakeMac, placeholder: 'MAC' })
        .backgroundColor(this.theme.input).fontColor(this.theme.ink).enabled(!this.state.wakeBusy)
        .onChange((value: string) => this.state.wakeMac = value)
      TextInput({ text: this.state.wakeIp, placeholder: 'IPv4' })
        .backgroundColor(this.theme.input).fontColor(this.theme.ink).enabled(!this.state.wakeBusy)
        .onChange((value: string) => this.state.wakeIp = value)
      if (!this.recentId.includes(':')) {
        Text(tr("唤醒代理 ID（留空则本地发送）")).fontColor(this.theme.secondary).fontSize(14).width('100%')
        TextInput({ text: this.state.wakeProxy, placeholder: 'ID' }).type(InputType.Number)
          .backgroundColor(this.theme.input).fontColor(this.theme.ink).enabled(!this.state.wakeBusy)
          .onChange((value: string) => this.state.wakeProxy = value)
      }
      if (this.state.wakeStatus) { Text(this.state.wakeStatus).fontSize(14).fontColor(this.theme.secondary) }
      if (!this.state.wakeBusy) {
        MobilePrimaryButton({ label: tr("远程开机"), action: () => this.controller?.wake('start') })
        this.Action(tr("保存"), () => this.controller?.wake('save'))
      }
      this.Action(tr("取消"), () => this.dismissModal())
    }.padding(20).width('100%')
  }
  @Builder
  RecentFilterMenu() {
    Menu() {
      MenuItem({ content: tr("全部设备") }).selectIcon(true).selected(this.state.recentFilter === undefined)
        .onClick(() => this.state.recentFilter = undefined)
      MenuItem({ content: tr("未分组") }).selectIcon(true).selected(this.state.recentFilter === '')
        .onClick(() => this.state.recentFilter = '')
      ForEach(this.state.recentGroups, (name: string) => {
        MenuItem({ content: name }).selectIcon(true).selected(this.state.recentFilter === name)
          .onClick(() => this.state.recentFilter = name)
      }, (name: string) => name)
      if (this.state.recentGroups.length) {
        MenuItem({ content: tr("删除分组"), builder: () => this.DeleteGroupMenu() })
      }
    }
  }
  private toggleGroup(group: string): void {
    if (!group) { this.selectedGroups = []; this.recentDraft = ''; }
    else if (this.selectedGroups.includes(group)) this.selectedGroups = this.selectedGroups.filter((name: string) => name !== group);
    else this.selectedGroups = this.selectedGroups.concat(group);
  }
  @Builder
  RecentCard(device: RecentDevice) {
    Column() {
      Stack({ alignContent: Alignment.TopEnd }) {
        Text(device.platform === 'windows' ? 'Windows' : device.platform === 'macos' ? 'macOS' : device.platform === 'linux' ? 'Linux' : tr("远程电脑"))
          .fontSize(19).fontWeight(600).fontColor(Color.White).width('100%').height('100%').textAlign(TextAlign.Center)
        if (this.state.previews && device.preview) { Image(`file://${device.preview}`).objectFit(ImageFit.Cover).width('100%').height('100%') }
        Button({ type: ButtonType.Normal }) {
          Row({ space: 2 }) {
            ForEach([0, 1, 2], () => {
              Row() {}.width(2.5).height(2.5).borderRadius(1.25).backgroundColor($r('sys.color.font_primary'))
            })
          }.width(26).height(17).justifyContent(FlexAlign.Center)
            .backgroundColor($r('sys.color.background_secondary'))
            .border({ width: 0.75, radius: 9, color: $r('sys.color.comp_divider') })
        }.width(44).height(44).padding(0).backgroundColor(Color.Transparent)
          .accessibilityText(tr("更多操作")).onClick(() => this.recentActions(device.id))
      }.aspectRatio(16 / 9).width('100%').backgroundColor(device.platform === 'windows' ? '#316AB7' : device.platform === 'macos' ? '#8057B9' : device.platform === 'linux' ? '#AE642B' : '#677587')
      Column({ space: 4 }) {
        Text(device.alias || device.name || device.id).fontSize(12).fontWeight(600).maxLines(1).textOverflow({ overflow: TextOverflow.Ellipsis }).width('100%')
        if (device.groups.length) {
          Text(device.groups.join(' · ')).fontSize(10).fontColor(this.theme.secondary).maxLines(1).textOverflow({ overflow: TextOverflow.Ellipsis }).width('100%')
        }
        Row({ space: 4 }) {
          Text(device.id.includes(':') ? device.id : `ID ${device.id}`).fontSize(10).fontColor(this.theme.secondary).layoutWeight(1)
          if (device.remember && !device.savedPasswordRejected) { MobileIcon({ name: 'key', iconExtent: 11, color: this.theme.secondary }).accessibilityText(tr("已保存密码")) }
          Text(device.id.includes(':') ? 'IP' : this.controller?.presence.online(device.id, this.controller?.now() ?? 0) ? tr("在线") : tr("离线")).fontSize(10)
            .fontColor(this.controller?.presence.online(device.id, this.controller?.now() ?? 0) ? this.theme.green : this.theme.secondary)
        }.width('100%')
      }.padding(9).width('100%')
    }.width('100%').backgroundColor(this.theme.surface).border({ width: 0.5, color: this.theme.line }).borderRadius(14).clip(true)
      .onClick(() => this.controller?.requestConnection(device.id))
      .gesture(LongPressGesture().onAction(() => this.recentActions(device.id)))
  }
  @Builder
  Recent() {
    Column({ space: 14 }) {
      Row() {
        Text(tr("最近连接")).fontSize(20).fontWeight(600).fontColor(this.theme.ink).layoutWeight(1)
        if (this.state.recent.length) {
          Text(tr("{0} 台设备", [String(this.visibleRecent().length)])).fontSize(12).fontColor(this.theme.secondary)
          Button(this.groupFilterLabel() + ' ▾', { type: ButtonType.Normal })
            .fontSize(13).fontColor(this.theme.blue).backgroundColor(Color.Transparent)
            .constraintSize({ maxWidth: '40%', minHeight: 44 }).margin({ left: 6 })
            .accessibilityText(tr("分组") + ' · ' + this.groupFilterLabel())
            .bindMenu(this.RecentFilterMenu())
        }
      }.width('100%')
      if (this.state.recent.length === 0) {
        Column() {
          MobileIcon({ name: 'history', iconExtent: 34, color: this.theme.mutedIcon })
          Text(tr("还没有连接记录")).fontSize(17).fontWeight(600).fontColor(this.theme.ink).margin({ top: 12, bottom: 8 })
          Text(tr("成功连接后，这里会显示最近的远程设备。")).fontSize(13).lineHeight(19).fontColor(this.theme.secondary).textAlign(TextAlign.Center)
        }.layoutWeight(1).width('100%').justifyContent(FlexAlign.Center).padding({ left: 6, right: 6 })
      } else if (!this.visibleRecent().length) {
        Text(tr("该分组暂无近期连接")).fontSize(14).fontColor(this.theme.secondary).layoutWeight(1)
      } else {
        Scroll() {
          GridRow({ columns: { xs: 1, sm: 2, md: 3, lg: 4 }, breakpoints: { value: ['300vp', '564vp', '756vp'], reference: BreakpointsReference.ComponentSize }, gutter: 12 }) {
            ForEach(this.visibleRecent(), (device: RecentDevice) => { GridCol() { this.RecentCard(device) } },
              (device: RecentDevice) => JSON.stringify(device) + this.controller?.presence.online(device.id, this.controller?.now() ?? 0))
          }.width('100%')
        }.layoutWeight(1).width('100%').align(Alignment.Top).scrollBar(BarState.Off)
      }
    }.padding(16).width('100%').height('100%').backgroundColor(this.theme.surface).borderRadius(18).border({ width: 0.5, color: this.theme.line })
  }
  @Builder
  Home() {
    Column() {
      Row({ space: 12 }) {
        Button({ type: ButtonType.Normal }) {
          Row({ space: 6 }) {
            Row() {}.width(6).height(6).borderRadius(3).backgroundColor(this.state.signal === 1 ? this.theme.green : this.theme.secondary)
            Text(this.state.signalText).fontSize(12).fontWeight(600).fontColor(this.state.signal === 1 ? this.theme.green : this.theme.secondary)
          }
        }.padding({ left: 11, right: 11 }).height(34).backgroundColor(this.theme.surface).borderRadius(17).onClick(() => this.controller?.reconnect())
        Blank()
        Stack({ alignContent: Alignment.TopEnd }) {
          MobileIconButton({ icon: 'envelope', label: tr("通知公告"), action: () => this.navigate('announcements') })
          if (this.state.unread > 0) {
            Text(this.state.unread > 99 ? '99+' : `${this.state.unread}`).fontSize(10).fontWeight(600).fontColor(Color.White)
              .textAlign(TextAlign.Center).padding({ left: 4, right: 4 }).constraintSize({ minWidth: 16 }).height(16)
              .backgroundColor(this.theme.dangerFill).borderRadius(8).translate({ x: 5, y: -3 }).hitTestBehavior(HitTestMode.None)
          }
        }
        Stack({ alignContent: Alignment.TopEnd }) {
          MobileIconButton({ icon: 'settings', label: tr("设置"), action: () => this.navigate('settings') })
          if (this.state.update) {
            Text('!').fontSize(10).fontWeight(600).fontColor(Color.White).textAlign(TextAlign.Center).width(16).height(16)
              .backgroundColor(this.theme.dangerFill).borderRadius(8).translate({ x: 5, y: -3 }).hitTestBehavior(HitTestMode.None)
          }
        }
      }.padding({ left: 20, right: 20 }).height(56).width('100%').constraintSize({ maxWidth: 1200 })
      Scroll() {
        if (this.viewWidth >= 900) {
          Row({ space: 24 }) {
            Column() { this.ConnectionCard() }.width(360)
            Column() { this.Recent() }.layoutWeight(1).height('100%')
          }.alignItems(VerticalAlign.Top).width('100%').constraintSize({ maxWidth: 1200 })
            .height(Math.max(360, this.viewHeight - 56)).padding({ left: 20, right: 20, top: 24, bottom: 12 })
        } else {
          Column({ space: 20 }) {
            this.ConnectionCard()
            Column() { this.Recent() }.layoutWeight(1).width('100%')
          }.width('100%').height(Math.max(440, this.viewHeight - 56)).padding({ left: 20, right: 20, top: 24, bottom: 12 })
        }
      }.layoutWeight(1).width('100%').align(Alignment.Top).scrollBar(BarState.Off)
    }.width('100%').height('100%')
  }
  @Builder
  PreviewRow() {
    Row({ space: 12 }) {
      Text(tr("保存远程画面预览")).fontSize(16).fontColor(this.theme.ink).layoutWeight(1)
      Toggle({ type: ToggleType.Switch, isOn: this.previewToggle }).selectedColor(this.theme.switchFill)
        .onChange((value: boolean) => {
          this.previewToggle = value;
          if (value && !this.state.previews) this.state.modal = 'previews';
          else if (!value) this.controller?.setPreviews(false);
        }).accessibilityText(tr("保存远程画面预览"))
    }.constraintSize({ minHeight: 52 }).padding({ left: 16, right: 16, top: 8, bottom: 8 }).width('100%')
  }
  private qualityLabels(): string[] {
    return [tr("低"), tr("中"), tr("高")].map((label: string, index: number) =>
      index === this.state.recommendedQuality ? tr("{0}（推荐）", [label]) : label);
  }
  @Builder
  SettingsToggle(title: string, value: boolean, help: string, changed: (value: boolean) => void) {
    Row() {
      Text(title).fontSize(16).fontColor(this.theme.ink).layoutWeight(1)
      Toggle({ type: ToggleType.Switch, isOn: value }).selectedColor(this.theme.switchFill)
        .onChange(changed).accessibilityText(title).accessibilityDescription(help)
    }.width('100%').constraintSize({ minHeight: 44 })
      .gesture(LongPressGesture().onAction(() => { if (help) this.controller?.toast(help); }))
  }
  @Builder
  ClipboardSettings() {
    this.SettingsToggle(tr("双向自动同步文本剪贴板"), this.state.clipboardSync, '',
      (value: boolean) => this.controller?.setClipboardSync(value))
    Text(tr("默认开启。返回前台时会发送新复制的文本。远端复制的文本会覆盖本机剪贴板。"))
      .fontSize(13).fontColor(this.theme.secondary).width('100%')
  }
  private profileLabel(device?: RecentDevice): string {
    if (!device) return tr("全局默认设置");
    const name = device.alias || device.name;
    return name && name !== device.id ? name + ' · ' + this.formatId(device.id) : this.formatId(device.id);
  }
  @Builder
  ProfileMenu() {
    Menu() {
      MenuItem({ content: tr("全局默认设置") }).selectIcon(true).selected(!this.state.profileDevice)
        .onClick(() => { this.controller?.selectProfile(''); })
      ForEach(this.state.recent, (device: RecentDevice) => {
        MenuItem({ content: this.profileLabel(device) }).selectIcon(true).selected(this.state.profileDevice === device.id)
          .onClick(() => { this.controller?.selectProfile(device.id); })
      }, (device: RecentDevice) => device.id)
    }
  }
  @Builder
  Settings() {
    Column() {
      if (!this.state.profileDevice) {
        this.SectionTitle(tr("主题模式"))
        Column() {
          MobileSegment({ labels: [tr("跟随系统主题"), tr("亮色"), tr("暗色")],
            selection: MobileAppearance.modes.indexOf(this.theme.mode), changed: (index: number) => this.changeTheme(index) })
        }.padding({ left: 12, right: 12, top: 8, bottom: 8 }).width('100%').backgroundColor(this.theme.surface)
          .borderRadius(26).border({ width: 0.5, color: this.theme.line })
      }
      this.SectionTitle(tr("会话设置"))
      Column() {
        Button(this.profileLabel(this.state.recent.find((d: RecentDevice) => d.id === this.state.profileDevice)) + ' ▾',
          { type: ButtonType.Normal }).width('100%').constraintSize({ minHeight: 44 })
          .fontSize(16).fontColor(this.theme.blue).backgroundColor(Color.Transparent).bindMenu(this.ProfileMenu())
        if (this.state.profileDevice) {
          this.Rule()
          this.SettingsToggle(tr("使用设备专属设置"), this.state.devicePreferencesEnabled, '',
            (value: boolean) => this.controller?.setDevicePreferencesEnabled(value))
        }
      }.padding(12).width('100%').backgroundColor(this.theme.surface).borderRadius(26).border({ width: 0.5, color: this.theme.line })
      if (!this.state.profileDevice || this.state.devicePreferencesEnabled) { this.SessionSettings() }
      if (!this.state.profileDevice) { this.ApplicationSettings() }
    }.width('100%')
  }
  @Builder
  SessionSettings() {
    Column() {
      this.SectionTitle(tr("鼠标控制"))
      Column() {
        Text(tr("控制模式")).fontSize(14).fontColor(this.theme.ink).width('100%').margin({ bottom: 4 })
        MobileSegment({ labels: [tr("相对位置"), tr("绝对位置")], selection: this.state.relative ? 0 : 1,
          changed: (i: number) => this.controller?.setRelative(i === 0) })
        this.Footer(tr("单指轻点左击，滑动移动光标，长按后拖动。双指轻点右击，滑动滚动，捏合缩放。放大后三指平移画面。"))
        Text(tr("虚拟鼠标")).fontSize(14).fontColor(this.theme.ink).width('100%').margin({ top: 12, bottom: 4 })
        MobileSegment({ labels: [tr("显示"), tr("隐藏")], selection: this.state.virtualMouseVisible ? 0 : 1,
          changed: (i: number) => this.controller?.setVirtualMouseVisible(i === 0) })
        this.SettingsToggle(tr("固定虚拟鼠标指针"), this.state.fixedMousePointer, '',
          (value: boolean) => this.controller?.setFixedMousePointer(value))
        this.SettingsToggle(tr("虚拟鼠标按键跟随指针"), this.state.mouseBarFollowsPointer, '',
          (value: boolean) => this.controller?.setMouseBarFollowsPointer(value))
        this.SettingsToggle(tr("翻转滚轮方向"), this.state.invertWheel, '',
          (value: boolean) => this.controller?.setInvertWheel(value))
        this.SettingsToggle(tr("游戏模式"), this.state.gameMode, '', (value: boolean) => this.controller?.setGameMode(value))
        this.SettingsToggle(tr("原生触控"), this.state.nativeTouch, '', (value: boolean) => this.controller?.setNativeTouch(value))
      }.padding(12).width('100%').backgroundColor(this.theme.surface).borderRadius(26).border({ width: 0.5, color: this.theme.line })
      this.SectionTitle(tr("键盘"))
      Column() {
        this.SettingsToggle(tr("点击输入框自动弹出键盘"), this.state.autoKeyboard, '', (value: boolean) => this.controller?.setAutoKeyboard(value))
      }.padding(12).width('100%').backgroundColor(this.theme.surface).borderRadius(26).border({ width: 0.5, color: this.theme.line })
      this.SectionTitle(tr("剪贴板"))
      Column() {
        this.ClipboardSettings()
      }.padding(12).width('100%').backgroundColor(this.theme.surface).borderRadius(26).border({ width: 0.5, color: this.theme.line })
      Column() {
        this.SectionTitle(tr("光标贴边时画面行为"))
      }.width('100%').accessibilityGroup(true).accessibilityDescription(tr("双指滚动远程页面。放大后可用三指拖动画面。"))
        .gesture(LongPressGesture().onAction(() => this.controller?.toast(tr("双指滚动远程页面。放大后可用三指拖动画面。"))))
      Column() {
        TabSegmentButtonV2({
          items: new SegmentButtonV2Items([{ text: tr("自动平移") }, { text: tr("保持原位") }]),
          selectedIndex: this.state.fixedPicture ? 1 : 0,
          $selectedIndex: (index: number) => this.controller?.setFixedPicture(index === 1),
          buttonMinHeight: LengthMetrics.vp(32), itemMinHeight: LengthMetrics.vp(28), buttonPadding: LengthMetrics.vp(2),
          buttonBorderRadius: LengthMetrics.vp(9), itemBorderRadius: LengthMetrics.vp(7),
          buttonBackgroundColor: ColorMetrics.resourceColor(this.theme.control), itemSelectedBackgroundColor: ColorMetrics.resourceColor(this.theme.selection),
          itemFontSize: LengthMetrics.fp(12), itemSelectedFontSize: LengthMetrics.fp(12),
          itemFontColor: ColorMetrics.resourceColor(this.theme.ink), itemSelectedFontColor: ColorMetrics.resourceColor(this.theme.selectionText)
        }).width('100%')
      }.padding(12).width('100%').backgroundColor(this.theme.surface).borderRadius(26).border({ width: 0.5, color: this.theme.line })
      this.SectionTitle(tr("画面偏好"))
      Column() {
        Text(tr("偏好模式")).fontSize(14).fontColor(this.theme.ink).width('100%').margin({ bottom: 4 })
        MobileSegment({ labels: [tr("帧率优先"), tr("画质优先"), tr("平衡")], selection: this.state.videoPreference,
          changed: (i: number) => this.controller?.setPreference(i) })
        Text(tr("画面质量")).fontSize(14).fontColor(this.theme.ink).width('100%').margin({ top: 12, bottom: 4 })
        MobileSegment({ labels: this.qualityLabels(), selection: this.state.defaultQuality >= 0 ? this.state.defaultQuality : this.state.recommendedQuality,
          changed: (i: number) => this.controller?.setDefaultQuality(i) })
        Text(tr("画面采集帧率")).fontSize(14).fontColor(this.theme.ink).width('100%').margin({ top: 12, bottom: 4 })
        MobileSegment({ labels: videoFrameRates.map((rate: number) => rate + ' fps'), selection: videoFrameRates.indexOf(this.state.defaultRate),
          changed: (i: number) => this.controller?.setDefaultRate(videoFrameRates[i]) })
      }.padding(12).width('100%').backgroundColor(this.theme.surface).borderRadius(26).border({ width: 0.5, color: this.theme.line })
      this.SectionTitle(tr("屏幕方向"))
      Column() {
        this.SettingsToggle(tr("自动旋转屏幕"), this.state.autoRotate,
          tr("手机全屏会话中，开启后画面随手机旋转，不受系统方向锁定影响。关闭后锁定当前方向。"),
          (value: boolean) => this.controller?.setAutoRotate(value))
      }.padding({ left: 16, right: 16, top: 4, bottom: 4 }).width('100%').backgroundColor(this.theme.surface)
        .borderRadius(26).border({ width: 0.5, color: this.theme.line })
    }.width('100%')
  }
  @Builder
  ServerField(label: string, value: string, hint: string, type: InputType, changed: (value: string) => void) {
    Column({ space: 6 }) {
      Text(label).fontSize(14).fontColor(this.theme.ink).width('100%').textAlign(TextAlign.Start)
      TextInput({ text: value, placeholder: hint }).type(type).fontSize(17).height(48).width('100%')
        .padding({ left: 14, right: 14 }).borderRadius(12).backgroundColor(this.theme.input)
        .fontColor(this.theme.ink).placeholderColor(this.theme.secondary).accessibilityText(label).onChange(changed)
    }.width('100%')
  }
  @Builder
  ServerSettings() {
    Column() {
      this.SettingsToggle(tr("强制中继连接"), this.state.forceRelay, '',
        (value: boolean) => this.controller?.setForceRelay(value))
      this.Rule()
      this.SettingsRowButton({
        label: tr("服务器"), detail: this.customServer ? tr("自定义") : tr("默认"), expanded: this.serverExpanded,
        action: () => { if (this.serverExpanded) this.saveServer(); else this.serverExpanded = true; }
      })
      if (this.serverExpanded) {
        this.Rule()
        Column() {
          Row({ space: 12 }) {
            Text(tr("使用自定义服务器")).fontSize(16).fontColor(this.theme.ink).layoutWeight(1)
            Toggle({ type: ToggleType.Switch, isOn: this.customServer }).selectedColor(this.theme.switchFill)
              .margin(0).onChange((value: boolean) => {
                this.customServer = value;
                if (!value) { this.editingServer = 'api.crossdesk.cn'; this.editingPort = '9099'; }
              }).accessibilityText(tr("使用自定义服务器"))
          }.constraintSize({ minHeight: 48 }).width('100%')
          Column({ space: 12 }) {
            if (this.customServer) {
              this.ServerField(tr("服务器地址"), this.editingServer, 'server.example.com', InputType.Normal,
                (value: string) => this.editingServer = value)
              this.ServerField(tr("服务器端口"), this.editingPort, '9099', InputType.Number,
                (value: string) => this.editingPort = value)
            }
            Row({ space: 12 }) {
              Text(tr("远控数据也使用代理")).layoutWeight(1)
              Toggle({ type: ToggleType.Switch, isOn: this.proxyRemoteSession })
                .onChange((value: boolean) => { this.proxyRemoteSession = value; }).accessibilityText(tr("远控数据也使用代理"))
            }.width('100%')
            this.ServerField(tr("网络代理"), this.editingProxy, 'proxy:8080', InputType.Normal,
              (value: string) => this.editingProxy = value)
          }.width('100%')
          Text(tr("留空时直接连接。")).fontSize(13).fontColor(this.theme.secondary)
            .width('100%').textAlign(TextAlign.Start).margin({ top: 6 })
        }.width('100%').padding({ left: 16, right: 16, bottom: 12 })
        this.Rule()
        this.Action(tr("完成"), () => { this.saveServer(); })
      }
    }.width('100%').backgroundColor(this.theme.surface).borderRadius(26).clip(true)
      .border({ width: 0.5, color: this.theme.line }).margin({ top: 28 })
  }
  @Builder
  ApplicationSettings() {
    Column() {
      Column() {
        this.SettingsToggle(tr("切换应用时进入画中画"), this.state.autoPictureInPicture, '',
          (value: boolean) => this.controller?.setAutoPictureInPicture(value))
      }.padding({ left: 16, right: 16, top: 4, bottom: 4 }).width('100%').backgroundColor(this.theme.surface)
        .borderRadius(26).border({ width: 0.5, color: this.theme.line }).margin({ top: 28 })
      this.ServerSettings()
      Text(this.state.identity ? tr("本机 ID  {0}", [String(this.formatId(this.state.identity))]) : this.state.signalText).fontSize(12).fontColor(this.theme.secondary)
        .textAlign(TextAlign.Center).padding({ left: 16, right: 16, top: 12 }).width('100%').copyOption(CopyOptions.LocalDevice)
      Text(tr("本设备仅作为控制端使用，无访问密码")).fontSize(12).fontColor(this.theme.secondary)
        .textAlign(TextAlign.Center).padding({ left: 16, right: 16, top: 4, bottom: 16 }).width('100%')
      this.SectionTitle(tr("本机配对信息"))
      Column() {
        this.SettingRow(tr("查看指纹"), '', () => this.controller?.pairingInfo(false))
        if (this.state.trustFingerprint) {
          Text(this.state.trustFingerprint).fontSize(14).fontFamily('monospace').fontColor(this.theme.secondary)
            .padding(16).width('100%').copyOption(CopyOptions.LocalDevice)
        }
        this.Rule()
        this.SettingRow(tr("复制配对信息"), '', () => this.controller?.pairingInfo(true))
      }.width('100%').backgroundColor(this.theme.surface).borderRadius(26).clip(true).border({ width: 0.5, color: this.theme.line })
      Text(tr("将配对信息添加到被控端的可信设备列表，并核对指纹。"))
        .fontSize(12).fontColor(this.theme.secondary).width('100%').padding({ left: 16, right: 16, top: 8, bottom: 12 })
      this.SectionTitle(tr("隐私"))
      Column() {
        this.SettingRow(tr("隐私与授权"), this.state.consent ? tr("已授权") : tr("未授权"), () => this.navigate('privacy'))
        this.Rule()
        this.PreviewRow()
        this.Rule()
        Button({ type: ButtonType.Normal }) { Text(tr("清除预览图")).fontSize(16).fontColor(this.theme.red).width('100%').textAlign(TextAlign.Start) }
          .height(48).width('100%').padding({ left: 16 }).backgroundColor(this.theme.surface)
          .onClick(() => this.state.modal = 'clearPreviews')
      }.width('100%').backgroundColor(this.theme.surface).borderRadius(26).clip(true).border({ width: 0.5, color: this.theme.line })
      Column() { this.SettingRow(tr("关于"), this.state.update ? tr("新版本 ●") : '', () => this.navigate('about')) }
        .width('100%').backgroundColor(this.theme.surface).borderRadius(26).clip(true).border({ width: 0.5, color: this.theme.line }).margin({ top: 28 })
    }.width('100%')
  }
  @Builder
  Privacy() {
    Column() {
      Column() {
        this.ValueRow(tr("授权状态"), this.state.consent ? tr("已授权") : tr("未授权"))
        this.Rule()
        this.SettingRow(tr("隐私政策"), '', () => this.controller?.document('PRIVACY.md', tr("隐私政策"), 'privacy'))
      }.width('100%').backgroundColor(this.theme.surface).borderRadius(12).clip(true).border({ width: 0.5, color: this.theme.line })
      this.Footer(tr("设备身份及选择保存的访问密码加密保存在本机。画面预览默认关闭，开启后从下一次连接起保存。剪贴板内容在结束会话时清除。离开应用后通过画中画或后台任务保持会话，可随时返回应用断开。"))
      if (this.state.consent) { this.Action(tr("撤回联网授权"), () => this.state.modal = 'revoke', true) }
      else { MobilePrimaryButton({ label: tr("阅读并授权"), action: () => this.state.modal = 'consent' }) }
    }.width('100%')
  }
  @Builder
  About() {
    Column() {
      Column() {
        this.ValueRow(tr("版本"), this.state.version)
        this.SettingRow(tr("复制诊断 ID"), '', () => this.controller?.copyDiagnostics(false))
        this.SettingRow(tr("复制最近故障信息"), '', () => this.controller?.copyDiagnostics(true))
        if (this.state.update) { this.Rule(); this.SettingRow(tr("新版本可用"), `v${this.state.update}`, () => this.controller?.platform.openLink('https://crossdesk.cn')) }
        if (this.state.updateStatus) { this.Footer(this.state.updateStatus) }
        this.Rule()
        this.Action(tr("检查更新"), () => this.controller?.checkLocal(true))
      }.width('100%').backgroundColor(this.theme.surface).borderRadius(12).clip(true).border({ width: 0.5, color: this.theme.line })
      Column() {
        this.SettingRow(tr("软件许可"), 'GPL-3.0-only', () => this.controller?.document('LICENSE', tr("软件许可")))
        this.Rule()
        this.SettingRow(tr("开源软件权利说明"), '', () => this.controller?.document('OPEN_SOURCE_NOTICE.txt', tr("开源软件权利说明")))
        this.Rule()
        this.SettingRow(tr("开源组件"), '', () => this.navigate('licenses'))
        this.Rule()
        this.SettingRow(tr("源码与构建说明"), '', () => this.navigate('source'))
      }.backgroundColor(this.theme.surface).borderRadius(12).clip(true).width('100%').border({ width: 0.5, color: this.theme.line }).margin({ top: 28 })
      this.Footer(tr("许可与版权声明可离线查阅。"))
    }.width('100%')
  }
  @Builder
  Announcements() {
    Column({ space: 12 }) {
      if (!this.state.consent) { Text(tr("同意联网后可查看公告")).fontSize(14); this.Action(tr("查看联网说明"), () => this.state.modal = 'consent') }
      if (this.controller?.inbox.failed) { this.Action(tr("加载失败，点击重试"), () => this.controller?.inbox.refresh()) }
      if (this.controller?.inbox.loading) { LoadingProgress().width(28).height(28) }
      if (this.state.announcementSaveFailed) { Text(tr("已读或删除状态保存失败，请重试")).fontSize(12).fontColor(this.theme.red) }
      Row({ space: 8 }) {
        Text(tr("共 {0} 条 · {1} 条未读", [String(this.state.announcementTotal), String(this.state.unread)]))
          .fontSize(13).fontColor(this.theme.secondary).layoutWeight(1)
        if (this.state.unread > 0) {
          Button({ type: ButtonType.Normal }) {
            Text(tr("全部已读")).fontSize(14).fontWeight(500).fontColor(this.theme.blue).textAlign(TextAlign.End)
          }.constraintSize({ minWidth: 48, maxWidth: '50%', minHeight: 48 }).padding(0).backgroundColor(Color.Transparent)
            .accessibilityText(tr("全部已读")).onClick(() => this.controller?.inbox.markAllRead())
        }
      }.width('100%').constraintSize({ minHeight: 48 }).padding({ left: 16, right: 16 })
      if (!this.state.announcements.length && this.controller?.inbox.loaded && !this.controller?.inbox.loading) { Text(tr("暂无公告")).fontSize(16).fontColor(this.theme.secondary).padding(40) }
      ForEach(this.state.announcements, (item: AnnouncementItem) => {
        Column({ space: 8 }) {
          Row({ space: 8 }) { if (!item.read) { Row() {}.width(6).height(6).borderRadius(3).backgroundColor(this.theme.blue) } Text(item.title).fontSize(17).fontWeight(600).layoutWeight(1) }.width('100%')
          Text(new Date(item.updated_at * 1000).toLocaleDateString()).fontSize(12).fontColor(this.theme.secondary).width('100%')
          Text(item.body).fontSize(13).fontColor(this.theme.secondary).maxLines(2).textOverflow({ overflow: TextOverflow.Ellipsis }).width('100%')
        }.padding(18).width('100%').backgroundColor(this.theme.surface).borderRadius(18).border({ width: 0.5, color: this.theme.line })
          .onClick(() => this.openAnnouncement(item)).gesture(LongPressGesture().onAction(() => { this.state.announcement = item; this.state.modal = 'deleteAnnouncement'; }))
      }, (item: AnnouncementItem) => `${item.id}:${item.revision}:${item.read}`)
      if (this.state.announcementTotal > this.state.announcements.length) { this.Action(tr("加载更多"), () => this.controller?.inbox.more()) }
    }.width('100%')
  }
  @Builder
  Content() {
    if (this.state.page === 'settings') { this.Settings() }
    else if (this.state.page === 'privacy') { this.Privacy() }
    else if (this.state.page === 'about') { this.About() }
    else if (this.state.page === 'announcements') { this.Announcements() }
    else if (this.state.page === 'announcement') {
      Column({ space: 16 }) {
        Text(this.state.announcement?.title ?? '').fontSize(24).fontWeight(600).width('100%').copyOption(CopyOptions.LocalDevice)
        if (this.state.announcement && !this.state.announcement.body) {
          if (this.controller?.inbox.loading) { LoadingProgress().width(24).height(24) }
          else if (this.controller?.inbox.connected) {
            this.Action(tr("重试"), () => {
              if (this.state.announcement) this.controller?.inbox.markRead(this.state.announcement)
            })
          }
        }
        Text() {
          ForEach(announcementSpans(this.state.announcement?.body ?? ''), (part: AnnouncementSpan) => {
            if (part.url) {
              Span(part.text).fontColor(this.theme.blue).onClick(() => this.controller?.platform.openLink(part.url))
            } else { Span(part.text) }
          })
        }.fontSize(16).lineHeight(25).width('100%').copyOption(CopyOptions.LocalDevice)
        this.Action(tr("删除公告"), () => this.state.modal = 'deleteAnnouncement', true)
      }.width('100%')
    } else if (this.state.page === 'document') {
      if (this.state.documentTitle === tr("隐私政策")) { this.PolicyText(this.state.documentText) }
      else {
      Column({ space: 12 }) {
        ForEach(this.state.documentText.match(/[\s\S]{1,4000}/g) ?? [], (paragraph: string) => {
          Text(paragraph).fontSize(15).lineHeight(24).width('100%').copyOption(CopyOptions.LocalDevice)
        })
      }.width('100%')
      }
    } else if (this.state.page === 'licenses') {
      Column() {
        this.SectionTitle(tr("OpenFEC 告知"))
        Column() { this.Footer(tr("OpenFEC 提供前向纠错能力，遵循 CeCILL-C 1.0 许可。其许可规定了有限保证及责任限制，请阅读组件详情。")) }
          .width('100%').backgroundColor(this.theme.surface).borderRadius(12).border({ width: 0.5, color: this.theme.line })
        Column() {
          ForEach(this.licenses, (component: LicenseComponent, index: number) => {
            if (index > 0) { this.Rule() }
            Button({ type: ButtonType.Normal }) {
              Row({ space: 12 }) {
                Column({ space: 4 }) {
                  Text(component.name).fontSize(16).fontColor(this.theme.ink).width('100%')
                  Text(component.license).fontSize(12).fontColor(this.theme.secondary).width('100%')
                }.layoutWeight(1).alignItems(HorizontalAlign.Start)
                MobileIcon({ name: 'chevron', iconExtent: 16, color: this.theme.mutedIcon })
              }.width('100%').padding({ left: 16, right: 12, top: 12, bottom: 12 })
            }.width('100%').padding(0).backgroundColor(this.theme.surface).onClick(() => { this.component = component; this.navigate('component'); })
          }, (component: LicenseComponent) => component.id)
        }.width('100%').backgroundColor(this.theme.surface).borderRadius(12).clip(true).border({ width: 0.5, color: this.theme.line }).margin({ top: 28 })
        this.Footer(tr("各组件遵循所列开源许可证。许可与版权声明可离线查阅，查看源码需要网络连接。"))
      }.width('100%')
    } else if (this.state.page === 'component') {
      Column() {
        Column() {
          this.ValueRow(tr("版本"), this.component?.version ?? '')
          this.Rule()
          this.ValueRow(tr("许可"), this.component?.license ?? '')
          this.Rule()
          this.SettingRow(tr("查看源码"), '', () => this.controller?.platform.openLink(this.component?.sourceURL ?? ''))
        }.width('100%').backgroundColor(this.theme.surface).borderRadius(12).clip(true).border({ width: 0.5, color: this.theme.line })
        this.SectionTitle(tr("许可与版权声明"))
        Column() {
          ForEach(this.component?.documents ?? [], (document: LicenseDocument, index: number) => {
            if (index > 0) { this.Rule() }
            this.SettingRow(document.title, '', () => this.controller?.document(document.asset, document.title, 'component'))
          })
        }.width('100%').backgroundColor(this.theme.surface).borderRadius(12).clip(true).border({ width: 0.5, color: this.theme.line })
      }.width('100%')
    } else if (this.state.page === 'source') {
      Column() {
        this.SectionTitle(tr("本版本源码与构建说明"))
        Column() {
          this.ValueRow(tr("源码版本"), (this.source?.revision ?? '').substring(0, 12))
          this.Rule()
          this.ValueRow('MiniRTC', (this.source?.miniRTCRevision ?? '').substring(0, 12))
          if (this.source?.isModified) { this.Rule(); this.Footer(tr("开发版本包含尚未发布的修改，以下链接为基础版本源码。")) }
          this.Rule()
          this.SettingRow(tr("查看源码"), '', () => this.controller?.platform.openLink(this.source?.sourceURL ?? ''))
        }.width('100%').backgroundColor(this.theme.surface).borderRadius(12).clip(true).border({ width: 0.5, color: this.theme.line })
        this.SectionTitle(tr("构建文档"))
        Column() {
          ForEach(this.source?.buildDocuments ?? [], (document: LicenseDocument, index: number) => {
            if (index > 0) { this.Rule() }
            this.SettingRow(document.title, '', () => this.controller?.document(document.asset, document.title, 'source'))
          })
        }.width('100%').backgroundColor(this.theme.surface).borderRadius(12).clip(true).border({ width: 0.5, color: this.theme.line })
      }.width('100%')
    }
  }
  @Builder
  SheetHeader(title: string, subtitle: string = '') {
    Row({ space: 12 }) {
      Column({ space: 5 }) {
        Text(title).fontSize(22).fontWeight(600).fontColor(this.theme.ink).width('100%')
        if (subtitle) { Text(subtitle).fontSize(15).fontColor(this.theme.secondary).width('100%') }
      }.layoutWeight(1)
      MobileIconButton({ icon: 'close', label: tr("关闭"), iconExtent: 36, iconSize: 20, action: () => this.dismissModal() })
    }.width('100%')
  }
  @Builder
  PasswordSheet() {
    Scroll() {
      Column() {
        Row() {}.width(36).height(5).backgroundColor(this.theme.dark ? this.theme.line : '#C6C6CB').borderRadius(3).margin({ bottom: 20 })
        this.SheetHeader(tr("连接远程桌面"), this.state.remote.includes(':') ? this.state.remote : tr("对端 ID  {0}", [String(this.formatId(this.state.remote))]))
        Row() {
          TextInput({ text: this.state.password, placeholder: this.state.remote.includes(':') ? tr("IP 直连密码") : tr("访问密码") }).type(this.showPassword ? InputType.Normal : InputType.Password)
            .fontColor(this.theme.ink).placeholderColor(this.theme.secondary).showPasswordIcon(false).maxLength(128).fontSize(17).height(50).layoutWeight(1).backgroundColor(Color.Transparent)
            .padding({ left: 14, right: 4 }).onChange((value: string) => this.state.password = value).onSubmit(() => this.controller?.begin(this.state.password))
          MobileIconButton({ icon: this.showPassword ? 'eye_off' : 'eye', label: this.showPassword ? tr("隐藏密码") : tr("显示密码"), iconExtent: 44,
            action: () => this.showPassword = !this.showPassword })
        }.width('100%').backgroundColor(this.theme.surface).borderRadius(10).border({ width: 0.5, color: this.theme.line }).margin({ top: 18 })
        if (this.state.notice && !this.state.remote.includes(':')) {
          this.Action(tr("复制最近故障信息"), () => this.controller?.copyDiagnostics(true))
        }
        if (this.state.notice) { Text(this.state.notice).fontSize(13).fontColor(this.theme.red).width('100%').copyOption(CopyOptions.LocalDevice).margin({ top: 8 }) }
        Row({ space: 12 }) {
          Column({ space: 3 }) {
            Text(tr("保存密码")).fontSize(15).fontWeight(600).fontColor(this.theme.ink).width('100%')
            Text(tr("密码将加密保存在此设备上")).fontSize(11).fontColor(this.theme.secondary).width('100%')
          }.layoutWeight(1)
          Toggle({ type: ToggleType.Switch, isOn: this.state.remember }).selectedColor(this.theme.switchFill)
            .onChange((value: boolean) => this.state.remember = value).accessibilityText(tr("保存密码"))
        }.width('100%').margin({ top: 18, bottom: 18 })
        MobilePrimaryButton({ label: this.state.changedHostKey ? tr("连接新设备") : tr("连接"), available: this.state.password.length > 0, action: () => this.controller?.begin(this.state.password) })
      }.padding({ left: 22, right: 22, top: 10, bottom: 22 }).width('100%')
    }.width(this.viewWidth < 600 ? '100%' : Math.min(520, this.viewWidth - 48)).constraintSize({ maxHeight: this.viewHeight * 0.92 })
      .backgroundColor(this.theme.background).borderRadius(24).scrollBar(BarState.Off)
      .shadow({ radius: 28, color: '#18000000', offsetY: 8 })
  }
  @Builder
  PolicyText(body: string) {
    Column({ space: 14 }) {
      ForEach(this.policyParagraphs(body), (paragraph: string) => {
        Text(paragraph.replace(/^#+\s*/, '').replace(/\*\*/g, '')).fontSize(paragraph.startsWith('更新日期：') ? 12 : 16)
          .fontWeight(paragraph.startsWith('#') ? 600 : 400).lineHeight(24)
          .fontColor(paragraph.startsWith('更新日期：') ? this.theme.secondary : this.theme.ink).width('100%').copyOption(CopyOptions.LocalDevice)
      })
    }.width('100%')
  }
  @Builder
  ConsentSheet() {
    Column() {
      Text(tr("隐私政策")).fontSize(17).fontWeight(600).fontColor(this.theme.ink).height(56).width('100%').textAlign(TextAlign.Center)
      this.Rule()
      Scroll() {
        Column({ space: 12 }) {
          if (!this.state.privacyAvailable) { Text(tr("隐私政策无法读取，请重新安装应用")).fontSize(14).fontColor(this.theme.red) }
          this.PolicyText(this.privacyText)
        }.padding(20).width('100%')
      }.layoutWeight(1).width('100%').align(Alignment.Top).scrollBar(BarState.Off)
      this.Rule()
      Column({ space: 12 }) {
        Row({ space: 8 }) {
          Checkbox({ name: 'consent' }).width(20).height(20).margin(0).select(this.accepted).selectedColor(this.theme.primary)
            .onChange((value: boolean) => this.accepted = value).accessibilityText(tr("我已阅读并同意隐私政策"))
          Text(tr("我已阅读并同意《隐私政策》")).fontSize(14).fontColor(this.theme.ink).layoutWeight(1).onClick(() => this.accepted = !this.accepted)
        }.width('100%').constraintSize({ minHeight: 44 })
        MobilePrimaryButton({ label: tr("同意并继续"), available: this.accepted && this.state.privacyAvailable, action: () => this.controller?.consent() })
        Button(tr("暂不同意"), { type: ButtonType.Normal }).fontSize(16).fontColor(this.theme.secondary).height(44).width('100%')
          .backgroundColor(Color.Transparent).onClick(() => this.dismissModal())
      }.padding({ left: 20, right: 20, top: 12, bottom: 12 }).width('100%')
    }.width(this.viewWidth < 600 ? '100%' : Math.min(640, this.viewWidth - 48)).height(Math.min(760, this.viewHeight * 0.9))
      .backgroundColor(this.theme.surface).borderRadius(20).clip(true)
  }
  private disconnectMessage(): string {
    if (this.state.disconnectLockRequest !== 0) return tr("正在请求锁屏…");
    if (this.state.disconnectLockFailed) return tr("锁屏未成功，请手动锁屏后再断开连接。");
    if (this.state.lockOnDisconnect === true) return tr("所有控制端断开后锁屏");
    if (this.state.lockOnDisconnect === false && !this.state.viewOnly && this.state.otherControllersConnected)
      return tr("其他控制端正在使用此设备");
    return tr("断开后将返回首页。");
  }
  @Builder
  DisconnectDialog() {
    Column({ space: 6 }) {
      Text(tr("断开远程连接？")).fontSize(20).fontWeight(600).fontColor(this.theme.ink)
      Text(this.disconnectMessage()).fontSize(15).fontColor(this.theme.secondary).textAlign(TextAlign.Center)
    }.padding(20).width('100%')
    this.Rule()
    Column() {
      this.Action(tr("断开连接"), () => this.controller?.end(''), true)
      if (this.state.lockOnDisconnect === false && !this.state.viewOnly) {
        this.Rule()
        Button(tr("锁屏并断开"), { type: ButtonType.Normal }).fontSize(16).fontWeight(500)
          .fontColor(this.theme.blue).backgroundColor(this.theme.surface).height(48).width('100%')
          .enabled(!this.state.otherControllersConnected).onClick(() => this.controller?.requestDisconnectLock())
      }
      this.Rule()
      this.Action(tr("取消"), () => this.dismissModal())
    }.width('100%').enabled(this.state.disconnectLockRequest === 0)
  }
  @Builder
  RecentPasswordEditor(lock: boolean) {
    Column({ space: 16 }) {
      this.SheetHeader(lock ? tr("修改锁屏密码") : tr("修改连接密码"), this.recentTitle() + ' · ' + this.recentId)
      TextInput({ text: this.editedPassword, placeholder: lock ? tr("Windows 账号密码") : tr("访问密码") })
        .type(InputType.Password).enableAutoFill(false).enabled(!this.editedBlank)
        .fontColor(this.theme.ink).placeholderColor(this.theme.secondary).backgroundColor(this.theme.input)
        .onChange((value: string) => this.editedPassword = value).onSubmit(() => this.saveRecentPassword())
      if (lock && this.recentDevice()?.platform === 'windows') {
        Row({ space: 12 }) {
          Text(tr("此账号未设置密码")).fontSize(15).fontColor(this.theme.ink).layoutWeight(1)
          Toggle({ type: ToggleType.Switch, isOn: this.editedBlank }).selectedColor(this.theme.switchFill)
            .accessibilityText(tr("此账号未设置密码")).onChange((value: boolean) => {
              this.editedBlank = value;
              if (value) this.editedPassword = '';
            })
        }.width('100%')
      }
      Text(lock ? (this.recentDevice()?.remember ? tr("保存在本机，供解锁此设备上的账号时使用。") :
        tr("下次连接时请勾选「保存密码」，才能使用锁屏密码。")) :
        (this.recentId.includes(':') ? tr("访问密码必须为 6 位英文字母或数字，区分大小写。") : tr("请输入 1–6 位英文字母或数字密码")))
        .fontSize(13).fontColor(this.theme.secondary).width('100%')
      MobilePrimaryButton({ label: tr("保存"), available: this.editedBlank || this.editedPassword.length > 0,
        action: () => this.saveRecentPassword() })
    }.padding(22).width('100%').enabled(!this.savingPassword)
  }
  @Builder
  DialogBody() {
    if (this.state.modal === 'connecting') {
      Column({ space: 14 }) {
        LoadingProgress().width(34).height(34).color(this.theme.blue)
        Text(tr("正在连接")).fontSize(20).fontWeight(600).fontColor(this.theme.ink)
        Text(this.state.deliveryStatus === 'checking' ? tr("正在确认设备状态…") : this.state.deliveryStatus === 'received' ? tr("正在建立远程连接") : this.state.signal === 1 ? tr("正在建立安全连接…") : this.state.signalText).fontSize(14).fontColor(this.theme.secondary).textAlign(TextAlign.Center).constraintSize({ minHeight: 36 })
      }.padding({ left: 26, right: 26, top: 24, bottom: 20 }).width('100%')
      this.Rule()
      this.Action(tr("取消连接"), () => this.controller?.end(''), true)
    } else if (this.state.modal === 'windowsUnlock') {
      Column({ space: 16 }) {
        this.SheetHeader(tr("远端 Windows 已锁屏"))
        if (this.state.windowsHasDraft) {
          Row({ space: 12 }) {
            Text(tr("确认使用已填写的密码解锁此 Windows 账号")).fontSize(15).fontColor(this.theme.ink).layoutWeight(1)
            Toggle({ type: ToggleType.Switch, isOn: this.state.windowsUseDraft }).selectedColor(this.theme.switchFill)
              .accessibilityText(tr("确认使用已填写的密码解锁此 Windows 账号")).onChange((value: boolean) => {
                this.state.windowsUseDraft = value;
                if (value) { this.state.windowsPassword = ''; this.state.windowsBlank = false; }
              })
          }.width('100%')
        }
        if (!this.state.windowsUseDraft) {
          TextInput({ text: this.state.windowsPassword, placeholder: tr("Windows 账号密码") })
            .type(InputType.Password).enableAutoFill(false).enabled(!this.state.windowsBlank)
            .fontColor(this.theme.ink).placeholderColor(this.theme.secondary).backgroundColor(this.theme.input)
            .onChange((value: string) => this.state.windowsPassword = value)
            .onSubmit(() => this.controller?.submitWindowsUnlock())
        }
        if (!this.state.windowsUseDraft && this.state.windowsAllowsBlank) {
          Row({ space: 12 }) {
            Text(tr("此账号未设置密码")).fontSize(15).fontColor(this.theme.ink).layoutWeight(1)
            Toggle({ type: ToggleType.Switch, isOn: this.state.windowsBlank }).selectedColor(this.theme.switchFill)
              .accessibilityText(tr("此账号未设置密码")).onChange((value: boolean) => {
                this.state.windowsBlank = value;
                if (value) this.state.windowsPassword = '';
              })
          }.width('100%')
        }
        Row({ space: 12 }) {
          Column({ space: 4 }) {
            Text(tr("下次直接登录")).fontSize(15).fontWeight(600).fontColor(this.theme.ink).width('100%')
            Text(tr("保存在本机，供解锁此设备上的账号时使用。")).fontSize(12).fontColor(this.theme.secondary).width('100%')
          }.layoutWeight(1)
          Toggle({ type: ToggleType.Switch, isOn: this.state.windowsRemember }).selectedColor(this.theme.switchFill)
            .accessibilityText(tr("下次直接登录")).onChange((value: boolean) => this.state.windowsRemember = value)
        }.width('100%')
        MobilePrimaryButton({ label: tr("解锁"), available: this.state.windowsUseDraft || this.state.windowsBlank || this.state.windowsPassword.length > 0,
          action: () => this.controller?.submitWindowsUnlock() })
        this.Action(tr("在 Windows 登录界面使用 PIN"), () => this.dismissModal())
      }.padding(22).width('100%')
    } else if (this.state.modal === 'privacyUnlock') {
      Column({ space: 12 }) {
        Text(tr("隐私屏已被解锁")).fontSize(20).fontWeight(600).fontColor(this.theme.ink)
        Text(tr("被控端已通过组合键解除隐私屏。点击“锁定”将重新开启隐私屏，并禁止本机使用组合键解锁。"))
          .fontSize(14).lineHeight(21).fontColor(this.theme.secondary).width('100%')
        if (this.state.privacyFeedback) { Text(this.state.privacyFeedback).fontSize(12).fontColor(this.theme.secondary) }
      }.padding(24).width('100%')
      this.Rule()
      Row() {
        Button(tr("确认"), { type: ButtonType.Normal }).fontSize(16).fontColor(this.theme.blue).height(50).layoutWeight(1)
          .backgroundColor(this.theme.surface).onClick(() => this.dismissModal())
        Divider().vertical(true).height(50).strokeWidth(0.5).color(this.theme.line)
        Button(tr("锁定"), { type: ButtonType.Normal }).fontSize(16).fontWeight(600).fontColor(this.theme.blue).height(50).layoutWeight(1)
          .backgroundColor(this.theme.surface).enabled(this.state.privacyCanLock).onClick(() => this.controller?.lockPrivacy())
      }.width('100%')
    } else if (this.state.modal === 'clipboard') {
      Column({ space: 16 }) {
        this.SheetHeader(tr("剪贴板"))
        this.ClipboardSettings()
        Text(tr("发送文本后，点击“粘贴到远端”使用。")).fontSize(13).fontColor(this.theme.secondary).width('100%')
        TextArea({ text: this.state.clipboardText, placeholder: tr("要发送到远端的文本") }).fontSize(15).height(120).borderRadius(12).barState(BarState.Off)
          .backgroundColor(this.theme.input).fontColor(this.theme.ink).placeholderColor(this.theme.secondary)
          .onChange((value: string) => this.state.clipboardText = value)
        Row({ space: 12 }) {
          Column() {
            Text(tr("从本机粘贴")).fontSize(12)
            PasteButton().onClick((_event: ClickEvent, result: PasteButtonOnClickResult) => {
            if (result === PasteButtonOnClickResult.SUCCESS) this.controller?.pasteLocalClipboard();
            else this.state.clipboardStatus = tr("无法访问剪贴板，请重试。");
            })
          }
          Column() {
            MobilePrimaryButton({ label: tr("发送文本"), available: this.state.ready,
              action: () => this.controller?.clipboard() })
          }.layoutWeight(1)
        }.width('100%')
        Row({ space: 8 }) {
          Column() { this.Action(tr("粘贴到远端"), () => this.controller?.shortcut(86)) }.layoutWeight(1)
          Column() { this.Action(tr("复制到本机"), () => this.controller?.copyRemote()) }.layoutWeight(1)
        }.width('100%')
        if (this.state.clipboardStatus) { this.Footer(this.state.clipboardStatus) }
      }.padding(20).width('100%')
    } else if (this.state.modal === 'displays') {
      Column({ space: 12 }) {
        this.SheetHeader(tr("显示器"))
        if (!this.state.displays.some((screen: RemoteDisplay) => screen.available !== false)) { this.Footer(tr("等待远端屏幕信息")) }
        ForEach(this.state.displays, (screen: RemoteDisplay, index: number) => {
          Button({ type: ButtonType.Normal }) {
            Row({ space: 12 }) {
              MobileIcon({ name: 'display', iconExtent: 22, color: index === this.state.selectedDisplay ? this.theme.blue : this.theme.secondary })
              Text(`${index + 1} · ${screen.name || '显示器'}`).fontSize(16).fontColor(this.theme.ink).layoutWeight(1).textAlign(TextAlign.Start)
              if (index === this.state.selectedDisplay) { MobileIcon({ name: 'check', iconExtent: 20, color: this.theme.blue }) }
            }.padding(14).width('100%')
          }.width('100%').padding(0).backgroundColor(index === this.state.selectedDisplay ? this.theme.selectedDisplay : this.theme.background).borderRadius(12)
            .visibility(screen.available === false ? Visibility.None : Visibility.Visible)
            .enabled(!this.state.displayFixed && (this.controller?.canSelectDisplay(index) ?? false))
            .onClick(() => this.controller?.selectDisplay(index))
        })
      }.padding(20).width('100%')
    } else if (this.state.modal === 'recentActions') {
      Text(this.recentTitle())
        .fontSize(17).fontWeight(600).fontColor(this.theme.ink).padding(20).width('100%').textAlign(TextAlign.Center)
      this.Rule()
      this.Action(tr("仅观看"), () => { this.dismissModal(); this.controller?.requestConnection(this.recentId, true); })
      this.Rule()
      if (SHOW_WAKE_ON_LAN) {
        this.Action(tr("远程开机"), () => this.controller?.openWake(this.recentDevice()))
        this.Rule()
      }
      this.Action(tr("修改名称"), () => this.editRecent(false))
      this.Rule()
      this.Action(tr("修改分组"), () => this.editRecent(true))
      this.Rule()
      this.Action(tr("修改连接密码"), () => this.state.modal = 'editConnection')
      this.Rule()
      if (MobileStore.supportsWindowsUnlock(this.recentDevice()?.platform ?? '')) {
        this.Action(tr("修改锁屏密码"), () => this.state.modal = 'editUnlock')
        this.Rule()
      }
      this.Action(tr("删除记录"), () => this.state.modal = 'delete', true)
      this.Rule()
      this.Action(tr("取消"), () => this.dismissModal())
    } else if (this.state.modal === 'wake') {
      this.WakeEditor()
    } else if (this.state.modal === 'editConnection' || this.state.modal === 'editUnlock') {
      this.RecentPasswordEditor(this.state.modal === 'editUnlock')
    } else if (this.state.modal === 'disconnect') {
      this.DisconnectDialog()
    } else if (this.state.modal === 'recentGroups' || this.state.modal === 'recentName') {
      Column({ space: 12 }) {
        this.SheetHeader(this.state.modal === 'recentGroups' ? tr("修改分组") : tr("修改名称"), this.recentTitle() + ' · ID ' + this.recentId)
        if (this.state.modal === 'recentGroups') {
          ForEach(['', ...this.state.recentGroups], (group: string) => {
            Button({ type: ButtonType.Normal }) {
              Row({ space: 10 }) {
                Text(group || tr("未分组")).fontSize(15).fontColor(this.theme.ink).layoutWeight(1).textAlign(TextAlign.Start)
                if (group ? this.selectedGroups.includes(group) : !this.selectedGroups.length && !this.recentDraft.trim()) {
                  MobileIcon({ name: 'check', iconExtent: 20, color: this.theme.blue })
                }
              }.width('100%')
            }.width('100%').height(44).borderRadius(10).backgroundColor(this.theme.background).onClick(() => this.toggleGroup(group))
          }, (group: string) => group)
        }
        TextInput({ text: this.recentDraft, placeholder: this.state.modal === 'recentGroups' ? tr("新建分组（可选）") : tr("修改名称") })
          .height(48).backgroundColor(this.theme.input).fontColor(this.theme.ink).placeholderColor(this.theme.secondary)
          .onChange((value: string) => this.recentDraft = value)
        MobilePrimaryButton({ label: tr("保存"), action: () => this.saveRecentEdit() })
      }.padding(20).width('100%')
    } else {
      Column({ space: 12 }) {
        Text(this.state.modal === 'deleteGroup' ? tr("删除分组") + ' · ' + this.groupToDelete :
          this.state.modal === 'notice' ? tr("连接提示") : this.state.modal === 'upgrade' ? tr("升级提示") :
          this.state.modal === 'revoke' ? tr("撤回联网授权？") : this.state.modal === 'previews' ? tr("保存远程画面预览？") : this.state.modal === 'clearPreviews' ? tr("清除预览图？") : this.state.modal === 'deleteAnnouncement' ? tr("删除公告？") : tr("删除记录？"))
          .fontSize(20).fontWeight(600).fontColor(this.theme.ink).textAlign(TextAlign.Center).width('100%')
        Text(this.state.modal === 'deleteGroup' ? tr("组内设备和连接记录将保留。") :
          this.state.modal === 'notice' || this.state.modal === 'upgrade' ? this.state.notice :
          this.state.modal === 'previews' ? tr("预览可能包含远程设备上的敏感内容。仅保存在本机，从下一次连接起生效，可随时关闭并清除。") :
          this.state.modal === 'clearPreviews' ? tr("将清除此设备保存的所有远程画面预览，保留连接记录和访问密码。") :
          this.state.modal === 'revoke' ? tr("将停止远程连接、关闭画面预览保存并清除已有预览。连接记录和密码会保留，重新连接前需再次授权。") :
          this.state.modal === 'delete' ? tr("同时删除该设备保存的密码和预览。") : tr("此公告将从列表中移除。"))
          .fontSize(14).lineHeight(21).fontColor(this.theme.secondary).textAlign(TextAlign.Center).width('100%')
      }.padding(24).width('100%')
      this.Rule()
      if (this.state.modal === 'notice') {
        this.Action(tr("复制最近故障信息"), () => this.controller?.copyDiagnostics(true))
      }
      if (this.state.modal === 'notice' || this.state.modal === 'upgrade') { this.Action(tr("知道了"), () => this.dismissModal()) }
      else {
        Row() {
          Button(tr("取消"), { type: ButtonType.Normal }).fontSize(16).fontColor(this.theme.blue).height(50).layoutWeight(1)
            .backgroundColor(this.theme.surface).onClick(() => this.dismissModal())
          Divider().vertical(true).height(50).strokeWidth(0.5).color(this.theme.line)
          Button(this.state.modal === 'previews' ? tr("开启") : this.state.modal === 'revoke' ? tr("撤回授权") : this.state.modal === 'clearPreviews' ? tr("清除") : tr("删除"), { type: ButtonType.Normal })
            .fontSize(16).fontWeight(600).fontColor(this.state.modal === 'previews' ? this.theme.blue : this.theme.red).height(50).layoutWeight(1)
            .backgroundColor(this.theme.surface).onClick(() => this.confirmModal())
        }.width('100%')
      }
    }
  }
  @Builder
  Modal() {
    Stack({ alignContent: this.viewWidth < 600 && (this.state.modal === 'password' || this.state.modal === 'consent') ? Alignment.Bottom : Alignment.Center }) {
      Column() {}.width('100%').height('100%').backgroundColor(this.theme.dark ? '#80000000' : this.state.modal === 'connecting' ? '#14000000' : '#38000000')
        .onClick(() => { if (this.state.modal !== 'consent' && this.state.modal !== 'connecting') this.dismissModal(); })
      if (this.state.modal === 'password') { this.PasswordSheet() }
      else if (this.state.modal === 'consent') { this.ConsentSheet() }
      else {
        Scroll() { Column() { this.DialogBody() }.width('100%') }
          .width(Math.min(this.state.modal === 'connecting' ? 292 : 420, this.viewWidth - 40)).constraintSize({ maxHeight: this.viewHeight * 0.9 })
          .backgroundColor(this.theme.surface).borderRadius(24).clip(true).scrollBar(BarState.Off).shadow({ radius: 28, color: '#18000000', offsetY: 8 })
      }
    }.width('100%').height('100%').transition(TransitionEffect.OPACITY.animation({ duration: 160 }))
  }
  build() {
    Stack({ alignContent: Alignment.Center }) {
      if (this.state.page === 'session' && this.state.ready) {
        MobileRemoteView({ state: this.state, controller: this.controller }).transition(TransitionEffect.OPACITY.animation({ duration: 200 }))
      } else if (this.state.page === 'home') { this.Home() }
      else {
        Column() {
          Row({ space: 0 }) {
            MobileIconButton({ icon: 'back', label: tr("返回"), iconExtent: 44, iconSize: 22, action: () => this.back() })
            Text(this.title()).fontSize(17).fontWeight(600).fontColor(this.theme.ink).layoutWeight(1).textAlign(TextAlign.Center)
              .maxLines(1).textOverflow({ overflow: TextOverflow.Ellipsis })
            if (this.state.page === 'announcements') {
              MobileIconButton({ icon: 'refresh', label: tr("刷新公告"), iconExtent: 44, iconSize: 22, action: () => this.controller?.inbox.refresh() })
            } else { Blank().width(44) }
          }.width('100%').constraintSize({ maxWidth: 720 }).height(56).padding({ left: 12, right: 12 })
          if (this.state.page === 'announcements') {
            Refresh({ refreshing: this.refreshing }) {
              Scroll() { Column() { this.Content() }.width('100%').constraintSize({ maxWidth: 720 }).padding({ left: 20, right: 20, top: 16, bottom: 28 }) }
                .width('100%').height('100%').align(Alignment.Top).scrollBar(BarState.Off)
            }.layoutWeight(1).width('100%').onRefreshing(() => { this.controller?.inbox.refresh(); this.refreshing = false; })
          } else {
            Scroll() { Column() { this.Content() }.width('100%').constraintSize({ maxWidth: 720 }).padding({ left: 20, right: 20, top: 16, bottom: 28 }) }
              .layoutWeight(1).width('100%').align(Alignment.Top).scrollBar(BarState.Off)
          }
        }.width('100%').height('100%').transition(TransitionEffect.asymmetric(TransitionEffect.move(TransitionEdge.END), TransitionEffect.move(TransitionEdge.END)).animation({ duration: 200 }))
      }
      if (this.state.modal) { this.Modal() }
    }.width('100%').height('100%').backgroundColor(this.theme.background)
      .onAreaChange((_old: Area, next: Area) => { this.viewWidth = Number(next.width); this.viewHeight = Number(next.height); })
  }
}
