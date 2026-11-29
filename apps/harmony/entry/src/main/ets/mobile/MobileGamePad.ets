import bridge from 'libcrossdesk.so';
import { util } from '@kit.ArkTS';
import { MobileController } from './MobileController';
import { tr } from './Localization';

const stickId: number = 1;
const lookId: number = 2;
const arrows: string[] = ['↑','←','↓','→'];
interface BindingKey { key: number; label: string; }
interface PadControl { id: number; key: number; x: number; y: number; size: number; radius: number; }
interface PadLayout {
  keys: BindingKey[]; saved: string; active: number; names: string[]; dirs: number[]; controls: PadControl[]; canAdd: boolean; canCopy: boolean;
  minSize: number; maxSize: number;
}
interface LayoutRequest {
  saved: string; op: string; id: number; key: number; name: string; x: number; y: number;
  w: number; h: number; first: number; second: number; size: number;
}

@Component
export struct MobileGamePad {
  controller?: MobileController;
  @Prop @Watch('resize') viewWidth: number = 0;
  @Prop @Watch('resize') viewHeight: number = 0;
  @Prop @Watch('release') resetRevision: number = 0;
  @State private layout: PadLayout = { keys: [], saved: '', active: 0, names: [], dirs: [], controls: [], canAdd: false, canCopy: false, minSize: 0, maxSize: 0 };
  @State private editing: boolean = false;
  @State private panel: string = '';
  @State private draft: string = '';
  @State private draftSize: number = 100;
  @State private pressed: number = 0;
  @State private stickX: number = 0;
  @State private stickY: number = 0;
  @State private dragId: number = 0;
  @State private dragX: number = 0;
  @State private dragY: number = 0;
  private owners: Map<number,number> = new Map<number,number>();
  private lastX: number[] = [];
  private lastY: number[] = [];
  private editFinger: number = -1;
  private startX: number = 0;
  private startY: number = 0;
  private moved: boolean = false;
  private target: number = 0;

