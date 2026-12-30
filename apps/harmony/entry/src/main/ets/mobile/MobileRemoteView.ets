import { image } from '@kit.ImageKit';
import { accessibility } from '@kit.AccessibilityKit';
import { KeyCode, pointer, inputDevice } from '@kit.InputKit';
import { RemoteShortcut, RemoteShortcuts } from './RemoteShortcuts';
import { RemoteShortcutPanel, RemoteShortcutManager } from './RemoteShortcutPanel';
import { tr } from './Localization';
import { ResolutionMode, resolutionLabel } from './RemoteDisplayResolutions';
import { MobileController, MobileState } from './MobileController';
import { RemoteEntry, RemoteFiles, MobileTransfers, TransferItem, TransferState } from './MobileTransfers';
import { RemoteViewport, MouseInput, TouchInput, NativeTouchInput, TouchPoint, clamp, NetworkStatistics, Traffic, asciiKey, videoFrameRates } from './ControllerModels';
import { MobileTheme } from './MobileTheme';
import { MobileSegment, MobileIcon, MobileIconButton } from './MobileWidgets';
import { KeyboardMappingPanel } from './KeyboardMappingPanel';
import { MobileKeyboardInput } from './MobileKeyboardInput';
import { MobileGamePad } from './MobileGamePad';

interface KeyRow { keys: string[]; }
interface WarningObstacle { x: number; y: number; width: number; height: number; }
const mouseBarWidth: number = 140;
const mousePointerLift: number = 24;
const pinnedHotspotInset: number = 16;
const wheelThreshold: number = 8;
const middleHoldMs: number = 350;
// The arrow paints 21.5 of the SVG viewBox's 48 units.
const cursorGlyphSize: number = 15 * 48 / 21.5;
const orbSize: number = 54;
const orbMargin: number = 8;
const orbDragThreshold: number = 10;
const deleteTrackingSlop: number = 8;
const editGameControlsId: number = 14;
const pinPointerId: number = 16;
const invertWheelId: number = 17;
const followPointerId: number = 18;
const keyboardMappingId: number = 19;
const menuIconSize: number = 19;
@Component
export struct MobileRemoteView {
  @StorageProp('mobileTheme') private theme: MobileTheme = new MobileTheme();
  @ObjectLink @Watch('stateChanged') state: MobileState;
  controller?: MobileController;
  @State private viewWidth: number = 1;
  @State private viewHeight: number = 1;
  @State private videoWidth: number = 1;
  @State private videoHeight: number = 1;
  @State private videoLeft: number = 0;
  @State private videoTop: number = 0;
  @State private zoom: number = 1;
  @State private cursorPixels: image.PixelMap | undefined = undefined;
  private cursorBytes?: ArrayBuffer;
  @State private cursorPixelSize: number = 1;
  @State private cursorX: number = 0;
  @State private cursorY: number = 0;
  @State private orbDrag: TouchPoint | undefined = undefined;
  @State private orbIdle: boolean = false;
  @State @Watch('updateOrbIdleTimer') private menu: string = '';
  @State private menuHeight: number = 390;
  @State private scalePreview: number = -1;
  private scaleTarget: string = '';
  @State private warningHeight: number = 48;
  @State private showViewOnlyNotice: boolean = false;
  private viewOnlyNoticeTimer: number = -1;
  @State private mouseBarGlobal: TouchPoint | undefined = undefined;
  @State private viewGlobal: TouchPoint = { x: 0, y: 0 };
  private announcedWarning: string = '';
  @State private endpointsExpanded: boolean = false;
  @State private keyboardHeight: number = 220;
  @State @Watch('keyboardVisibilityChanged') private keyboard: boolean = false;
  @State @Watch('stopDeleteRepeat') private symbolPage: boolean = false;
  @State @Watch('stopDeleteRepeat') private shortcutPanel: boolean = false;
  @State @Watch('updateKeyboardFocus') private shortcutManager: boolean = false;
  @State private editingShortcut: boolean = false;
  @State private pinnedShortcuts: RemoteShortcut[] = [];
  @State private shortcutRevision: number = 0;
  private shortcutStore?: RemoteShortcuts;
  private shortcutPlatform: string = '';
  @State private heldDelete: string = '';
  private deletePointer: number = -1;
  private deleteTimer: number = -1;
  @State private shift: boolean = false;
  @State private modifiers: number[] = [];
  @State private systemKeyboard: boolean = false;
  private hardwareKeyboard: boolean = false;
  private deviceRevision: number = 0;
  private devicesChanged: () => void = () => { this.refreshHardwareKeyboard(); };
  @State private gameActive: boolean = false;
  @State private editingGameControls: boolean = false;
  @State private gameReset: number = 0;
  @State private mouseTip: TouchPoint = { x: 0, y: 0 };
  @State private mouseBarPosition: TouchPoint = { x: 0, y: mousePointerLift };
  private manualMouseBarPosition?: TouchPoint;
  private savedPointer?: TouchPoint;
  private handleOffset: TouchPoint = { x: 0, y: 0 };
  @State private physicalCursor: boolean = false;
  private hidSystemPointer: boolean = false;
  private lastPhysicalX: number = -1;
  private lastPhysicalY: number = -1;
  @State private leftHeld: boolean = false;
  @State private rightHeld: boolean = false;
  @State private wheelHeld: boolean = false;
  @State private gripHeld: boolean = false;
  @State private wheelPhase: number = 2;
  private surface: XComponentController = new XComponentController();
  private viewport: RemoteViewport = new RemoteViewport();
  private mouse: MouseInput = new MouseInput((x: number, y: number, flag: number, scroll: number) => {
    if (flag === 1) this.viewport.recordPrimaryInput(x, y);
    this.controller?.pointer(x, y, flag, scroll); this.updateCursor();
  });
  private touches: TouchInput = new TouchInput(this.viewport, this.mouse);
  @State private nativeTouch: boolean = false;
  private penId: number = -1;
  private nativePenStroke: boolean = false;
  private nativeInput: NativeTouchInput = new NativeTouchInput();
  private longTimer: number = -1;
  private lastReset: number = -1;
  private lastWidth: number = 0;
  private lastHeight: number = 0;
  private lastRelative: boolean = true;
  private lastPointerPinned: boolean = false;
  private landscapeAtFit: boolean = false;
  private orbStartX: number = 0;
  private orbStartY: number = 0;
  private originX: number = 0;
  private originY: number = 0;
  private orbPointer: number = -1;
  private orbHovered: boolean = false;
  private orbViewVisible: boolean = false;
  private orbTimer: number = -1;
  private barTouches: Map<number, TouchObject> = new Map();
  private middleTimer: number = -1;
  private wheelStartX: number = 0;
  private wheelY: number = 0;
  private surfaceFocused: boolean = false;
  private layoutKeyboard = new MobileKeyboardInput((text: string) => this.controller?.text(text),
    (code: number) => this.controller?.chord(code), (code: number, down: boolean) => this.controller?.physicalKey(code, down),
    () => { if (this.systemKeyboard && !this.shortcutPanel) this.keyboard = false; });

  private updateKeyboardFocus(): void {
    this.layoutKeyboard.focus(this.surfaceFocused && this.state.ready && this.state.hasFrame && this.state.supportsTextInput &&
      !this.state.viewOnly && !this.state.gameMode && !this.state.modal && !this.menu && !this.shortcutManager);
  }

