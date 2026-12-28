import { tr } from './Localization';
import { common } from '@kit.AbilityKit';
import { preferences } from '@kit.ArkData';
import { asset } from '@kit.AssetStoreKit';
import { cryptoFramework } from '@kit.CryptoArchitectureKit';
import { util } from '@kit.ArkTS';
import { fileIo as fs } from '@kit.CoreFileKit';
import { image } from '@kit.ImageKit';
import bridge from 'libcrossdesk.so';

export interface SessionPreferences {
  muted?: boolean;
  clipboardSync?: boolean;
  orbDockedLeft?: boolean;
  orbVerticalFraction?: number;
  autoKeyboard?: boolean;
  swapMacCtrlCmd?: boolean;
  relative: boolean; virtualMouseVisible: boolean; fixedMousePointer?: boolean; mouseBarFollowsPointer?: boolean;
  fixedPicture: boolean;
  gameMode: boolean; gameMouseVisible?: boolean; nativeTouch: boolean; autoRotate?: boolean; lockedLandscape?: boolean; invertWheel?: boolean;
  videoPreference?: number; defaultQuality: number; defaultRate: number;
}
export interface WakeProfile { mac: string; ip: string; proxy?: string; }
export interface RecentDevice {
  wake?: WakeProfile;
  sessionPreferences?: SessionPreferences;
  id: string; name: string; alias: string; groups: string[];
  platform: string; remember: boolean; savedPasswordRejected?: boolean;
  preview: string; credentialRef?: string; fingerprint?: string;
}
export class MobileStore {
  private static trustLoading?: Promise<string>;
  private data: preferences.Preferences;
  readonly directory: string;
  readonly previewDirectory: string;
  private previewEpoch: number = 0;
  static preferences(context: common.UIAbilityContext): preferences.Preferences {
    return preferences.getPreferencesSync(context, { name: 'crossdesk_mobile' });
  }
  constructor(context: common.UIAbilityContext) {
    this.data = MobileStore.preferences(context);
    this.directory = `${context.filesDir}/mobile`;
    this.previewDirectory = `${context.cacheDir}/mobile-previews`;
    try { fs.mkdirSync(this.previewDirectory, true); } catch {}
    for (const name of ['', '/outgoing', '/received']) {
      try { fs.mkdirSync(this.directory + name, true); } catch { /* Existing directories are reusable. */ }
    }
  }
  text(key: string, fallback: string = ''): string { const value = this.data.getSync(key, fallback); return typeof value === 'string' ? value : fallback; }
  flag(key: string, fallback: boolean = false): boolean { const value = this.data.getSync(key, fallback); return typeof value === 'boolean' ? value : fallback; }
  remove(key: string): void { this.data.deleteSync(key); this.data.flushSync(); }
  has(key: string): boolean { return this.data.hasSync(key); }
  keys(): string[] { return Object.keys(this.data.getAllSync()); }
  setRotation(autoRotate: boolean, lockedLandscape: boolean): void {
    this.data.putSync('lockedLandscape', lockedLandscape);
    this.put('autoRotate', autoRotate);
  }
  setMouseBarMode(pinned: boolean, follows: boolean): void {
    this.data.putSync('fixedMousePointer', pinned);
    this.put('mouseBarFollowsPointer', follows);
  }
  setOrbPlacement(left: boolean, fraction: number): void {
    this.data.putSync('orbDockedLeft', left);
    this.put('orbVerticalFraction', fraction);
  }
  number(key: string, fallback: number): number { const value = this.data.getSync(key, fallback); return typeof value === 'number' ? value : fallback; }
  put(key: string, value: string | number | boolean): void { this.data.putSync(key, value); this.data.flushSync(); }
  static scope(server: string, port: number): string { return `${server.trim().toLowerCase().replace(/\.$/, '')}:${port}`; }
  static microphoneKey(scope: string, id: string): string { return `microphone:${JSON.stringify([scope, id])}`; }
  static async hash(value: string): Promise<string> {
    const md = cryptoFramework.createMd('SHA256'); await md.update({ data: new util.TextEncoder().encodeInto(value) });
    const digest = await md.digest(); return Array.from(digest.data).map((b: number) => b.toString(16).padStart(2, '0')).join('');
  }
  private async query(key: string): Promise<asset.AssetMap> {
    const query: asset.AssetMap = new Map();
    query.set(asset.Tag.ALIAS, new util.TextEncoder().encodeInto(await MobileStore.hash(`crossdesk-mobile:${key}`)));
    return query;
  }
  async secret(key: string): Promise<string> {
    const query = await this.query(key); query.set(asset.Tag.RETURN_TYPE, asset.ReturnType.ALL);
    try {
      const found = await asset.query(query); const value = found.length ? found[0].get(asset.Tag.SECRET) : undefined;
      return value instanceof Uint8Array ? util.TextDecoder.create('utf-8').decodeWithStream(value) : '';
    } catch (error) {
      if ((error as ErrorWithCode).code === asset.ErrorCode.NOT_FOUND) return '';
      throw new Error(tr("安全存储不可用，请解锁设备后重试"));
    }
  }
  async saveSecret(key: string, value: string): Promise<void> {
    if (!value) { await this.removeSecret(key); return; }
    const attributes = await this.query(key);
    attributes.set(asset.Tag.SECRET, new util.TextEncoder().encodeInto(value));
    attributes.set(asset.Tag.ACCESSIBILITY, asset.Accessibility.DEVICE_FIRST_UNLOCKED);
    attributes.set(asset.Tag.SYNC_TYPE, asset.SyncType.NEVER);
    attributes.set(asset.Tag.CONFLICT_RESOLUTION, asset.ConflictResolution.OVERWRITE);
    await asset.add(attributes);
  }
  async removeSecret(key: string): Promise<void> {
    try { await asset.remove(await this.query(key)); }
    catch (error) { if ((error as ErrorWithCode).code !== asset.ErrorCode.NOT_FOUND) throw new Error(tr("无法删除已保存的凭据")); }
  }
  async trustKey(): Promise<string> {
    // Serializes pairing export and reconnects, including overlapping page lifetimes.
    if (MobileStore.trustLoading) return MobileStore.trustLoading;
    const task = this.loadTrustKey(); MobileStore.trustLoading = task;
    try { return await task; }
    finally { if (MobileStore.trustLoading === task) MobileStore.trustLoading = undefined; }
  }
  private async loadTrustKey(): Promise<string> {
    let seed = await this.secret('device-trust:v1');
    if (!seed) {
      if (this.flag('deviceTrustInitialized')) throw new Error('Device signing identity missing');
      seed = bridge.mobileGenerateTrustKey();
      await this.saveSecret('device-trust:v1', seed);
    }
    // Validate persisted data without replacing a corrupt/unavailable identity.
    bridge.mobileTrustInfo(seed, '');
    this.put('deviceTrustInitialized', true);
    return seed;
  }
  recent(scope: string): RecentDevice[] {
    try {
      const entries = JSON.parse(this.text(`recent:${scope}`, '[]')) as RecentDevice[];
      return entries.filter((d: RecentDevice) => typeof d.id === 'string' && (/^[0-9]{9}$/.test(d.id) || (d.id.includes(':') && bridge.mobileDirectEndpoint(d.id) === d.id)) && typeof d.name === 'string').slice(0, 20)
        .map((d: RecentDevice) => {
          d.alias = typeof d.alias === 'string' ? d.alias : '';
          d.groups = Array.isArray(d.groups) ? d.groups : [];
          try { if (typeof d.preview !== 'string' || !d.preview.startsWith(`${this.previewDirectory}/`) || !fs.accessSync(d.preview)) d.preview = ''; }
          catch { d.preview = ''; }
          return d;
        });
    } catch { return []; }
  }
  private mutations: Map<string, number> = new Map();
  private revision(scope: string, id: string): number {
    const key = scope + '/' + id, next = (this.mutations.get(key) ?? 0) + 1;
    this.mutations.set(key, next); return next;
  }
  static windowsKey(scope: string, id: string): string { return 'windows-unlock-v1:' + scope + '/' + id; }
  static readonly pendingUnlock: string = 'pending:';
  static supportsWindowsUnlock(platform: string): boolean {
    return !platform || platform === 'unknown' || platform === 'windows';
  }
  static validUnlockPassword(password: string, blank: boolean): boolean {
    return blank === (password === '') && !password.includes('\0') &&
      new util.TextEncoder().encodeInto(password).length <= 1024;
  }
  rejectSavedPassword(scope: string, id: string): void {
    const entries = this.recent(scope);
    const device = entries.find((d: RecentDevice) => d.id === id);
    if (!device?.remember || device.savedPasswordRejected) return;
    device.savedPasswordRejected = true;
    this.put(`recent:${scope}`, JSON.stringify(entries));
  }
  async editPassword(scope: string, id: string, lock: boolean, password: string, blank: boolean): Promise<string> {
    const device = this.recent(scope).find((d: RecentDevice) => d.id === id);
    if (!device) return tr("保存失败，请重试");
    if (lock) {
      if (!MobileStore.supportsWindowsUnlock(device.platform) || (blank && device.platform !== 'windows') ||
        !MobileStore.validUnlockPassword(password, blank)) return tr("无法提交 Windows 密码。");
      const key = MobileStore.windowsKey(scope, id);
      const previous = await this.secret(key);
      const target = previous.substring(0, previous.indexOf(':'));
      // Never bind an offline edit to an account that has not been confirmed.
      const prefix = !blank && /^CrossDesk\/WindowsUnlock\/viewer\/[0-9a-f]{64}$/.test(target) ?
        target + ':' : MobileStore.pendingUnlock;
      await this.saveSecret(key, prefix + (blank ? 'B' : 'P' + password));
      return '';
    }
    const direct = id.includes(':');
    if (direct && !/^[A-Za-z0-9]{6}$/.test(password)) return tr("访问密码必须为 6 位英文字母或数字，区分大小写。");
    if (blank || !/^[A-Za-z0-9]{1,6}$/.test(password)) return tr("请输入 1–6 位英文字母或数字密码");
    if (direct && bridge.mobileDirectEndpoint(id, true)) {
      if (!device.credentialRef || !device.fingerprint || !/^[0-9a-f]{64}$/.test(device.fingerprint))
        return tr("请先通过此域名连接并勾选「保存密码」，以确认设备身份。");
      await this.saveSecret('domain-v1:' + scope + ':' + id + ':' + device.credentialRef, device.fingerprint + ':' + password);
    } else {
      await this.saveSecret('password:' + scope + ':' + id, password);
    }
    if (!device.remember || device.savedPasswordRejected) {
      const entries = this.recent(scope);
      const updated = entries.find((d: RecentDevice) => d.id === id);
      if (!updated) return tr("保存失败，请重试");
      updated.remember = true;
      updated.savedPasswordRejected = false;
      this.put('recent:' + scope, JSON.stringify(entries));
    }
    return '';
  }
  async saveRecent(scope: string, device: RecentDevice, password: string, fingerprint: string = ''): Promise<void> {
    const revision = this.revision(scope, device.id);
    const domain = device.id.includes(':') && !!bridge.mobileDirectEndpoint(device.id, true);
    if (domain && device.remember) {
      if (!/^[0-9a-f]{64}$/.test(fingerprint)) throw new Error(tr("直连证书无效"));
      device.credentialRef = util.generateRandomUUID();
      device.fingerprint = fingerprint;
      await this.saveSecret(`domain-v1:${scope}:${device.id}:${device.credentialRef}`, fingerprint + ':' + password);
    } else if (!domain) {
      if (device.remember) await this.saveSecret(`password:${scope}:${device.id}`, password);
      else await this.removeSecret(`password:${scope}:${device.id}`);
    }
    if (this.mutations.get(scope + '/' + device.id) !== revision) {
      if (device.credentialRef) await this.removeSecret(`domain-v1:${scope}:${device.id}:${device.credentialRef}`);
      return;
    }
    const old = this.recent(scope), previous = old.find((d: RecentDevice) => d.id === device.id);
    device.savedPasswordRejected = false;
    device.preview = previous?.preview ?? '';
    device.alias = previous?.alias ?? '';
    device.groups = previous?.groups ?? [];
    device.sessionPreferences = previous?.sessionPreferences;
    device.wake = previous?.wake;
    if (device.name === device.id && previous) device.name = previous.name;
    const next = [device, ...old.filter((d: RecentDevice) => d.id !== device.id)].slice(0, 20);
    try {
      this.put(`recent:${scope}`, JSON.stringify(next));
    } catch (error) {
      if (device.credentialRef) await this.removeSecret(`domain-v1:${scope}:${device.id}:${device.credentialRef}`);
      throw error as Error;
    }
    if (!device.remember) await this.removeSecret(MobileStore.windowsKey(scope, device.id));
    if (previous?.credentialRef) await this.removeSecret(`domain-v1:${scope}:${device.id}:${previous.credentialRef}`);
    for (const dropped of old.filter((d: RecentDevice) => !next.some((n: RecentDevice) => n.id === d.id))) {
      await this.removeSecret(MobileStore.windowsKey(scope, dropped.id));
      if (dropped.credentialRef) await this.removeSecret(`domain-v1:${scope}:${dropped.id}:${dropped.credentialRef}`);
      await this.removeSecret(`password:${scope}:${dropped.id}`); this.removePreview(dropped.preview);
    }
  }
  setSessionPreferences(scope: string, id: string, settings?: SessionPreferences): boolean {
    const entries = this.recent(scope);
    const device = entries.find((d: RecentDevice) => d.id === id);
    if (!device) return false;
    device.sessionPreferences = settings;
    this.put(`recent:${scope}`, JSON.stringify(entries));
    return true;
  }
  wakeProfile(scope: string, id: string, profile: WakeProfile, learned: boolean): void {
    const entries = this.recent(scope);
    const device = entries.find((d: RecentDevice) => d.id === id);
    if (!device || (learned && device.wake?.mac)) return;
    device.wake = { mac: profile.mac, ip: profile.ip,
      proxy: learned ? device.wake?.proxy : profile.proxy };
    this.put('recent:' + scope, JSON.stringify(entries));
  }
  metadata(scope: string, id: string, name: string, platform: string): void {
    const entries = this.recent(scope);
    const device = entries.find((d: RecentDevice) => d.id === id);
    if (!device) return;
    if (name && name.trim()) device.name = name.trim();
    device.platform = platform;
    this.put(`recent:${scope}`, JSON.stringify(entries));
  }
  editRecent(scope: string, id: string, alias?: string, groups?: string[]): void {
    const entries = this.recent(scope);
    const device = entries.find((d: RecentDevice) => d.id === id);
    if (!device) return;
    if (alias !== undefined) device.alias = alias.trim();
    if (groups !== undefined) device.groups = Array.from(new Set<string>(groups)).sort();
    this.put(`recent:${scope}`, JSON.stringify(entries));
  }
  deleteGroup(scope: string, group: string): void {
    if (!group) return;
    const entries = this.recent(scope);
    if (!entries.some((device: RecentDevice) => device.groups.includes(group))) return;
    entries.forEach((device: RecentDevice) => {
      device.groups = device.groups.filter((name: string) => name !== group);
    });
    this.put(`recent:${scope}`, JSON.stringify(entries));
  }
  async delete(scope: string, id: string): Promise<void> {
    this.revision(scope, id);
    const old = this.recent(scope), ref = old.find((d: RecentDevice) => d.id === id)?.credentialRef;
    this.put(`recent:${scope}`, JSON.stringify(old.filter((d: RecentDevice) => d.id !== id)));
    this.remove(MobileStore.microphoneKey(scope, id));
    await this.removeSecret(MobileStore.windowsKey(scope, id));
    if (ref) await this.removeSecret(`domain-v1:${scope}:${id}:${ref}`);
    await this.removeSecret(`password:${scope}:${id}`);
    this.removePreview(old.find((d: RecentDevice) => d.id === id)?.preview ?? '');
  }
  private removePreview(path: string): void {
    if (!path.startsWith(`${this.previewDirectory}/`)) return;
    try { fs.unlinkSync(path); } catch { /* Already removed. */ }
  }
  clearPreviews(): void {
    this.previewEpoch++;
    let names: string[] = [];
    try { names = fs.listFileSync(this.previewDirectory); } catch { /* The system may already have cleared the cache. */ }
    for (const name of names) this.removePreview(`${this.previewDirectory}/${name}`);
  }
  discardRaw(path: string): void {
    if (!path.startsWith(`${this.previewDirectory}/preview-`) || !/^preview-[0-9]+-[0-9]+\.rgba$/.test(path.substring(this.previewDirectory.length + 1))) return;
    try { fs.unlinkSync(path); } catch { /* Already removed. */ }
  }
  discardOutgoing(path: string): void {
    if (!path.startsWith(`${this.directory}/outgoing/`) || path.substring(this.directory.length + 10).includes('/')) return;
    try { fs.unlinkSync(path); } catch { /* Already removed. */ }
  }
  // Only sample the decoded video surface during display handover, never the full screen.
  static async hasVideoContent(surface: string): Promise<boolean> {
    let frame: image.PixelMap | undefined;
    let sample: image.PixelMap | undefined;
    try {
      frame = await image.createPixelMapFromSurface(surface);
      const size = (await frame.getImageInfo()).size;
      sample = await frame.createScaledPixelMap(24 / size.width, 16 / size.height);
      const pixels = new Uint8Array(sample.getPixelBytesNumber());
      await sample.readPixelsToBuffer(pixels.buffer);
      for (let i = 0; i + 3 < pixels.length; i += 4) {
        if (pixels[i] > 8 || pixels[i + 1] > 8 || pixels[i + 2] > 8) return true;
      }
    } catch { /* Surface replacement can invalidate a readback. */ }
    finally {
      if (sample) sample.release();
      if (frame) frame.release();
    }
    return false;
  }
  async savePreview(scope: string, id: string, raw: string, surface?: string, valid: () => boolean = () => true): Promise<boolean> {
    if (!raw.startsWith(`${this.previewDirectory}/preview-`) || !/^preview-[0-9]+-[0-9]+\.rgba$/.test(raw.substring(this.previewDirectory.length + 1))) return false;
    const epoch = this.previewEpoch;
    let pixel: image.PixelMap | undefined;
    const packer = image.createImagePacker();
    let output: fs.File | undefined;
    let temporary = '';
    try {
      if (!this.flag('previews') || !this.flag('consent') || !this.recent(scope).some((d: RecentDevice) => d.id === id)) return false;
      if (surface) {
        if (!valid()) return false;
        const frame = await image.createPixelMapFromSurface(surface);
        try {
          const size = (await frame.getImageInfo()).size;
          const factor = Math.max(640 / size.width, 360 / size.height);
          pixel = await frame.createScaledPixelMap(factor, factor);
          const scaled = (await pixel.getImageInfo()).size;
          await pixel.crop({ x: Math.floor((scaled.width - 640) / 2), y: Math.floor((scaled.height - 360) / 2),
            size: { width: 640, height: 360 } });
        } finally { frame.release(); }
      } else {
        const file = fs.openSync(raw, fs.OpenMode.READ_ONLY); const bytes = new ArrayBuffer(640 * 360 * 4);
        try { if (fs.readSync(file.fd, bytes) !== bytes.byteLength) return false; } finally { fs.closeSync(file); }
        pixel = await image.createPixelMap(bytes, { size: { width: 640, height: 360 }, pixelFormat: image.PixelMapFormat.RGBA_8888 });
      }
      const destination = `${this.previewDirectory}/${await MobileStore.hash(`${scope}:${id}`)}.jpg`;
      temporary = `${raw}.tmp`;
      output = fs.openSync(temporary, fs.OpenMode.CREATE | fs.OpenMode.WRITE_ONLY | fs.OpenMode.TRUNC);
      await packer.packToFile(pixel, output.fd, { format: 'image/jpeg', quality: 82 }); fs.closeSync(output); output = undefined;
      if (!valid() || epoch !== this.previewEpoch || !this.flag('previews') || !this.flag('consent')) return false;
      const entries = this.recent(scope), target = entries.find((d: RecentDevice) => d.id === id); if (!target) return false;
      fs.renameSync(temporary, destination); temporary = ''; target.preview = destination;
      this.put(`recent:${scope}`, JSON.stringify(entries));
      return true;
    } finally {
      if (output) fs.closeSync(output); if (pixel) pixel.release(); packer.release();
      try { fs.unlinkSync(raw); } catch { /* Revocation may already have removed it. */ }
      if (temporary) try { fs.unlinkSync(temporary); } catch { /* Best effort cleanup. */ }
    }
  }
}
interface ErrorWithCode { code: number; }
