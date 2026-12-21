import { tr } from './Localization';
// Platform-independent controller rules ported from the Android client.
// Keep gesture geometry, acknowledgement ordering and expiry behavior identical.
export function clamp(value: number, low: number, high: number): number {
  return Math.max(low, Math.min(high, value));
}
interface KeyboardBounds { x: number; y: number; width: number; height: number; bottomAligned?: boolean; }
export class RemoteViewport {
  private static readonly POINTER_INSET: number = 18;
  private containerWidth: number = 0;
  private containerHeight: number = 0;
  fixedPicture: boolean = false;
  private keyboard?: KeyboardBounds;
  private lastInput?: TouchPoint;
  private keyboardAnchor?: TouchPoint;
  private gestureLift?: number;
  private gestureZoomed: boolean = false;
  private freelyPanned: boolean = false;
  private keepManualPan: boolean = false;
  private keyboardMouseOffsetX: number = 0;
  private keyboardMouseOffsetY: number = 0;
  baseWidth: number = 1;
  baseHeight: number = 1;
  baseLeft: number = 0;
  baseTop: number = 0;
  scale: number = 1;
  offsetX: number = 0;
  offsetY: number = 0;
  fit(width: number, height: number, videoWidth: number, videoHeight: number): void {
    if (Math.min(width, height, videoWidth, videoHeight) <= 0) return;
    this.containerWidth = width; this.containerHeight = height;
    const scale = Math.min(width / videoWidth, height / videoHeight);
    this.baseWidth = Math.max(1, videoWidth * scale); this.baseHeight = Math.max(1, videoHeight * scale);
    this.baseLeft = (width - this.baseWidth) / 2; this.baseTop = (height - this.baseHeight) / 2;
    this.constrain();
  }
  width(): number { return this.baseWidth * this.scale; }
  height(): number { return this.baseHeight * this.scale; }
  canPanForPointer(): boolean { return this.scale > 1.001 && !this.fixedPicture; }
  left(): number { return this.baseLeft + this.baseWidth * (1 - this.scale) / 2 + this.offsetX + this.keyboardMouseOffsetX; }
  private basePictureTop(): number {
    return this.baseTop + this.baseHeight * (1 - this.scale) / 2 + this.offsetY;
  }
  top(): number { return this.basePictureTop() + this.keyboardMouseOffsetY - this.keyboardLift(); }
  recordPrimaryInput(x: number, y: number): void { this.lastInput = { x, y }; }
  keyboardLift(): number {
    const kb = this.keyboard, anchor = this.keyboardAnchor;
    if (!kb || this.fixedPicture) return 0;
    if (this.gestureLift !== undefined) return this.gestureLift;
    if (!anchor) return 0;
    const x = this.left() - this.keyboardMouseOffsetX + anchor.x * this.width();
    const y = this.basePictureTop() + anchor.y * this.height();
    const spansWidth = kb.bottomAligned && kb.width >= this.containerWidth - 16;
    const offscreenRow = kb.bottomAligned && y >= this.containerHeight;
    if ((x < kb.x || x > kb.x + kb.width) && !(spansWidth && (x < 0 || x > this.containerWidth))) return 0;
    if (y < kb.y || (y > kb.y + kb.height && !offscreenRow)) return 0;
    return y - Math.max(0, kb.y - RemoteViewport.POINTER_INSET);
  }
  contains(x: number, y: number): boolean { return x >= this.left() && x < this.left() + this.width() && y >= this.top() && y < this.top() + this.height(); }
  x(value: number): number { return clamp((value - this.left()) / this.width(), 0, 1); }
  y(value: number): number { return clamp((value - this.top()) / this.height(), 0, 1); }
  visiblePointer(point: TouchPoint): TouchPoint {
    const px = clamp(this.left() + point.x * this.width(), 0, this.containerWidth - 1);
    const py = clamp(this.top() + point.y * this.height(), 0, this.containerHeight - 1);
    return { x: this.x(px), y: this.y(py) };
  }
  fitMouseBar(x: number, y: number): void {
    if (!this.canPanForPointer()) return;
    const px = this.left() + x * this.width(), py = this.top() + y * this.height();
    const dx = this.boundedPan(clamp(px, 0, this.containerWidth - 1) - px, this.left(), this.width(), this.containerWidth);
    const dy = this.boundedPan(clamp(py, 0, this.containerHeight - 1) - py, this.top(), this.height(), this.containerHeight);
    if (this.keyboard) {
      this.keyboardMouseOffsetX += dx;
      this.keyboardMouseOffsetY += dy;
    } else {
      this.offsetX += dx;
      this.offsetY += dy;
    }
  }
  clearMouseBarAdjustment(): void { this.keyboardMouseOffsetX = this.keyboardMouseOffsetY = 0; }
  panDesktop(dx: number, dy: number, tip: TouchPoint): void {
    const moveX = clamp(dx, Math.min(0, tip.x - this.left() - this.width()), Math.max(0, tip.x - this.left()));
    const moveY = clamp(dy, Math.min(0, tip.y - this.top() - this.height()), Math.max(0, tip.y - this.top()));
    if (moveX === 0 && moveY === 0) return;
    this.freelyPanned = true;
    this.pan(moveX, moveY);
  }
  zoom(factor: number, x: number, y: number, dx: number = 0, dy: number = 0): void {
    if (!Number.isFinite(factor) || factor <= 0) return;
    if (this.keyboard) {
      if (this.gestureLift === undefined) this.gestureLift = this.keyboardLift();
      this.gestureZoomed = true;
    }
    const next = clamp(this.scale * factor, 1, 10), ratio = next / this.scale;
    if (next === 1) { this.resetTransform(); return; }
    const fx = x - this.baseLeft - this.baseWidth / 2;
    const fy = y - this.baseTop - this.baseHeight / 2 - this.keyboardMouseOffsetY + this.keyboardLift();
    this.offsetX = fx - (fx - this.offsetX - this.keyboardMouseOffsetX) * ratio + dx;
    this.keyboardMouseOffsetX = 0;
    this.offsetY = fy - (fy - this.offsetY) * ratio + dy;
    this.scale = next; this.constrain();
  }
  private takeOverKeyboardPan(): void {
    if (!this.keyboard) return;
    const adjustment = this.keyboardMouseOffsetY - this.keyboardLift();
    this.offsetX += this.keyboardMouseOffsetX;
    if (adjustment !== 0) this.keepManualPan = true;
    this.offsetY += adjustment;
    this.keyboardAnchor = undefined;
    this.gestureLift = undefined;
    this.gestureZoomed = false;
    this.clearMouseBarAdjustment();
  }
  pan(x: number, y: number, gesture: boolean = false): void {
    if (x === 0 && y === 0) return;
    if (gesture && this.scale <= 1.001 && !this.freelyPanned) {
      if (this.keyboard) {
        this.takeOverKeyboardPan();
        const lowestRow = this.baseTop + this.baseHeight;
        this.offsetY = clamp(this.offsetY + y, Math.min(0, this.keyboard.y - lowestRow), 0);
      }
      return;
    }
    if (gesture && this.keyboard) {
      if (this.gestureLift === undefined) this.gestureLift = this.keyboardLift();
    } else this.takeOverKeyboardPan();
    this.offsetX += x; this.offsetY += y; this.constrain();
  }
  setKeyboardBounds(bounds?: KeyboardBounds): void {
    if (!this.keyboard || !bounds) {
      this.keyboardAnchor = bounds ? this.lastInput : undefined;
      this.gestureLift = undefined;
      this.gestureZoomed = false;
      this.clearMouseBarAdjustment();
    }
    this.keyboard = bounds;
    if (!bounds && this.scale <= 1.001 && !this.freelyPanned) this.resetTransform();
    this.constrain();
  }
  private visibleHeight(x: number, y: number): number {
    if (this.keyboard && x >= this.keyboard.x && x <= this.keyboard.x + this.keyboard.width &&
      y < this.keyboard.y + this.keyboard.height) return this.keyboard.y;
    return this.containerHeight;
  }
  followPointer(x: number, y: number, previousY: number): void {
    if (!this.canPanForPointer() || !this.containerWidth || !this.containerHeight) return;
    const cursorX = this.left() + x * this.width(), cursorY = this.top() + y * this.height();
    const dx = this.boundedPan(this.pointerPan(cursorX, this.containerWidth), this.left(), this.width(), this.containerWidth);
    const visibleHeight = this.visibleHeight(cursorX + dx, Math.min(cursorY, this.top() + previousY * this.height()));
    const dy = this.boundedPan(this.pointerPan(cursorY, visibleHeight), this.top(), this.height(), this.containerHeight);
    this.pan(dx, dy);
  }
  panForAbsolutePointer(x: number, y: number): boolean {
    if (!this.canPanForPointer() || !this.contains(x, y)) return false;
    const height = this.visibleHeight(x, y);
    if (x < 0 || x >= this.containerWidth || y < 0 || y >= height) return false;
    const dx = this.boundedPan(this.pointerPan(x, this.containerWidth), this.left(), this.width(), this.containerWidth);
    const dy = this.boundedPan(this.pointerPan(y, height), this.top(), this.height(), this.containerHeight);
    if (dx === 0 && dy === 0) return false;
    this.pan(dx, dy);
    return true;
  }
  private pointerPan(position: number, length: number): number {
    const margin = Math.min(RemoteViewport.POINTER_INSET, length / 2);
    return clamp(position, margin, length - margin) - position;
  }
  private boundedPan(delta: number, start: number, size: number, surfaceSize: number): number {
    return clamp(delta, Math.min(0, surfaceSize - (start + size)), Math.max(0, -start));
  }
  resetTransform(): void {
    this.scale = 1;
    this.resetPan();
  }
  endFixedPointerPan(): boolean {
    if (!this.freelyPanned) return false;
    this.resetPan();
    return true;
  }
  private resetPan(): void {
    this.freelyPanned = false;
    this.offsetX = this.offsetY = 0; this.keepManualPan = false;
    this.clearMouseBarAdjustment();
  }
  reset(): void {
    this.lastInput = this.keyboardAnchor = undefined;
    this.gestureLift = undefined;
    this.gestureZoomed = false;
    this.resetTransform();
  }
  finish(): void {
    if (this.gestureLift !== undefined) {
      if (this.gestureZoomed) {
        this.keyboardAnchor = this.lastInput;
        this.gestureLift = undefined;
        this.gestureZoomed = false;
      } else this.takeOverKeyboardPan();
    }
    if (this.scale <= 1.001 && (this.scale > 1 || (!this.keyboard && !this.keepManualPan && !this.freelyPanned))) this.resetTransform();
  }
  constrain(): void {
    if (this.freelyPanned) {
      const limitX = (this.containerWidth + this.width()) / 2 - 1;
      const limitY = (this.containerHeight + this.height()) / 2 - 1;
      this.offsetX = clamp(this.offsetX, -limitX, limitX);
      this.offsetY = clamp(this.offsetY, -limitY, limitY);
      return;
    }
    const maximumX = this.baseWidth * (this.scale - 1) / 2;
    const maximumY = this.baseHeight * (this.scale - 1) / 2;
    let minimumY = -maximumY;
    if (this.keepManualPan) {
      const visible = Math.min(this.height(), this.containerHeight * 0.2);
      minimumY = Math.min(minimumY, visible - this.baseTop - (this.baseHeight + this.height()) / 2);
    }
    if (this.keyboard) {
      const limit = this.keyboard.y - Math.min(RemoteViewport.POINTER_INSET, this.keyboard.y / 2);
      minimumY = Math.min(minimumY, limit - this.baseTop - (this.baseHeight + this.height()) / 2);
    }
    this.offsetX = clamp(this.offsetX, -maximumX, maximumX);
    this.offsetY = clamp(this.offsetY, minimumY, maximumY);
  }
}
export class MouseInput {
  x: number = 0.5;
  y: number = 0.5;
  gesture: boolean = false;
  private virtualButtons: number = 0;
  get left(): boolean { return (this.virtualButtons & 1) !== 0; }
  get right(): boolean { return (this.virtualButtons & 2) !== 0; }
  get middle(): boolean { return (this.virtualButtons & 4) !== 0; }
  revision: number = 0;
  virtualPointer?: TouchPoint;
  fixedHotspot?: TouchPoint;
  private sender: (x: number, y: number, flag: number, scroll: number) => void;
  constructor(sender: (x: number, y: number, flag: number, scroll: number) => void) { this.sender = sender; }
  private physical: number = 0;
  private buttons(): number {
    return this.physical | this.virtualButtons | (this.gesture ? 1 : 0);
  }
  private sendChanges(previous: number): void {
    const current = this.buttons();
    for (let i = 0; i < 3; i++) {
      const bit = 1 << i;
      if (((previous ^ current) & bit) !== 0) this.send(i * 2 + ((current & bit) !== 0 ? 1 : 2));
    }
  }
  physicalButton(index: number, down: boolean): void {
    const previous = this.buttons(), bit = 1 << index;
    this.physical = down ? this.physical | bit : this.physical & ~bit;
    this.sendChanges(previous);
  }
  held(): boolean { return this.virtualButtons !== 0; }
  move(x: number, y: number): void { this.x = clamp(x, 0, 1); this.y = clamp(y, 0, 1); this.send(0); }
  aimVirtualPointer(): void {
    if (this.virtualPointer) this.move(this.virtualPointer.x, this.virtualPointer.y);
  }
  moveVirtualPointer(dx: number, dy: number, viewport: RemoteViewport, visibleOnly: boolean = false): void {
    if (!this.virtualPointer) return;
    if (this.fixedHotspot) {
      viewport.panDesktop(-dx, -dy, this.fixedHotspot);
      this.virtualPointer = { x: viewport.x(this.fixedHotspot.x), y: viewport.y(this.fixedHotspot.y) };
    } else {
      const target: TouchPoint = { x: clamp(this.virtualPointer.x + dx / viewport.width(), 0, 1),
        y: clamp(this.virtualPointer.y + dy / viewport.height(), 0, 1) };
      this.virtualPointer = visibleOnly ? viewport.visiblePointer(target) : target;
    }
    this.aimVirtualPointer();
  }
  drag(dx: number, dy: number, width: number, height: number): void {
    if (this.held() && width > 0 && height > 0) this.move(this.x + dx / width, this.y + dy / height);
  }
  gestureLeft(down: boolean): void {
    if ((down && this.held()) || this.gesture === down) return;
    const previous = this.buttons();
    this.gesture = down; this.sendChanges(previous);
  }
  button(left: boolean, down: boolean): void {
    this.setVirtualButton(left ? 1 : 2, down);
  }
  middleButton(down: boolean): void {
    this.setVirtualButton(4, down);
  }
  private setVirtualButton(bit: number, down: boolean): void {
    if (((this.virtualButtons & bit) !== 0) === down) return;
    if (down) { this.gestureLeft(false); this.revision++; }
    this.aimVirtualPointer();
    const previous = this.buttons();
    if (down) this.virtualButtons |= bit; else this.virtualButtons &= ~bit;
    this.sendChanges(previous);
  }
  click(right: boolean = false): void { if (!this.held() && (this.physical & (right ? 2 : 1)) === 0) { this.send(right ? 3 : 1); this.send(right ? 4 : 2); } }
  scroll(delta: number, horizontal: boolean = false): void { if (delta !== 0) this.sender(this.x, this.y, horizontal ? 8 : 7, delta > 0 ? 1 : -1); }
  wheelAt(target: TouchPoint, steps: number, horizontal: boolean): void {
    this.x = target.x; this.y = target.y;
    this.sender(this.x, this.y, horizontal ? 8 : 7, steps);
  }
  release(): void {
    const previous = this.buttons();
    this.physical = this.virtualButtons = 0; this.gesture = false;
    this.sendChanges(previous); this.revision++;
  }
  private send(flag: number): void { this.sender(this.x, this.y, flag, 0); }
}
export const videoFrameRates: number[] = [30, 60, 120, 144];
export interface VideoValues { quality: number; frameRate: number; preference: number; }
export class VideoSettings {
  highFrameRate: boolean = false;
  supported: boolean = false;
  pending: boolean = false;
  failed: boolean = false;
  selection: VideoValues;
  applied: VideoValues;
  requestId: number = 0;
  appliedRequestId: number = -1;
  static readonly SAVE_QUALITY: number = 1;
  static readonly SAVE_RATE: number = 2;
  static readonly SAVE_PREFERENCE: number = 4;
  readonly recommended: number;
  private initial: VideoValues;
  lastRequested: VideoValues;
  lastSaveFields: number = 0;
  private outstanding: Map<number, number> = new Map<number, number>();
  constructor(preference: number = 1, longEdge: number = 1920, savedQuality: number = -1, savedRate: number = 30) {
    this.recommended = longEdge > 0 && longEdge <= 1280 ? 0 : 1;
    this.applied = { quality: this.recommended, frameRate: 30, preference: clamp(preference, 0, 2) };
    const quality = Number.isInteger(savedQuality) && savedQuality >= 0 && savedQuality <= 2 ? savedQuality : this.recommended;
    this.initial = { quality: quality, frameRate: videoFrameRates.includes(savedRate) ? savedRate : 30, preference: this.applied.preference };
    this.selection = this.initial;
    this.lastRequested = this.initial;
  }
  valid(v: VideoValues): boolean { return Number.isInteger(v.quality) && v.quality >= 0 && v.quality <= 2 &&
    videoFrameRates.includes(v.frameRate) && Number.isInteger(v.preference) && v.preference >= 0 && v.preference <= 2; }
  support(value: boolean, high: boolean = false): void {
    const lostHighRate = this.highFrameRate && !high;
    this.highFrameRate = value && high; this.supported = value;
    if (!value || lostHighRate) {
      this.outstanding.clear(); this.pending = this.failed = false;
    }
    if (!this.pending) this.selection = this.confirmedOrDefault();
  }
  private confirmedOrDefault(): VideoValues {
    const value = this.appliedRequestId < 0 ? this.initial : this.applied;
    if (this.supported && !this.highFrameRate && value.frameRate > 60)
      return { quality: value.quality, frameRate: 60, preference: value.preference };
    return value;
  }
  begin(value: VideoValues, saveFields: number = 0): number {
    if (!this.supported || !this.valid(value) || (!this.highFrameRate && value.frameRate > 60)) return -1;
    this.lastSaveFields = (this.pending ? this.lastSaveFields : 0) | saveFields;
    this.requestId = (this.requestId + 1) >>> 0;
    this.outstanding.set(this.requestId, this.lastSaveFields);
    this.lastRequested = this.selection = value; this.pending = true; this.failed = false;
    return this.requestId;
  }
  receive(value: VideoValues, id: number, accepted: boolean): number {
    if (!this.supported || !this.valid(value) || (!this.highFrameRate && value.frameRate > 60)) return 0;
    const fields = this.outstanding.get(id);
    if (fields === undefined) return 0;
    this.outstanding.delete(id);
    if (accepted) {
      this.applied = value; this.appliedRequestId = id;
      this.outstanding.forEach((_mask: number, key: number) => {
        if (((id - key) | 0) >= 0) this.outstanding.delete(key);
      });
    }
    if (id === this.requestId) { this.pending = false; this.failed = !accepted; }
    if (!this.pending) this.selection = this.confirmedOrDefault();
    return accepted ? fields : 0;
  }
  expire(id: number): void {
    if (!this.pending || id !== this.requestId) return;
    this.outstanding.clear(); this.outstanding.set(id, this.lastSaveFields);
    this.pending = false; this.failed = true; this.selection = this.confirmedOrDefault();
  }
  feedback(): string { return !this.supported ? tr("连接建立后可调整，需被控端支持。") : this.failed ? tr("调整失败，请重试。") : this.pending ? tr("等待电脑端确认…") : ''; }
}
export interface Traffic { inbound: number; outbound: number; loss: number; }
export interface NetworkReport {
  relayProtocol?: string; rtt: number; mode: number; srtp: boolean; localEndpoint?: string; remoteEndpoint?: string; decoder?: string; video: Traffic; audio: Traffic; data: Traffic; total: Traffic; }