  private async refreshHardwareKeyboard(): Promise<void> {
    const revision = ++this.deviceRevision;
    try {
      const ids = await inputDevice.getDeviceList();
      if (revision !== this.deviceRevision) return;
      this.hardwareKeyboard = ids.some((id: number) => {
        try {
          return inputDevice.getKeyboardTypeSync(id) === inputDevice.KeyboardType.ALPHABETIC_KEYBOARD &&
            !inputDevice.getDeviceInfoSync(id).isVirtual;
        } catch { return false; }
      });
    } catch { /* Keyboard enumeration is optional. */ }
  }
  private keyboardVisibilityChanged(): void {
    this.controller?.cancelTextFocus();
    this.stopDeleteRepeat();
    if (!this.keyboard) { this.layoutKeyboard.hide(); this.systemKeyboard = false; this.modifiers = []; this.shift = false; }
  }
  private toggleShortcuts(): void {
    this.shortcutPanel = !this.shortcutPanel;
    this.modifiers = []; this.shift = false;
    if (this.systemKeyboard) {
      if (this.shortcutPanel) this.layoutKeyboard.hide();
      else this.selectKeyboard(true);
    }
  }
  private selectKeyboard(system: boolean): void {
    this.systemKeyboard = system && this.state.supportsTextInput;
    this.symbolPage = false;
    this.shortcutPanel = false;
    this.shift = false;
    this.modifiers = [];
    if (this.systemKeyboard) {
      this.getUIContext().getFocusController().requestFocus('remoteKeyboardSurface');
      this.updateKeyboardFocus();
      this.layoutKeyboard.show();
    } else this.layoutKeyboard.hide();
  }
  aboutToAppear(): void {
    if (this.state.ready && this.state.viewOnly) {
      this.showViewOnlyNotice = true;
      this.viewOnlyNoticeTimer = setTimeout(() => { this.showViewOnlyNotice = false; }, 3000);
    }
    if (this.controller) {
      this.controller.releaseInput = () => this.release();
      this.controller.canShowKeyboard = () => !this.keyboard && !this.hardwareKeyboard && !this.menu &&
        !this.shortcutManager && !this.gameActive;
      this.controller.showKeyboardForTextField = () => {
        this.keyboard = true;
        this.selectKeyboard(true);
      };
      if (this.state.autoKeyboard) {
        this.refreshHardwareKeyboard();
        try { inputDevice.on('change', this.devicesChanged); } catch {}
      }
      this.controller.dismissSessionPanel = () => this.dismissPanelOnBack();
      this.shortcutStore = new RemoteShortcuts(this.controller.store);
    }
    this.refreshShortcuts(); this.stateChanged();
  }
  private refreshShortcuts(): void { this.pinnedShortcuts = this.shortcutStore?.pinned(this.state.platform) ?? []; this.shortcutRevision++; }
  private sendShortcut(item: RemoteShortcut): void {
    if (!this.state.ready || item.platform !== RemoteShortcuts.platform(this.state.platform)) return;
    this.modifiers = []; this.shift = false;
    if (item.service) this.controller?.sas(); else this.controller?.chord(item.key, item.modifiers);
  }
  private manageShortcuts(): void { this.controller?.release(); this.menu = ''; this.editingShortcut = false; this.shortcutManager = true; }
  private dismissPanelOnBack(): void {
    if (this.shortcutManager) {
      if (this.editingShortcut) this.editingShortcut = false;
      else { this.shortcutManager = false; this.refreshShortcuts(); }
    } else if (this.menu) this.menu = '';
    else if (this.keyboard) { this.keyboard = false; this.modifiers = []; }
  }
  aboutToDisappear(): void {
    this.deviceRevision++;
    try { inputDevice.off('change', this.devicesChanged); } catch {}
    if (this.controller) {
      this.controller.cancelTextFocus();
      this.controller.canShowKeyboard = () => false;
      this.controller.showKeyboardForTextField = () => {};
    }
    clearTimeout(this.viewOnlyNoticeTimer);
    this.surfaceFocused = false; this.updateKeyboardFocus();
    this.hideSystemPointer(false);
    this.orbViewVisible = false;
    clearTimeout(this.orbTimer);
    this.release();
    if (this.controller) { this.controller.releaseInput = () => {}; this.controller.dismissSessionPanel = () => {}; }
    this.controller?.surface('0');
  }
  private stateChanged(): void {
    if (!this.state.ready || !this.state.viewOnly) this.showViewOnlyNotice = false;
    this.updateKeyboardFocus();
    const bitmap = this.state.cursorBitmap;
    if (this.cursorBytes !== bitmap?.rgba) {
      this.cursorBytes = bitmap?.rgba;
      this.cursorPixelSize = bitmap ? 1 / bitmap.scale : 1;
      try {
        this.cursorPixels = bitmap ? image.createPixelMapSync(bitmap.rgba, {
          size: { width: bitmap.width, height: bitmap.height },
          srcPixelFormat: image.PixelMapFormat.RGBA_8888, pixelFormat: image.PixelMapFormat.RGBA_8888,
          alphaType: image.AlphaType.UNPREMUL }) : undefined;
      } catch { this.cursorPixels = undefined; }
    }
    if (!this.state.ready || !this.state.hasFrame || this.state.viewOnly || this.state.modal || this.state.gameMode) {
      this.hideSystemPointer(false);
    }
    this.viewport.fixedPicture = this.state.fixedPicture;
    const warning = this.state.ready ? this.state.privacyWarning : '';
    if (warning !== this.announcedWarning) {
      this.announcedWarning = warning;
      const context = this.getUIContext().getHostContext();
      if (warning && context && accessibility.isOpenAccessibilitySync()) {
        accessibility.sendAccessibilityEvent({ type: 'announceForAccessibilityNotInterrupt',
          bundleName: context.applicationInfo.name, triggerAction: 'common',
          textAnnouncedForAccessibility: warning }).catch(() => {});
      }
    }
    const game = !this.state.viewOnly && this.state.ready && this.state.gameMode;
    const native = !this.state.viewOnly && this.state.ready && this.state.supportsNativeTouch && this.state.nativeTouch;
    if (game !== this.gameActive || native !== this.nativeTouch ||
        (this.penId >= 0 && this.nativePenStroke !== this.state.supportsNativePen)) {
      this.release(); this.physicalCursor = false; this.hideSystemPointer(false);
      if (native && !this.nativeTouch) this.viewport.constrain();
      this.gameActive = game; this.nativeTouch = native;
      if (!game) this.editingGameControls = false;
    }
    if (!this.state.ready || this.state.modal || this.state.viewOnly || this.gameActive) this.keyboard = false;
    if (this.keyboard && this.systemKeyboard && !this.state.supportsTextInput) this.selectKeyboard(false);
    if (!this.state.ready || this.state.modal === 'privacyUnlock' || this.state.modal === 'windowsUnlock') this.shortcutManager = false;
    if (this.shortcutPlatform !== this.state.platform) {
      this.shortcutPlatform = this.state.platform; this.shortcutManager = false; this.refreshShortcuts();
    }
    if (this.lastReset !== this.state.viewportReset || this.lastRelative !== this.state.relative) {
      this.release();
      if (this.lastReset !== this.state.viewportReset) { this.viewport.reset(); this.applyViewport(); }
      this.lastReset = this.state.viewportReset; this.lastRelative = this.state.relative;
    }
    this.touches.fixedMousePointer = this.showMouseBar() && this.pointerPinned();
    this.touches.relative = this.state.relative || this.touches.fixedMousePointer;
    if (this.lastWidth !== this.state.width || this.lastHeight !== this.state.height) {
      this.lastWidth = this.state.width; this.lastHeight = this.state.height; this.fit();
    } else { this.applyViewport(); }
  }
  private release(): void {
    this.layoutKeyboard.resetKeys();
    this.stopDeleteRepeat();
    if (this.nativeInput.reset() || (this.penId >= 0 && this.nativePenStroke)) this.controller?.touchFrame([]);
    this.penId = -1;
    if (this.gameActive) this.gameReset++;
    this.cancelMiddleHold();
    this.touches.cancel(); this.mouse.release(); this.barTouches.clear();
    this.leftHeld = this.rightHeld = this.wheelHeld = this.gripHeld = false; this.modifiers = [];
    if (this.longTimer >= 0) clearTimeout(this.longTimer); this.longTimer = -1;
  }
  private fit(): void { this.touches.forgetTap(); this.viewport.fit(this.viewWidth, this.viewHeight, this.state.width, this.state.height); this.applyViewport(); }
  private applyViewport(): void {
    const pinned = this.pointerPinned();
    const following = this.followsPointer() && this.showMouseBar();
    const fittedLandscape = this.viewWidth > this.viewHeight && this.viewport.scale === 1;
    if (fittedLandscape && !this.landscapeAtFit && pinned) this.viewport.resetTransform();
    this.landscapeAtFit = fittedLandscape;
    if ((pinned !== this.lastPointerPinned || (!pinned && !following)) && this.viewport.endFixedPointerPan()) {
      if (this.mouse.virtualPointer && !following) this.mouse.virtualPointer = this.viewport.visiblePointer(this.mouse.virtualPointer);
      this.savedPointer = undefined;
    }
    this.lastPointerPinned = pinned;
    this.viewport.clearMouseBarAdjustment();
    if (this.showMouseBar() && this.viewWidth > 1 && this.viewport.baseWidth > 1) {
      this.positionMouseBar();
    } else if (this.mouse.virtualPointer) {
      this.mouse.fixedHotspot = undefined;
      this.savedPointer = this.mouse.virtualPointer;
      this.mouse.virtualPointer = undefined;
      this.viewport.constrain();
    }
    this.videoWidth = this.viewport.baseWidth; this.videoHeight = this.viewport.baseHeight; this.zoom = this.viewport.scale;
    this.videoLeft = this.viewport.left() + (this.viewport.width() - this.viewport.baseWidth) / 2;
    this.videoTop = this.viewport.top() + (this.viewport.height() - this.viewport.baseHeight) / 2;
    this.updateCursor();
  }
  private mouseBarHeight(): number { return this.pointerPinned() ? 48 : 68; }
  private positionMouseBar(): void {
    const maxX = Math.max(0, this.viewWidth - mouseBarWidth - 8);
    const mouseBarHeight = this.mouseBarHeight();
    const maxY = Math.max(0, this.viewHeight - mouseBarHeight - 8);
    const pinned = this.pointerPinned();
    const kb = this.keyboard ? this.keyboardPosition() : undefined;
    let x = clamp(this.manualMouseBarPosition?.x ?? maxX, 0, maxX);
    let barY = clamp(this.manualMouseBarPosition?.y ?? maxY, 0, maxY);
    let target: TouchPoint = this.mouse.virtualPointer ?? this.savedPointer ??
      { x: this.viewport.x(maxX - 8), y: this.viewport.y(Math.max(0, maxY - mousePointerLift) - 16) };
    if (pinned) {
      const right = this.viewport.baseLeft + this.viewport.baseWidth;
      x = clamp(right - Math.min(pinnedHotspotInset, this.viewport.baseWidth / 2) - pinnedHotspotInset, 0, maxX);
      const bottom = this.viewport.baseTop + this.viewport.baseHeight;
      const fittedTipY = bottom - Math.min(mousePointerLift, this.viewport.baseHeight / 2);
      barY = clamp(Math.min(this.viewHeight * 0.8 - mouseBarHeight, fittedTipY + mousePointerLift), 0, maxY);
    } else if (this.followsPointer()) {
      const px = this.viewport.left() + target.x * this.viewport.width();
      const py = this.viewport.top() + target.y * this.viewport.height();
      const limit = kb ? Math.min(maxY, kb.y - mouseBarHeight - 6) : maxY;
      const tip: TouchPoint = {
        x: clamp(px, pinnedHotspotInset, maxX + pinnedHotspotInset),
        y: Math.max(1, Math.min(limit - mousePointerLift, Math.max(pinnedHotspotInset, py)))
      };
      this.viewport.panDesktop(tip.x - px, tip.y - py, tip);
      x = tip.x - pinnedHotspotInset;
      barY = tip.y + mousePointerLift;
    } else {
      if (this.nativeTouch || this.physicalCursor) target = this.viewport.visiblePointer(target);
      else this.viewport.fitMouseBar(target.x, target.y);
    }
    if (kb && !this.followsPointer()) {
      const headroom = pinned ? mousePointerLift + pinnedHotspotInset : 0;
      if (x < kb.x + this.keyboardWidth() && x + mouseBarWidth > kb.x &&
          barY - headroom < kb.y + this.keyboardHeight && barY + mouseBarHeight > kb.y) {
        const above = kb.y - mouseBarHeight - 6;
        const below = kb.y + this.keyboardHeight + headroom + 6;
        barY = above >= headroom || below > maxY ? clamp(above, Math.min(headroom, maxY), maxY) : below;
      }
    }
    const hotspot: TouchPoint = { x: x + pinnedHotspotInset, y: Math.max(0, barY - mousePointerLift) };
    this.mouse.fixedHotspot = pinned ? hotspot : undefined;
    if (pinned) {
      target = { x: this.viewport.x(hotspot.x), y: this.viewport.y(hotspot.y) };
    }
    this.mouse.virtualPointer = target;
    const tipX = pinned ? hotspot.x : this.viewport.left() + target.x * this.viewport.width();
    const tipY = pinned ? hotspot.y : this.viewport.top() + target.y * this.viewport.height();
    if (tipX !== this.mouseTip.x || tipY !== this.mouseTip.y) this.mouseTip = { x: tipX, y: tipY };
    if (x !== this.mouseBarPosition.x || barY !== this.mouseBarPosition.y) this.mouseBarPosition = { x: x, y: barY };
  }
  private updateCursor(): void {
    if (this.state.viewOnly) {
      // The read-only overlay is clipped to the transformed video rectangle.
      this.cursorX = (this.state.hostCursor?.x ?? 0) * this.viewport.width();
      this.cursorY = (this.state.hostCursor?.y ?? 0) * this.viewport.height();
      return;
    }
    this.cursorX = this.viewport.left() + this.mouse.x * this.viewport.width(); this.cursorY = this.viewport.top() + this.mouse.y * this.viewport.height();
  }
  private penSample(point: TouchObject, phase: number, pressure: number, event: TouchEvent): void {
    const x = this.viewport.x(point.x), y = this.viewport.y(point.y);
    if (this.nativePenStroke) {
      const tiltX = Math.round(clamp(event.tiltX, -90, 90)), tiltY = Math.round(clamp(event.tiltY, -90, 90));
      this.controller?.touchFrame([[0, phase, x, y, phase === 2 ? 0 : clamp(pressure, 0, 1), tiltX, tiltY, 0]]);
    } else {
      this.mouse.move(x, y);
      if (phase !== 1) this.mouse.gestureLeft(phase === 0);
    }
  }
  private penTouch(event: TouchEvent): void {
    if (event.type === TouchType.Cancel) { this.release(); return; }
    if (event.type === TouchType.Down && this.penId < 0) {
      const tip = event.changedTouches[0];
      if (!tip || !this.state.ready || !this.state.hasFrame || this.state.viewOnly || this.state.modal ||
          !this.viewport.contains(tip.x, tip.y)) return;
      this.release();
      this.penId = tip.id;
      this.nativePenStroke = this.state.supportsNativePen;
      this.viewport.recordPrimaryInput(this.viewport.x(tip.x), this.viewport.y(tip.y));
    }
    const tip = event.changedTouches.find((point: TouchObject) => point.id === this.penId);
    if (!tip) return;
    const phase = event.type === TouchType.Down ? 0 : event.type === TouchType.Up ? 2 : 1;
    if (phase === 1) {
      for (const sample of event.getHistoricalPoints()) {
        if (sample.touchObject.id === this.penId) this.penSample(sample.touchObject, phase, sample.force, event);
      }
    }
    this.penSample(tip, phase, event.pressure, event);
    if (phase === 2) this.penId = -1;
  }
  private sendGameTap(px: number, py: number): void {
    if (!this.gameActive || this.nativeTouch || !this.state.supportsNativeTouch || !this.viewport.contains(px,py)) return;
    const x = this.viewport.x(px), y = this.viewport.y(py);
    this.viewport.recordPrimaryInput(x,y);
    this.controller?.touchFrame([[0,0,x,y]]);
    this.controller?.touchFrame([[0,2,x,y]]);
  }
  private forwardNativeTouch(type: TouchType, changes: TouchObject[]): void {
    if (type === TouchType.Cancel) {
      if (this.nativeInput.reset()) this.controller?.touchFrame([]);
      return;
    }
    if (!this.nativeTouch || !this.state.supportsNativeTouch) return;
    const phase = type === TouchType.Down ? 0 : type === TouchType.Up ? 2 : 1;
    const points = this.nativeInput.frame(changes, phase, this.viewport);
    if (points.length > 0) this.controller?.touchFrame(points);
  }
  private touch(event: TouchEvent): void {
    if (event.sourceTool === SourceTool.Pen) { this.penTouch(event); return; }
    if (this.penId >= 0) return;
    if (event.source === SourceType.Mouse) return;
    this.physicalCursor = false; this.hideSystemPointer(false);
    if (this.nativeTouch && this.state.supportsNativeTouch) {
      if (event.type === TouchType.Cancel) { this.release(); return; }
      this.forwardNativeTouch(event.type, event.changedTouches);
      return;
    }
    const kind = event.type === TouchType.Down ? 'down' : event.type === TouchType.Move ? 'move' : event.type === TouchType.Up ? 'up' : 'cancel';
    if (kind === 'down') {
      if (this.longTimer >= 0) clearTimeout(this.longTimer);
      if (!this.state.viewOnly && event.touches.length === 1) this.longTimer = setTimeout(() => { this.touches.hold(); this.applyViewport(); }, 450);
    }
    if (kind === 'up' || kind === 'cancel' || event.touches.length > 1) { if (this.longTimer >= 0) clearTimeout(this.longTimer); this.longTimer = -1; }
    const fingerTimeMs = event.sourceTool === SourceTool.Finger ? event.timestamp / 1_000_000 : undefined;
    this.touches.touchEvent(event, kind, this.state.viewOnly, fingerTimeMs);
    this.applyViewport();
  }
  // The video supplies the hardware cursor too. Leave other surfaces and
  // pre-existing system visibility alone when returning to local controls.
  private hideSystemPointer(hide: boolean): void {
    if (this.hidSystemPointer === hide) return;
    try {
      if (hide && !pointer.isPointerVisibleSync()) return;
      pointer.setPointerVisibleSync(!hide);
      this.hidSystemPointer = hide;
    } catch {} // Some touch-only devices do not provide a pointer service.
  }
  private movePhysicalPointer(x: number, y: number, moving: boolean): void {
    this.hideSystemPointer(!this.state.viewOnly && this.state.hasFrame && !this.state.modal &&
      this.viewport.contains(x, y));
    const changed = !this.physicalCursor || x !== this.lastPhysicalX || y !== this.lastPhysicalY;
    this.lastPhysicalX = x;
    this.lastPhysicalY = y;
    this.physicalCursor = true;
    if (moving && changed && !this.touches.fixedMousePointer && this.viewport.panForAbsolutePointer(x, y)) this.applyViewport();
    this.mouse.move(this.viewport.x(x), this.viewport.y(y));
  }
  private physicalMouse(event: MouseEvent): void {
    if (event.sourceTool === SourceTool.Pen || this.penId >= 0) return;
    this.touches.forgetTap();
    if (!this.viewport.contains(event.x, event.y) && event.action !== MouseAction.Release) {
      this.hideSystemPointer(false); return;
    }
    this.movePhysicalPointer(event.x, event.y, event.action === MouseAction.Move);
    const button = event.button === MouseButton.Left ? 0 : event.button === MouseButton.Right ? 1 : event.button === MouseButton.Middle ? 2 : -1;
    if (button >= 0 && (event.action === MouseAction.Press || event.action === MouseAction.Release))
      this.mouse.physicalButton(button, event.action === MouseAction.Press);
  }
  private orbX(): number {
    const right = Math.max(0, this.viewWidth - orbSize);
    return this.orbDrag ? clamp(this.orbDrag.x, 0, right) : (this.state.orbDockedLeft ? 0 : right);
  }
  private orbTravel(): number {
    return Math.max(0, this.viewHeight - orbSize - 2 * orbMargin);
  }
  private orbY(): number {
    const travel = this.orbTravel(), fraction = this.state.orbVerticalFraction;
    const top = fraction < 0 ? 17 : orbMargin + fraction * travel;
    return clamp(this.orbDrag?.y ?? top, orbMargin, orbMargin + travel);
  }
  private setOrbIdle(idle: boolean): void {
    if (this.orbIdle !== idle) {
      this.getUIContext().animateTo({ duration: 160, curve: Curve.EaseOut }, () => { this.orbIdle = idle; });
    }
  }
  private updateOrbIdleTimer(): void {
    this.updateKeyboardFocus();
    clearTimeout(this.orbTimer);
    if (this.orbViewVisible && !this.menu && this.orbPointer < 0 && !this.orbHovered) {
      if (!this.orbIdle) this.orbTimer = setTimeout(() => this.setOrbIdle(true), 3000);
    } else {
      this.setOrbIdle(false);
    }
  }
  private finishOrbTouch(released: boolean = false): void {
    if (released && this.orbDrag && this.orbTravel() > 0) {
      this.controller?.setOrbPlacement(this.orbX() + orbSize / 2 < this.viewWidth / 2,
        (this.orbY() - orbMargin) / this.orbTravel());
    }
    this.orbDrag = undefined;
    this.orbPointer = -1;
    this.updateOrbIdleTimer();
  }
  private orbTouch(event: TouchEvent): void {
    if (event.type === TouchType.Cancel) { this.finishOrbTouch(); return; }
    const p = this.orbPointer < 0 ? event.changedTouches[0] :
      event.changedTouches.find((touch: TouchObject) => touch.id === this.orbPointer);
    if (!p) return;
    if (event.type === TouchType.Down && this.orbPointer < 0) {
      this.release(); this.orbPointer = p.id; this.updateOrbIdleTimer();
      this.orbStartX = p.screenX; this.orbStartY = p.screenY;
      this.originX = this.orbX(); this.originY = this.orbY();
      return;
    }
    if (p.id !== this.orbPointer) return;
    if (event.type !== TouchType.Move && event.type !== TouchType.Up) return;
    const dx = p.screenX - this.orbStartX, dy = p.screenY - this.orbStartY;
    if (this.orbDrag || Math.hypot(dx, dy) >= orbDragThreshold) {
      this.menu = '';
      this.orbDrag = { x: this.originX + dx, y: this.originY + dy };
    }
    if (event.type === TouchType.Up) {
      if (!this.orbDrag) this.menu = this.menu ? '' : 'controls';
      this.finishOrbTouch(true);
    }
  }
  private cancelMiddleHold(): void {
    if (this.middleTimer >= 0) clearTimeout(this.middleTimer);
    this.middleTimer = -1;
  }
  private startWheel(p: TouchObject): void {
    this.wheelStartX = p.windowX;
    this.wheelY = p.windowY;
    this.mouse.aimVirtualPointer();
    this.middleTimer = setTimeout(() => {
      this.middleTimer = -1;
      this.mouse.middleButton(true);
    }, middleHoldMs);
  }
  private moveWheel(p: TouchObject, previous: TouchObject): void {
    if (this.mouse.middle) {
      this.moveMouseBar(p.windowX - previous.windowX, p.windowY - previous.windowY);
      return;
    }
    const delta = p.windowY - this.wheelY;
    this.wheelPhase = (this.wheelPhase + (p.windowY - previous.windowY) * 0.65) % 5;
    if (Math.abs(p.windowX - this.wheelStartX) > wheelThreshold || Math.abs(delta) > wheelThreshold) {
      this.cancelMiddleHold();
    }
    if (Math.abs(delta) > wheelThreshold) {
      this.mouse.scroll(delta);
      this.wheelY = p.windowY;
    }
  }
  private endBarPress(button: number, cancelled: boolean): void {
    this.barTouches.delete(button);
    if (button === 1) {
      const tap = !cancelled && this.middleTimer >= 0;
      this.cancelMiddleHold();
      if (tap) this.mouse.middleButton(true);
      this.mouse.middleButton(false);
    } else this.mouse.button(button === 0, false);
  }
  private barTouch(event: TouchEvent, button: number): void {
    this.touches.forgetTap();
    const previous = this.barTouches.get(button);
    const p = previous ? event.changedTouches.find((t: TouchObject) => t.id === previous.id) : event.changedTouches[0];
    if (event.type === TouchType.Cancel) {
      this.endBarPress(button, true);
    } else if (!p) return;
    else if (event.type === TouchType.Down && !previous) {
      this.barTouches.set(button, p);
      this.physicalCursor = false; this.hideSystemPointer(false);
      if (button === 1) this.startWheel(p);
      else this.mouse.button(button === 0, true);
    } else if ((event.type === TouchType.Move || event.type === TouchType.Up) && previous) {
      if (p.windowX !== previous.windowX || p.windowY !== previous.windowY) {
        if (button === 1) this.moveWheel(p, previous);
        else if (event.type === TouchType.Move && this.mouse.held()) {
          this.moveMouseBar(p.windowX - previous.windowX, p.windowY - previous.windowY);
        }
      }
      if (event.type === TouchType.Up) this.endBarPress(button, false);
      else this.barTouches.set(button, p);
    }
    this.leftHeld = this.mouse.left; this.rightHeld = this.mouse.right;
    this.wheelHeld = this.barTouches.has(1);
  }
  private action(index: number): void {
    if (index === 13) this.controller?.setAutoRotate(!this.state.autoRotate);
    if (index === 12) {
      this.keyboard = false;
      this.controller?.toggleViewOnly();
      if (this.state.viewOnly) this.menu = '';
    }
    if (index === 0) { this.menu = ''; this.keyboard = !this.keyboard; if (this.keyboard) this.selectKeyboard(true); }
    if (index === 1) this.controller?.setRelative(!this.state.relative);
    if (index === pinPointerId) this.controller?.setFixedMousePointer(!this.pointerPinned());
    if (index === followPointerId) this.controller?.setMouseBarFollowsPointer(!this.followsPointer());
    if (index === invertWheelId) this.controller?.setInvertWheel(!this.state.invertWheel);
    if (index === keyboardMappingId) { this.release(); this.menu = 'mapping'; }
    if (index === 11) this.controller?.setNativeTouch(!this.nativeTouch);
    if (index === 2) {
      this.release();
      if (this.gameActive) this.controller?.setGameMouseVisible(!this.state.gameMouseVisible);
      else this.controller?.setVirtualMouseVisible(!this.state.virtualMouseVisible);
      this.menu = '';
    }
    if (index === 3) { this.state.modal = 'displays'; this.menu = ''; }
    if (index === 4) this.menu = 'video';
    if (index === 5) this.controller?.mute();
    if (index === 15) this.controller?.toggleMicrophone();
    if (index === 6) this.menu = 'files';
    if (index === 7) this.menu = 'network';
    if (index === 8) { this.state.modal = 'clipboard'; this.menu = ''; }
    if (index === 9) this.controller?.togglePrivacy();
    if (index === 10 && this.state.ready) {
      this.controller?.release(); this.keyboard = false; this.menu = ''; this.controller?.setGameMode(!this.gameActive);
    }
    if (index === editGameControlsId) {
      this.editingGameControls = true;
      this.menu = '';
    }
    this.applyViewport();
  }
  private labels(): string[] {
    return [tr("键盘"), this.state.relative ? tr("相对鼠标") : tr("绝对鼠标"), this.mouseVisible() ? tr("收起鼠标") : tr("虚拟鼠标"), tr("显示器"), tr("画面设置"), this.state.muted ? tr("静音") : tr("声音"), tr("文件传输"), tr("网络状态"), tr("剪贴板"), this.state.privacyButtonTitle, tr(this.gameActive ? "退出游戏模式" : "游戏模式"), tr("原生触控"), tr("仅观看"), tr("自动旋转屏幕"), tr("编辑游戏按键"),
      tr(this.state.microphoneSharing ? "停止共享麦克风" : this.state.microphoneRequest ? "连接中…" : "共享麦克风"),
      tr("固定指针"), tr("翻转滚轮方向"), tr("跟随指针"), tr("按键映射")];
  }
  private controlIds(): number[] {
    if (this.state.viewOnly) return [12, 3, 4, 13, 5, 7];
    const pointerControls = this.columns() === 4 ? [invertWheelId, pinPointerId, followPointerId] :
      [pinPointerId, followPointerId, invertWheelId];
    const inputControls = this.gameActive ? [2] : [0, 2, ...pointerControls, 1];
    if (!this.gameActive && this.state.platform && this.state.platform !== 'unknown') inputControls.push(keyboardMappingId);
    return [12, ...inputControls, 11, 10, editGameControlsId, 3, 4, 13, 5, 15, 8, 6, 7, 9].filter((index: number) =>
      (index !== 15 || this.state.supportsMicrophone) && (index !== editGameControlsId || this.gameActive) && (index !== 11 || this.state.supportsNativeTouch) &&
      (index !== 1 || (!this.nativeTouch && !(this.showMouseBar() && this.pointerPinned()))) &&
      (index !== 10 || this.state.ready) &&
      (index !== 9 || this.state.privacyVisible));
  }
  private icons(): string[] { return ['keyboard', 'mouse', 'mouse', 'display', 'sliders', this.state.muted ? 'muted' : 'audio', 'folder', 'chart', 'clipboard', this.state.privacyEnabled ? 'eye_off' : 'eye', 'gamepad', 'mouse', 'monitor_eye', 'rotate', 'settings', 'microphone', 'cursor_lock', 'invert_wheel', 'cursor_follow', 'key_mapping']; }
  private swapMacCtrlCmd(): boolean {
    return !this.gameActive && this.state.platform === 'macos' && this.state.swapMacCtrlCmd;
  }
  private controlSelected(index: number): boolean {
    return index === 2 && this.gameActive && this.mouseVisible() || index === 8 && this.state.clipboardSync ||
      index === 11 && this.nativeTouch || index === 12 && this.state.viewOnly ||
      index === 13 && this.state.autoRotate || index === 15 && this.state.microphoneSharing ||
      index === pinPointerId && this.pointerPinned() || index === followPointerId && this.followsPointer() ||
      index === invertWheelId && this.state.invertWheel;
  }
  private columns(): number { return this.viewHeight < 400 && this.viewWidth >= 400 ? 4 : 3; }
  private menuWidth(): number { return Math.max(1, Math.min(this.viewWidth - 16, this.columns() === 4 ? 380 : Math.max(280, Math.min(340, this.viewWidth - 160)))); }
  private menuX(): number { return clamp(this.state.orbDockedLeft ? this.orbX() + orbSize + 12 : this.orbX() - this.menuWidth() - 12, 8, this.viewWidth - this.menuWidth() - 8); }
  private pointerPinned(): boolean { return !this.gameActive && this.state.fixedMousePointer; }
  private followsPointer(): boolean { return this.gameActive || this.state.mouseBarFollowsPointer; }
  private mouseVisible(): boolean { return this.gameActive ? this.state.gameMouseVisible : this.state.virtualMouseVisible; }
  private showMouseBar(): boolean {
    return !this.state.viewOnly && this.mouseVisible() && this.state.hasFrame;
  }
  private moveMouseBar(dx: number, dy: number): void {
    this.physicalCursor = false; this.hideSystemPointer(false);
    this.mouse.moveVirtualPointer(dx, dy, this.viewport, this.nativeTouch && !this.pointerPinned() && !this.followsPointer());
    this.applyViewport();
  }
  private dragMouseBar(event: GestureEvent): void {
    const dx = event.offsetX - this.handleOffset.x;
    const dy = event.offsetY - this.handleOffset.y;
    this.handleOffset = { x: event.offsetX, y: event.offsetY };
    if (dx === 0 && dy === 0) return;
    if (this.followsPointer()) {
      this.moveMouseBar(dx, dy);
      return;
    }
    this.manualMouseBarPosition = { x: this.mouseBarPosition.x + dx, y: this.mouseBarPosition.y + dy };
    this.positionMouseBar();
  }
  private keyboardPosition(): TouchPoint {
    return { x: (this.viewWidth - this.keyboardWidth()) / 2, y: Math.max(0, this.viewHeight - this.keyboardHeight) };
  }
  private keyboardWidth(): number { return Math.max(1, this.viewWidth); }
  private warningWidth(): number { return Math.max(1, Math.min(500, this.viewWidth - 24)); }
  private warningPosition(): TouchPoint {
    const gap = 12, width = this.warningWidth(), x = (this.viewWidth - width) / 2;
    const lowest = this.viewHeight - this.warningHeight - gap;
    const videoBottom = this.videoTop + this.videoHeight * (1 + this.zoom) / 2;
    let y = this.state.hasFrame ? Math.min(videoBottom + gap, lowest) : lowest;
    const obstacles: WarningObstacle[] = [{ x: this.orbX(), y: this.orbY(), width: orbSize, height: orbSize }];
    if (this.keyboard) {
      const kb = this.keyboardPosition();
      obstacles.push({ x: kb.x, y: kb.y, width: this.keyboardWidth(), height: this.keyboardHeight });
    }
    if (this.mouseBarGlobal) {
      obstacles.push({ x: this.mouseBarGlobal.x - this.viewGlobal.x, y: this.mouseBarGlobal.y - this.viewGlobal.y,
        width: mouseBarWidth, height: this.mouseBarHeight() });
    }
    for (const control of obstacles.sort((a: WarningObstacle, b: WarningObstacle) => b.y - a.y)) {
      if (x < control.x + control.width && x + width > control.x &&
        y < control.y + control.height && y + this.warningHeight > control.y)
        y = control.y - this.warningHeight - gap;
    }
    return { x: x, y: Math.max(0, y) };
  }
  private keyboardTitle(key: string): string {
    if (this.shift && key.length === 1) {
      const index = "1234567890`-=[]\\;',./".indexOf(key);
      if (index >= 0) return "!@#$%^&*()~_+{}|:\"<>?".charAt(index);
    }
    switch (key) {
      case 'space': return tr("空格");
      case 'Start': return 'Win';
      case 'Win': return this.state.platform === 'windows' ? 'Win+' : RemoteShortcuts.modifierName(91, this.state.platform);
      case 'Alt': return RemoteShortcuts.modifierName(18, this.state.platform);
      default: return this.shift && key.length === 1 ? key.toUpperCase() : key;
    }
  }
  private keyboardRows(): KeyRow[] {
    const common: KeyRow = { keys: this.state.platform === 'windows' ? ['Ctrl','Start','Win','Alt','space','Enter'] :
      ['Ctrl','Win','Alt','space','Enter'] };
    return this.symbolPage ? [
      { keys: ['`','-','=','[',']','\\',';',"'",',','.','/'] },
      { keys: ['F1','F2','F3','F4','F5','F6'] }, { keys: ['F7','F8','F9','F10','F11','F12'] },
      { keys: ['Esc','Tab','Caps','Ins','Del','Home','End'] },
      { keys: ['⇧','←','↑','↓','→','PgUp','PgDn','⌫'] }, common
    ] : [{ keys: ['1','2','3','4','5','6','7','8','9','0'] }, { keys: ['q','w','e','r','t','y','u','i','o','p'] },
      { keys: ['a','s','d','f','g','h','j','k','l'] }, { keys: ['⇧','z','x','c','v','b','n','m','⌫'] }, common];
  }
  private stopDeleteRepeat(): void {
    clearTimeout(this.deleteTimer);
    this.deleteTimer = -1;
    this.deletePointer = -1;
    if (this.heldDelete) this.heldDelete = '';
  }
  private deleteCode(key: string): number {
    return key === '⌫' ? 8 : key === 'Del' ? 46 : 0;
  }
  private pressDelete(code: number): () => void {
    const modifiers = this.shift ? [...this.modifiers, 16] : [...this.modifiers];
    this.modifiers = [];
    this.shift = false;
    const send = (): void => { this.controller?.chord(code, modifiers); };
    send();
    return send;
  }
  private deleteTouch(key: string, event: TouchEvent): void {
    const code = this.deleteCode(key);
    if (!code || event.source !== SourceType.TouchScreen) return;
    if (event.type === TouchType.Down) {
      const finger = event.changedTouches[0];
      if (!finger || this.heldDelete === key) return;
      this.stopDeleteRepeat();
      this.heldDelete = key;
      this.deletePointer = finger.id;
      const send = this.pressDelete(code);
      const repeat = (): void => {
        send();
        this.deleteTimer = setTimeout(repeat, 60);
      };
      this.deleteTimer = setTimeout(repeat, 400);
      return;
    }
    if (this.heldDelete !== key) return;
    if (event.type === TouchType.Cancel) { this.stopDeleteRepeat(); return; }
    const finger = event.changedTouches.find((touch: TouchObject) => touch.id === this.deletePointer);
    if (!finger) return;
    if (event.type === TouchType.Up || finger.x < -deleteTrackingSlop || finger.y < -deleteTrackingSlop ||
      finger.x >= Number(event.target.area.width) + deleteTrackingSlop ||
      finger.y >= Number(event.target.area.height) + deleteTrackingSlop) {
      this.stopDeleteRepeat();
    }
  }
  private modifierCode(value: string): number {
    return value === 'Ctrl' ? 17 : value === 'Alt' ? 18 : value === 'Win' ? 91 : 0;
  }
  private keyBackground(key: string): string {
    if (this.heldDelete === key || (key === '⇧' && this.shift) || this.modifiers.includes(this.modifierCode(key))) {
      return this.theme.activeKey;
    }
    return key.length > 1 || key === '⇧' ? this.theme.specialKey : this.theme.characterKey;
  }
  private keyboardKey(value: string): void {
    if (value === 'Start') { this.modifiers = []; this.shift = false; this.controller?.chord(91); return; }
    const deletion = this.deleteCode(value);
    if (deletion) { this.pressDelete(deletion); return; }
    if (value === '⇧') { this.shift = !this.shift; return; }
    const modifier = this.modifierCode(value);
    if (modifier) { this.modifiers = this.modifiers.includes(modifier) ? this.modifiers.filter((m: number) => m !== modifier) : [...this.modifiers, modifier]; return; }
    const names = ['space','Enter','Esc','Tab','↑','↓','←','→','Caps','Ins','Home','End','PgUp','PgDn'];
    const codes = [32,13,27,9,38,40,37,39,20,45,36,35,33,34];
    let code = names.includes(value) ? codes[names.indexOf(value)] : /^F([1-9]|1[0-2])$/.test(value) ? 111 + Number(value.substring(1)) : 0;
    if (!code && value.length === 1) {
      const key = asciiKey(value);
      code = key & 255;
      if (key & 256) this.modifiers = [...this.modifiers, 16];
    }
    if (code) { this.controller?.chord(code, this.shift ? [...this.modifiers, 16] : this.modifiers); this.modifiers = []; }
    else this.controller?.text(this.shift ? value.toUpperCase() : value);
    this.shift = false;
  }
  private scaleIndex(): number {
    return this.scalePreview >= 0 && this.scaleTarget === this.state.scaleOutput ?
      this.scalePreview : this.state.scaleIndex;
  }
  private changeScale(value: number, mode: SliderChangeMode): void {
    const index = Math.round(value);
    if (mode === SliderChangeMode.Begin || mode === SliderChangeMode.Click) this.scaleTarget = this.state.scaleOutput;
    if (mode === SliderChangeMode.Moving || mode === SliderChangeMode.Begin) {
      this.scalePreview = index;
      return;
    }
    this.scalePreview = -1;
    if (this.scaleTarget === this.state.scaleOutput && index >= 0 && index < this.state.scaleOptions.length)
      this.controller?.updateDisplayScale(this.state.scaleOptions[index], this.scaleTarget);
    this.scaleTarget = '';
  }
  @Builder
  ResolutionMenu(modes: ResolutionMode[], displayId: number, displayKey: string) {
    Menu() {
      ForEach(modes, (mode: ResolutionMode) => {
        MenuItem({ content: resolutionLabel(mode) })
          .selected(resolutionLabel(mode) === this.state.resolutionCurrent)
          .onClick(() => this.controller?.updateResolution(displayId, displayKey, false, mode))
      }, (mode: ResolutionMode) => resolutionLabel(mode))
    }
  }