  aboutToAppear(): void { this.apply(); }
  aboutToDisappear(): void { this.release(); }
  private release(): void {
    this.owners.clear(); this.pressed = 0; this.stickX = this.stickY = 0;
    this.editFinger = -1; this.dragId = 0;
    this.controller?.gameInput(0,0,0,0);
  }
  private resize(): void { this.release(); this.apply(); }
  private apply(op: string = '', id: number = 0, key: number = 0, name: string = '', x: number = 0, y: number = 0, size: number = 0): void {
    if (!this.controller || this.viewWidth <= 0 || this.viewHeight <= 0) return;
    const store = this.controller.store;
    const saved = store.text('gameLayoutsV1', '');
    const q: LayoutRequest = { saved: saved, op: op, id: id, key: key, name: name, x: x, y: y, size: size,
      w: this.viewWidth, h: this.viewHeight, first: store.number('gameAction0',32), second: store.number('gameAction1',82) };
    const result = bridge.mobileGameLayout(JSON.stringify(q));
    if (result.length === 0) return;
    const next = JSON.parse(result) as PadLayout;
    if (saved !== next.saved) store.put('gameLayoutsV1',next.saved);
    this.layout = next;
  }
  private visibleX(c: PadControl): number { return this.dragId === c.id ? this.dragX : c.x; }
  private visibleY(c: PadControl): number { return this.dragId === c.id ? this.dragY : c.y; }
  private hit(x: number, y: number): PadControl | undefined {
    return this.layout.controls.find((c: PadControl) => Math.hypot(x-c.x,y-c.y) <= c.radius);
  }
  private stick(x: number, y: number): void {
    const c = this.layout.controls[0], dirs = this.layout.dirs;
    const travel = 46 * c.size / 100;
    const dx = (x-c.x)/travel, dy = (y-c.y)/travel, length = Math.max(1,Math.hypot(dx,dy));
    this.stickX = dx/length; this.stickY = dy/length;
    this.controller?.gameInput(stickId,this.stickX,this.stickY,dirs[0] | (dirs[1]<<8) | (dirs[2]<<16) | (dirs[3]<<24));
  }
  private camera(): number {
    if (this.pressed & (1 << lookId)) return lookId;
    for (const key of [-1,-2]) {
      const c = this.layout.controls.find((item: PadControl) => item.key === key && (this.pressed & (1 << item.id)) !== 0);
      if (c) return c.id;
    }
    return 0;
  }
  private editorTouch(type: TouchType, p: TouchObject): void {
    if (type === TouchType.Down && this.editFinger < 0) {
      const c = this.hit(p.x,p.y);
      if (!c) return;
      this.editFinger = p.id; this.startX = p.x; this.startY = p.y; this.moved = false;
      this.dragX = c.x; this.dragY = c.y; this.dragId = c.id;
    } else if (p.id === this.editFinger) {
      const c = this.layout.controls.find((item: PadControl) => item.id === this.dragId);
      if (!c) return;
      this.moved = this.moved || Math.hypot(p.x-this.startX,p.y-this.startY)>5;
      if (this.moved) { this.dragX = c.x+p.x-this.startX; this.dragY = c.y+p.y-this.startY; }
      if (type === TouchType.Up) {
        this.editFinger = -1; this.dragId = 0;
        if (this.moved) this.apply('move',c.id,0,'',this.dragX,this.dragY);
        else {
          this.target = c.id; this.draftSize = c.size;
          this.panel = c.id === stickId ? 'directions' : 'bind';
        }
      }
    }
  }
  private touch(event: TouchEvent): void {
    if (event.type === TouchType.Cancel) { this.release(); return; }
    if (this.panel) return;
    for (const p of event.changedTouches) {
      if (this.editing) { this.editorTouch(event.type,p); continue; }
      if (event.type === TouchType.Down) {
        const c = this.hit(p.x,p.y), id = c?.id ?? lookId;
        if ((this.pressed & (1 << id)) || this.owners.has(p.id)) continue;
        this.owners.set(p.id,id); this.pressed |= 1 << id;
        this.lastX[id] = p.x; this.lastY[id] = p.y;
        if (id === stickId) this.stick(p.x,p.y);
        else if (c) this.controller?.gameInput(id,1,0,c.key);
      } else {
        const id = this.owners.get(p.id);
        if (id === undefined) continue;
        if (event.type === TouchType.Up) {
          this.owners.delete(p.id); this.pressed &= ~(1 << id);
          if (id === stickId) this.stickX = this.stickY = 0;
          if (id !== lookId) this.controller?.gameInput(id,0,0,0);
        } else if (event.type === TouchType.Move) {
          if (id === stickId) this.stick(p.x,p.y);
          const dx = p.x-this.lastX[id], dy = p.y-this.lastY[id];
          if (id === this.camera() && (dx || dy)) this.controller?.gameInput(lookId,2*dx,2*dy,0);
          this.lastX[id] = p.x; this.lastY[id] = p.y;
        }
      }
    }
  }
  private keyName(k: number): string {
    if (k < 0) return k === -1 ? 'LMB' : k === -2 ? 'RMB' : 'MMB';
    return this.layout.keys.find((opt: BindingKey) => opt.key === k)?.label ?? '';
  }
  private keyCodes(): number[] {
    const codes = this.layout.keys.map((opt: BindingKey) => opt.key);
    return this.panel === 'direction' ? codes : [-1,-2,-3].concat(codes);
  }
  private currentName(): string { return this.layout.names[this.layout.active] ?? ''; }
  private naming(copy: boolean): void { this.draft = copy ? '' : this.currentName(); this.panel = copy ? 'copy' : 'rename'; }
  private validName(): boolean {
    const name = this.draft.trim();
    return !!name && new util.TextEncoder().encodeInto(name).length <= 64 &&
      (!this.layout.names.includes(name) || (this.panel === 'rename' && name === this.currentName()));
  }
  private profileMenu(): MenuElement[] {
    const rows = this.layout.names.map((name: string,i: number): MenuElement => ({
      value: (i === this.layout.active ? '✓  ' : '')+name, action: () => this.apply('select',i)
    }));
    if (this.layout.canCopy) rows.push({ value: tr('复制布局'), action: () => this.naming(true) });
    rows.push({ value: tr('重命名'), action: () => this.naming(false) });
    if (this.layout.names.length > 1) rows.push({ value: tr('删除'), action: () => { this.panel = 'deleteProfile'; } });
    return rows;
  }
  @Builder
  private EditorPanel() {
    Column() {}.width('100%').height('100%').backgroundColor('#77000000').onClick(() => { this.panel = ''; })
    Column({ space: 6 }) {
      if (this.panel === 'directions' || this.panel === 'bind') {
        Button(tr('调整大小') + ' · ' + this.draftSize + '%').height(36).onClick(() => { this.panel = 'resize'; })
      }
      if (this.panel === 'copy' || this.panel === 'rename') {
        Text(tr(this.panel === 'copy' ? '复制布局' : '重命名')).fontWeight(FontWeight.Bold)
        TextInput({ text: this.draft, placeholder: tr('名称') }).onChange((s: string) => { this.draft = s; })
        Button(tr('保存')).enabled(this.validName()).onClick(() => {
          this.apply(this.panel,0,0,this.draft.trim()); this.panel = '';
        })
      } else if (this.panel === 'resize') {
        Text(tr('调整大小') + ' · ' + this.draftSize + '%').fontWeight(FontWeight.Bold)
        Slider({ value: this.draftSize, min: this.layout.minSize, max: this.layout.maxSize, step: 1 })
          .accessibilityText(tr('调整大小')).onChange((size: number) => { this.draftSize = Math.round(size); })
        Button(tr('保存')).onClick(() => {
          this.apply('resize', this.target, 0, '', 0, 0, this.draftSize); this.panel = '';
        })
      } else if (this.panel === 'deleteProfile') {
        Text(tr('删除')+' · '+this.currentName()+'?')
        Button(tr('删除')).onClick(() => { this.apply('deleteProfile'); this.panel = ''; })
      } else if (this.panel === 'directions') {
        ForEach(arrows,(arrow: string,i: number) => {
          Button(arrow+'   '+this.keyName(this.layout.dirs[i])).height(36).onClick(() => { this.target=i; this.panel='direction'; })
        })
      } else {
        if (this.panel === 'bind') {
          Button(tr('删除')).height(36).onClick(() => { this.apply('remove',this.target); this.panel=''; })
        }
        Scroll() {
          Flex({wrap:FlexWrap.Wrap}) {
            ForEach(this.keyCodes(),(k: number) => {
              Button(this.keyName(k)).height(36).margin(2).onClick(() => {
                this.apply(this.panel,this.target,k); this.panel='';
              })
            })
          }.width('100%')
        }.layoutWeight(1).width('100%')
      }
      Button(tr('取消')).height(36).onClick(() => { this.panel = ''; })
    }.width(Math.min(380,this.viewWidth-16)).height(Math.min(330,this.viewHeight-16))
      .justifyContent(FlexAlign.Center).padding(12).borderRadius(14).backgroundColor('#F1F3F5')
      .position({x:Math.max(8,(this.viewWidth-380)/2),y:Math.max(8,(this.viewHeight-330)/2)})
  }
  build() {
    Stack({ alignContent: Alignment.TopStart }) {
      ForEach(this.layout.controls,(c: PadControl) => {
        if (c.id === stickId) {
          Stack() {
            Circle().width(34*c.size/100).height(34*c.size/100).fill('#BBFFFFFF')
              .translate({x:32*this.stickX*c.size/100,y:32*this.stickY*c.size/100})
          }.width(2*c.radius).height(2*c.radius).borderRadius(c.radius).backgroundColor('#88404448')
            .border({width:1,color:this.editing ? '#77CFFF' : '#BBFFFFFF'})
            .position({x:this.visibleX(c)-c.radius,y:this.visibleY(c)-c.radius})
        } else {
          Text(this.keyName(c.key)).width(2*c.radius).height(2*c.radius).textAlign(TextAlign.Center).maxLines(1)
            .minFontSize(9*c.size/100).maxFontSize(13*c.size/100)
            .fontColor(Color.White).borderRadius(c.radius).border({width:1,color:this.editing ? '#77CFFF' : '#BBFFFFFF'})
            .backgroundColor((this.pressed & (1 << c.id)) ? '#BE335D79' : '#88404448')
            .position({x:this.visibleX(c)-c.radius,y:this.visibleY(c)-c.radius})
        }
      },(c: PadControl) => JSON.stringify(c))
      Column() {}.width('100%').height('100%').onTouch((event: TouchEvent) => this.touch(event))
      Row({ space: 4 }) {
        Button(this.editing ? '✓' : '⚙').width(44).height(44).padding(0)
          .accessibilityText(tr(this.editing ? '完成' : '游戏按键')).backgroundColor('#BB404448')
          .onClick(() => { this.release(); this.editing=!this.editing; })
        if (this.editing) {
          Button(this.currentName()+' ▾').constraintSize({maxWidth:150}).height(44).bindMenu(this.profileMenu())
          Button('+').width(44).height(44).padding(0).accessibilityText(tr('添加按键')).enabled(this.layout.canAdd)
            .onClick(() => { this.target=0; this.panel='add'; })
        }
      }.position({x:12,y:12})
      if (this.editing && !this.panel) {
        Text(tr('拖动移动，轻点编辑')).fontColor(Color.White).fontSize(12).backgroundColor('#AA30343A')
          .position({x:12,y:60}).hitTestBehavior(HitTestMode.None)
      }
      if (this.panel) { this.EditorPanel() }
    }.width('100%').height('100%')
  }
}
