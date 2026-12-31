import { RemoteShortcuts } from './RemoteShortcuts';
import { tr } from './Localization';
import { RemoteDisplayResolutions, RemoteResolutionStore, ResolutionDisplay, ResolutionMode, ResolutionRequest,
  ResolutionPreference, displayPreference, resolutionLabel, scaleKey, scaleOptions, scalePercent } from './RemoteDisplayResolutions';
import { RemotePrivacyScreen, PrivacyStatus } from './RemotePrivacyScreen';
import bridge from 'libcrossdesk.so';
import { common, abilityAccessCtrl, bundleManager } from '@kit.AbilityKit';
import { display, promptAction, window } from '@kit.ArkUI';
import { util } from '@kit.ArkTS';
import { pasteboard, systemDateTime } from '@kit.BasicServicesKit';
import { MobileStore, RecentDevice, SessionPreferences, WakeProfile } from './MobileStore';
import { MobilePlatform, MobileLifecycle } from './MobilePlatform';
import { MobileClipboardSync } from './MobileClipboardSync';
import { BrowserEvent, BrowserRequest, RemoteFiles, MobileTransfers, TransferItem, TransferState } from './MobileTransfers';
import { AnnouncementInbox, AnnouncementItem, AnnouncementRequest, AnnouncementResponse } from './AnnouncementInbox';
import { VideoSettings, VideoValues, NetworkStatistics, NetworkReport, RecentPresence, PresenceMessage, asciiKey } from './ControllerModels';

interface Command {
  swap?: boolean;
  windowsUnlock?: boolean; target?: string; blank?: boolean;
  fileId?: number;
  viewOnly?: boolean;
  forceRelay?: boolean;
  surfaceEpoch?: number;
  contacts?: number[][];
  modifiers?: number[];
  trustKey?: string;
  displayResolutions?: ResolutionPreference[];
  virtualFollow?: boolean; viewportScale?: number; scalePercent?: number;
  displayId?: number; displayKey?: string; width?: number; height?: number;
  op: string; session?: number; connection?: number; server?: string; port?: number; proxy?: string; fullProxy?: boolean; identity?: string;
  logs?: string; certificates?: string; directory?: string; previewDirectory?: string; remote?: string; password?: string; expectedKey?: string; saved?: boolean; version?: string;
  id?: string; x?: number; y?: number; flag?: number; scroll?: number; code?: number; down?: boolean;
  index?: number; muted?: boolean; visible?: boolean; text?: string; message?: Object; quality?: number; frameRate?: number;
  preference?: number; blockLocalInput?: boolean; request?: number; path?: string; name?: string; body?: string; local?: boolean;
}
interface NativeEvent {
  browser?: BrowserEvent;
  state?: string; target?: string; blank?: boolean;
  fileId?: number;
  surfaceEpoch?: number;
  shape?: number; hotX?: number; hotY?: number; scale?: number;
  x?: number; y?: number;
  type: string; session: number; connection?: number; status?: number; controller?: boolean; generation?: number;
  id?: string; identity?: string; message?: Object; report?: NetworkReport; width?: number; height?: number;
  surface?: string; displayId?: number; detail?: string; frame?: number; latency?: number; latencyCount?: number; text?: string; reason?: string; name?: string; progress?: number;
  sending?: boolean; path?: string; ok?: boolean; request?: number | string; latest?: string;
}
export interface RemoteDisplay { name: string; available?: boolean; left?: number; top?: number; right?: number; bottom?: number; }
interface WakeCommand extends WakeProfile { action: string; id: string; token: number; online: boolean; }
interface WakeResult extends WakeProfile { token: number; saved: boolean; busy: boolean; status: string; }
interface HostInfo { supports_text_focus?: boolean; fixed_display?: number; active_display?: number; capture_epoch?: number; view_epoch?: number; display_revision?: number;
  vdd_unavailable?: boolean;
  wake_on_lan?: WakeProfile; uses_wayland_pointer?: boolean; lock_on_disconnect?: boolean; other_controllers_connected?: boolean; supports_microphone?: boolean; host_name: string; platform: string; app_version: string; supports_video_settings: boolean; supports_high_frame_rate?: boolean; supports_text_input?: boolean; prefers_ime_keys?: boolean; supports_native_touch?: boolean; supports_native_pen?: boolean; supports_relative_mouse?: boolean; displays: RemoteDisplay[]; display_resolutions?: ResolutionDisplay[]; }
interface SettingAck { quality: number; frame_rate: number; preference: number; request_id: number; accepted: boolean; }
interface ServiceStatus { available: boolean; interactive_stage?: string; }
interface VideoCodecStatus { encoder: string; capture_method?: string; }
interface TextFocus { request_id: number; display_id: number; state: string; }
interface ControlData { text_focus?: TextFocus; request_id?: number; accepted?: boolean; display_resolution?: ResolutionRequest; display_resolutions?: ResolutionDisplay[]; type: number; host_info?: HostInfo; video_settings?: SettingAck; service_status?: ServiceStatus; privacy_status?: PrivacyStatus; video_codec?: VideoCodecStatus; }
interface PresenceRequest { type: string; devices: string[]; subscribe: boolean; }
interface SignalType { type: string; }
interface TrustInfo { pairing: string; fingerprint: string; }

export interface CursorBitmap {
  rgba: ArrayBuffer; width: number; height: number; scale: number; hotX: number; hotY: number;
}
interface HostCursor { displayId: number; x: number; y: number; }