  @Builder
  NetworkRow(title: string, traffic: Traffic | undefined) {
    Row({ space: 4 }) {
      Text(title).fontSize(11).minFontSize(8).maxFontSize(11).maxLines(1).fontWeight(title === tr("合计") ? 600 : 400).fontColor(this.theme.ink).width(48)
      Text(NetworkStatistics.rate(traffic?.inbound ?? -1)).fontSize(11).minFontSize(8).maxLines(1).layoutWeight(1).textAlign(TextAlign.End)
      Text(NetworkStatistics.rate(traffic?.outbound ?? -1)).fontSize(11).minFontSize(8).maxLines(1).layoutWeight(1).textAlign(TextAlign.End)
      Text(NetworkStatistics.loss(traffic?.loss ?? -1)).fontSize(11).width(46).textAlign(TextAlign.End)
    }.padding({ left: 4, right: 4 }).height(26).width('100%').borderRadius(5).backgroundColor(title === tr("合计") ? (this.theme.dark ? this.theme.control : '#122E7ADB') : Color.Transparent)
  }
  @Builder
  NetworkDetail(label: string, value: string, encrypted: boolean = false) {
    Row({ space: 4 }) {
      Text(label).fontSize(12).fontColor(this.theme.secondary).layoutWeight(1)
      if (encrypted) { MobileIcon({ name: 'lock', iconExtent: 14, color: this.theme.green }) }
      Text(value).fontSize(12).fontColor(encrypted ? this.theme.green : this.theme.ink).textAlign(TextAlign.End)
    }.width('100%').constraintSize({ minHeight: 21 })
  }
  @Builder
  NetworkCodec(label: string, value: string) {
    Row({ space: 8 }) {
      Text(label).fontSize(12).fontColor(this.theme.secondary).maxLines(1)
      Text(value).fontSize(12).fontColor(this.theme.ink).textAlign(TextAlign.End).layoutWeight(1)
        .maxLines(1).textOverflow({ overflow: TextOverflow.MARQUEE })
        .marqueeOptions({ start: true, step: 0.5, loop: -1, fromStart: true })
    }.width('100%').constraintSize({ minHeight: 21 })
  }
  @Builder
  Menu() {
    Column({ space: 10 }) {
      Row({ space: 6 }) {
        if (this.menu !== 'controls') {
          MobileIconButton({ icon: 'back', label: this.menu === 'browser' ? tr("文件传输") : tr("返回控制栏"),
            iconExtent: 30, iconSize: 19, action: () => this.menu = this.menu === 'browser' ? 'files' : 'controls' })
        }
        Row({ space: 6 }) {
          if (this.menu === 'controls') { Row() {}.width(6).height(6).borderRadius(3).backgroundColor(this.theme.green) }
          Text(this.menu === 'mapping' ? tr("按键映射") : this.menu === 'controls' ? tr("已连接") : this.menu === 'browser' ? tr("远端文件") : this.menu === 'files' ? tr("文件传输") : this.menu === 'video' ? tr("画面设置") : tr("网络状态"))
            .fontSize(this.menu === 'browser' || this.menu === 'files' ? 17 : 14).fontWeight(600).fontColor(this.theme.ink)
        }.layoutWeight(1)
        MobileIconButton({ icon: 'close', label: tr("关闭控制栏"), iconExtent: 30, iconSize: 20, action: () => this.menu = '' })
      }.width('100%')
      if (this.menu === 'browser') {
        RemoteFilePanel({ browser: this.state.remoteFiles, controller: this.controller,
          available: Math.min(500, Math.max(100, this.viewHeight - 86)), showTransfers: () => this.menu = 'files' })
      } else {
        this.MenuContent()
      }
      if (this.menu !== 'browser' && this.menu !== 'files') {
        Button(tr("断开连接"), { type: ButtonType.Normal }).fontSize(14).fontColor(Color.White).width('100%').height(34).borderRadius(8).backgroundColor(this.theme.dangerFill)
          .onClick(() => { this.release(); this.state.modal = 'disconnect'; this.menu = ''; this.keyboard = false; })
      }
    }.padding(12).width(this.menuWidth()).backgroundColor(this.theme.surface).borderRadius(18)
      .border({ width: 0.5, color: this.theme.line }).shadow({ radius: 24, color: '#33000000', offsetY: 6 })
      .onAreaChange((_old: Area, next: Area) => this.menuHeight = Number(next.height))
      .position({ x: this.menuX(), y: clamp(this.orbY(), 8, Math.max(8, this.viewHeight - this.menuHeight - 8)) })
  }
  @Builder
  FileAction(title: string, icon: string, color: string, action: () => void) {
    Button({ type: ButtonType.Normal }) {
      Row({ space: 6 }) {
        MobileIcon({ name: icon, color: color, iconExtent: 20 })
        Text(title).fontColor(color).fontWeight(600).maxFontSize(14).minFontSize(10).maxLines(2)
      }.justifyContent(FlexAlign.Center).width('100%')
    }.layoutWeight(1).height(50).padding(4).borderRadius(12).backgroundColor('#1B' + color.slice(1)).onClick(action)
  }
  @Builder
  MenuContent() {
    Scroll() {
        Column({ space: 8 }) {
          if (this.menu === 'controls') {
            GridRow({ columns: this.columns(), gutter: 7 }) {
              ForEach(this.controlIds(), (index: number) => {
                GridCol() {
                  Column({ space: 4 }) {
                    Stack() {
                      MobileIcon({ name: this.icons()[index], iconExtent: menuIconSize })
                      if (index === pinPointerId) {
                        MobileIcon({ name: 'cursor_shackle', iconExtent: menuIconSize })
                          .rotate({ x: 0, y: 1, z: 0, centerX: menuIconSize * 18.5 / 24,
                            angle: this.pointerPinned() ? 0 : 180 })
                          .animation({ duration: 200, curve: Curve.EaseInOut })
                      }
                    }
                    Text(this.labels()[index]).fontSize(10).minFontSize(8).maxFontSize(10).fontColor(this.theme.ink).maxLines(2).textAlign(TextAlign.Center)
                  }
                    .height(52).width('100%').justifyContent(FlexAlign.Center)
                    .backgroundColor(this.controlSelected(index) ? this.theme.selectedControl : this.theme.toolbarButton).borderRadius(10)
                    .enabled(index !== 9 || this.state.ready && this.state.privacyCanToggle)
                    .opacity(index === 9 && (!this.state.ready || !this.state.privacyCanToggle) ? 0.45 : 1)
                    .accessibilitySelected(this.controlSelected(index) || index === 9 && this.state.privacyEnabled)
                    .accessibilityText(index === 9 ? `${this.labels()[index]}，${this.state.privacyStatus}` : this.labels()[index]).accessibilityLevel('yes').onClick(() => this.action(index))
                }
              }, (index: number) => index.toString())
            }
            if (this.state.privacyFeedback) { Text(this.state.privacyFeedback).fontSize(11).fontColor(this.theme.secondary).width('100%') }
            TransferPanel({ transfers: this.state.transfers, controller: this.controller, openList: () => this.menu = 'files' })
          } else if (this.menu === 'mapping') {
            KeyboardMappingPanel({ controller: this.controller, close: () => this.menu = 'controls' })
          } else if (this.menu === 'files') {
            if (this.state.ready && !this.state.viewOnly) {
              Row({ space: 10 }) {
                this.FileAction(tr("发送文件"), 'upload', this.theme.blue, () => this.controller?.chooseFile())
                this.FileAction(tr("远端文件"), 'display', this.theme.dark ? '#65DDCD' : '#087D78', () => {
                  this.controller?.browseFiles({ path: this.state.remoteFiles.path });
                  this.menu = 'browser';
                })
              }.width('100%')
            }
            TransferPanel({ transfers: this.state.transfers, controller: this.controller, details: true, canSend: this.state.ready && !this.state.viewOnly })
          } else if (this.menu === 'video') {
            Column({ space: 4 }) {
              Text(tr("被控端分辨率")).fontSize(12).width('100%')
              Button(`${this.state.resolutionCurrent} ▾`, { type: ButtonType.Normal })
                .fontSize(13).fontColor(this.theme.ink).backgroundColor(this.theme.toolbarButton).borderRadius(7)
                .width('100%').height(34).enabled(this.state.resolutionEnabled)
                .bindMenu(this.ResolutionMenu(this.state.resolutionModes, this.state.selectedDisplay, this.state.resolutionKey))
              if (this.state.resolutionModes.length > 0) {
                Row({ space: 8 }) {
                  Text(tr("跟随本机屏幕")).fontSize(13).fontColor(this.theme.ink).layoutWeight(1)
                  Toggle({ type: ToggleType.Switch, isOn: this.state.resolutionFollowing })
                    .selectedColor(this.theme.switchFill).enabled(this.state.resolutionEnabled)
                    .accessibilityText(tr("跟随本机屏幕"))
                    .onChange((enabled: boolean) => {
                      if (enabled !== this.state.resolutionFollowing) {
                        this.controller?.updateResolution(this.state.selectedDisplay, this.state.resolutionKey, enabled);
                      }
                    })
                }.width('100%').padding({ left: 12 }).constraintSize({ minHeight: 40 })
              }
            }.width('100%')
            if (this.state.adjustingResolution && !this.state.viewOnly) {
              this.ResolutionProgress()
            }
            if (this.state.scaleOptions.length > 1) {
              Row({ space: 8 }) {
                Text('DPI').fontSize(12).fontColor(this.theme.secondary)
                Slider({ value: this.scaleIndex(), min: 0, max: this.state.scaleOptions.length - 1, step: 1 })
                  .layoutWeight(1).enabled(this.state.scaleEnabled).selectedColor(this.theme.blue)
                  .accessibilityText(`DPI ${this.state.scaleOptions[this.scaleIndex()]}%`)
                  .onChange((value: number, mode: SliderChangeMode) => this.changeScale(value, mode))
                Text(`${this.state.scaleOptions[this.scaleIndex()]}%`).fontSize(12).width(40).textAlign(TextAlign.End)
              }.width('100%')
            }
            if (!this.state.adjustingResolution && this.state.resolutionFeedback) {
              Text(this.state.resolutionFeedback).fontSize(12).fontColor(this.theme.secondary).width('100%')
            }
            if (this.state.videoFailed) {
              Button(this.state.videoFeedback, { type: ButtonType.Normal }).fontSize(12).fontColor(this.theme.blue)
                .backgroundColor(Color.Transparent).onClick(() => this.controller?.retryVideo())
            } else if (this.state.videoFeedback) {
              Text(this.state.videoFeedback).fontSize(12).fontColor(this.theme.secondary).width('100%')
            }
            Text(tr("画面质量")).fontSize(12).width('100%')
            MobileSegment({ labels: [tr("低"), tr("中"), tr("高")], selection: this.state.showVideoSelection ? this.state.videoQuality : -1,
              available: this.state.videoSupported, changed: (i: number) => this.controller?.updateVideo(0, i) })
            Text(tr("画面采集帧率")).fontSize(12).width('100%')
            MobileSegment({ labels: this.state.highFrameRate ? ['30 fps', '60 fps', '120 fps', '144 fps'] : ['30 fps', '60 fps'],
              selection: this.state.showVideoSelection ? videoFrameRates.indexOf(this.state.videoRate) : -1,
              available: this.state.videoSupported, changed: (i: number) => this.controller?.updateVideo(1, videoFrameRates[i]) })
            Text(tr("画面偏好")).fontSize(12).width('100%')
            MobileSegment({ labels: [tr("帧率优先"), tr("画质优先"), tr("平衡")], selection: this.state.showVideoSelection ? this.state.videoSelectedPreference : -1,
              available: this.state.videoSupported, changed: (i: number) => this.controller?.updateVideo(2, i) })
          } else {
            Row({ space: 4 }) {
              Text('').width(48)
              Text(tr("接收")).fontSize(11).fontColor(this.theme.secondary).layoutWeight(1).textAlign(TextAlign.End)
              Text(tr("发送")).fontSize(11).fontColor(this.theme.secondary).layoutWeight(1).textAlign(TextAlign.End)
              Text(tr("丢包率")).fontSize(11).minFontSize(8).maxFontSize(11).maxLines(2).fontColor(this.theme.secondary).width(46).textAlign(TextAlign.End)
            }.padding({ left: 4, right: 4 }).height(24).width('100%')
            Column() {
              this.NetworkRow(tr("视频"), this.controller?.network.current(this.state.networkTime)?.video)
              this.NetworkRow(tr("音频"), this.controller?.network.current(this.state.networkTime)?.audio)
              this.NetworkRow(tr("数据"), this.controller?.network.current(this.state.networkTime)?.data)
              this.NetworkRow(tr("合计"), this.controller?.network.current(this.state.networkTime)?.total)
            }.width('100%')
            Divider().strokeWidth(0.5).color(this.theme.line).margin({ top: 2, bottom: 2 })
            this.NetworkDetail(tr("帧率"), `${this.controller?.network.fps(this.state.networkTime) ?? '—'} FPS`)
            this.NetworkDetail(tr("分辨率"), this.state.hasFrame ? `${this.state.width} × ${this.state.height}` : '—')
            this.NetworkDetail(tr("画面延时"), NetworkStatistics.delay(this.controller?.network.latency(this.state.networkTime) ?? -1))
            this.NetworkDetail(tr("连接延时（RTT）"), NetworkStatistics.delay(this.state.networkTime - (this.controller?.network.rttTime ?? 0) < 3000 ? this.controller?.network.rtt ?? -1 : -1))
            if (this.controller?.network.current(this.state.networkTime)?.mode === 0
              && this.controller?.network.report?.localEndpoint && this.controller?.network.report?.remoteEndpoint) {
              Row({ space: 4 }) {
                Text(tr("连接方式")).fontSize(12).fontColor(this.theme.secondary).layoutWeight(1)
                Text(tr("P2P 直连")).fontSize(12).fontColor(this.theme.blue)
                MobileIcon({ name: 'chevron', iconExtent: 13, color: this.theme.blue })
                  .rotate({ angle: this.endpointsExpanded ? 90 : 0 })
              }.width('100%').constraintSize({ minHeight: 28 })
                .onClick(() => { this.endpointsExpanded = !this.endpointsExpanded; })
                .onDisAppear(() => { this.endpointsExpanded = false; })
              if (this.endpointsExpanded) {
                this.NetworkCodec(tr("本端地址"), this.controller?.network.report?.localEndpoint || '—')
                this.NetworkCodec(tr("对端地址"), this.controller?.network.report?.remoteEndpoint || '—')
              }
            } else {
              this.NetworkDetail(tr("连接方式"), this.controller?.network.mode(this.state.networkTime) ?? '—')
            }
            this.NetworkDetail(tr("媒体加密"), this.controller?.network.current(this.state.networkTime) === undefined ? '—' : this.controller?.network.report?.srtp ? tr("SRTP 已启用") : tr("未启用"), this.controller?.network.current(this.state.networkTime)?.srtp === true)
            this.NetworkCodec(tr("控制端"), 'HarmonyOS / ' + (this.state.version || '—'))
            this.NetworkCodec(tr("被控端"), this.controller?.hostSystem || '—')
            this.NetworkCodec(tr("采集方式"), this.controller?.network.captureMethod || '—')
            this.NetworkCodec(tr("被控端编码器"), this.controller?.network.remoteEncoder || '—')
            this.NetworkCodec(tr("控制端解码器"), this.controller?.network.report?.decoder || '—')
          }
        }.width('100%')
    }.constraintSize({ maxHeight: Math.max(48, this.viewHeight - (this.menu === 'files' ? 86 : 132)) })
      .width('100%').scrollBar(BarState.Off)
  }
  @Builder
  Keyboard() {
    Column({ space: 3 }) {
      Row({ space: 2 }) {
        if (this.state.supportsTextInput) {
          Button(tr(this.systemKeyboard ? '电脑键盘' : '系统键盘'), { type: ButtonType.Normal })
            .height(44).fontSize(13).fontColor(this.theme.ink).backgroundColor(Color.Transparent)
            .onClick(() => this.selectKeyboard(!this.systemKeyboard))
        }
        if (this.shortcutPanel) {
          Text(tr('快捷键')).layoutWeight(1).fontSize(14).textAlign(TextAlign.Center)
        } else {
          Scroll() {
            Row({ space: 4 }) {
              ForEach(this.pinnedShortcuts, (item: RemoteShortcut) => {
                Button(item.title(), { type: ButtonType.Normal }).height(44).constraintSize({ minWidth: 44 }).fontSize(13)
                  .padding({ left: 10, right: 10 }).fontColor(this.theme.ink).backgroundColor(Color.Transparent)
                  .accessibilityText(`${item.title()}, ${item.chord()}`).onClick(() => this.sendShortcut(item))
              }, (item: RemoteShortcut) => item.id)
            }
          }.scrollable(ScrollDirection.Horizontal).scrollBar(BarState.Off).layoutWeight(1)
        }
        Button('•••', { type: ButtonType.Normal }).width(44).height(44).padding(0).fontColor(this.theme.ink).backgroundColor(Color.Transparent)
          .accessibilityText(tr('更多快捷键')).onClick(() => { this.toggleShortcuts(); })
        MobileIconButton({ icon: 'close', label: tr('收起键盘'), iconExtent: 44, iconSize: 20, buttonFill: this.theme.keyboard, action: () => { this.keyboard = false; this.modifiers = []; } })
      }.width('100%').height(44)
      if (this.shortcutPanel) {
        Column() {
          RemoteShortcutPanel({ store: this.shortcutStore, platform: RemoteShortcuts.platform(this.state.platform), revision: this.shortcutRevision,
            send: (item: RemoteShortcut) => this.sendShortcut(item), manage: () => this.manageShortcuts(), changed: () => this.refreshShortcuts() })
        }.width('100%').height(Math.min(230, Math.max(100, this.viewHeight - 88)))
      } else if (!this.systemKeyboard) {
      Row() {
        ForEach([false, true], (symbols: boolean) => {
          Button(tr(symbols ? '符号功能' : '字母数字'), { type: ButtonType.Normal })
            .height(32).layoutWeight(1).fontSize(13).fontColor(this.theme.ink)
            .backgroundColor(this.symbolPage === symbols ? (this.theme.dark ? this.theme.control : Color.White) : Color.Transparent)
            .onClick(() => { this.symbolPage = symbols; this.shift = false; this.modifiers = []; })
        })
      }
      Scroll() {
      Column({ space: 3 }) {
      ForEach(this.keyboardRows(), (row: KeyRow) => {
        Row({ space: 3 }) {
          ForEach(row.keys, (key: string) => {
            Text(this.keyboardTitle(key)).fontSize(key.length > 2 ? 11 : 14).minFontSize(8).maxFontSize(key.length > 2 ? 11 : 14).maxLines(1)
              .height(31).layoutWeight(key === 'space' ? 3 : 1).textAlign(TextAlign.Center).borderRadius(5).fontColor(this.theme.ink)
              .shadow({ radius: 0.5, color: '#33000000', offsetY: 1 })
              .backgroundColor(this.keyBackground(key))
              .accessibilityText(this.keyboardTitle(key)).accessibilityLevel('yes')
              .onTouch((event: TouchEvent) => this.deleteTouch(key, event))
              .onClick((event: ClickEvent) => {
                // Touchscreen delete is sent on down. Other activations use a single click.
                if (!this.deleteCode(key) || event.source !== SourceType.TouchScreen) this.keyboardKey(key);
              })
          }, (key: string) => key)
        }.width('100%')
      })
      }.width('100%')
      }.width('100%').constraintSize({ maxHeight: Math.max(31, this.viewHeight - 90) }).scrollBar(BarState.Off)
      }
    }.padding(5).width(this.keyboardWidth()).backgroundColor(this.theme.keyboard).borderRadius(12)
      .shadow({ radius: 20, color: '#33000000', offsetY: 5 })
      .position(this.keyboardPosition())
      .onAreaChange((_old: Area, next: Area) => {
        this.keyboardHeight = Number(next.height);
        this.viewport.setKeyboardBounds({ x: Number(next.position.x), y: Number(next.position.y),
          width: Number(next.width), height: this.keyboardHeight, bottomAligned: true });
        this.applyViewport();
      })
      .onDisAppear(() => { this.viewport.setKeyboardBounds(); this.applyViewport(); })
  }
  private mouseFill(color: string, pressed: boolean = false): string {
    // Only the grip raises the opacity of the entire panel.
    const alpha = this.gripHeld || pressed ? '#D9' : '#8C';
    return alpha + (pressed ? this.theme.primary : color).substring(1);
  }
  @Builder
  MouseBar() {
    Column() {
      if (!this.pointerPinned()) {
        Stack() {
          Row() {}.width(28).height(3).borderRadius(2).backgroundColor(this.theme.mouseInk)
        }.width('100%').height(20).accessibilityText(tr('拖动虚拟鼠标'))
          .onTouch((event: TouchEvent) => {
            if (event.type === TouchType.Down) this.gripHeld = true;
            if (event.type === TouchType.Up || event.type === TouchType.Cancel) this.gripHeld = false;
          })
          .onDisAppear(() => { this.gripHeld = false; })
          .gesture(PanGesture().onActionStart((event: GestureEvent) => {
            this.handleOffset = { x: 0, y: 0 };
            this.dragMouseBar(event);
          }).onActionUpdate((event: GestureEvent) => this.dragMouseBar(event))
            .onActionEnd((event: GestureEvent) => this.dragMouseBar(event)))
      }
      Row() {
        ForEach([0, 1, 2], (button: number) => {
          Stack() {
            if (button === 1) {
              Stack() {
                Stack() {
                  ForEach([-1, 0, 1, 2, 3, 4, 5, 6], (line: number) => {
                    Row() {}.width(12).height(1.5).backgroundColor(this.wheelHeld ? Color.White : this.theme.mouseInk)
                      .position({ x: 0, y: line * 5 + this.wheelPhase })
                  })
                }.width(12).height(24).borderRadius(2).clip(true)
              }.width(18).height(30).borderRadius(6)
                .backgroundColor(this.mouseFill(this.theme.surface, this.wheelHeld))
                .blendMode(BlendMode.SRC)
            } else {
              Row() {}.width(42).height(40)
                .borderRadius({ topLeft: button === 0 ? 14 : 6, bottomLeft: button === 0 ? 14 : 6,
                  topRight: button === 2 ? 14 : 6, bottomRight: button === 2 ? 14 : 6 })
                .backgroundColor(this.mouseFill(this.theme.mouseButton, button === 0 ? this.leftHeld : this.rightHeld))
                .blendMode(BlendMode.SRC)
            }
          }.width(44).height(44)
            .accessibilityText(button === 0 ? tr("鼠标左键，按住拖动") : button === 1 ?
              tr("鼠标滚轮") + ' ' + tr("轻点可单击中键，上下滑动可滚动，长按后可拖动") : tr("鼠标右键，按住拖动"))
            .accessibilityLevel('yes').accessibilityRole(AccessibilityRoleType.BUTTON)
            .onAccessibilityActionIntercept((action: AccessibilityAction) => {
              if (action !== AccessibilityAction.ACCESSIBILITY_CLICK) return AccessibilityActionInterceptResult.ACTION_CONTINUE;
              if (button === 1) {
                if (!this.wheelHeld) {
                  this.mouse.middleButton(true);
                  this.mouse.middleButton(false);
                }
              } else {
                this.mouse.aimVirtualPointer();
                this.mouse.click(button === 2);
              }
              return AccessibilityActionInterceptResult.ACTION_INTERCEPT;
            })
            .onTouch((event: TouchEvent) => this.barTouch(event, button))
        })
      }.height(48).direction(Direction.Ltr)
    }.width(mouseBarWidth).height(this.mouseBarHeight()).borderRadius(18)
      .backgroundColor(this.pointerPinned() ? Color.Transparent : this.mouseFill(this.theme.surface))
      // Isolate SRC to replace the panel fill under each key without touching the video.
      .blendMode(BlendMode.SRC_OVER, BlendApplyType.OFFSCREEN)
      .border({ width: 0.5, color: this.pointerPinned() ? Color.Transparent : this.mouseFill(this.theme.mouseBorder) })
      .position(this.mouseBarPosition)
      .onAreaChange((_old: Area, area: Area) => {
        this.mouseBarGlobal = { x: Number(area.globalPosition.x), y: Number(area.globalPosition.y) };
      })
      .onDisAppear(() => { this.release(); this.mouseBarGlobal = undefined; })
    if (!this.physicalCursor && this.state.cursorShape !== 1) {
      this.Cursor(true)
    }
  }
  @Builder
  Cursor(virtualMouse: boolean) {
    if (this.cursorPixels && this.state.cursorBitmap) {
      Image(this.cursorPixels).objectFit(ImageFit.Fill)
        .interpolation(ImageInterpolation.High)
        .width(this.state.cursorBitmap.width * this.cursorPixelSize)
        .height(this.state.cursorBitmap.height * this.cursorPixelSize)
        .position({ x: (virtualMouse ? this.mouseTip.x : this.cursorX) - this.state.cursorBitmap.hotX * this.cursorPixelSize,
                    y: (virtualMouse ? this.mouseTip.y : this.cursorY) - this.state.cursorBitmap.hotY * this.cursorPixelSize })
        .draggable(false).hitTestBehavior(HitTestMode.None).accessibilityLevel('no')
    } else {
      Image($rawfile(`cursors/${this.state.cursorShape}.svg`)).syncLoad(true)
        .width(cursorGlyphSize).height(cursorGlyphSize)
        .position({ x: (virtualMouse ? this.mouseTip.x : this.cursorX) - cursorGlyphSize / 2,
                    y: (virtualMouse ? this.mouseTip.y : this.cursorY) - cursorGlyphSize / 2 })
        .draggable(false).hitTestBehavior(HitTestMode.None).accessibilityLevel('no')
    }
  }
  @Styles
  sessionStatusBackground() {
    .backgroundColor('#B0202024').borderRadius(14)
  }
  @Builder
  ResolutionProgress() {
    Row({ space: 10 }) {
      LoadingProgress().width(16).height(16).color(this.theme.secondary).accessibilityLevel('no')
      Text(tr("屏幕尺寸自适应调整中")).fontSize(15).fontWeight(FontWeight.Medium).fontColor(this.theme.ink)
        .flexShrink(1)
    }.padding({ left: 18, right: 18, top: 11, bottom: 11 }).constraintSize({ minHeight: 44, maxWidth: '100%' })
      .backgroundColor(this.theme.dark ? '#E62C2C2E' : '#EDF9F9FB').borderRadius(22)
      .border({ width: 0.5, color: this.theme.dark ? '#30FFFFFF' : '#80FFFFFF' })
      .shadow({ radius: 10, color: '#24000000', offsetY: 3 }).hitTestBehavior(HitTestMode.None)
  }
  @Builder
  PrivacyWarning() {
    Row() {
      MobileIcon({ name: 'eye', iconExtent: 20, color: '#FFC56D' })
      Text(this.state.privacyWarning).fontSize(14).fontColor(Color.White).layoutWeight(1)
        .padding({ left: 10, top: 9, bottom: 9 })
      MobileIconButton({ icon: 'close', label: tr("知道了"), iconExtent: 48, iconSize: 16,
        color: '#D4D6DA', buttonFill: '#00000000', action: () => this.controller?.dismissPrivacyWarning() })
    }.width(this.warningWidth()).padding({ left: 14 }).backgroundColor('#F224262B').borderRadius(14)
      .border({ width: 1, color: '#46494F' })
      .onAreaChange((_old: Area, area: Area) => { this.warningHeight = Number(area.height); })
      .position(this.warningPosition()).onClick(() => {})
  }
  build() {
    Stack({ alignContent: Alignment.TopStart }) {
      XComponent({ id: 'mobileVideo', type: XComponentType.SURFACE, controller: this.surface })
        .width(this.videoWidth).height(this.videoHeight).position({ x: this.videoLeft, y: this.videoTop })
        .scale({ x: this.zoom, y: this.zoom }).onLoad(() => this.controller?.surface(this.surface.getXComponentSurfaceId(), this.surface))
        .onDestroy(() => this.controller?.surface('0'))
      if (!this.state.hasFrame && (!this.state.adjustingResolution || this.state.viewOnly)) {
        Column({ space: 12 }) {
          LoadingProgress().width(32).height(32).color(Color.White)
          Text(tr("等待远端画面…")).fontSize(14).fontColor(Color.White)
        }.padding(20).constraintSize({ minWidth: 200 }).sessionStatusBackground()
          .position({ x: (this.viewWidth - 200) / 2, y: (this.viewHeight - 104) / 2 }).hitTestBehavior(HitTestMode.None)
      }
      Text('').width('100%').height('100%').id('remoteKeyboardSurface').focusOnTouch(true)
        .focusable(!this.shortcutManager).enabled(!this.shortcutManager).defaultFocus(true)
        .onTouch((e: TouchEvent) => { if (!this.gameActive) this.touch(e); }).onMouse((e: MouseEvent) => { if (!this.gameActive) this.physicalMouse(e); })
        .onHover((inside: boolean) => { if (!inside) this.hideSystemPointer(false); })
        .onHoverMove((event: HoverEvent) => {
          if (this.gameActive || this.state.viewOnly || !this.state.ready || !this.state.hasFrame || this.state.modal ||
              this.penId >= 0 || event.x === undefined || event.y === undefined || !this.viewport.contains(event.x, event.y)) {
            this.hideSystemPointer(false); return;
          }
          this.movePhysicalPointer(event.x, event.y, event.sourceTool !== SourceTool.Pen);
        })
        .onAxisEvent((event: AxisEvent) => {
          this.touches.forgetTap();
          if (this.gameActive || !this.viewport.contains(event.x, event.y)) return;
          this.mouse.move(this.viewport.x(event.x), this.viewport.y(event.y));
          this.mouse.scroll(-event.getVerticalAxisValue());
          this.mouse.scroll(event.getHorizontalAxisValue(), true);
        })
        .onFocus(() => { this.surfaceFocused = true; this.updateKeyboardFocus(); if (this.keyboard && this.systemKeyboard && !this.shortcutPanel) this.layoutKeyboard.show(); })
        .onKeyPreIme((e: KeyEvent) => this.layoutKeyboard.preIme(e, this.state.prefersImeKeys,
          !this.state.keyboardProfile && this.swapMacCtrlCmd(), this.gameActive ? [] : this.state.mappedKeys,
          this.gameActive ? [] : this.state.mappedShortcuts))
        .onKeyEvent((e: KeyEvent) => {
          if (e.keyCode === KeyCode.KEYCODE_BACK || this.shortcutManager || this.menu || this.state.modal || this.state.viewOnly) return false;
          if (e.type !== KeyType.Down && e.type !== KeyType.Up) return false;
          if (this.layoutKeyboard.unconsumed(e)) return true;
          const code = !this.state.keyboardProfile && this.swapMacCtrlCmd() ? MobileKeyboardInput.swapCtrlCmd(e.keyCode) : e.keyCode;
          this.controller?.physicalKey(code, e.type === KeyType.Down); return true;
        })
        .onBlur(() => { this.surfaceFocused = false; this.updateKeyboardFocus(); this.hideSystemPointer(false); this.controller?.release(); })
        .accessibilityText(tr("单指轻点左击，滑动移动光标，长按后拖动。双指轻点右击，滑动滚动，捏合缩放。放大后三指平移画面。"))
      if (this.gameActive) {
        if (!this.menu && !this.state.modal && this.state.hasFrame) {
          MobileGamePad({ controller: this.controller, viewWidth: this.viewWidth, viewHeight: this.viewHeight,
            editing: $editingGameControls,
            resetRevision: this.gameReset, nativeTouch: this.nativeTouch, supportsNativeTouch: this.state.supportsNativeTouch,
            onGameTap: (x: number, y: number) => this.sendGameTap(x,y),
            onNativeTouch: (type: TouchType, changes: TouchObject[]) => this.forwardNativeTouch(type, changes) })
        }
      }
      if (this.state.viewOnly && this.state.hasFrame && this.state.cursorShape !== 1 &&
          this.state.hostCursor?.displayId === this.state.selectedDisplay) {
        Stack({ alignContent: Alignment.TopStart }) {
          this.Cursor(false)
        }.width(this.videoWidth * this.zoom).height(this.videoHeight * this.zoom)
          .position({ x: this.videoLeft - this.videoWidth * (this.zoom - 1) / 2,
                      y: this.videoTop - this.videoHeight * (this.zoom - 1) / 2 })
          .clip(true).hitTestBehavior(HitTestMode.None)
      } else if (!this.state.viewOnly && this.state.hasFrame && this.state.cursorShape !== 1 && (!this.gameActive || !this.state.supportsRelativeMouse) &&
        (this.physicalCursor || (!this.showMouseBar() && (this.gameActive || !this.nativeTouch)))) {
        this.Cursor(false)
      }
      if (this.state.ready && this.state.privacyWarning) { this.PrivacyWarning() }
      else if (this.state.ready && this.state.adjustingResolution && !this.state.viewOnly && !this.menu && !this.state.modal) {
        Row() {
          this.ResolutionProgress()
        }.width('100%').padding({ left: 16, right: 16 }).justifyContent(FlexAlign.Center).position({ left: 0, top: 12 })
          .hitTestBehavior(HitTestMode.None)
      }
      if (this.showViewOnlyNotice) {
        Row() {
          Text(tr("当前处于仅观看模式")).fontSize(20).fontColor(Color.White).textAlign(TextAlign.Center)
            .padding({ left: 20, right: 20, top: 12, bottom: 12 }).sessionStatusBackground()
        }.width('100%').padding({ left: 16, right: 16 }).justifyContent(FlexAlign.Center).position({ left: 0, top: 64 })
          .hitTestBehavior(HitTestMode.None)
      }
      if (this.menu) { Column() {}.width('100%').height('100%').onClick(() => this.menu = '') }
      if (this.keyboard) { this.Keyboard() }
      if (!this.menu && !this.editingGameControls && this.showMouseBar()) { this.MouseBar() }
      if (this.menu) { this.Menu() }
      Stack() {
        Stack() {
          Image($r('app.media.mobile_brand')).width(46).height(46).objectFit(ImageFit.Cover).borderRadius(23).draggable(false)
        }.width(orbSize).height(orbSize).backgroundColor(this.theme.orb).borderRadius(orbSize / 2)
          .shadow({ radius: 14, color: '#33000000', offsetY: 4 })
          .translate({ x: this.orbIdle ? (this.state.orbDockedLeft ? -orbSize / 2 : orbSize / 2) : 0 })
          .opacity(this.orbIdle ? 0.5 : 1)
      }.width(orbSize).height(orbSize).hitTestBehavior(HitTestMode.Block)
        .position({ x: this.orbX(), y: this.orbY() })
        .accessibilityText(tr("远程控制菜单，拖动可移动")).accessibilityLevel('yes')
        .onHover((hovered: boolean) => { this.orbHovered = hovered; this.updateOrbIdleTimer(); })
        .onTouch((e: TouchEvent) => this.orbTouch(e))
      if (this.shortcutManager) {
        RemoteShortcutManager({ store: this.shortcutStore, platform: RemoteShortcuts.platform(this.state.platform), editing: $editingShortcut,
          changed: () => this.refreshShortcuts(), close: () => { this.shortcutManager = false; this.refreshShortcuts(); } })
      }
    }.width('100%').height('100%').backgroundColor(Color.Black).clip(true)
      .onVisibleAreaChange([0], (visible: boolean) => {
        this.orbViewVisible = visible;
        if (!visible) { this.orbHovered = false; this.finishOrbTouch(); }
        else this.updateOrbIdleTimer();
      })
      .onAreaChange((_old: Area, next: Area) => {
        this.viewGlobal = { x: Number(next.globalPosition.x), y: Number(next.globalPosition.y) };
        this.release(); this.viewWidth = Number(next.width); this.viewHeight = Number(next.height); this.fit();
        this.controller?.updateDisplayViewport(this.getUIContext().vp2px(this.viewWidth), this.getUIContext().vp2px(this.viewHeight));
      })
  }
}