export interface FrameSample { time: number; count: number; latency: number; latencyCount: number; }
export class NetworkStatistics {
  report?: NetworkReport;
  captureMethod: string = '';
  remoteEncoder: string = '';
  reportTime: number = -Infinity;
  rttTime: number = -Infinity;
  rtt: number = -1;
  width: number = 0;
  height: number = 0;
  lastFrame: number = 0;
  frames: FrameSample[] = [];
  receive(report: NetworkReport, now: number): void {
    this.report = report; this.reportTime = now;
    if (Number.isFinite(report.rtt) && report.rtt >= 0 && report.rtt <= 2000) {
      this.rtt = this.rtt >= 0 && now - this.rttTime < 3000 ? this.rtt + 0.25 * (report.rtt - this.rtt) : report.rtt;
      this.rttTime = now;
    }
  }
  frame(id: number, latency: number, width: number, height: number, now: number, latencyCount: number = -1): void {
    if (id <= this.lastFrame || width <= 0 || height <= 0) return;
    const count = Math.min(240, id - this.lastFrame);
    this.frames.push({ time: now, count: count, latency: latency, latencyCount: latencyCount < 0 ? count : latencyCount });
    this.lastFrame = id; this.width = width; this.height = height; this.prune(now);
  }
  reset(): void { this.frames = []; this.width = this.height = 0; }
  prune(now: number): void { this.frames = this.frames.filter((f: FrameSample) => now - f.time < 1000).slice(-240); }
  fps(now: number): number { this.prune(now); return this.frames.reduce((n: number, f: FrameSample) => n + f.count, 0); }
  latency(now: number): number {
    this.prune(now); const valid = this.frames.filter((f: FrameSample) => Number.isFinite(f.latency) && f.latency >= 0);
    const count = valid.reduce((n: number, f: FrameSample) => n + f.latencyCount, 0);
    return count ? valid.reduce((n: number, f: FrameSample) => n + f.latency * f.latencyCount, 0) / count : -1;
  }
  current(now: number): NetworkReport | undefined { return now - this.reportTime < 3000 ? this.report : undefined; }
  mode(now: number): string { const report = this.current(now); return !report ? '—' : report.mode === 0 ? tr("P2P 直连") : report.mode === 1 ? tr("TURN 中继") + (report.relayProtocol ? ` (${report.relayProtocol})` : '') : '—'; }
  static rate(n: number): string { return !Number.isFinite(n) || n < 0 ? '—' : n >= 1000000 ? `${(n / 1000000).toFixed(1)} Mbps` : n >= 1000 ? `${(n / 1000).toFixed(0)} Kbps` : `${n} bps`; }
  static loss(n: number): string { return Number.isFinite(n) && n >= 0 ? `${(n * 100).toFixed(1)}%` : '—'; }
  static delay(n: number): string { return !Number.isFinite(n) || n < 0 ? '—' : n < 1 ? '<1 ms' : `${n.toFixed(0)} ms`; }
}
export interface PresenceDevice { id: string; online: boolean; }
export interface PresenceMessage { type: string; devices?: PresenceDevice[]; id?: string; online?: boolean; }
export class RecentPresence {
  watched: string[] = [];
  connected: boolean = false;
  awaiting: boolean = true;
  lastRefresh: number = 0;
  values: Map<string, boolean> = new Map();
  times: Map<string, number> = new Map();
  private sender: (ids: string[]) => void;
  constructor(sender: (ids: string[]) => void) { this.sender = sender; }
  watch(ids: string[], now: number): void {
    if (JSON.stringify(ids) === JSON.stringify(this.watched)) return;
    this.watched = ids; this.values.clear(); this.times.clear(); this.awaiting = true; this.refresh(now);
  }
  connect(value: boolean, now: number): void {
    if (value === this.connected) return;
    this.connected = value; this.values.clear(); this.times.clear(); this.awaiting = true; this.refresh(now);
  }
  online(id: string, now: number): boolean { return this.connected && !this.awaiting && this.values.get(id) === true && now - (this.times.get(id) ?? -Infinity) < 60000; }
  receive(message: PresenceMessage, now: number): void {
    if (!this.connected) return;
    let devices: PresenceDevice[] = [];
    if (message.type === 'presence' && Array.isArray(message.devices)) {
      this.values.clear(); this.times.clear(); this.awaiting = false; devices = message.devices;
    } else if (message.type === 'presence_update' && !this.awaiting && typeof message.id === 'string' && typeof message.online === 'boolean') {
      devices = [{ id: message.id, online: message.online }];
    }
    devices.forEach((d: PresenceDevice) => {
      if (this.watched.includes(d.id) && typeof d.online === 'boolean') { this.values.set(d.id, d.online); this.times.set(d.id, now); }
    });
  }
  refreshAfterWake(id: string, now: number): void {
    if (!this.watched.includes(id)) return;
    this.values.delete(id); this.times.delete(id); this.refresh(now);
  }
  tick(now: number): void { if (this.connected && now - this.lastRefresh >= 30000) this.refresh(now); }
  private refresh(now: number): void { if (this.connected) { this.lastRefresh = now; this.sender(this.watched.slice()); } }
}
export function asciiKey(character: string): number {
  if (character.length !== 1) return 0;
  const c = character.charCodeAt(0);
  if (c >= 97 && c <= 122) return c - 32;
  if (c >= 65 && c <= 90) return c | 0x100;
  if (c >= 48 && c <= 57) return c;
  if (c === 32 || c === 9 || c === 13) return c;
  if (c === 10) return 13;
  const plain = ';=,-./`[\\]\'', shifted = ':+<_>?~{|}"';
  const codes: number[] = [186, 187, 188, 189, 190, 191, 192, 219, 220, 221, 222];
  const index = plain.indexOf(character); if (index >= 0) return codes[index];
  const upper = shifted.indexOf(character); if (upper >= 0) return codes[upper] | 0x100;
  const digit = ')!@#$%^&*('.indexOf(character); return digit >= 0 ? (48 + digit) | 0x100 : 0;
}
export class NativeTouchInput {
  private contacts: Map<number, number> = new Map<number, number>();
  reset(): boolean {
    const active = this.contacts.size > 0;
    this.contacts.clear();
    return active;
  }
  frame(changes: TouchObject[], phase: number, viewport: RemoteViewport): number[][] {
    const points: number[][] = [];
    for (const p of changes) {
      if (phase === 0) {
        if (this.contacts.has(p.id) || !viewport.contains(p.x, p.y) || this.contacts.size >= 10) continue;
        const assigned = Array.from(this.contacts.values());
        let slot = 0;
        while (assigned.includes(slot)) slot++;
        this.contacts.set(p.id, slot);
      }
      const slot = this.contacts.get(p.id);
      if (slot === undefined) continue;
      const x = viewport.x(p.x), y = viewport.y(p.y);
      if (phase === 0 && changes.length === 1 && this.contacts.size === 1) viewport.recordPrimaryInput(x, y);
      points.push([slot, phase, x, y]);
      if (phase === 2) this.contacts.delete(p.id);
    }
    return points;
  }
}

