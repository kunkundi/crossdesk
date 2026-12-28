import { tr } from './Localization';

export interface ResolutionMode { width: number; height: number; }
export interface ResolutionPreference extends ResolutionMode { display_key: string; pixel_size?: ResolutionMode; follow?: boolean; }
export interface ResolutionDisplay extends ResolutionPreference {
  display_id: number; display_key: string; width: number; height: number; modes: ResolutionMode[];
  preference_key?: string;
  virtual_follow?: boolean; supports_virtual_follow?: boolean; viewport_follow?: string;
  desktop_scale?: number; scale_percent?: number; scale_percentages?: number[];
}
interface DisplayQuery extends ResolutionMode {
  display: ResolutionDisplay; mac: boolean; privacy: boolean; fallback: boolean; fixed?: boolean;
}
interface DisplayMatch extends ResolutionMode {
  virtual_follow: boolean; viewport_scale: number;
}
export interface ResolutionRequest {
  display_id: number; display_key: string; width?: number; height?: number; request_id: number; accepted: boolean;
  virtual_follow?: boolean; viewport_scale?: number; scale_percent?: number;
}
function matchesKey(saved: string, current: string): boolean {
  if (saved === current) return true;
  if (current.startsWith('CrossDeskMac/Instance/')) return current === 'CrossDeskMac/Instance/' + saved;
  return current.length === 36 && saved.endsWith(current) &&
    /^[1-9][0-9]{0,9}\|[0-9a-fA-F]{8}(-[0-9a-fA-F]{4}){3}-[0-9a-fA-F]{12}$/.test(saved) &&
    Number(saved.slice(0, saved.indexOf('|'))) <= 0xffffffff;
}
function preferenceKey(display: ResolutionDisplay): string {
  const stable = display.preference_key;
  return typeof stable === 'string' && matchesKey(display.display_key, stable) ? stable : display.display_key;
}
function scalePrefix(display: ResolutionDisplay): string {
  return display.virtual_follow ? 'virtual:' : 'physical:';
}
export function scaleKey(display: ResolutionDisplay): string {
  return scalePrefix(display) + display.display_key;
}
export function scalePercent(display: ResolutionDisplay): number {
  return display.scale_percent ?? Math.round((display.desktop_scale ?? 1) * 100);
}
export function scaleOptions(display: ResolutionDisplay): number[] {
  const levels = display.scale_percentages;
  if (!levels || !Array.isArray(levels) || levels.length < 2 || levels.length > 32 ||
      !levels.includes(scalePercent(display))) return [];
  let previous = 99;
  for (const level of levels) {
    if (!Number.isInteger(level) || level <= previous || level > 500) return [];
    previous = level;
  }
  return levels;
}
export function resolutionLabel(mode: ResolutionMode): string { return `${mode.width} × ${mode.height}`; }
function sameMode(a: ResolutionMode, b: ResolutionMode): boolean { return a.width === b.width && a.height === b.height; }
function validMode(mode: ResolutionMode): boolean {
  return !!mode && Number.isInteger(mode.width) && Number.isInteger(mode.height) &&
    mode.width > 0 && mode.width <= 32768 && mode.height > 0 && mode.height <= 32768;
}
export function validResolutionPreference(value: ResolutionPreference): boolean {
  if (!validMode(value) || (value.pixel_size !== undefined && !validMode(value.pixel_size)) ||
      typeof value.display_key !== 'string' || !value.display_key.length ||
      value.display_key.length > 1024 || value.display_key.includes('\0')) return false;
  const bytes = Array.from(value.display_key).reduce((n: number, c: string) => {
    const point = c.codePointAt(0) ?? 0;
    return n + (point < 128 ? 1 : point < 2048 ? 2 : point < 65536 ? 3 : 4);
  }, 0);
  return bytes <= 1024;
}
function resolutionPreference(value: ResolutionPreference): ResolutionPreference {
  const result: ResolutionPreference = { display_key: value.display_key, width: value.width, height: value.height };
  if (value.pixel_size) result.pixel_size = { width: value.pixel_size.width, height: value.pixel_size.height };
  return result;
}
export function displayPreference(display: ResolutionDisplay): ResolutionPreference {
  const result = resolutionPreference(display);
  result.display_key = preferenceKey(display);
  return result;
}
export function readResolutionPreferences(text: string): ResolutionPreference[] {
  if (text.length > 65536) return [];
  try {
    const values = JSON.parse(text) as ResolutionPreference[];
    if (!Array.isArray(values) || values.length > 32) return [];
    const keys: string[] = [];
    const result: ResolutionPreference[] = [];
    for (const value of values) {
      if (!validResolutionPreference(value) || keys.includes(value.display_key)) return [];
      keys.push(value.display_key);
      const entry = resolutionPreference(value);
      if (value.follow === true) entry.follow = true;
      result.push(entry);
    }
    return result;
  } catch { return []; }
}
export class RemoteResolutionStore {
  private read: (key: string) => string;
  private write: (key: string, value: string) => void;
  private keys: () => string[];
  constructor(read: (key: string) => string, write: (key: string, value: string) => void, keys: () => string[]) {
    this.read = read; this.write = write; this.keys = keys;
  }
  load(scope: string, id: string): ResolutionPreference[] {
    if (!id) return [];
    try { return readResolutionPreferences(this.read(`resolutions:${JSON.stringify([scope, id])}`)); }
    catch { return []; }
  }
  scale(scope: string, id: string, display: ResolutionDisplay): number {
    if (!id) return 0;
    try {
      const key = preferenceKey(display);
      const prefix = scalePrefix(display);
      const value = this.read(`dpi:${JSON.stringify([scope, id, prefix + key])}`);
      if (value || key === display.display_key) return Number(value) || 0;
      const instance = this.read(`dpi:${JSON.stringify([scope, id, scaleKey(display)])}`);
      if (instance) return Number(instance) || 0;
      let legacy: number | undefined = undefined;
      for (const name of this.keys()) {
        if (!name.startsWith('dpi:')) continue;
        let parts: string[];
        try { parts = JSON.parse(name.slice(4)) as string[]; } catch { continue; }
        if (!Array.isArray(parts) || parts[0] !== scope || parts[1] !== id || typeof parts[2] !== 'string' ||
            !parts[2].startsWith(prefix) || !matchesKey(parts[2].slice(prefix.length), key)) continue;
        const percent = Number(this.read(name)) || 0;
        if (legacy !== undefined && legacy !== percent) return 0;
        legacy = percent;
      }
      return legacy ?? 0;
    }
    catch { return 0; }
  }
  rememberScale(scope: string, id: string, display: ResolutionDisplay): void {
    if (!id || !scaleOptions(display).length) return;
    try { this.write(`dpi:${JSON.stringify([scope, id, scalePrefix(display) + preferenceKey(display)])}`, String(scalePercent(display))); }
    catch { console.warn('Could not save remote display scale'); }
  }
  remember(scope: string, id: string, preference: ResolutionPreference, follow: boolean = false): void {
    if (!id || !validResolutionPreference(preference)) return;
    try {
      const values = this.load(scope, id).filter((value: ResolutionPreference) => !matchesKey(value.display_key, preference.display_key));
      if (values.length >= 32) values.shift();
      const entry = resolutionPreference(preference);
      if (follow) entry.follow = true;
      values.push(entry);
      this.write(`resolutions:${JSON.stringify([scope, id])}`, JSON.stringify(values));
      // A fixed macOS mode also selects the backing density.
      if (!follow && entry.pixel_size) this.write(`dpi:${JSON.stringify([scope, id, 'physical:' + entry.display_key])}`, '0');
    } catch { console.warn('Could not save remote display resolution'); }
  }
}
export class RemoteDisplayResolutions {
  displays: ResolutionDisplay[] = [];
  requested?: ResolutionRequest;
  pending: boolean = false;
  failed: boolean = false;
  display(id: number): ResolutionDisplay | undefined { return this.displays.find((d: ResolutionDisplay) => d.display_id === id); }
  following: Set<string> = new Set<string>();
  private physicalModes: Map<string, ResolutionMode> = new Map<string, ResolutionMode>();
  private lastId: number = 0;
  private lastKey: string = '';
  private checkedScaleKey: string = '';
  private lastSize?: ResolutionMode;
  private automatic: boolean = false;
  fixedOnVirtualDisplay: boolean = false;
  private fallback: boolean = false;
  private canRetryResize: boolean = false;
  // Retry a dropped virtual desktop once, without repeating first activation.
  retryingResize(): boolean {
    return this.canRetryResize && !this.pending && (this.fallback || (!this.failed &&
      this.displays.some((d: ResolutionDisplay) => d.display_key === this.lastKey && !d.virtual_follow)));
  }
  invalidateViewport(): void { this.lastKey = ''; this.canRetryResize = false; }
  fixedMode(display: ResolutionDisplay, resolve: (query: string) => string): ResolutionMode | undefined {
    if (display.modes.some((mode: ResolutionMode) => sameMode(display, mode))) return display;
    const hint = this.physicalModes.get(display.display_key) ?? display;
    const query: DisplayQuery = { display: display, width: hint.width, height: hint.height,
      mac: false, privacy: false, fallback: false, fixed: true };
    const target = JSON.parse(resolve(JSON.stringify(query))) as ResolutionMode;
    if (validMode(target) && display.modes.some((mode: ResolutionMode) => sameMode(mode, target))) return target;
    this.failed = true;
    return undefined;
  }
  follows(display: ResolutionDisplay): boolean {
    const key = preferenceKey(display);
    return Array.from(this.following).some((saved: string) => matchesKey(saved, key));
  }
  select(display: ResolutionDisplay, follow: boolean): void {
    const key = preferenceKey(display);
    this.following.forEach((saved: string) => { if (matchesKey(saved, key)) this.following.delete(saved); });
    if (follow) this.following.add(key);
    this.requested = undefined;
    this.invalidateViewport();
    this.fallback = false;
    this.failed = false;
  }
  begin(id: number, mode: ResolutionMode, match?: DisplayMatch): ResolutionRequest | undefined {
    const display = this.display(id);
    const virtual = match?.virtual_follow ?? false;
    if (this.pending || !display || !validMode(mode) ||
        (!virtual && !display.modes.some((m: ResolutionMode) => sameMode(m, mode)))) return undefined;
    if (sameMode(display, mode) && (display.virtual_follow ?? false) === virtual) {
      this.failed = false;
      return undefined;
    }
    this.lastId = ((this.lastId + 1) >>> 0) || 1;
    this.requested = { display_id: id, display_key: display.display_key, width: mode.width,
      height: mode.height, request_id: this.lastId, accepted: false,
      virtual_follow: virtual, viewport_scale: match?.viewport_scale ?? 0 };
    this.pending = true; this.failed = false; this.automatic = match !== undefined; this.fallback = false;
    this.fixedOnVirtualDisplay = !this.automatic && display.virtual_follow === true && display.supports_virtual_follow === true;
    if (!this.automatic) this.canRetryResize = false;
    return this.requested;
  }
  needsScaleCheck(display: ResolutionDisplay): boolean {
    return !this.failed && this.checkedScaleKey !== scaleKey(display) && scaleOptions(display).length > 0;
  }
  beginScale(id: number, percent: number, restoring: boolean = false): ResolutionRequest | undefined {
    const display = this.display(id);
    if (this.pending || !display || !scaleOptions(display).length || (restoring && !this.needsScaleCheck(display))) return undefined;
    this.checkedScaleKey = scaleKey(display);
    if (!scaleOptions(display).includes(percent) || percent === scalePercent(display)) return undefined;
    this.lastId = ((this.lastId + 1) >>> 0) || 1;
    this.requested = { display_id: id, display_key: display.display_key, scale_percent: percent,
      request_id: this.lastId, accepted: false, virtual_follow: display.virtual_follow ?? false };
    this.pending = true; this.failed = false; this.automatic = restoring; this.fallback = false;
    this.fixedOnVirtualDisplay = false;
    return this.requested;
  }
  match(id: number, size: ResolutionMode, mac: boolean, privacy: boolean,
    resolve: (query: string) => string): ResolutionRequest | undefined {
    const display = this.display(id);
    if (this.pending || !display || size.width < 320 || size.height < 320 ||
        !this.follows(display) || !display.modes.length) return undefined;
    const same = this.lastKey === display.display_key && !!this.lastSize && sameMode(this.lastSize, size);
    const retry = same && this.retryingResize();
    if (same && !retry && !this.fallback) return undefined;
    const fixedOnly = same && this.fallback && !retry;
    this.canRetryResize = !same && display.virtual_follow === true;
    this.lastKey = display.display_key; this.lastSize = size; this.fallback = false;
    if (fixedOnly && display.virtual_follow) return undefined;
    const query: DisplayQuery = { display: display, width: size.width, height: size.height,
      mac: mac, privacy: privacy, fallback: fixedOnly };
    const target = JSON.parse(resolve(JSON.stringify(query))) as DisplayMatch;
    if (!validMode(target)) { this.failed = true; return undefined; }
    return this.begin(id, target, target);
  }
  expire(id: number): void {
    if (this.pending && this.requested?.request_id === id) {
      this.pending = false; this.failed = true;
      this.fallback = !this.requested.scale_percent && this.requested.virtual_follow === true;
      if (this.requested.scale_percent) this.requested = undefined;
    }
  }
  private valid(displays: ResolutionDisplay[]): boolean {
    if (!Array.isArray(displays) || displays.length > 32) return false;
    const ids: number[] = [];
    for (const d of displays) {
      if (!d || !Number.isInteger(d.display_id) || d.display_id < 0 || d.display_id >= 32 || ids.includes(d.display_id) ||
          !validResolutionPreference(d) || !Array.isArray(d.modes) || d.modes.length > 256 || !d.modes.every((m: ResolutionMode) => validMode(m))) return false;
      ids.push(d.display_id);
    }
    return true;
  }
  private update(displays: ResolutionDisplay[]): void {
    if (this.checkedScaleKey && !displays.some((d: ResolutionDisplay) =>
      scaleKey(d) === this.checkedScaleKey && scaleOptions(d).length > 0)) this.checkedScaleKey = '';
    // Keep the last physical size while a virtual output borrows its key.
    if (displays.length > 0) {
      const physical = new Map<string, ResolutionMode>();
      for (const display of displays) {
        const size = display.virtual_follow ? this.physicalModes.get(display.display_key) : display;
        if (size) physical.set(display.display_key, { width: size.width, height: size.height });
      }
      this.physicalModes = physical;
    }
    this.displays = displays;
  }
  host(displays: ResolutionDisplay[]): void {
    if (!this.valid(displays)) return;
    this.update(displays);
    const request = this.requested;
    if (!this.pending || !request) return;
    const slot = this.display(request.display_id);
    if (slot && slot.display_key !== request.display_key) {
      this.pending = false;
      this.requested = undefined;
      this.invalidateViewport();
    } else if (request.scale_percent !== undefined) {
      if (!slot || !scaleOptions(slot).includes(request.scale_percent) ||
          (slot.virtual_follow ?? false) !== request.virtual_follow) this.expire(request.request_id);
    } else if (!this.automatic && !slot?.modes.some((m: ResolutionMode) => m.width === request.width && m.height === request.height)) {
      this.expire(request.request_id);
    }
  }
  confirms(request: ResolutionRequest, display: ResolutionDisplay): boolean {
    if (display.display_id !== request.display_id || display.display_key !== request.display_key) return false;
    if (request.scale_percent !== undefined) {
      return (display.virtual_follow ?? false) === request.virtual_follow && scalePercent(display) === request.scale_percent &&
        scaleOptions(display).includes(request.scale_percent);
    }
    if (display.width !== request.width || display.height !== request.height) return false;
    if ((display.virtual_follow ?? false) === (request.virtual_follow ?? false)) return true;
    return this.fixedOnVirtualDisplay && display.virtual_follow === true && display.supports_virtual_follow === true &&
      display.modes.some((m: ResolutionMode) => sameMode(m, display));
  }
  receive(response: ResolutionRequest, displays: ResolutionDisplay[],
    onScale: (display: ResolutionDisplay) => void): ResolutionPreference | undefined {
    const request = this.requested;
    if (!request || !response || response.request_id !== request.request_id || response.display_id !== request.display_id ||
        response.display_key !== request.display_key || response.width !== request.width || response.height !== request.height ||
        response.scale_percent !== request.scale_percent || (response.virtual_follow ?? false) !== request.virtual_follow ||
        (response.viewport_scale ?? 0) !== (request.viewport_scale ?? 0) ||
        typeof response.accepted !== 'boolean' || !this.valid(displays)) return undefined;
    this.update(displays); this.pending = false; this.requested = undefined;
    const confirmed = displays.find((d: ResolutionDisplay) => this.confirms(request, d));
    this.failed = !response.accepted || !confirmed;
    this.fallback = this.failed && !request.scale_percent && request.virtual_follow === true;
    if (!this.failed && request.scale_percent && confirmed) {
      if (!this.automatic) onScale(confirmed);
    } else if (!this.failed && confirmed) {
      if (confirmed.virtual_follow) this.checkedScaleKey = '';
      if (this.automatic) return undefined;
      this.select(confirmed, false);
      return displayPreference(confirmed);
    }
    return undefined;
  }
  feedback(): string { return this.pending ? tr("等待电脑端确认…") : this.failed ? tr("调整失败，请重试。") : ''; }
}