interface FileAppearance { icon: string; color: string; }

@Component
struct FileBadge {
  @StorageProp('mobileTheme') private theme: MobileTheme = new MobileTheme();
  @Prop name: string;
  @Prop directory: boolean = false;
  extent: number = 40;

  private appearance(): FileAppearance {
    if (this.directory) return { icon: 'folder', color: this.theme.dark ? '#FFC663' : '#BE7807' };
    const dot = this.name.lastIndexOf('.');
    const ext = dot > 0 ? this.name.slice(dot + 1).toLowerCase() : '';
    switch (ext) {
      case 'pdf':
        return { icon: 'document', color: this.theme.dark ? '#FF9891' : '#DB453B' };
      case 'doc': case 'docx': case 'txt': case 'md': case 'rtf': case 'odt':
        return { icon: 'document', color: this.theme.blue };
      case 'xls': case 'xlsx': case 'csv': case 'ods':
        return { icon: 'sheet', color: this.theme.dark ? '#78DDA6' : '#16844D' };
      case 'zip': case 'rar': case '7z': case 'tar': case 'gz':
        return { icon: 'archive', color: this.theme.dark ? '#FFBA76' : '#CE6B17' };
      case 'jpg': case 'jpeg': case 'png': case 'gif': case 'webp': case 'heic': case 'svg':
        return { icon: 'photo', color: this.theme.dark ? '#65DDCD' : '#087D78' };
      case 'mp4': case 'mov': case 'mkv': case 'avi': case 'webm':
        return { icon: 'film', color: this.theme.dark ? '#BEA3FF' : '#8050DB' };
      case 'mp3': case 'wav': case 'aac': case 'm4a': case 'flac':
        return { icon: 'audiofile', color: this.theme.dark ? '#FFA5CD' : '#C44482' };
      default: return { icon: 'document', color: this.theme.secondary };
    }
  }

