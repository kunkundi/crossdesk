import { MobileController } from './MobileController';
import { tr } from './Localization';
import { RemoteShortcuts } from './RemoteShortcuts';

enum GameControl { Reset, Stick, Look, Fire, Aim, Primary, Secondary }
const keyCodes: number[] = RemoteShortcuts.keys().concat([16, 17, 18]);
function keyName(code: number): string {
  return RemoteShortcuts.keyName(code, 'windows') || RemoteShortcuts.modifierName(code, 'windows');
}

@Component
export struct MobileGamePad {
  controller?: MobileController;
  @Prop viewWidth: number = 0;
  @Prop viewHeight: number = 0;
  @Prop @Watch('release') resetRevision: number = 0;
  @State private primary: number = 32;
  @State private secondary: number = 82;
  @State private editing: boolean = false;
  @State private pressed: number = 0;
  @State private stickX: number = 0;
  @State private stickY: number = 0;
  private owners: number[] = [-1,-1,-1,-1,-1,-1,-1];
  private lastX: number[] = [];
  private lastY: number[] = [];

  aboutToAppear(): void {
    this.primary = this.saved(0); this.secondary = this.saved(1);
  }
  aboutToDisappear(): void { this.release(); }
  private saved(slot: number): number {
    const fallback = slot === 0 ? 32 : 82;
    const value = this.controller?.store.number('gameAction' + slot, fallback) ?? fallback;
    return keyCodes.includes(value) ? value : fallback;
  }
  private release(): void {
    this.owners.fill(-1); this.pressed = 0; this.stickX = this.stickY = 0;
    this.controller?.gameInput(GameControl.Reset,0,0,0);
  }
  private menu(slot: number): MenuElement[] {
    return keyCodes.map((code: number): MenuElement => ({
      value: keyName(code), action: () => {
        if (slot === 0) this.primary = code; else this.secondary = code;
        this.controller?.store.put('gameAction' + slot, code);
      }
    }));
  }
  private cx(c: number): number {
    if (c === GameControl.Stick) return 72;
    return this.viewWidth - (c === GameControl.Aim || c === GameControl.Primary ? 100 : 42);
  }
  private cy(c: number): number {
    if (c === GameControl.Stick) return this.viewHeight - 72;
    return this.viewHeight - (c === GameControl.Primary || c === GameControl.Secondary ? 100 : 42);
  }
  private hit(x: number, y: number): number {
    for (const c of [GameControl.Stick, GameControl.Fire, GameControl.Aim, GameControl.Primary, GameControl.Secondary]) {
      if (Math.hypot(x-this.cx(c), y-this.cy(c)) <= (c === GameControl.Stick ? 56 : 26)) return c;
    }
    return GameControl.Look;
  }
  private stick(x: number, y: number): void {
    const dx = (x-this.cx(GameControl.Stick))/46, dy = (y-this.cy(GameControl.Stick))/46;
    const length = Math.max(1, Math.hypot(dx,dy));
    this.stickX = dx/length; this.stickY = dy/length;
    this.controller?.gameInput(GameControl.Stick,this.stickX,this.stickY,0);
  }
  private touch(event: TouchEvent): void {
    if (event.type === TouchType.Cancel) { this.release(); return; }
    if (this.editing) return;
    for (const p of event.changedTouches) {
      if (event.type === TouchType.Down) {
        const c = this.hit(p.x,p.y);
        if (this.owners[c] !== -1 || this.owners.includes(p.id)) continue;
        this.owners[c] = p.id; this.pressed |= 1 << c;
        this.lastX[c] = p.x; this.lastY[c] = p.y;
        if (c === GameControl.Stick) this.stick(p.x,p.y);
        else if (c !== GameControl.Look) {
          const binding = c === GameControl.Primary ? this.primary : c === GameControl.Secondary ? this.secondary : 0;
          this.controller?.gameInput(c, 1, 0, binding);
        }
      } else {
        const c = this.owners.indexOf(p.id);
        if (c < 1) continue;
        if (event.type === TouchType.Up) {
          this.owners[c] = -1; this.pressed &= ~(1 << c);
          if (c === GameControl.Stick) this.stickX = this.stickY = 0;
          if (c !== GameControl.Look) this.controller?.gameInput(c,0,0,0);
        } else if (event.type === TouchType.Move) {
          if (c === GameControl.Stick) this.stick(p.x,p.y);
          const camera = this.owners[GameControl.Look] >= 0 ? GameControl.Look :
            this.owners[GameControl.Fire] >= 0 ? GameControl.Fire : GameControl.Aim;
          const dx = p.x - this.lastX[c], dy = p.y - this.lastY[c];
          if (c === camera && (dx !== 0 || dy !== 0)) {
            this.controller?.gameInput(GameControl.Look, 2 * dx, 2 * dy, 0);
          }
          this.lastX[c] = p.x; this.lastY[c] = p.y;
        }
      }
    }
  }
  build() {
    Stack({ alignContent: Alignment.TopStart }) {
      Stack() {
        Circle().width(34).height(34).fill('#BBFFFFFF').translate({ x: 32*this.stickX, y: 32*this.stickY })
      }.width(112).height(112).borderRadius(56).backgroundColor('#88404448')
        .border({ width: 1, color: '#BBFFFFFF' })
        .position({ x: this.cx(GameControl.Stick)-56, y: this.cy(GameControl.Stick)-56 })
      ForEach([GameControl.Fire,GameControl.Aim,GameControl.Primary,GameControl.Secondary], (c: number) => {
        Text(c === GameControl.Fire ? 'LMB' : c === GameControl.Aim ? 'RMB' : keyName(c === GameControl.Primary ? this.primary : this.secondary))
          .width(52).height(52).textAlign(TextAlign.Center).maxLines(1).minFontSize(9).maxFontSize(13).fontColor(Color.White)
          .borderRadius(26).border({ width: 1, color: '#BBFFFFFF' })
          .backgroundColor((this.pressed & (1 << c)) ? '#BE335D79' : '#88404448')
          .position({ x: this.cx(c)-26, y: this.cy(c)-26 })
      })
      Column() {}.width('100%').height('100%').onTouch((event: TouchEvent) => this.touch(event))
      Row({ space: 6 }) {
        Button(this.editing ? tr('完成') : '⚙').width(this.editing ? 72 : 44).height(44).padding(0)
          .accessibilityText(tr('游戏按键')).backgroundColor('#BB404448')
          .onClick(() => { this.release(); this.editing = !this.editing; })
        if (this.editing) {
          Button('① ' + keyName(this.primary)).height(44).bindMenu(this.menu(0))
          Button('② ' + keyName(this.secondary)).height(44).bindMenu(this.menu(1))
        }
      }.position({ x: 12, y: 12 })
    }.width('100%').height('100%')
  }
}