@Observed
export class MobileState {
  lockOnDisconnect: boolean | undefined = undefined;
  otherControllersConnected: boolean = false;
  disconnectLockRequest: number = 0;
  disconnectLockFailed: boolean = false;
  supportsMicrophone: boolean = false;
  microphoneRequest: number = 0;
  microphoneSharing: boolean = false;
  cursorShape: number = 0;
  cursorBitmap?: CursorBitmap;
  hostCursor: HostCursor | undefined = undefined;
  supportsTextInput: boolean = false;
  prefersImeKeys: boolean = false;
  supportsNativeTouch: boolean = false;
  supportsNativePen: boolean = false;
  supportsRelativeMouse: boolean = false;
  trustFingerprint: string = '';
  changedHostKey: boolean = false;
  page: string = 'home';
  consent: boolean = false;
  privacyAvailable: boolean = false;
  modal: string = '';
  wakeMac: string = '';
  wakeIp: string = '';
  wakeProxy: string = '';
  wakeBusy: boolean = false;
  wakeStatus: string = '';
  notice: string = '';
  server: string = 'api.crossdesk.cn';
  proxyRemoteSession: boolean = false;
  signalingProxy: string = '';
  port: string = '9099';
  remote: string = '';
  password: string = '';
  windowsPassword: string = '';
  windowsAllowsBlank: boolean = false;
  windowsBlank: boolean = false;
  windowsRemember: boolean = false;
  windowsHasDraft: boolean = false;
  windowsUseDraft: boolean = false;
  remember: boolean = false;
  signal: number = -1;
  signalText: string = tr("未连接");
  identity: string = '';
  connecting: boolean = false;
  deliveryStatus: string = '';
  ready: boolean = false;
  connectViewOnly: boolean = false;
  viewOnly: boolean = false;
  relative: boolean = true;
  virtualMouseVisible: boolean = true;
  gameMouseVisible: boolean = false;
  fixedMousePointer: boolean = false;
  mouseBarFollowsPointer: boolean = false;
  invertWheel: boolean = false;
  swapMacCtrlCmd: boolean = false;
  keyboardProfile: string = '';
  mappedKeys: number[] = [];
  mappedShortcuts: number[] = [];
  gameMode: boolean = false;
  autoKeyboard: boolean = false;
  nativeTouch: boolean = false;
  profileDevice: string = '';
  devicePreferencesEnabled: boolean = false;
  muted: boolean = false;
  orbDockedLeft: boolean = false;
  orbVerticalFraction: number = -1;
  previews: boolean = false;
  videoPreference: number = 1;
  autoRotate: boolean = true;
  lockedLandscape: boolean = false;
  autoPictureInPicture: boolean = true;
  fixedPicture: boolean = false;
  recommendedQuality: number = 1;
  defaultQuality: number = -1;
  defaultRate: number = 30;
  showVideoSelection: boolean = false;
  videoFailed: boolean = false;
  forceRelay: boolean = false;
  version: string = '';
  update: string = '';
  updateStatus: string = '';
  recent: RecentDevice[] = [];
  recentGroups: string[] = [];
  recentFilter: string | undefined = undefined;
  width: number = 16;
  height: number = 9;
  hasFrame: boolean = false;
  displays: RemoteDisplay[] = [];
  selectedDisplay: number = 0;
  displayFixed: boolean = false;
  viewportReset: number = 0;
  platform: string = '';
  hostName: string = '';
  transfers: MobileTransfers = new MobileTransfers();
  remoteFiles: RemoteFiles = new RemoteFiles();
  clipboardSync: boolean = true;
  remoteClipboard: string = '';
  clipboardText: string = '';
  clipboardStatus: string = '';
  videoQuality: number = 1;
  videoRate: number = 30;
  videoSelectedPreference: number = 1;
  videoSupported: boolean = false;
  highFrameRate: boolean = false;
  videoFeedback: string = '';
  resolutionModes: ResolutionMode[] = [];
  resolutionKey: string = '';
  resolutionFollowing: boolean = false;
  resolutionCurrent: string = tr("设备不支持");
  resolutionEnabled: boolean = false;
  scaleOptions: number[] = [];
  scaleIndex: number = 0;
  scaleOutput: string = '';
  scaleEnabled: boolean = false;
  resolutionFeedback: string = '';
  adjustingResolution: boolean = false;
  privacyStatus: string = '';
  privacyButtonTitle: string = tr("隐私屏");
  privacyFeedback: string = '';
  privacyWarning: string = '';
  privacyEnabled: boolean = false;
  privacyActive: boolean = false;
  privacyCanToggle: boolean = false;
  privacyCanLock: boolean = false;
  privacyVisible: boolean = true;
  networkTime: number = 0;
  unread: number = 0;
  announcementTotal: number = 0;
  announcementSaveFailed: boolean = false;
  announcements: AnnouncementItem[] = [];
  announcement?: AnnouncementItem;
  documentTitle: string = '';
  documentText: string = '';
  documentBack: string = 'about';
}
export class MobileController {
  state: MobileState = new MobileState();
  store: MobileStore;
  platform: MobilePlatform;
  private clipboardSync: MobileClipboardSync;
  video: VideoSettings = new VideoSettings();
  private resolutions: RemoteDisplayResolutions = new RemoteDisplayResolutions();
  private nextLockRequest: number = 0;
  private lockDeadline: number = 0;
  private lockTimeout: number = -1;
  private resolutionTimeout: number = -1;
  private resizeRequest?: ResolutionRequest;
  private resizeTimeout: number = -1;
  private resizeCheck: number = -1;
  private resizeFrameReady: boolean = false;
  private followTimeout: number = -1;
  private displayViewport?: ResolutionMode;
  private resolutionScope: string = '';
  private resolutionStore: RemoteResolutionStore;
  private privacyScreen: RemotePrivacyScreen = new RemotePrivacyScreen();
  private lastPrivacyWarning: string = '';
  network: NetworkStatistics = new NetworkStatistics();
  presence: RecentPresence;
  inbox: AnnouncementInbox;
  releaseInput: () => void = () => {};
  canShowKeyboard: () => boolean = () => false;
  showKeyboardForTextField: () => void = () => {};
  private supportsTextFocus: boolean = false;
  private focusSequence: number = 0;
  private pendingFocus: number = 0;
  private focusDeadline: number = 0;
  dismissSessionPanel: () => void = () => {};
  private nextMicrophoneRequest: number = 0;
  private microphoneRestorePending: boolean = false;
  private microphoneKey: string = '';
  private microphoneIdentity: string = '';
  private foreground: boolean = true;
  private context: common.UIAbilityContext;
  private timer: number = -1;
  private lastTick: number = 0;
  private session: number = 0;
  private connection: number = 0;
  private started: boolean = false;
  private starting: boolean = false;
  private signalGeneration: number = -1;
  private pendingPassword: string = '';
  private expectedKey: string = '';
  private savedCredential: boolean = false;
  private connectingId: string = '';
  private serviceAvailable: boolean = false;
  private settingsTimeout: number = -1;
  private versionRequest: number = 0;
  private localVersionRequest: number = 0;
  private remoteVersionRequest: number = 0;
  private checkingLocal: boolean = false;
  private checkedRemote: boolean = false;
  private remoteVersion: string = '';
  get hostSystem(): string {
    const platform = this.state.platform;
    const name = !platform || platform === 'unknown' ? '—' : RemoteShortcuts.platformName(platform);
    return name === '—' && !this.remoteVersion ? '—' : name + ' / ' + (this.remoteVersion || '—');
  }
  private wakeOffer?: WakeProfile;
  private wakeToken: number = 0;
  private wakeId: string = '';
  private wakeScope: string = '';
  private wakePending: boolean = false;
  private receivedHostInfo: boolean = false;
  private videoSurface: string = '0';
  private surfaceEpoch: number = 0;
  private previewEligible: boolean = false;
  private historySaved: boolean = false;
  private previewPending: boolean = false;
  private previewSaved: boolean = false;
  private previewAttempts: number = 0;
  private uiEpoch: number = 0;
  private passwordLookupEpoch?: number;
  private privacy: string = '';
  constructor(context: common.UIAbilityContext) {
    this.context = context; this.store = new MobileStore(context);
    this.clipboardSync = new MobileClipboardSync(context, (text: string) => this.clipboard(text),
      (message: string) => { this.state.clipboardStatus = message; });
    this.resolutionStore = new RemoteResolutionStore((key: string) => this.store.text(key),
      (key: string, value: string) => this.store.put(key, value), () => this.store.keys());
    this.state.consent = this.store.flag('consent'); this.state.server = this.store.text('server', 'api.crossdesk.cn');
    this.state.signalingProxy = this.store.text('signalingProxy');
    this.state.proxyRemoteSession = this.store.flag('proxyRemoteSession');
    this.state.port = this.store.text('port', '9099'); this.state.remote = this.store.text('lastRemote');
    this.selectProfile('');
    this.state.forceRelay = this.store.flag('forceRelay', false);
    this.state.previews = this.store.flag('previews');
    this.state.autoPictureInPicture = this.store.flag('autoPictureInPicture', true);
    try { this.state.version = bundleManager.getBundleInfoForSelfSync(bundleManager.BundleFlag.GET_BUNDLE_INFO_DEFAULT).versionName; } catch {}
    try {
      this.privacy = util.TextDecoder.create('utf-8').decodeWithStream(context.resourceManager.getRawFileContentSync('PRIVACY.md'));
      this.state.privacyAvailable = this.privacy.trim().length > 0;
    } catch { this.state.privacyAvailable = false; }
    this.platform = new MobilePlatform(context, (reason: string) => this.end(reason), () => this.release(), (text: string) => this.toast(text));
    this.platform.onMute = (muted: boolean) => { if (muted !== this.state.muted) this.mute(); };
    this.platform.onVisibility = (visible: boolean) => {
      if (this.state.ready) this.send({ op: 'visible', visible: visible });
      this.updateClipboardSync();
    };
    this.presence = new RecentPresence((ids: string[]) => {
      const request: PresenceRequest = { type: 'recent_connections_presence', devices: ids, subscribe: true };
      this.send({ op: 'signal', message: request });
    });
    this.inbox = new AnnouncementInbox((request: AnnouncementRequest) => this.send({ op: 'signal', message: request }),
      (scope: string) => this.store.text(`inbox:${scope}`, '{}'), (scope: string, body: string) => this.store.put(`inbox:${scope}`, body));
    this.inbox.changed = () => { this.state.announcements = this.inbox.items.slice(); this.state.unread = this.inbox.unread;
      this.state.announcementSaveFailed = this.inbox.saveFailed;
      this.state.announcementTotal = this.inbox.total;
      const selected = this.state.announcement;
      if (selected && !this.inbox.loading) this.state.announcement = this.inbox.items.find((item: AnnouncementItem) =>
        item.id === selected.id && item.revision === selected.revision); };
    MobileLifecycle.foreground = () => this.resume(); MobileLifecycle.background = () => this.background(); MobileLifecycle.destroy = () => this.destroy();
    this.history(); this.schedulePoll();
    if (!this.state.consent) this.state.modal = 'consent'; else this.resume();
  }
  private send(command: Command): void { bridge.mobileCommand(JSON.stringify(command)); }
  scope(): string { return MobileStore.scope(this.state.server, Number(this.state.port)); }
  now(): number { return systemDateTime.getUptime(systemDateTime.TimeType.STARTUP, false); }
  toast(text: string): void { if (this.foreground) promptAction.showToast({ message: text, duration: 3000 }); else this.state.notice = text; }
  async consent(): Promise<void> {
    if (!this.state.privacyAvailable) { this.state.notice = tr("隐私政策无法读取，请重新安装应用"); return; }
    try { this.store.put('consent', true); this.state.consent = true; this.state.modal = ''; await this.ensureSignal(); this.checkLocal(); }
    catch { this.toast(tr("无法保存联网授权，请重试")); }
  }
  revoke(): void {
    this.end(''); this.stopSignal(); this.state.consent = false; this.state.previews = false;
    this.store.put('consent', false); this.store.put('previews', false); this.store.clearPreviews(); this.history();
    this.state.update = ''; this.state.updateStatus = ''; this.state.page = 'home'; this.state.modal = 'consent';
  }
  resume(): void {
    const afterBackground = !this.foreground;
    this.foreground = true; this.platform.resume(); this.syncPrivacy(); this.scheduleDisplayFollow();
    if (this.state.consent) {
      if (this.started) this.send({ op: afterBackground ? 'resumeSignaling' : 'verifySignaling', session: this.session });
      else this.ensureSignal();
      this.checkLocal(); this.inbox.connect(this.state.signal === 1);
    }
    else this.state.modal = 'consent';
  }
  background(): void {
    if (this.state.modal === 'wake') this.state.modal = '';
    this.stopMicrophone();
    this.cancelWindowsUnlock();
    this.foreground = false; this.uiEpoch++; this.release(); this.platform.background();
    this.localVersionRequest = this.remoteVersionRequest = 0; this.checkingLocal = false; this.inbox.connect(false);
    if (!this.state.ready && !this.platform.choosing) { if (this.state.connecting) this.end(''); this.stopSignal(); }
  }
  destroy(): void { this.foreground = false; this.end(''); this.stopSignal(); this.platform.dispose(); if (this.timer >= 0) clearTimeout(this.timer); this.timer = -1; }
  private async ensureSignal(): Promise<void> {
    if (!this.foreground || !this.state.consent || this.started || this.starting) return;
    this.starting = true; const session = ++this.session, scope = this.scope();
    try {
      let identity = await this.store.secret(`identity:${scope}`);
      const trustKey = await this.store.trustKey();
      // A public ID alone is not a login credential. Discard legacy incomplete records.
      if (identity && !/^[0-9]{9}@.+$/.test(identity)) { await this.store.removeSecret(`identity:${scope}`); identity = ''; }
      if (session !== this.session || !this.foreground || !this.state.consent) return;
      this.state.signalText = tr("正在连接…"); this.state.signal = 0; this.started = true;
      this.send({ op: 'start', session: session, server: this.state.server, port: Number(this.state.port), proxy: this.state.signalingProxy, fullProxy: this.state.proxyRemoteSession, identity: identity,
        trustKey: trustKey, logs: this.context.cacheDir, certificates: '/etc/security/certificates', directory: this.store.directory,
        previewDirectory: this.store.previewDirectory, version: this.state.version });
      this.joinIfReady();
    } catch {
      const reason = tr("安全存储不可用，请解锁设备后重试");
      if (this.state.connecting) this.end(reason);
      this.state.signalText = reason;
      this.state.signal = -1;
    } finally { if (session === this.session) this.starting = false; }
  }
  private stopSignal(): void {
    // LAN wake and direct readiness checks remain usable without signaling.
    if (this.state.modal === 'wake') this.wakePending = false;
    this.session++; this.starting = this.started = false; this.signalGeneration = -1;
    this.send({ op: 'stop' }); this.state.signal = -1; this.state.identity = ''; this.state.signalText = tr("未连接");
    this.presence.connect(false, this.now()); this.inbox.connect(false); this.platform.cancelRequests();
    this.localVersionRequest = this.remoteVersionRequest = 0; this.checkingLocal = false;
  }
  reconnect(): void { if (!this.state.consent) { this.state.modal = 'consent'; return; } this.stopSignal(); this.ensureSignal(); }
  saveSettings(server: string, port: string, proxy: string = this.state.signalingProxy, full: boolean = this.state.proxyRemoteSession): boolean {
    server = server.trim(); const number = Number(port);
    if (!server || server.length > 253 || /[\s/@?#]/.test(server) || !Number.isInteger(number) || number < 1 || number > 65535) {
      this.toast(tr("请输入有效的服务器地址和端口")); return false;
    }
    const normalized = proxy === '' ? '' : bridge.mobileNormalizeProxy(proxy, full);
    if (normalized === undefined) {
      this.toast(tr("请检查代理地址和账号设置。")); return false;
    }
    const serverChanged = server !== this.state.server || port !== this.state.port;
    const enabled = full && normalized.length > 0;
    if (serverChanged || normalized !== this.state.signalingProxy || enabled !== this.state.proxyRemoteSession) {
      this.store.put('proxyRemoteSession', enabled); this.state.proxyRemoteSession = enabled;
      this.store.put('server', server); this.store.put('port', port); this.store.put('signalingProxy', normalized);
      this.state.server = server; this.state.port = port; this.state.signalingProxy = normalized;
      this.end(''); this.stopSignal();
      if (serverChanged) { this.state.recentFilter = undefined; this.inbox.reset(); this.history(); }
      this.ensureSignal();
    }
    this.navigate('settings');
    return true;
  }
  navigate(page: string): void {
    if (page === 'settings') this.selectProfile('');
    this.uiEpoch++; this.state.page = page; this.state.modal = '';
  }
  async copyDiagnostics(failure: boolean): Promise<void> {
    try {
      const report = bridge.mobileDiagnosticReport(JSON.stringify({ directory: this.store.directory,
        host: this.state.server, port: Number(this.state.port), failure: failure }));
      if (!report) throw new Error('diagnostics unavailable');
      await pasteboard.getSystemPasteboard().setData(pasteboard.createData(pasteboard.MIMETYPE_TEXT_PLAIN,
        `CrossDesk ${this.state.version} (HarmonyOS)\n${report}`));
      this.toast(tr("已复制到剪贴板"));
    } catch { this.toast(tr("复制失败，请重试")); }
  }
  async pairingInfo(copy: boolean): Promise<void> {
    try {
      const seed = await this.store.trustKey();
      const info = JSON.parse(bridge.mobileTrustInfo(seed, this.state.identity)) as TrustInfo;
      if (!this.foreground || this.state.page !== 'settings') return;
      this.state.trustFingerprint = info.fingerprint.replace(/(.{4})(?!$)/g, '$1 ');
      if (copy) {
        try {
          await pasteboard.getSystemPasteboard().setData(pasteboard.createData(pasteboard.MIMETYPE_TEXT_PLAIN, info.pairing));
          this.toast(tr("配对信息已复制。"));
        } catch { this.toast(tr("无法复制配对信息，请重试。")); }
      }
    } catch { this.toast(tr("安全存储不可用，请解锁设备后重试")); }
  }
  history(): void {
    const values = this.store.recent(this.scope()), now = this.now();
    const ids = values.filter((d: RecentDevice) => !d.id.includes(':')).map((d: RecentDevice) => d.id);
    this.presence?.watch(ids, now);
    this.state.recent = values.filter((d: RecentDevice) => this.presence?.online(d.id, now))
      .concat(values.filter((d: RecentDevice) => !this.presence?.online(d.id, now)));
    const groups = new Set<string>();
    values.forEach((d: RecentDevice) => d.groups.forEach((name: string) => groups.add(name)));
    this.state.recentGroups = Array.from(groups).sort();
    if (this.state.recentFilter && !groups.has(this.state.recentFilter)) this.state.recentFilter = undefined;
  }
  openWake(device?: RecentDevice): void {
    if (!device) return;
    if (!this.state.consent) { this.state.modal = 'consent'; return; }
    this.wakeToken++;
    this.wakeId = device.id; this.wakeScope = this.scope();
    this.state.wakeMac = device.wake?.mac ?? ''; this.state.wakeIp = device.wake?.ip ?? '';
    this.state.wakeProxy = device.wake?.proxy ?? '';
    this.state.wakeStatus = '';
    this.wakePending = this.state.wakeBusy = false;
    this.state.modal = 'wake';
    if (!device.id.includes(':') && !this.started) this.ensureSignal();
  }
  wake(action: string): void {
    if (this.wakePending || this.state.modal !== 'wake' || !this.foreground ||
        !this.state.consent || this.wakeScope !== this.scope()) return;
    const request: WakeCommand = { action: action, id: this.wakeId, token: this.wakeToken,
      mac: this.state.wakeMac.trim(), ip: this.state.wakeIp.trim(), proxy: this.state.wakeProxy.trim(),
      online: this.presence.online(this.wakeId, this.now()) };
    this.wakePending = this.state.wakeBusy = true;
    this.send({ op: 'wake', session: this.session, message: request });
  }
  private wakeResult(result: WakeResult): void {
    if (this.state.modal !== 'wake' || !this.foreground || result.token !== this.wakeToken ||
        this.wakeScope !== this.scope() || !this.state.consent) return;
    this.wakePending = false; this.state.wakeBusy = result.busy;
    if (result.saved) {
      this.store.wakeProfile(this.wakeScope, this.wakeId, result, false);
      this.history();
      if (!result.status) { this.state.modal = ''; return; }
      if (result.busy) this.presence.refreshAfterWake(this.wakeId, this.now());
    }
    this.state.wakeStatus = tr(result.status);
  }
  editRecent(id: string, alias?: string, groups?: string[]): void {
    this.store.editRecent(this.scope(), id, alias, groups);
    this.history();
  }
  deleteGroup(scope: string, group: string): void {
    if (scope !== this.scope()) return;
    try { this.store.deleteGroup(scope, group); this.history(); }
    catch { this.toast(tr("保存失败，请重试")); }
  }
  async deleteRecent(id: string): Promise<void> {
    try { await this.store.delete(this.scope(), id); this.history(); } catch { this.toast(tr("记录或密码删除失败，请重试")); }
  }
  private async savedPassword(scope: string, device?: RecentDevice): Promise<string> {
    if (!device?.remember || device.savedPasswordRejected) return '';
    const id = device.id;
    if (!id.includes(':') || !bridge.mobileDirectEndpoint(id, true)) {
      return this.store.secret(`password:${scope}:${id}`);
    }
    const key = this.expectedKey;
    if (!device.credentialRef || !key) return '';
    const secret = await this.store.secret(`domain-v1:${scope}:${id}:${device.credentialRef}`);
    const password = secret.substring(65);
    return secret.startsWith(key + ':') && /^[A-Za-z0-9]{6}$/.test(password) ? password : '';
  }
  async requestConnection(id: string, viewOnly: boolean = this.state.connectViewOnly): Promise<void> {
    if (this.state.connecting || this.state.ready || this.state.modal === 'password' || this.passwordLookupEpoch === this.uiEpoch) return;
    id = id.trim(); if (/^[0-9 ]+$/.test(id)) id = id.replace(/ /g, ''); this.state.remote = id;
    if (!/^[0-9]{9}$/.test(id)) {
      const endpoint = bridge.mobileDirectEndpoint(id);
      if (!endpoint) { this.toast(tr("请输入设备 ID、IP 或域名")); return; }
      id = endpoint; this.state.remote = endpoint;
    }
    if (!this.state.consent) { this.state.modal = 'consent'; return; }
    const epoch = ++this.uiEpoch, scope = this.scope();
    this.state.viewOnly = viewOnly;
    this.passwordLookupEpoch = epoch;
    this.state.password = ''; this.state.notice = '';
    const record = this.store.recent(scope).find((d: RecentDevice) => d.id === id);
    this.state.remember = record?.remember ?? false;
    const fingerprint = record?.fingerprint ?? '';
    this.expectedKey = /^[0-9a-f]{64}$/.test(fingerprint) ? fingerprint : '';
    this.state.changedHostKey = false;
    let password = '', notice = '';
    try { password = await this.savedPassword(scope, record); }
    catch { notice = tr("已保存密码无法读取，请重新输入"); }
    finally { if (this.passwordLookupEpoch === epoch) this.passwordLookupEpoch = undefined; }
    if (epoch !== this.uiEpoch || !this.foreground || !this.state.consent || this.state.remote !== id) return;
    if (password) { this.startConnection(password, true); return; }
    this.state.notice = notice; this.state.modal = 'password';
  }
  begin(password: string): void {
    if (this.state.modal === 'password') this.startConnection(password);
  }
  private startConnection(password: string, saved: boolean = false): void {
    this.savedCredential = saved;
    if (this.state.connecting || this.state.ready) return;
    if (!this.state.consent || (!/^[0-9]{9}$/.test(this.state.remote) &&
        (!bridge.mobileDirectEndpoint(this.state.remote) || !/^[A-Za-z0-9]{6}$/.test(password))) || !password || password.length > 128 || password.includes('@')) { this.toast(tr("请输入有效的访问密码")); return; }
    this.joinSent = false; this.connection++; this.connectingId = this.state.remote; this.pendingPassword = password;
    this.resolutionScope = this.scope();
    this.microphoneKey = MobileStore.microphoneKey(this.resolutionScope, this.connectingId);
    this.microphoneRestorePending = this.foreground && !this.state.viewOnly;
    this.state.deliveryStatus = '';
    this.state.connecting = true; this.state.ready = false; this.state.modal = 'connecting'; this.state.notice = '';
    this.state.keyboardProfile = ''; this.state.mappedKeys = []; this.state.mappedShortcuts = [];
    this.state.platform = ''; this.state.hostName = '';
    this.state.transfers = new MobileTransfers();
    this.state.remoteFiles = new RemoteFiles();
    this.state.remoteClipboard = ''; this.state.displays = []; this.state.width = 16; this.state.height = 9; this.state.hasFrame = false;
    this.state.selectedDisplay = 0; this.state.displayFixed = false; this.captureEpoch = -1; this.displayUpdates = false;
    this.vddUnavailable = false;
    this.state.viewportReset++; this.remoteVersion = ''; this.receivedHostInfo = false; this.wakeOffer = undefined;
    this.serviceAvailable = this.checkedRemote = false;
    this.previewEligible = this.state.previews; this.historySaved = false; this.previewSaved = this.previewPending = false; this.previewAttempts = 0;
    this.network = new NetworkStatistics();
    this.video = this.selectProfile(this.connectingId); this.syncVideo();
    this.resetResolutions();
    this.privacyScreen = new RemotePrivacyScreen(); this.syncPrivacy();
    this.store.put('lastRemote', this.state.remote); this.state.password = '';
    this.ensureSignal(); this.joinIfReady();
  }
  private joinSent: boolean = false;
  private joinIfReady(): void {
    if (!this.state.connecting || this.joinSent || !this.started ||
        (!this.connectingId.includes(':') && (this.state.signal !== 1 || !this.state.identity))) return;
    const saved = this.resolutionStore.load(this.resolutionScope, this.connectingId);
    for (const entry of saved) {
      if (entry.follow) this.resolutions.following.add(entry.display_key);
    }
    this.joinSent = true; this.send({ op: 'connect', connection: this.connection, remote: this.connectingId, password: this.pendingPassword, expectedKey: this.expectedKey, saved: this.savedCredential,
      forceRelay: this.state.forceRelay, viewOnly: this.state.viewOnly, windowsUnlock: this.state.remember, muted: this.state.muted,
      displayResolutions: this.state.viewOnly ? [] : saved.filter((entry: ResolutionPreference) => !entry.follow) });
  }
  requestDisconnectLock(): void {
    if (!this.state.ready || this.state.viewOnly || this.state.lockOnDisconnect !== false ||
        this.state.otherControllersConnected || this.state.disconnectLockRequest !== 0) return;
    this.nextLockRequest = this.nextLockRequest % 0xffffffff + 1;
    const request = this.nextLockRequest;
    this.state.disconnectLockRequest = request;
    this.state.disconnectLockFailed = false;
    this.lockDeadline = this.now() + 10000;
    this.lockTimeout = setTimeout(() => this.finishDisconnectLock(request, false), 10000);
    this.send({ op: 'disconnectLock', connection: this.connection, request: request });
  }
  private finishDisconnectLock(request: number, accepted: boolean): void {
    if (!request || request !== this.state.disconnectLockRequest) return;
    clearTimeout(this.lockTimeout);
    this.lockTimeout = -1;
    this.state.disconnectLockRequest = 0;
    if (accepted && this.now() < this.lockDeadline) this.end('');
    else this.state.disconnectLockFailed = true;
  }
  end(reason: string): void {
    this.clipboardSync.update(false, false);
    if (this.lockTimeout >= 0) clearTimeout(this.lockTimeout);
    this.lockTimeout = -1;
    this.state.disconnectLockRequest = 0;
    this.state.disconnectLockFailed = false;
    this.state.lockOnDisconnect = undefined;
    this.state.otherControllersConnected = false;
    this.stopMicrophone();
    this.state.supportsMicrophone = false;
    this.cancelWindowsUnlock();
    this.release(); this.send({ op: 'disconnect' }); this.platform.disconnect();
    this.resetResolutions();
    this.connection++; this.uiEpoch++; this.pendingPassword = ''; this.joinSent = false;
    this.privacyScreen = new RemotePrivacyScreen(); this.syncPrivacy();
    this.state.cursorShape = 0;
    this.state.cursorBitmap = undefined;
    this.state.hostCursor = undefined;
    this.state.supportsTextInput = false;
    this.supportsTextFocus = false;
    this.state.prefersImeKeys = false;
    this.state.supportsNativeTouch = false;
    this.state.supportsNativePen = false;
    this.state.supportsRelativeMouse = false;
    this.state.connecting = this.state.ready = false; this.state.page = 'home'; this.state.modal = ''; this.state.password = '';
    this.state.transfers = new MobileTransfers();
    this.state.remoteFiles = new RemoteFiles();
    this.state.remoteClipboard = this.state.clipboardText = this.state.clipboardStatus = ''; this.remoteVersionRequest = 0;
    if (this.settingsTimeout >= 0) clearTimeout(this.settingsTimeout); this.settingsTimeout = -1;
    this.selectProfile('');
    this.history(); if (reason) { this.state.notice = reason; this.state.modal = 'notice'; }
    if (this.foreground && this.state.consent) this.checkLocal();
  }
  release(): void {
    this.releaseInput();
    this.cancelTextFocus();
    if (!this.state.viewOnly) this.send({ op: 'release' });
  }
  toggleViewOnly(): void {
    if (!this.state.ready) return;
    this.release();
    this.state.hostCursor = undefined;
    this.state.viewOnly = !this.state.viewOnly;
    this.send({ op: 'viewOnly', connection: this.connection, viewOnly: this.state.viewOnly });
    this.updateClipboardSync();
    if (this.state.viewOnly) { this.state.remoteFiles = new RemoteFiles(); this.stopMicrophone(); this.cancelWindowsUnlock(); }
    else this.startNextFile();
    this.syncResolutions();
    this.syncPrivacy();
  }
  private restoreMicrophoneIfReady(): void {
    if (!this.microphoneRestorePending || !this.state.ready || !this.state.supportsMicrophone) return;
    this.microphoneRestorePending = false;
    try {
      if (!this.microphoneIdentity || this.store.text(this.microphoneKey) !== this.microphoneIdentity) return;
      const permission = abilityAccessCtrl.createAtManager().getSelfPermissionStatus('ohos.permission.MICROPHONE');
      if (permission === abilityAccessCtrl.PermissionStatus.GRANTED) this.startMicrophone(false);
    } catch { /* Only an explicit tap may request permission. */ }
  }
  private stopMicrophone(): void {
    this.microphoneRestorePending = false;
    if (this.state.microphoneRequest === 0) return;
    this.state.microphoneRequest = 0;
    this.state.microphoneSharing = false;
    this.send({ op: 'microphone', connection: this.connection, request: 0 });
  }
  toggleMicrophone(): void {
    if (this.state.microphoneRequest) {
      this.stopMicrophone();
      try { this.store.remove(this.microphoneKey); } catch { this.toast(tr("保存失败，请重试")); }
      return;
    }
    this.startMicrophone(true);
  }
  private async startMicrophone(requestPermission: boolean): Promise<void> {
    if (this.state.microphoneRequest || !this.foreground || !this.state.consent || !this.state.ready ||
        this.state.viewOnly || !this.state.supportsMicrophone) return;
    this.microphoneRestorePending = false;
    this.nextMicrophoneRequest = this.nextMicrophoneRequest % 0xffffffff + 1;
    const request = this.nextMicrophoneRequest;
    this.state.microphoneRequest = request;
    if (requestPermission) {
      let granted = false;
      try {
        const result = await abilityAccessCtrl.createAtManager().requestPermissionsFromUser(this.context, ['ohos.permission.MICROPHONE']);
        granted = result.authResults[0] === 0;
      } catch {}
      if (request !== this.state.microphoneRequest) return;
      if (!granted) {
        this.stopMicrophone();
        this.toast(tr("无法使用本机麦克风。请检查默认输入设备和麦克风权限。"));
        return;
      }
    }
    this.send({ op: 'microphone', connection: this.connection, request: request });
  }
  gameInput(control: number, x: number, y: number, binding: number): void {
    if (this.state.viewOnly || !this.state.ready || (control !== 0 && (!this.foreground || this.state.modal || (control === 2 && !this.state.supportsRelativeMouse)))) return;
    this.send({ op: 'gameInput', flag: control, x: x, y: y, code: binding, connection: this.connection });
  }
  cancelTextFocus(): void { this.pendingFocus = 0; }
  private canRequestFocus(): boolean {
    return this.supportsTextFocus && this.state.autoKeyboard && this.foreground && this.state.ready &&
      this.state.hasFrame && !this.state.viewOnly && !this.state.gameMode && !this.state.modal && this.canShowKeyboard();
  }
  private focusRequest(release: boolean): number {
    this.cancelTextFocus();
    if (!release || !this.canRequestFocus()) return 0;
    this.focusSequence = this.focusSequence % 2147483647 + 1;
    this.pendingFocus = this.focusSequence;
    this.focusDeadline = this.now() + 2300;
    return this.pendingFocus;
  }
  touchFrame(contacts: number[][]): void {
    if (this.state.viewOnly || !this.state.ready || (contacts.length > 0 &&
        (!this.state.supportsNativeTouch || !this.foreground || this.state.modal))) return;
    const request = this.focusRequest(contacts.length === 1 && contacts[0][1] === 2);
    this.send({ op: 'touch', contacts: contacts, displayId: this.state.selectedDisplay, connection: this.connection, request: request });
  }
  private waylandPointer: boolean = false;
  private vddUnavailable: boolean = false;
  pointer(x: number, y: number, flag: number, scroll: number): void {
    if (this.state.viewOnly || this.state.modal === 'privacyUnlock' || this.state.modal === 'windowsUnlock') return;
    if (flag === 7 && this.state.invertWheel) scroll = -scroll;
    if (this.state.platform === 'linux' && (flag === 7 || flag === 8)) {
      this.send({ op: 'pointer', x: x, y: y, flag: 0, scroll: 0 });
      if ((flag === 7) === this.waylandPointer) scroll = -scroll;
    }
    this.send({ op: 'pointer', x: x, y: y, flag: flag, scroll: scroll,
      request: flag === 0 ? 0 : this.focusRequest(flag === 2) });
  }
  mappingKey(device: boolean): string {
    return 'keyboardMapping/' + this.state.platform + (device ? '/' + this.scope() + '/' + this.connectingId : '');
  }
  loadKeyboardMapping(): void {
    const profile = this.store.text(this.mappingKey(true), this.store.text(this.mappingKey(false)));
    if (profile === this.state.keyboardProfile) return;
    this.release();
    const request: Record<string, string> = { 'profile': profile };
    const result = JSON.parse(bridge.mobileKeyboardMapping(JSON.stringify(request))) as Record<string, number[]>;
    this.state.mappedKeys = result['typing'] ?? [];
    this.state.mappedShortcuts = result['shortcuts'] ?? [];
    this.state.keyboardProfile = profile;
  }
  physicalKey(code: number, down: boolean): void {
    if (this.state.viewOnly || this.state.modal === 'privacyUnlock' || this.state.modal === 'windowsUnlock') return;
    this.send({ op: 'key', code: code, down: down, text: this.state.gameMode ? '' : this.state.keyboardProfile,
      swap: this.state.platform === 'macos' && this.state.swapMacCtrlCmd });
  }
  key(code: number, down: boolean): void { if (this.state.viewOnly || this.state.modal === 'privacyUnlock' || this.state.modal === 'windowsUnlock') return; this.send({ op: 'virtualKey', code: code, down: down }); }
  chord(code: number, modifiers: number[] = []): void {
    if (this.state.viewOnly || !this.state.ready || !this.state.consent || this.state.modal === 'privacyUnlock' || this.state.modal === 'windowsUnlock') return;
    this.send({ op: 'chord', code, modifiers: [17, 16, 18, 91].filter((key: number) => modifiers.includes(key)), connection: this.connection });
  }
  shortcut(code: number): void { this.chord(code, [this.state.platform === 'macos' ? 91 : 17]); }
  text(text: string): void {
    if (!this.foreground || !this.state.ready || !this.state.consent || this.state.viewOnly || this.state.modal || !text) return;
    if (this.state.supportsTextInput && !this.state.gameMode) {
      if (!text.includes('\0') && new util.TextEncoder().encodeInto(text).length <= 16 * 1024)
        this.send({ op: 'text', text, connection: this.connection });
      return;
    }
    if (text.length > 2048 || Array.from(text).some((c: string) => asciiKey(c) === 0)) { this.toast(tr("中文等文本请通过剪贴板发送，再点击粘贴")); return; }
    for (const c of text) { const code = asciiKey(c); this.chord(code & 255, code & 256 ? [16] : []); }
  }
  setFixedMousePointer(value: boolean): void {
    this.setMouseBarMode(value, false);
  }
  setMouseBarFollowsPointer(value: boolean): void {
    this.setMouseBarMode(false, value);
  }
  private setMouseBarMode(pinned: boolean, follows: boolean): void {
    this.release();
    this.state.fixedMousePointer = pinned;
    this.state.mouseBarFollowsPointer = follows;
    if (this.state.devicePreferencesEnabled)
      this.store.setSessionPreferences(this.scope(), this.state.profileDevice, this.sessionPreferences());
    else this.store.setMouseBarMode(pinned, follows);
  }
  setInvertWheel(value: boolean): void {
    this.state.invertWheel = value; this.saveSetting('invertWheel', value);
  }
  setVirtualMouseVisible(value: boolean): void {
    this.state.virtualMouseVisible = value; this.saveSetting('virtualMouseVisible', value);
  }
  setGameMouseVisible(value: boolean): void {
    this.state.gameMouseVisible = value; this.saveSetting('gameMouseVisible', value);
  }
  setRelative(value: boolean): void { this.release(); this.state.relative = value; this.saveSetting('relative', value); }
  mute(): void {
    this.state.muted = !this.state.muted;
    this.platform.setMuted(this.state.muted);
    this.send({ op: 'mute', muted: this.state.muted });
    this.saveSetting('muted', this.state.muted);
  }
  setOrbPlacement(left: boolean, fraction: number): void {
    this.state.orbDockedLeft = left;
    this.state.orbVerticalFraction = fraction;
    if (this.state.devicePreferencesEnabled)
      this.store.setSessionPreferences(this.scope(), this.state.profileDevice, this.sessionPreferences());
    else this.store.setOrbPlacement(left, fraction);
  }
  private captureEpoch: number = -1;
  private displayUpdates: boolean = false;
  canSelectDisplay(index: number): boolean {
    if (this.state.displayFixed || index < 0 || index >= this.state.displays.length) return false;
    const d = this.state.displays[index];
    if (d.available === false) return false;
    return this.state.platform !== 'linux' ||
      ((d.right ?? 0) > (d.left ?? 0) && (d.bottom ?? 0) > (d.top ?? 0));
  }
  selectDisplay(index: number): void {
    if (!this.canSelectDisplay(index)) return;
    if (this.displayUpdates) {
      this.release();
      this.send({ op: 'display', index: index });
    } else {
      this.applyDisplay(index, false);
    }
    this.state.modal = '';
  }
  private applyDisplay(index: number, follow: boolean): void {
    if (this.state.selectedDisplay !== index) this.clearResizeNotice();
    this.resizeFrameReady = false;
    this.release(); this.state.selectedDisplay = index; this.state.viewportReset++; this.state.hasFrame = false; this.network.reset();
    this.send({ op: follow ? 'followDisplay' : 'display', index: index }); this.syncResolutions();
  }
  selectProfile(id: string): VideoSettings {
    const custom = id ? this.store.recent(this.scope()).find((d: RecentDevice) => d.id === id)?.sessionPreferences : undefined;
    this.state.profileDevice = id; this.state.devicePreferencesEnabled = !!custom;
    this.state.muted = custom ? (custom.muted ?? false) : this.store.flag('muted');
    this.state.clipboardSync = custom ? (custom.clipboardSync ?? true) : this.store.flag('clipboardSync', true);
    this.state.orbDockedLeft = custom ? (custom.orbDockedLeft ?? false) : this.store.flag('orbDockedLeft');
    this.state.orbVerticalFraction = custom ? (custom.orbVerticalFraction ?? -1) : this.store.number('orbVerticalFraction', -1);
    // A disabled auto-rotate switch without a saved direction defaults to portrait.
    const legacyLandscape = this.store.flag('autoLandscape');
    this.state.autoRotate = custom ? (custom.autoRotate ?? !legacyLandscape) : this.store.flag('autoRotate', !legacyLandscape);
    this.state.lockedLandscape = custom
      ? (custom.lockedLandscape ?? (legacyLandscape && custom.autoRotate === undefined))
      : this.store.flag('lockedLandscape', legacyLandscape && !this.store.has('autoRotate'));
    this.state.relative = custom?.relative ?? this.store.flag('relative', true);
    this.state.virtualMouseVisible = custom?.virtualMouseVisible ?? this.store.flag('virtualMouseVisible', true);
    this.state.gameMouseVisible = custom ? (custom.gameMouseVisible ?? false) : this.store.flag('gameMouseVisible', false);
    this.state.fixedMousePointer = custom ? (custom.fixedMousePointer ?? false) : this.store.flag('fixedMousePointer', false);
    this.state.mouseBarFollowsPointer = !this.state.fixedMousePointer &&
      (custom ? (custom.mouseBarFollowsPointer ?? false) : this.store.flag('mouseBarFollowsPointer', false));
    this.state.invertWheel = custom ? (custom.invertWheel ?? false) : this.store.flag('invertWheel', false);
    this.state.swapMacCtrlCmd = custom ? (custom.swapMacCtrlCmd ?? false) : this.store.flag('swapMacCtrlCmd', false);
    this.state.fixedPicture = custom?.fixedPicture ?? this.store.flag('fixedPicture');
    this.state.gameMode = custom?.gameMode ?? this.store.flag('gameMode');
    this.state.nativeTouch = custom?.nativeTouch ?? this.store.flag('nativeTouch');
    this.state.autoKeyboard = custom ? (custom.autoKeyboard ?? false) : this.store.flag('autoKeyboard');
    this.state.videoPreference = custom?.videoPreference ?? this.store.number('videoPreference', 1);
    this.state.defaultQuality = custom?.defaultQuality ?? this.store.number('defaultVideoQuality', -1);
    this.state.defaultRate = custom?.defaultRate ?? this.store.number('defaultVideoRate', 30);
    let edge = 1920;
    try { const screen = display.getDefaultDisplaySync(); edge = Math.max(screen.width, screen.height); } catch {}
    const settings = new VideoSettings(this.state.videoPreference, edge, this.state.defaultQuality, this.state.defaultRate);
    this.state.recommendedQuality = settings.recommended;
    return settings;
  }
  private sessionPreferences(): SessionPreferences {
    const s = this.state;
    return { relative: s.relative, virtualMouseVisible: s.virtualMouseVisible, gameMouseVisible: s.gameMouseVisible,
      muted: s.muted, clipboardSync: s.clipboardSync, orbDockedLeft: s.orbDockedLeft, orbVerticalFraction: s.orbVerticalFraction,
      fixedMousePointer: s.fixedMousePointer, mouseBarFollowsPointer: s.mouseBarFollowsPointer, invertWheel: s.invertWheel,
      swapMacCtrlCmd: s.swapMacCtrlCmd,
      fixedPicture: s.fixedPicture, autoRotate: s.autoRotate, lockedLandscape: s.lockedLandscape,
      gameMode: s.gameMode, nativeTouch: s.nativeTouch, videoPreference: s.videoPreference,
      autoKeyboard: s.autoKeyboard,
      defaultQuality: s.defaultQuality, defaultRate: s.defaultRate };
  }
  setDevicePreferencesEnabled(enabled: boolean): void {
    const id = this.state.profileDevice;
    if (!id || enabled === this.state.devicePreferencesEnabled) return;
    this.store.setSessionPreferences(this.scope(), id, enabled ? this.sessionPreferences() : undefined);
    this.selectProfile(id);
  }
  private saveSetting(key: string, value: boolean | number): void {
    if (this.state.devicePreferencesEnabled)
      this.store.setSessionPreferences(this.scope(), this.state.profileDevice, this.sessionPreferences());
    else this.store.put(key, value);
  }
  setGameMode(value: boolean): void { this.state.gameMode = value; this.saveSetting('gameMode', value); }
  setAutoKeyboard(value: boolean): void { this.state.autoKeyboard = value; this.saveSetting('autoKeyboard', value); }
  setNativeTouch(value: boolean): void { this.state.nativeTouch = value; this.saveSetting('nativeTouch', value); }
  setDefaultQuality(value: number): void { this.state.defaultQuality = value; this.saveSetting('defaultVideoQuality', value); }
  setDefaultRate(value: number): void { this.state.defaultRate = value; this.saveSetting('defaultVideoRate', value); }
  setFixedPicture(value: boolean): void { this.state.fixedPicture = value; this.saveSetting('fixedPicture', value); }
  updateVideo(field: number, value: number): void {
    if (field !== 0 && field !== 1 && field !== 2) return;
    const old = this.video.selection;
    const next: VideoValues = { quality: field === 0 ? value : old.quality, frameRate: field === 1 ? value : old.frameRate, preference: field === 2 ? value : old.preference };
    this.sendVideo(next, field === 0 ? VideoSettings.SAVE_QUALITY : field === 1 ? VideoSettings.SAVE_RATE : VideoSettings.SAVE_PREFERENCE);
  }
  retryVideo(): void {
    if (this.video.failed) this.sendVideo(this.video.lastRequested, this.video.lastSaveFields);
  }
  private sendVideo(next: VideoValues, fields: number): void {
    if (!this.state.ready || !this.state.consent) return;
    const id = this.video.begin(next, fields); if (id < 0) return;
    this.send({ op: 'videoSettings', quality: next.quality, frameRate: next.frameRate, preference: next.preference, request: id });
    if (this.settingsTimeout >= 0) clearTimeout(this.settingsTimeout);
    this.settingsTimeout = setTimeout(() => { this.video.expire(id); this.syncVideo(); }, 5000); this.syncVideo();
  }
  updateResolution(displayId: number, displayKey: string, follow: boolean, mode?: ResolutionMode): void {
    if (this.state.viewOnly || !this.state.ready || !this.state.consent || this.resolutions.pending ||
        !this.privacyScreen.isUserDesktop || this.privacyScreen.unlockNotice) return;
    const display = this.resolutions.display(this.state.selectedDisplay);
    if (!display || !display.modes.length || display.display_id !== displayId || display.display_key !== displayKey) return;
    if (!follow) {
      const fixed = mode ?? this.resolutions.fixedMode(display, (query: string): string => bridge.mobileMatchDisplayResolution(query));
      if (!fixed) { this.syncResolutions(); return; }
      if (display.virtual_follow || display.width !== fixed.width || display.height !== fixed.height) {
        const request = this.resolutions.begin(displayId, fixed);
        if (request) this.sendResolution(request);
        return;
      }
      if (!display.modes.some((value: ResolutionMode) => value.width === fixed.width && value.height === fixed.height)) return;
    }
    this.clearResizeNotice();
    this.resolutions.select(display, follow);
    this.resolutionStore.remember(this.resolutionScope, this.connectingId, displayPreference(display), follow);
    this.syncResolutions();
  }
  updateDisplayScale(percent: number, output: string): void {
    if (!this.state.scaleEnabled || !this.state.consent || !this.privacyScreen.isUserDesktop ||
        this.privacyScreen.unlockNotice || output !== this.state.scaleOutput) return;
    const request = this.resolutions.beginScale(this.state.selectedDisplay, percent);
    if (request) this.sendResolution(request);
  }
  updateDisplayViewport(width: number, height: number): void {
    this.displayViewport = { width: Math.round(width) & ~1, height: Math.round(height) & ~1 };
    this.scheduleDisplayFollow();
  }
  private scheduleDisplayFollow(): void {
    if (this.followTimeout >= 0) clearTimeout(this.followTimeout);
    this.followTimeout = -1;
    const display = this.resolutions.display(this.state.selectedDisplay);
    if (!display || this.resolutions.pending || !this.displayViewport ||
        (!this.state.resolutionFollowing && !this.resolutions.needsScaleCheck(display))) return;
    this.followTimeout = setTimeout(() => {
      this.followTimeout = -1;
      if (!this.foreground || this.platform.pipActive || !this.state.ready || !this.state.consent ||
          this.state.viewOnly || this.state.otherControllersConnected || !this.state.hasFrame ||
          !this.privacyScreen.isUserDesktop || this.privacyScreen.unlockNotice || !this.displayViewport) return;
      // KeyboardAvoidMode.RESIZE shrinks the page temporarily, even for local
      // dialogs. Wait for the full video area to return before matching.
      try {
        const win = this.context.windowStage.getMainWindowSync();
        if (win.getWindowAvoidArea(window.AvoidAreaType.TYPE_KEYBOARD).bottomRect.height > 0) return;
      } catch { /* A window may not expose avoid areas. */ }
      let request = this.resolutions.match(this.state.selectedDisplay, this.displayViewport, this.state.platform === 'macos',
        this.privacyScreen.active(), (query: string): string => bridge.mobileMatchDisplayResolution(query));
      // Match first so a temporary output gets its own saved DPI.
      if (!request && this.resolutions.needsScaleCheck(display)) {
        const percent = this.resolutionStore.scale(this.resolutionScope, this.connectingId, display);
        request = this.resolutions.beginScale(display.display_id, percent, true);
      }
      if (request) this.sendResolution(request);
      else this.state.resolutionFeedback = this.resolutions.feedback();
    }, this.resolutions.retryingResize() ? 1000 : 350);
  }
  private clearResizeNotice(): void {
    if (this.resizeTimeout >= 0) clearTimeout(this.resizeTimeout);
    if (this.resizeCheck >= 0) clearTimeout(this.resizeCheck);
    this.resizeTimeout = this.resizeCheck = -1;
    this.resizeRequest = undefined;
    this.resizeFrameReady = false;
    this.state.adjustingResolution = false;
  }
  private async checkResizeFrame(request: ResolutionRequest): Promise<void> {
    if (this.resizeRequest !== request) return;
    const epoch = this.surfaceEpoch;
    const visible = this.resizeFrameReady && this.foreground && !this.platform.pipActive &&
      await MobileStore.hasVideoContent(this.videoSurface);
    if (this.resizeRequest !== request) return;
    if (visible && this.resizeFrameReady && epoch === this.surfaceEpoch) this.clearResizeNotice();
    else this.resizeCheck = setTimeout(() => this.checkResizeFrame(request), 200);
  }
  private syncResizeNotice(display?: ResolutionDisplay): void {
    const request = this.resizeRequest;
    if (!request || this.resolutions.pending) return;
    if (this.resolutions.failed || !display || !this.resolutions.confirms(request, display)) {
      this.clearResizeNotice();
    } else if (this.resizeTimeout < 0) {
      this.resizeTimeout = setTimeout(() => this.clearResizeNotice(), 5000);
      this.resizeCheck = setTimeout(() => this.checkResizeFrame(request), 300);
    }
  }
  private sendResolution(request: ResolutionRequest): void {
    this.clearResizeNotice();
    if (!request.scale_percent) {
      this.resizeRequest = request;
      this.state.adjustingResolution = true;
    }
    this.send({ op: 'displayResolution', connection: this.connection, displayId: request.display_id, displayKey: request.display_key,
      width: request.width, height: request.height, request: request.request_id,
      virtualFollow: request.virtual_follow, viewportScale: request.viewport_scale, scalePercent: request.scale_percent });
    if (this.resolutionTimeout >= 0) clearTimeout(this.resolutionTimeout);
    this.resolutionTimeout = setTimeout(() => {
      this.resolutions.expire(request.request_id); this.syncResolutions();
    }, !request.scale_percent && (request.virtual_follow || this.resolutions.fixedOnVirtualDisplay) ? 30000 : 10000);
    this.syncResolutions();
  }
  private resetResolutions(): void {
    this.clearResizeNotice();
    this.displayViewport = undefined;
    if (this.resolutionTimeout >= 0) clearTimeout(this.resolutionTimeout);
    this.resolutionTimeout = -1; this.resolutions = new RemoteDisplayResolutions(); this.syncResolutions();
  }
  private syncResolutions(): void {
    const display = this.resolutions.display(this.state.selectedDisplay);
    this.syncResizeNotice(display);
    this.state.resolutionModes = display?.modes ?? [];
    this.state.resolutionKey = display?.display_key ?? '';
    this.state.resolutionFollowing = display !== undefined && this.resolutions.follows(display);
    this.scheduleDisplayFollow();
    this.state.resolutionCurrent = display ? resolutionLabel(display) : tr("设备不支持");
    const enabled = !this.state.viewOnly && this.state.ready && this.privacyScreen.isUserDesktop && !this.resolutions.pending;
    this.state.resolutionEnabled = enabled && this.state.resolutionModes.length > 0;
    this.state.scaleOptions = display ? scaleOptions(display) : [];
    this.state.scaleOutput = display ? `${display.display_id}:${scaleKey(display)}:${this.state.scaleOptions.join(',')}` : '';
    const request = this.resolutions.requested;
    const pending = request?.display_id === this.state.selectedDisplay ? request.scale_percent : undefined;
    this.state.scaleIndex = display ? Math.max(0, this.state.scaleOptions.indexOf(pending ?? scalePercent(display))) : 0;
    this.state.scaleEnabled = enabled && this.state.scaleOptions.length > 1;
    this.state.resolutionFeedback = this.resolutions.feedback();
    if (!this.resolutions.pending && this.resolutionTimeout >= 0) { clearTimeout(this.resolutionTimeout); this.resolutionTimeout = -1; }
  }
  setPreference(value: number): void { this.state.videoPreference = value; this.saveSetting('videoPreference', value); }
  setForceRelay(value: boolean): void {
    this.store.put('forceRelay', value);
    this.state.forceRelay = value;
  }
  setAutoRotate(value: boolean): void {
    this.state.autoRotate = value;
    if (!value) this.state.lockedLandscape = this.platform.isLandscape();
    if (this.state.devicePreferencesEnabled)
      this.store.setSessionPreferences(this.scope(), this.state.profileDevice, this.sessionPreferences());
    else this.store.setRotation(value, this.state.lockedLandscape);
    if (this.state.ready) this.platform.setAutoRotate(value, this.state.lockedLandscape);
  }
  setPreviews(value: boolean): void {
    this.store.put('previews', value); this.state.previews = value;
    if (!value) { this.send({ op: 'cancelPreview' }); this.previewEligible = false; this.store.clearPreviews(); this.history(); }
    this.state.modal = '';
  }
  setAutoPictureInPicture(value: boolean): void {
    this.store.put('autoPictureInPicture', value);
    this.state.autoPictureInPicture = value;
  }
  clearPreviews(): void { this.send({ op: 'cancelPreview' }); this.previewEligible = false; this.store.clearPreviews(); this.history(); this.toast(tr("已清除预览")); }
  setClipboardSync(value: boolean): void {
    this.state.clipboardSync = value;
    this.state.clipboardStatus = '';
    this.updateClipboardSync();
    this.saveSetting('clipboardSync', value);
  }
  private updateClipboardSync(): void {
    this.clipboardSync.update(this.state.clipboardSync && this.state.consent && this.state.ready && !this.state.viewOnly,
      this.foreground && !this.platform.pipActive);
  }
  async pasteLocalClipboard(): Promise<void> {
    if (this.state.viewOnly || !this.foreground || this.platform.pipActive || !this.state.ready) return;
    const connection = this.connection, draft = this.state.clipboardText, epoch = this.uiEpoch;
    const active = (): boolean => this.uiEpoch === epoch && this.connection === connection &&
      this.foreground && !this.platform.pipActive && !this.state.viewOnly && this.state.ready &&
      this.state.modal === 'clipboard' && this.state.clipboardText === draft;
    try {
      const data = await pasteboard.getSystemPasteboard().getData();
      if (!active()) return;
      const text = data.getPrimaryText();
      if (text) { this.state.clipboardText = text; this.state.clipboardStatus = ''; }
      else this.state.clipboardStatus = tr("剪贴板中没有文本");
    } catch {
      if (active()) this.state.clipboardStatus = tr("无法访问剪贴板，请重试。");
    }
  }
  clipboard(text: string = this.state.clipboardText): void {
    if (this.state.viewOnly || !this.foreground || this.platform.pipActive || !this.state.consent) return;
    if (!text) { this.state.clipboardStatus = tr("剪贴板中没有文本"); return; }
    if (!this.state.ready || text.includes('\0')) { this.state.clipboardStatus = tr("指令发送失败，请重试"); return; }
    if (new util.TextEncoder().encodeInto(text).length > 128 * 1024) { this.state.clipboardStatus = tr("剪贴板文本超过 128 KiB"); return; }
    this.send({ op: 'clipboard', session: this.session, connection: this.connection, text: text });
  }
  copyRemote(): void {
    if (this.state.viewOnly || !this.foreground || this.platform.pipActive || !this.state.ready) return;
    if (!this.state.remoteClipboard) { this.state.clipboardStatus = tr("尚未收到远端文本"); return; }
    this.clipboardSync.copyRemote(this.state.remoteClipboard, true);
  }
  sas(): void {
    if (this.state.viewOnly || this.state.platform !== 'windows') return;
    if (!this.serviceAvailable) { this.toast(tr("请在远端启用 CrossDesk 系统服务后重试")); return; }
    this.send({ op: 'sas' });
  }
  browseFiles(request: BrowserRequest): void {
    if (!this.state.ready || this.state.viewOnly || (this.state.remoteFiles.pending && !request.close)) return;
    this.state.remoteFiles.request(request);
    this.send({ op: 'browseFiles', connection: this.connection, message: request });
  }
  async chooseFile(): Promise<void> {
    if (!this.state.ready || this.state.viewOnly) return;
    const transfers = this.state.transfers;
    const files = await this.platform.choose();
    if (transfers !== this.state.transfers || !this.state.ready || this.state.viewOnly || !files.length) return;
    transfers.enqueue(files);
    this.startNextFile();
  }
  retryFile(item: TransferItem): void {
    if (!this.state.ready || this.state.viewOnly) return;
    this.state.transfers.retry(item);
    this.startNextFile();
  }
  private async startNextFile(): Promise<void> {
    const transfers = this.state.transfers;
    while (this.state.ready && !this.state.viewOnly) {
      const item = transfers.next();
      if (!item) return;
      const path = await this.platform.prepareFile(item.uri, this.store.directory);
      if (transfers !== this.state.transfers || !this.state.ready || this.state.viewOnly) {
        if (path) this.store.discardOutgoing(path);
        transfers.deferReading(item);
        return;
      }
      if (!path) {
        transfers.sentProgress(item.fileId, -1);
        continue;
      }
      item.state = TransferState.Transferring;
      this.send({ op: 'sendFile', connection: this.connection, fileId: item.fileId, path: path, name: item.name });
      return;
    }
  }
  async saveFile(item: TransferItem): Promise<void> {
    const transfers = this.state.transfers;
    if (transfers.items[item.number - 1] !== item || !item.canSave() || this.platform.choosing) return;
    const previous = item.state;
    item.state = TransferState.Saving;
    const saved = await this.platform.save(item.path, item.name);
    if (transfers !== this.state.transfers) return;
    item.state = saved === undefined ? previous : saved ? TransferState.Saved : TransferState.SaveFailed;
  }
  surface(id: string, controller?: XComponentController): void {
    if (id !== this.videoSurface) {
      this.videoSurface = id;
      this.resizeFrameReady = false;
      this.state.hasFrame = false;
      this.send({ op: 'surface', id: id, surfaceEpoch: ++this.surfaceEpoch });
    }
    if (controller) this.platform.surface(controller, this.state.width, this.state.height);
  }
  async checkLocal(manual: boolean = false): Promise<void> {
    if (!this.state.consent || !this.foreground || this.checkingLocal) return;
    this.checkingLocal = true; const request = ++this.versionRequest; this.localVersionRequest = request;
    const epoch = this.uiEpoch; if (manual) this.state.updateStatus = tr("正在检查…");
    const body = await this.platform.version();
    if (request !== this.localVersionRequest || epoch !== this.uiEpoch || !this.foreground || !this.state.consent) return;
    this.checkingLocal = false;
    if (body) this.send({ op: 'version', body: body, local: true, version: this.state.version, request: request });
    else if (manual) this.state.updateStatus = tr("检查失败，请稍后重试");
  }
  private async checkRemote(version: string): Promise<void> {
    if (this.checkedRemote || !this.foreground || !this.state.consent || !this.state.ready) return;
    this.checkedRemote = true;
    // The native bridge clears invalid versions and accepts v-prefixed desktop releases.
    if (!version) { this.state.notice = tr("被控端版本过低，请升级到最新版本。"); this.state.modal = 'upgrade'; return; }
    const request = ++this.versionRequest, connection = this.connection; this.remoteVersionRequest = request;
    const body = await this.platform.version();
    if (body && request === this.remoteVersionRequest && connection === this.connection && this.foreground && this.state.consent)
      this.send({ op: 'version', body: body, version: version, request: request });
  }
  document(name: string, title: string, back: string = 'about'): void {
    try {
      this.state.documentText = name === 'PRIVACY.md' ? this.privacy : util.TextDecoder.create('utf-8').decodeWithStream(this.context.resourceManager.getRawFileContentSync(name));
      this.state.documentTitle = title; this.state.documentBack = back; this.state.page = 'document'; this.state.modal = '';
    } catch { this.toast(tr("无法读取文档")); }
  }
  dismissPrivacyWarning(): void { this.state.privacyWarning = ''; }
  dismissPrivacyUnlock(): void {
    this.privacyScreen.unlockNotice = false;
    this.scheduleDisplayFollow();
    if (this.state.modal === 'privacyUnlock') this.state.modal = '';
  }
  lockPrivacy(): void { this.sendPrivacy(true); }
  togglePrivacy(): void { this.sendPrivacy(false); }
  private sendPrivacy(lock: boolean): void {
    if (this.state.viewOnly || !this.state.ready || !this.state.consent) return;
    const enable = !this.privacyScreen.active(), request = this.privacyScreen.begin(this.now(), lock);
    if (request < 0) return;
    this.send({ op: 'privacy', flag: lock ? 3 : enable ? 1 : 2, request: request,
      blockLocalInput: true });
    this.syncPrivacy();
  }
  private syncPrivacy(): void {
    const now = this.now(); this.privacyScreen.tick(now);
    const warning = this.privacyScreen.sessionWarning(now);
    if (warning !== this.lastPrivacyWarning) {
      this.lastPrivacyWarning = warning;
      this.state.privacyWarning = warning;
    }
    this.state.privacyStatus = this.privacyScreen.status(now); this.state.privacyFeedback = this.privacyScreen.feedback(now);
    this.state.privacyButtonTitle = this.privacyScreen.buttonTitle(now);
    this.state.privacyVisible = this.privacyScreen.desktopAvailable;
    this.state.privacyCanLock = !this.state.viewOnly && this.privacyScreen.canLock(now);
    if (this.foreground && this.state.ready && this.privacyScreen.unlockNotice && !this.state.modal) {
      this.release();
      this.state.modal = 'privacyUnlock';
    } else if (!this.privacyScreen.unlockNotice && this.state.modal === 'privacyUnlock') {
      this.state.modal = '';
    }
    this.state.privacyEnabled = this.privacyScreen.enabled(now);
    this.state.privacyActive = this.privacyScreen.active(); this.state.privacyCanToggle = this.privacyScreen.canToggle(now);
  }
  private syncVideo(): void {
    this.state.videoQuality = this.video.selection.quality; this.state.videoRate = this.video.selection.frameRate;
    this.state.videoSelectedPreference = this.video.selection.preference; this.state.videoSupported = this.video.supported;
    this.state.highFrameRate = this.video.highFrameRate;
    this.state.videoFeedback = this.video.feedback();
    this.state.showVideoSelection = this.video.pending || this.video.appliedRequestId >= 0;
    this.state.videoFailed = this.video.failed;
  }
  private schedulePoll(): void {
    this.timer = setTimeout(() => {
      this.poll();
      if (this.timer >= 0) this.schedulePoll();
    }, this.state.ready || this.state.connecting ? 50 : 250);
  }
  private poll(): void {
    try {
      const data = bridge.mobilePoll();
      if (data !== '[]') (JSON.parse(data) as NativeEvent[]).forEach((event: NativeEvent) => this.event(event));
    }
    catch { this.state.signalText = tr("原生通信库不可用，请重新构建并安装"); }
    const now = this.now();
    if (now - this.lastTick >= 1000) {
      this.lastTick = now;
      if (this.state.ready) this.syncPrivacy();
      this.state.networkTime = now; this.presence.tick(now);
      if (this.state.modal === 'wake' && this.state.wakeBusy) this.wake('poll');
      if (this.foreground && this.state.page !== 'session') this.history();
    }
  }
  private receiveCursor(e: NativeEvent): void {
    this.state.cursorShape = e.shape ?? 0;
    let bitmap: CursorBitmap | undefined;
    const w = e.width ?? 0, h = e.height ?? 0, scale = e.scale ?? 1;
    if (w > 0 && h > 0 && scale > 0) {
      const bytes = bridge.mobileCursorPixels();
      if (bytes && bytes.byteLength === w * h * 4) {
        bitmap = { rgba: bytes, width: w, height: h, scale: scale,
          hotX: e.hotX ?? 0, hotY: e.hotY ?? 0 };
      }
    }
    this.state.cursorBitmap = bitmap;
  }
  private event(e: NativeEvent): void {
    if (e.type !== 'version' && (e.session !== this.session || (e.connection !== undefined && e.connection !== this.connection))) {
      if (e.type === 'preview' && e.path) this.store.discardRaw(e.path); return;
    }
    if (e.type === 'wake' && e.message) { this.wakeResult(e.message as WakeResult); return; }
    if (e.type === 'identity' && e.identity) {
      this.state.identity = e.identity.split('@')[0]; const scope = this.scope();
      if (e.identity.includes('@')) this.store.saveSecret(`identity:${scope}`, e.identity).catch(() => this.toast(tr("设备身份保存失败，请检查安全存储")));
      this.joinIfReady(); this.configureInbox();
    } else if (e.type === 'signal' && !e.controller) {
      if (e.generation !== this.signalGeneration) { this.signalGeneration = e.generation ?? -1; this.presence.connect(false, this.now()); this.inbox.connect(false); }
      this.state.signal = e.status ?? -1; this.state.identity = e.id || this.state.identity;
      const labels = [tr("正在连接…"), tr("已连接"), tr("连接失败"), tr("服务器已断开"), tr("正在重连…"), tr("服务器已断开"), tr("服务器证书校验失败"), tr("服务器升级中")];
      this.state.signalText = labels[this.state.signal] ?? tr("未连接"); this.presence.connect(this.state.signal === 1, this.now()); this.configureInbox(); this.joinIfReady();
    } else if (e.type === 'signalMessage' && e.generation === this.signalGeneration && e.message) {
      const type = (e.message as SignalType).type;
      if (type === 'announcements_changed') this.inbox.catalogChanged((e.message as AnnouncementResponse).reset_pages === true);
      else if (type === 'announcements') this.inbox.receive(e.message as AnnouncementResponse);
      else this.presence.receive(e.message as PresenceMessage, this.now());
    } else if (e.type === 'requestFailed') this.inbox.fail(String(e.request ?? ''));
    else if (e.type === 'joinDelivery' && this.state.connecting) {
      this.state.deliveryStatus = e.text ?? '';
    } else if (e.type === 'connection') {
      if (e.status === 1 && !this.state.ready) this.connected(e.detail ?? '');
      else if (e.detail?.startsWith('HostKeyChanged:')) {
        const key = e.detail.substring(15), previous = this.expectedKey;
        this.end(''); this.expectedKey = key; this.state.remote = this.connectingId;
        this.state.changedHostKey = true;
        this.state.notice = tr("设备身份已变化。核对以下公钥指纹后，重新输入密码。") + '\n' + previous + '\n↓\n' + key;
        this.state.modal = 'password';
      } else if (e.status === 4 && e.detail) this.end(e.detail.split('\n').map((line: string) => tr(line)).join('\n'));
      else if (e.status === 6) {
        if (this.state.connecting && this.savedCredential) {
          try { this.store.rejectSavedPassword(this.scope(), this.connectingId); }
          catch { this.toast(tr("保存失败，请重试")); }
        }
        this.end(''); this.state.remote = this.connectingId; this.state.notice = tr("访问密码错误，请重新输入"); this.state.modal = 'password';
      } else if ((e.status ?? 0) >= 3) {
        const reasons = ['', '', '', tr("连接已断开"), tr("连接失败"), tr("远端已关闭连接"), tr("访问密码错误"), tr("找不到该设备 ID"), tr("远端当前不可用"), tr("无法通过代理取得中继地址")];
        if (e.status === 8 && this.state.deliveryStatus === 'failed') this.end(tr("对端未响应，请确认设备在线后重试。"));
        else if (e.status === 4 && this.connectingId.includes(':')) this.end(tr("IP 直连失败，请检查电脑的直连地址和网络。"));
        else this.end(reasons[e.status ?? 0] ?? tr("连接已结束"));
      }
    } else if (e.type === 'ended') this.end(e.reason ?? '');
    else if (e.type === 'windowsUnlock') this.windowsUnlockEvent(e);
    else if (e.type === 'data' && e.message) this.data(e.message as ControlData);
    else if (e.type === 'microphone' && this.state.microphoneRequest !== 0 && e.request === this.state.microphoneRequest) {
      this.state.microphoneSharing = e.ok === true;
      if (e.ok && this.microphoneIdentity) {
        try { this.store.put(this.microphoneKey, this.microphoneIdentity); } catch { this.toast(tr("保存失败，请重试")); }
      }
      if (!e.ok) this.state.microphoneRequest = 0;
      if (e.text) this.toast(tr(e.text));
    }
    else if (e.type === 'cursor') this.receiveCursor(e);
    else if (e.type === 'cursorPosition') {
      const displayId = e.displayId ?? -1;
      this.state.hostCursor = this.state.viewOnly && displayId >= 0 ?
        { displayId: displayId, x: e.x ?? 0, y: e.y ?? 0 } : undefined;
    }
    else if (e.type === 'frame') {
      if (this.videoSurface === '0' || e.surfaceEpoch !== this.surfaceEpoch) return;
      if (e.displayId !== undefined && e.displayId !== this.state.selectedDisplay) return;
      const width = e.width ?? 16, height = e.height ?? 9;
      const target = this.resizeRequest;
      if (target && target.width && target.height && this.resizeTimeout >= 0) {
        // Accept scaled video, including rounding to even NV12 dimensions.
        this.resizeFrameReady = width > 0 && height > 0 &&
          Math.abs(width * target.height - height * target.width) <= 2 * Math.max(target.width, target.height);
      }
      if (!this.state.hasFrame || width !== this.state.width || height !== this.state.height) {
        this.state.hasFrame = true;
        this.state.width = width; this.state.height = height;
        this.platform.videoSize(width, height);
        this.scheduleDisplayFollow();
      }
      this.network.frame(e.frame ?? 0, e.latency ?? -1, this.state.width, this.state.height, this.now(), e.latencyCount ?? -1);
      if (this.previewEligible && this.historySaved && !this.previewSaved && !this.previewPending && this.previewAttempts < 3) {
        this.previewAttempts++; this.previewPending = true; this.send({ op: 'preview' });
      }
    } else if (e.type === 'network' && e.report) this.network.receive(e.report, this.now());
    else if (e.type === 'clipboard' && !this.state.viewOnly && e.text) {
      this.state.remoteClipboard = e.text;
      this.clipboardSync.copyRemote(e.text, false);
    } else if (e.type === 'clipboardSent') this.state.clipboardStatus = e.ok ? tr("已发送，请在远端粘贴") : tr("指令发送失败，请重试");
    else if (e.type === 'feedback') this.toast(e.text ?? '');
    else if (e.type === 'browser' && e.browser && this.state.ready && !this.state.viewOnly) {
      this.state.remoteFiles.receive(e.browser);
    } else if (e.type === 'file' && e.fileId !== undefined && e.progress !== undefined) {
      const transfers = this.state.transfers;
      if (e.sending) {
        if (transfers.sentProgress(e.fileId, e.progress)) this.startNextFile();
      } else {
        transfers.receivedProgress(e.fileId, e.name || 'received-file', e.progress, e.path ?? '');
      }
    } else if (e.type === 'privacyFailed') { this.privacyScreen.failed(Number(e.request)); this.syncPrivacy(); }
    else if (e.type === 'disconnectLockFailed') this.finishDisconnectLock(Number(e.request), false);
    else if (e.type === 'resolutionFailed') { this.resolutions.expire(Number(e.request)); this.syncResolutions(); }
    else if (e.type === 'settingsFailed') { this.video.expire(Number(e.request)); this.syncVideo(); }
    else if (e.type === 'preview') {
      this.previewPending = false;
      if (e.ok && e.path && this.previewEligible && this.state.previews &&
          e.displayId === this.state.selectedDisplay && (!e.surface || e.surface === this.videoSurface)) {
        const viewport = this.state.viewportReset;
        const current = (): boolean => e.session === this.session && e.connection === this.connection;
        const valid = (): boolean => current() && this.state.ready && this.previewEligible &&
          this.state.viewportReset === viewport && (!e.surface || e.surface === this.videoSurface);
        this.previewPending = true;
        this.store.savePreview(this.scope(), this.connectingId, e.path, e.surface, valid)
          .then((saved: boolean) => { if (saved && valid()) { this.previewSaved = true; this.history(); } })
          .catch(() => {}).finally(() => { if (current()) this.previewPending = false; });
      } else if (e.path) this.store.discardRaw(e.path);
    } else if (e.type === 'version') {
      if (e.request === this.localVersionRequest && this.foreground && this.state.consent) {
        if (e.ok) { this.state.update = e.latest ?? ''; this.state.updateStatus = this.state.update ? tr("发现新版本 {0}", [String(this.state.update)]) : tr("已是最新版本"); }
        else this.state.updateStatus = tr("暂无鸿蒙版本信息，请稍后重试");
      } else if (e.request === this.remoteVersionRequest && e.ok && e.latest && this.foreground && this.state.ready) {
        this.state.notice = tr("被控端版本过低，请升级到最新版本。"); this.state.modal = 'upgrade';
      }
    } else if (e.type === 'error') {
      this.state.signalText = e.text ?? tr("连接失败"); if (this.state.connecting) { this.end(e.text ?? tr("连接失败")); this.stopSignal(); }
      else if (!this.state.ready) { const text = e.text ?? tr("操作失败"); this.stopSignal(); this.state.signalText = text; } else this.toast(e.text ?? tr("操作失败"));
    }
  }
  private configureInbox(): void {
    if (this.state.identity) this.inbox.configure(`${this.scope()}:${this.state.identity}`);
    this.inbox.connect(this.state.signal === 1 && this.foreground && this.state.consent);
  }
  private windowsTarget: string = '';
  private windowsSubmitted: boolean = false;
  private windowsFromStore: boolean = false;
  private windowsDraft: string = '';
  private windowsToSave: string = '';
  private windowsTimeout: number = -1;

  cancelWindowsUnlock(): void {
    if (this.windowsTimeout >= 0) clearTimeout(this.windowsTimeout);
    this.windowsTimeout = -1;
    if (this.state.modal === 'windowsUnlock') this.state.modal = '';
    this.windowsTarget = this.windowsDraft = this.windowsToSave = this.state.windowsPassword = '';
    this.state.windowsHasDraft = this.state.windowsUseDraft = false;
    this.state.windowsRemember = this.state.windowsBlank = this.windowsSubmitted = this.windowsFromStore = false;
  }
  private windowsKey(): string { return MobileStore.windowsKey(this.scope(), this.connectingId); }
  private canUnlockWindows(): boolean {
    return this.foreground && this.state.ready && this.state.consent && this.state.remember &&
      !this.state.viewOnly && this.windowsTarget !== '' && !this.windowsSubmitted;
  }
  private windowsUnlockEvent(e: NativeEvent): void {
    if (!e.target || e.connection !== this.connection) return;
    if (e.state === 'offer') {
      if (!this.foreground || this.state.viewOnly || !this.state.remember) return;
      this.windowsTarget = e.target;
      this.state.windowsAllowsBlank = e.blank === true;
      this.windowsTimeout = setTimeout(() => this.cancelWindowsUnlock(), 120000);
      this.presentWindowsUnlock();
      return;
    }
    if (e.target !== this.windowsTarget) return;
    if (this.windowsSubmitted && this.foreground && this.state.ready && !this.state.viewOnly) {
      if (e.state === 'accepted' && this.windowsToSave) {
        this.store.saveSecret(this.windowsKey(), this.windowsToSave)
          .catch(() => this.toast(tr("无法更新本机保存的 Windows 密码。")));
      } else if ((e.state === 'rejected' && this.windowsFromStore) || (e.state === 'accepted' && this.windowsDraft)) {
        this.store.removeSecret(this.windowsKey())
          .catch(() => this.toast(tr("无法删除已保存的凭据")));
      }
      if (e.state === 'rejected') this.toast(tr("Windows 拒绝了账号密码。请关闭此提示，在远端登录界面重试或选择 PIN。"));
      else if (e.state === 'expired') this.toast(tr("请在远端登录界面完成解锁。"));
      else if (e.state === 'failed') this.toast(tr("无法提交 Windows 密码。"));
    }
    this.cancelWindowsUnlock();
  }
  private async presentWindowsUnlock(): Promise<void> {
    if (!this.canUnlockWindows()) return;
    const connection = this.connection, target = this.windowsTarget;
    let saved = '';
    try { saved = await this.store.secret(this.windowsKey()); }
    catch { this.toast(tr("已保存密码无法读取，请重新输入")); }
    if (connection !== this.connection || target !== this.windowsTarget || !this.canUnlockWindows()) return;
    if (this.state.modal) { this.cancelWindowsUnlock(); return; }
    const pending = saved.startsWith(MobileStore.pendingUnlock);
    const prefix = pending ? MobileStore.pendingUnlock : target + ':';
    if (saved.startsWith(prefix)) {
      const value = saved.substring(prefix.length);
      const blank = this.state.windowsAllowsBlank && value === 'B';
      if (blank || (value.startsWith('P') && value.length > 1)) {
        if (!pending) {
          this.windowsFromStore = true;
          this.sendWindowsUnlock(value.substring(1), blank, false);
          return;
        }
        this.windowsDraft = value;
        this.state.windowsBlank = blank;
        this.state.windowsHasDraft = this.state.windowsUseDraft = !blank;
        this.state.windowsRemember = true;
      }
    }
    this.release();
    this.state.modal = 'windowsUnlock';
  }
  submitWindowsUnlock(): void {
    if (this.state.modal !== 'windowsUnlock') return;
    this.windowsFromStore = this.state.windowsUseDraft || (this.state.windowsBlank && this.windowsDraft === 'B');
    const password = this.state.windowsUseDraft ? this.windowsDraft.substring(1) : this.state.windowsPassword;
    this.sendWindowsUnlock(password, this.state.windowsBlank, this.state.windowsRemember);
  }
  private sendWindowsUnlock(password: string, blank: boolean, remember: boolean): void {
    if (!this.canUnlockWindows()) return;
    if ((blank && !this.state.windowsAllowsBlank) || !MobileStore.validUnlockPassword(password, blank)) {
      this.toast(tr("无法提交 Windows 密码。")); return;
    }
    this.state.windowsPassword = '';
    this.state.modal = '';
    this.windowsSubmitted = true;
    if (remember) this.windowsToSave = this.windowsTarget + ':' + (blank ? 'B' : 'P' + password);
    clearTimeout(this.windowsTimeout);
    this.windowsTimeout = setTimeout(() => {
      this.cancelWindowsUnlock();
      this.toast(tr("请在远端登录界面完成解锁。"));
    }, 35000);
    this.send({ op: 'windowsUnlock', connection: this.connection, target: this.windowsTarget,
      password: password, blank: blank });
  }

  private connected(fingerprint: string): void {
    this.state.ready = true; this.state.connecting = false; this.state.modal = ''; this.state.page = 'session';
    this.microphoneIdentity = this.connectingId.includes(':') ? fingerprint : this.connectingId;
    this.restoreMicrophoneIfReady();
    const device: RecentDevice = { id: this.connectingId, name: this.state.hostName || this.connectingId,
      platform: this.state.platform, remember: this.state.remember, preview: '', alias: '', groups: [] };
    const password = this.pendingPassword; this.pendingPassword = '';
    const scope = this.scope(), connection = this.connection;
    this.store.saveRecent(scope, device, password, fingerprint).then(() => {
      if (connection === this.connection && scope === this.scope()) {
        this.historySaved = true;
        if (this.wakeOffer) this.store.wakeProfile(scope, device.id, this.wakeOffer, true);
        if (this.state.hostName) this.store.metadata(scope, device.id, this.state.hostName, this.state.platform);
        this.history();
      }
    }).catch(() => this.toast(tr("密码保存失败，本次连接仍可使用")));
    this.platform.connected(this.state.autoRotate, this.state.autoPictureInPicture, this.state.lockedLandscape, this.state.muted);
    this.updateClipboardSync();
    this.presentWindowsUnlock();
    this.syncResolutions();
    if (this.video.supported && this.video.requestId === 0) this.sendVideo(this.video.selection, 0);
    if (this.receivedHostInfo) this.checkRemote(this.remoteVersion);
  }
  private data(message: ControlData): void {
    if (message.type === 24) {
      const focus = message.text_focus;
      if (!focus || !this.pendingFocus || focus.request_id !== this.pendingFocus) return;
      this.cancelTextFocus();
      if (focus.state === 'editable' && this.canRequestFocus() && focus.display_id === this.state.selectedDisplay &&
          this.now() <= this.focusDeadline) this.showKeyboardForTextField();
      return;
    }
    if (message.type === 23) {
      this.finishDisconnectLock(message.request_id ?? 0, message.accepted === true);
      return;
    }
    if (message.type === 14 && message.video_codec) {
      this.network.remoteEncoder = message.video_codec.encoder;
      this.network.captureMethod = message.video_codec.capture_method ?? '';
      return;
    }
    if (message.type === 10 && message.privacy_status) { this.privacyScreen.receive(message.privacy_status, this.now()); this.syncPrivacy(); return; }
    if (message.type === 5) {
      this.serviceAvailable = message.service_status?.available === true;
      const wasAvailable = this.privacyScreen.isUserDesktop;
      this.privacyScreen.setInteractiveStage(message.service_status?.interactive_stage ?? '');
      if (wasAvailable !== this.privacyScreen.isUserDesktop) {
        this.resolutions.invalidateViewport();
        this.syncResolutions();
      }
      this.syncPrivacy(); return;
    }
    if (message.type === 12 && message.video_settings) {
      const v = message.video_settings;
      const fields = this.video.receive({ quality: v.quality, frameRate: v.frame_rate, preference: v.preference }, v.request_id, v.accepted === true);
      if ((fields & VideoSettings.SAVE_QUALITY) !== 0) this.setDefaultQuality(v.quality);
      if ((fields & VideoSettings.SAVE_RATE) !== 0) this.setDefaultRate(v.frame_rate);
      if ((fields & VideoSettings.SAVE_PREFERENCE) !== 0) this.setPreference(v.preference);
      if (!this.video.pending && this.settingsTimeout >= 0) clearTimeout(this.settingsTimeout); this.syncVideo(); return;
    }
    if (message.type === 16 && message.display_resolution && message.display_resolutions) {
      const confirmed = this.resolutions.receive(message.display_resolution, message.display_resolutions,
        (display: ResolutionDisplay) => this.resolutionStore.rememberScale(this.resolutionScope, this.connectingId, display));
      if (confirmed) this.resolutionStore.remember(this.resolutionScope, this.connectingId, confirmed);
      if (!this.resolutions.pending && this.resolutionTimeout >= 0) clearTimeout(this.resolutionTimeout);
      this.syncResolutions(); return;
    }
    if (message.host_info) {
      const info = message.host_info;
      if (info.vdd_unavailable && !this.vddUnavailable) {
        this.toast(tr("被控端无法启用虚拟显示驱动（VDD），分辨率可能受限。"));
      }
      this.vddUnavailable = info.vdd_unavailable === true;
      this.supportsTextFocus = info.supports_text_focus === true;
      this.wakeOffer = info.wake_on_lan;
      if (this.historySaved && this.wakeOffer) this.store.wakeProfile(this.scope(), this.connectingId, this.wakeOffer, true);
      this.state.lockOnDisconnect = info.lock_on_disconnect;
      this.state.otherControllersConnected = info.other_controllers_connected === true;
      if (this.state.otherControllersConnected) this.resolutions.invalidateViewport();
      this.state.supportsMicrophone = info.supports_microphone === true;
      if (!this.state.supportsMicrophone && this.state.microphoneRequest) this.stopMicrophone();
      const textInput = info.supports_text_input === true;
      if (this.state.supportsTextInput !== textInput) this.release();
      this.state.supportsTextInput = textInput;
      this.state.prefersImeKeys = info.platform === 'windows' ||
        (info.platform === 'macos' && info.prefers_ime_keys !== false);
      this.state.supportsNativeTouch = info.supports_native_touch === true;
      this.state.supportsNativePen = info.supports_native_pen === true;
      this.state.supportsRelativeMouse = info.supports_relative_mouse === true;
      this.waylandPointer = info.uses_wayland_pointer === true;
      this.state.platform = info.platform; this.loadKeyboardMapping(); this.state.hostName = info.host_name;
      this.restoreMicrophoneIfReady();
      this.state.displays = Array.isArray(info.displays) ? info.displays.slice(0, 32) : [];
      const fixed = info.fixed_display ?? -1;
      this.state.displayFixed = fixed >= 0 && fixed < this.state.displays.length;
      const actual = this.state.displayFixed ? fixed : (info.active_display ?? -1);
      const epoch = info.view_epoch ?? info.capture_epoch ?? -1;
      this.displayUpdates = info.display_revision !== undefined;
      if ((actual >= 0 || this.displayUpdates) && actual < this.state.displays.length &&
          (actual !== this.state.selectedDisplay || (this.captureEpoch >= 0 && epoch !== this.captureEpoch))) {
        this.applyDisplay(actual, true);
      }
      this.captureEpoch = epoch;
      this.resolutions.host(info.display_resolutions === undefined ? [] : info.display_resolutions); this.syncResolutions();
      this.store.metadata(this.scope(), this.connectingId, info.host_name, info.platform);
      const supported = this.video.supported; this.video.support(info.supports_video_settings === true, info.supports_high_frame_rate === true); this.syncVideo();
      if (this.state.ready && this.video.supported && !supported) this.sendVideo(this.video.selection, 0);
      this.receivedHostInfo = true; this.remoteVersion = info.app_version; this.checkRemote(info.app_version);
    }
  }
}