  build() {
    Stack() {
      MobileIcon({ name: this.appearance().icon, color: this.appearance().color, iconExtent: 21 })
    }.width(this.extent).height(this.extent).borderRadius(10).backgroundColor('#1B' + this.appearance().color.slice(1))
  }
}

@Component
struct RemoteFilePanel {
  @StorageProp('mobileTheme') private theme: MobileTheme = new MobileTheme();
  @ObjectLink @Watch('changed') browser: RemoteFiles;
  @Prop available: number;
  controller?: MobileController;
  showTransfers: () => void = () => {};
  private scroller: Scroller = new Scroller();

  private changed(): void {
    if (this.browser.state === 'queued') this.showTransfers();
  }

  private open(path: string, folder?: string): void {
    this.controller?.browseFiles({ path: path, folder: folder });
    this.scroller.scrollEdge(Edge.Top);
  }

  private formatSize(bytes: number): string {
    const units = ['B', 'KB', 'MB', 'GB', 'TB'];
    let index = 0;
    while (bytes >= 1024 && index < units.length - 1) { bytes /= 1024; index++; }
    return bytes.toFixed(index === 0 ? 0 : 1) + ' ' + units[index];
  }

  private selectedSize(): string {
    const names = new Set<string>(this.browser.selected);
    let bytes = 0;
    for (const entry of this.browser.entries) {
      if (names.has(entry.name)) bytes += entry.size;
    }
    return this.formatSize(bytes);
  }