export interface TouchPoint { x: number; y: number; }
interface FingerTap extends TouchPoint { timeMs: number; revision: number; }
// Track the original contacts by ID. ArkUI may reorder touches or lift both in one event.
class TwoFingerTap {
  private origins: Map<number, TouchPoint> = new Map();
  private started: number;
  readonly revision: number;
  target?: TouchPoint;
  constructor(time: number, revision: number) { this.started = time; this.revision = revision; }
  get finished(): boolean { return this.origins.size === 0; }

  private withinSlop(p: TouchObject, viewport: RemoteViewport, relative: boolean): boolean {
    const start = this.origins.get(p.id);
    return start !== undefined && Math.hypot(p.x - start.x, p.y - start.y) <= 10 &&
      (relative || viewport.contains(p.x, p.y));
  }
  update(event: TouchEvent, kind: string, time: number, viewport: RemoteViewport, relative: boolean): boolean {
    const elapsed = time - this.started;
    if (elapsed < 0 || elapsed > 250 || event.touches.length > 2) return false;
    if (kind === 'down') {
      if (elapsed > 150 || this.target) return false;
      for (const p of event.changedTouches) {
        if (this.origins.has(p.id) || this.origins.size >= 2) return false;
        this.origins.set(p.id, { x: p.x, y: p.y });
      }
    }
    if (kind === 'move') {
      for (const sample of event.getHistoricalPoints()) {
        if (!this.withinSlop(sample.touchObject, viewport, relative)) return false;
      }
    }
    for (const p of event.touches) if (!this.withinSlop(p, viewport, relative)) return false;
    for (const p of event.changedTouches) if (!this.withinSlop(p, viewport, relative)) return false;
    if (kind === 'down' && this.origins.size === 2) {
      if (event.touches.length !== 2) return false;
      const x = (event.touches[0].x + event.touches[1].x) / 2;
      const y = (event.touches[0].y + event.touches[1].y) / 2;
      this.target = { x: viewport.x(x), y: viewport.y(y) };
    }
    if (kind === 'up') for (const p of event.changedTouches) this.origins.delete(p.id);
    return true;
  }
}
export class TouchInput {
  private static readonly PINCH_SLOP: number = 4;
  relative: boolean = true;
  fixedMousePointer: boolean = false;
  private active: boolean = false;
  private multi: boolean = false;
  private moved: boolean = false;
  private long: boolean = false;
  private multiMode: string = '';
  private suppressed: boolean = false;
  private firstStart: TouchPoint = { x: 0, y: 0 };
  private secondStart: TouchPoint = { x: 0, y: 0 };
  private revision: number = 0;
  private tapTarget?: TouchPoint;
  private lastTap?: FingerTap;
  private twoFingerTap?: TwoFingerTap;
  private startX: number = 0;
  private startY: number = 0;
  private lastX: number = 0;
  private lastY: number = 0;
  private focusX: number = 0;
  private focusY: number = 0;
  private span: number = 0;
  private scrollX: number = 0;
  private scrollY: number = 0;
  readonly viewport: RemoteViewport;
  readonly mouse: MouseInput;
  constructor(viewport: RemoteViewport, mouse: MouseInput) { this.viewport = viewport; this.mouse = mouse; }
  forgetTap(): void { this.lastTap = undefined; this.twoFingerTap = undefined; }
  cancel(): void {
    this.forgetTap();
    this.active = this.long = false;
    this.multi = this.suppressed = true;
    this.mouse.gestureLeft(false);
    this.viewport.finish();
  }
  private nearLastTap(point: TouchPoint, timeMs?: number): boolean {
    const last = this.lastTap;
    return last !== undefined && timeMs !== undefined && last.revision === this.mouse.revision &&
      timeMs >= last.timeMs && timeMs - last.timeMs <= 300 &&
      Math.hypot((point.x - last.x) * this.viewport.width(), (point.y - last.y) * this.viewport.height()) <= 12;
  }
  private aimGestureTarget(): void {
    if (this.tapTarget) {
      if (this.mouse.virtualPointer) this.mouse.virtualPointer = this.tapTarget;
      this.mouse.move(this.tapTarget.x, this.tapTarget.y);
      this.tapTarget = undefined;
    } else this.mouse.aimVirtualPointer();
  }
  hold(): void {
    if (!this.active || this.multi || this.long || this.moved || this.revision !== this.mouse.revision || this.mouse.held()) return;
    this.forgetTap();
    this.aimGestureTarget();
    this.mouse.gestureLeft(true);
    this.long = true;
  }
  touchEvent(event: TouchEvent, kind: string, viewOnly: boolean, time?: number): void {
    if (kind === 'cancel') { this.cancel(); return; }
    const changed = event.changedTouches;
    const fresh = kind === 'down' && changed.length > 0 &&
      event.touches.every((p: TouchObject) => changed.some((q: TouchObject) => q.id === p.id));
    if (fresh) {
      this.begin();
      this.startX = changed[0].x; this.startY = changed[0].y;
      this.twoFingerTap = time !== undefined ? new TwoFingerTap(time, this.mouse.revision) : undefined;
    }
    const tap = this.twoFingerTap;
    if (tap) {
      if (time === undefined || viewOnly || this.mouse.held() || this.mouse.revision !== tap.revision ||
          !tap.update(event, kind, time, this.viewport, this.relative)) this.twoFingerTap = undefined;
      else if (tap.finished) {
        this.twoFingerTap = undefined;
        if (tap.target) {
          if (this.relative) this.mouse.aimVirtualPointer();
          else {
            if (this.mouse.virtualPointer) this.mouse.virtualPointer = tap.target;
            this.mouse.move(tap.target.x, tap.target.y);
          }
          this.mouse.click(true);
        }
      }
    }
    // Up samples still carry the lifted coordinates, but the pan/zoom logic needs the remaining contacts.
    const active = kind === 'up' ? event.touches.filter((p: TouchObject) =>
      !changed.some((q: TouchObject) => p.id === q.id)) : event.touches;
    if (kind === 'move' && !this.multi && active.length === 1) {
      for (const sample of event.getHistoricalPoints()) {
        if (sample.touchObject.id === active[0].id) this.touch([sample.touchObject], 'move', viewOnly, time);
      }
    }
    if (kind === 'up' && !this.multi && !active.length && changed.length === 1) {
      this.touch(changed, 'move', viewOnly, time);
    }
    // Gesture classification compares each finger with its own starting position.
    const ordered = active.length === 2 && active[0].id > active[1].id ? [active[1], active[0]] : active;
    this.touch(ordered, kind, viewOnly, time);
  }
  touch(points: TouchPoint[], kind: string, viewOnly: boolean = false, fingerTimeMs?: number): void {
    if (this.relative || viewOnly || fingerTimeMs === undefined) this.lastTap = undefined;
    if (kind === 'cancel') { this.cancel(); return; }
    if (this.suppressed) return;
    if (points.length >= 2) {
      if (this.long) { this.cancel(); return; }
      this.lastTap = undefined;
      const x = points.reduce((sum: number, p: TouchPoint) => sum + p.x, 0) / points.length;
      const y = points.reduce((sum: number, p: TouchPoint) => sum + p.y, 0) / points.length;
      const span = Math.max(TouchInput.PINCH_SLOP, Math.hypot(points[1].x - points[0].x, points[1].y - points[0].y));
      if (!this.multi || kind === 'down' || kind === 'up') {
        this.multi = true;
        this.multiMode = points.length >= 3 ? 'pan' : '';
        this.firstStart = { x: points[0].x, y: points[0].y };
        this.secondStart = { x: points[1].x, y: points[1].y };
        this.focusX = x; this.focusY = y; this.span = span;
        this.scrollX = this.scrollY = 0;
        return;
      }
      if (kind !== 'move' || this.mouse.held()) return;
      const dx = x - this.focusX, dy = y - this.focusY;
      if (!this.multiMode) {
        const ax = points[0].x - this.firstStart.x, ay = points[0].y - this.firstStart.y;
        const bx = points[1].x - this.secondStart.x, by = points[1].y - this.secondStart.y;
        const a = Math.hypot(ax, ay), b = Math.hypot(bx, by);
        const together = Math.min(a, b) >= 2.4 && ax * bx + ay * by >= 0.8 * a * b;
        const drift = Math.hypot(dx, dy), spacing = Math.abs(span - this.span);
        if (!together && spacing >= (Math.min(a,b) >= 2.4 ? 14 : 28) && spacing >= drift * 1.25) this.multiMode = 'zoom';
        else if (drift >= 12 && (together || drift >= spacing)) this.multiMode = viewOnly ? 'pan' : 'wheel';
        else return;
      }
      this.twoFingerTap = undefined;
      const pointer = this.mouse.virtualPointer;
      const px = this.viewport.left() + (pointer?.x ?? 0) * this.viewport.width();
      const py = this.viewport.top() + (pointer?.y ?? 0) * this.viewport.height();
      if (this.multiMode === 'zoom') {
        this.viewport.zoom(span / this.span, this.focusX, this.focusY, dx, dy);
      } else if (this.multiMode === 'pan') {
        this.viewport.pan(dx, dy, true);
      } else if (!viewOnly && this.viewport.contains(x, y)) {
        this.scrollX -= dx; this.scrollY += dy;
        const horizontal = Math.abs(this.scrollX) > Math.abs(this.scrollY);
        const distance = horizontal ? this.scrollX : this.scrollY;
        const steps = Math.trunc(distance / 16);
        if (steps !== 0) {
          const target = pointer ?? (this.relative ? { x: this.mouse.x, y: this.mouse.y } :
            { x: this.viewport.x(this.startX), y: this.viewport.y(this.startY) });
          this.mouse.wheelAt(target, steps, horizontal);
          this.scrollX = horizontal ? distance % 16 : 0;
          this.scrollY = horizontal ? 0 : distance % 16;
        }
      }
      if (pointer && !this.fixedMousePointer && this.multiMode !== 'wheel')
        this.mouse.virtualPointer = { x: this.viewport.x(px), y: this.viewport.y(py) };
      this.span = span; this.focusX = x; this.focusY = y;
      return;
    }
    if (this.multi) {
      if (kind === 'up' && points.length === 0) { this.active = false; this.viewport.finish(); }
      return;
    }
    if (viewOnly) return;
    if (kind === 'down' && points.length === 1) {
      const p = points[0]; this.active = true; this.moved = this.long = false;
      this.revision = this.mouse.revision; this.startX = this.lastX = p.x; this.startY = this.lastY = p.y;
      this.tapTarget = undefined;
      if (!this.relative && !this.mouse.held()) {
        this.active = this.viewport.contains(p.x, p.y);
        if (this.active) {
          const target: TouchPoint = { x: this.viewport.x(p.x), y: this.viewport.y(p.y) };
          this.tapTarget = target;
        } else this.forgetTap();
      }
    } else if (kind === 'move' && this.active && points.length) {
      const p = points[0];
      const distance = Math.hypot(p.x - this.startX, p.y - this.startY);
      if (!this.moved && !this.long && !this.mouse.held() && distance <= 10) return;
      if (p.x === this.lastX && p.y === this.lastY) return;
      this.moved = true;
      this.forgetTap();
      this.tapTarget = undefined;
      if (this.mouse.virtualPointer) {
        if (!this.relative && !this.mouse.held()) {
          this.mouse.virtualPointer = { x: this.viewport.x(p.x), y: this.viewport.y(p.y) };
          this.mouse.aimVirtualPointer();
        } else if (this.fixedMousePointer) {
          this.mouse.moveVirtualPointer(this.lastX - p.x, this.lastY - p.y, this.viewport);
        } else this.mouse.moveVirtualPointer(p.x - this.lastX, p.y - this.lastY, this.viewport);
      } else if (this.relative) {
        const dx = p.x - this.lastX, dy = p.y - this.lastY;
        const previousY = this.mouse.y;
        this.mouse.move(this.mouse.x + dx / this.viewport.width(), this.mouse.y + dy / this.viewport.height());
        this.viewport.followPointer(this.mouse.x, this.mouse.y, previousY);
      } else {
        this.viewport.panForAbsolutePointer(p.x, p.y);
        const x = this.viewport.x(p.x), y = this.viewport.y(p.y);
        this.mouse.move(x, y);
      }
      this.lastX = p.x; this.lastY = p.y;
    } else if (kind === 'up') {
      if (this.active && !this.moved && !this.long && this.revision === this.mouse.revision) {
        if (!this.relative && !this.mouse.held() && fingerTimeMs !== undefined) {
          const point = this.tapTarget ?? { x: this.mouse.x, y: this.mouse.y };
          if (this.lastTap && this.nearLastTap(point, fingerTimeMs)) this.tapTarget = this.lastTap;
          const target = this.tapTarget ?? point;
          this.lastTap = { x: target.x, y: target.y, timeMs: fingerTimeMs, revision: this.mouse.revision };
        }
        this.aimGestureTarget(); this.mouse.click();
      }
      this.mouse.gestureLeft(false); this.long = false; this.active = false;
    }
  }
  begin(): void { if (!this.active) { this.multi = false; this.suppressed = false; } }
}