  @Builder
  Navigation(icon: string, label: string, path: string) {
    Button({ type: ButtonType.Normal }) {
      Row({ space: 4 }) {
        MobileIcon({ name: icon, iconExtent: 17, color: this.theme.blue })
        Text(label).fontColor(this.theme.blue).fontWeight(600).minFontSize(10).maxFontSize(12).maxLines(2)
          .textAlign(TextAlign.Center)
      }.width('100%').justifyContent(FlexAlign.Center)
    }.padding(2).height(40).layoutWeight(1).backgroundColor(Color.Transparent).onClick(() => this.open(path))
  }

  build() {
    Column({ space: 5 }) {
      if (this.browser.state === 'unsupported') {
        Text(tr("远端不支持文件浏览，请从电脑发送文件。")).fontSize(13).fontColor(this.theme.secondary)
      } else {
        Row({ space: 8 }) {
          MobileIcon({ name: 'display', iconExtent: 17, color: this.theme.secondary })
          Text(this.browser.path === '@roots' ? tr("磁盘") : this.browser.path).fontSize(13).fontColor(this.theme.ink)
            .maxLines(1).textOverflow({ overflow: TextOverflow.Ellipsis }).ellipsisMode(EllipsisMode.CENTER).layoutWeight(1)
        }.width('100%').height(36).padding({ left: 10, right: 10 }).borderRadius(10).backgroundColor(this.theme.input)
        Row() {
          this.Navigation('home', tr("主目录"), '')
          this.Navigation('drive', tr("磁盘"), '@roots')
          this.Navigation('up', tr("上级目录"), this.browser.parent)
          MobileIconButton({ icon: 'refresh', label: tr("刷新"), iconExtent: 40, iconSize: 18,
            action: () => this.open(this.browser.path) })
        }.width('100%')
        Divider().color(this.theme.line).strokeWidth(0.5)
        if (this.browser.state === 'error') {
          Text(tr("加载失败，点击重试")).fontColor(this.theme.blue).fontSize(13)
            .onClick(() => this.controller?.browseFiles(this.browser.last))
        } else if (this.browser.state === 'failed') {
          Text(tr("下载失败，请重试")).fontColor(this.theme.red).fontSize(13)
        } else if (this.browser.state === 'loading') {
          Text(tr("加载中…")).fontColor(this.theme.secondary).fontSize(13)
        } else if (this.browser.entries.length === 0) {
          Text(tr("空文件夹")).fontColor(this.theme.secondary).fontSize(13)
        }
        List({ scroller: this.scroller }) {
          Repeat<RemoteEntry>(this.browser.entries)
            .each((row: RepeatItem<RemoteEntry>) => {
              ListItem() {
                Row({ space: 8 }) {
                  FileBadge({ name: row.item.name, directory: row.item.directory, extent: 34 })
                  Text(row.item.name).fontSize(14).fontColor(this.theme.ink).layoutWeight(1).maxLines(1)
                    .textOverflow({ overflow: TextOverflow.Ellipsis }).ellipsisMode(EllipsisMode.CENTER)
                  if (row.item.directory) {
                    MobileIcon({ name: 'chevron', iconExtent: 14, color: this.theme.secondary })
                  } else {
                    Text(this.formatSize(row.item.size)).fontSize(12).fontColor(this.theme.secondary)
                    if (this.browser.selected.includes(row.item.name)) {
                      Stack() {
                        MobileIcon({ name: 'check', iconExtent: 16, color: '#FFFFFF' })
                      }.width(20).height(20).borderRadius(10).backgroundColor(this.theme.primary)
                    } else {
                      Row() {}.width(20).height(20).border({ width: 1.5, color: this.theme.mutedIcon, radius: 10 })
                    }
                  }
                }.width('100%').padding({ left: 7, right: 9 }).constraintSize({ minHeight: 50 }).borderRadius(12)
                  .backgroundColor(this.browser.selected.includes(row.item.name) ? this.theme.selectedDisplay : Color.Transparent)
                  .accessibilitySelected(this.browser.selected.includes(row.item.name))
                  .onClick(() => {
                    if (row.item.directory) this.open(this.browser.path, row.item.name);
                    else this.browser.toggle(row.item.name);
                  })
              }
            }).virtualScroll()
        }.layoutWeight(1).width('100%')
        if (this.browser.selected.length > 0) {
          Row({ space: 8 }) {
            Column({ space: 2 }) {
              Text(tr("已选 {0} 项", [String(this.browser.selected.length)])).fontSize(14).fontWeight(600).fontColor(this.theme.ink)
              Text(this.selectedSize()).fontSize(12).fontColor(this.theme.secondary)
            }.layoutWeight(1).alignItems(HorizontalAlign.Start)
            Button({ type: ButtonType.Normal }) {
              Row({ space: 6 }) {
                MobileIcon({ name: 'download', iconExtent: 20, color: '#FFFFFF' })
                Text(this.browser.pending ? tr("加载中…") : tr("下载")).fontColor(Color.White)
                  .minFontSize(10).maxFontSize(14).fontWeight(600).maxLines(2)
              }.justifyContent(FlexAlign.Center).width('100%')
            }.height(44).padding(4).borderRadius(12).layoutWeight(1).backgroundColor(this.theme.primary)
              .onClick(() => this.controller?.browseFiles({ path: this.browser.path, names: this.browser.selected }))
          }.width('100%').padding({ top: 4 })
        }
      }
    }.width('100%').height(this.browser.state === 'unsupported' ? 'auto' : this.available)
      .enabled(!this.browser.pending)
      .onDisAppear(() => this.controller?.browseFiles({ path: '', close: true }))
  }
}

@Component
struct TransferPanel {
  @StorageProp('mobileTheme') private theme: MobileTheme = new MobileTheme();
  @ObjectLink transfers: MobileTransfers;
  @Prop canSend: boolean = false;
  controller?: MobileController;
  details: boolean = false;
  openList: () => void = () => {};

  build() {
    if (this.details) {
      Column() {
        if (this.transfers.items.length === 0) {
          Column({ space: 10 }) {
            MobileIcon({ name: 'history', color: this.theme.mutedIcon, iconExtent: 36 })
            Text(tr("暂无传输记录")).fontSize(14).fontColor(this.theme.secondary)
          }.width('100%').height(160).justifyContent(FlexAlign.Center)
        } else {
          Row({ space: 7 }) {
            Text(tr("传输记录")).fontSize(14).fontWeight(600).fontColor(this.theme.ink)
            Text(String(this.transfers.items.length)).fontSize(12).fontColor(this.theme.secondary).fontWeight(600)
              .padding({ left: 7, right: 7 }).height(20).borderRadius(10).backgroundColor(this.theme.input)
          }.width('100%').height(36)
        }
        ForEach(this.transfers.items, (item: TransferItem) => {
          TransferRow({ item: item, controller: this.controller, canSend: this.canSend })
          Divider().color(this.theme.line).strokeWidth(0.5).margin({ left: 48 })
        }, (item: TransferItem) => String(item.number))
      }.width('100%')
    } else if (this.transfers.items.length > 0) {
      Column({ space: 5 }) {
        Row({ space: 6 }) {
          Text(`${tr("文件传输")} (${this.transfers.items.length})`).fontColor(this.theme.blue).fontSize(13).fontWeight(600)
          Text(this.transfers.counts()).fontSize(11).fontColor(this.transfers.failed ? this.theme.red : this.theme.secondary)
            .layoutWeight(1).textAlign(TextAlign.End)
          Text('›').fontSize(18).fontColor(this.theme.blue)
        }.width('100%').constraintSize({ minHeight: 32 }).onClick(this.openList)
        if (this.transfers.lastSend) {
          TransferRow({ item: this.transfers.lastSend, compact: true })
        }
        if (this.transfers.lastReceive) {
          TransferRow({ item: this.transfers.lastReceive, compact: true })
        }
        if (this.transfers.items.length === 1 && this.transfers.lastReceive) {
          TransferSaveButton({ item: this.transfers.lastReceive, controller: this.controller, compact: true })
        }
      }.width('100%')
    }
  }
}

@Component
struct TransferRow {
  @StorageProp('mobileTheme') private theme: MobileTheme = new MobileTheme();
  @ObjectLink item: TransferItem;
  @Prop canSend: boolean = false;
  controller?: MobileController;
  compact: boolean = false;

  private colorForState(): string {
    if (this.item.state === TransferState.Failed || this.item.state === TransferState.SaveFailed) return this.theme.red;
    if (this.item.state === TransferState.Completed || this.item.state === TransferState.Saved) return this.theme.green;
    if (this.item.state === TransferState.Transferring) return this.theme.blue;
    return this.theme.secondary;
  }

  build() {
    if (this.compact) {
      Text(`${this.item.caption()} · ${this.item.name}`).fontSize(11).fontColor(this.colorForState()).width('100%')
        .maxLines(1).textOverflow({ overflow: TextOverflow.Ellipsis })
    } else {
      Row({ space: 8 }) {
        FileBadge({ name: this.item.name })
        Column({ space: 4 }) {
          Text(this.item.name).fontSize(14).fontWeight(600).fontColor(this.theme.ink).width('100%')
            .maxLines(1).textOverflow({ overflow: TextOverflow.Ellipsis }).ellipsisMode(EllipsisMode.CENTER)
          Text() {
            Span(this.item.prefix()).fontColor(this.theme.secondary)
            Span(this.item.status()).fontColor(this.colorForState())
          }.fontSize(12).width('100%')
          if (this.item.state === TransferState.Transferring) {
            Progress({ value: this.item.percent, total: 100, type: ProgressType.Linear }).width('100%').color(this.theme.blue)
          }
        }.layoutWeight(1)
        if (this.canSend && this.item.sending && this.item.state === TransferState.Failed) {
          Button(tr("重试"), { type: ButtonType.Normal }).fontSize(13).fontColor(this.theme.red)
            .backgroundColor('#1B' + this.theme.red.slice(1)).borderRadius(10).height(36)
            .onClick(() => this.controller?.retryFile(this.item))
        } else if (this.item.canSave()) {
          TransferSaveButton({ item: this.item, controller: this.controller })
        }
      }.width('100%').constraintSize({ minHeight: 68 })
    }
  }
}

@Component
struct TransferSaveButton {
  @StorageProp('mobileTheme') private theme: MobileTheme = new MobileTheme();
  @ObjectLink item: TransferItem;
  controller?: MobileController;
  compact: boolean = false;

  build() {
    if (this.item.canSave()) {
      Button(this.compact ? tr("保存收到的文件") : tr("保存"), { type: ButtonType.Normal }).fontSize(13)
        .fontColor(this.theme.blue).backgroundColor(this.theme.selectedDisplay).borderRadius(10).height(36)
        .onClick(() => this.controller?.saveFile(this.item))
    }
  }
}
