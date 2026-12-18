import bridge from 'libcrossdesk.so';
import { util } from '@kit.ArkTS';
import { MobileController } from './MobileController';
import { tr } from './Localization';

const stickId: number = 1;
const lookId: number = 2;
const tapSlop: number = 6;
const arrows: string[] = ['↑','←','↓','→'];
interface BindingKey { key: number; label: string; }
interface PadControl { id: number; key: number; x: number; y: number; size: number; radius: number; }
interface PadContact { id: number; key: number; x: number; y: number; }
interface PadLayout {
  keys: BindingKey[]; saved: string; active: number; names: string[]; dirs: number[]; controls: PadControl[]; canCopy: boolean;
  minSize: number; maxSize: number;
}
interface LayoutRequest {
  saved: string; blankName: string; op: string; id: number; key: number; name: string; x: number; y: number;
  w: number; h: number; first: number; second: number; size: number;
}

@Component
export struct MobileGamePad {
  controller?: MobileController;
  @Prop @Watch('resize') viewWidth: number = 0;
  @Prop @Watch('resize') viewHeight: number = 0;
  @Prop @Watch('release') resetRevision: number = 0;
  @Prop nativeTouch: boolean = false;
  @Prop supportsNativeTouch: boolean = false;
  onGameTap: (x: number, y: number) => void = () => {};
  onNativeTouch: (type: TouchType, points: TouchObject[]) => void = () => {};
  @State private layout: PadLayout = { keys: [], saved: '', active: 0, names: [], dirs: [], controls: [], canCopy: false, minSize: 0, maxSize: 0 };
  @Link editing: boolean;
  @State private panel: string = '';
  @State private draft: string = '';
  @State private draftSize: number = 100;
  @State private toolsAtBottom: boolean = false;
  @State private pressed: Set<number> = new Set<number>();
  @State private stickX: number = 0;
  @State private stickY: number = 0;
  @State private selectedId: number = 0;
  @State private pinchSize: number = 0;
  @State private dragId: number = 0;
  @State private dragX: number = 0;
  @State private dragY: number = 0;
  private owners: Map<number, PadContact> = new Map<number, PadContact>();
  private keyLabels: Map<number, string> = new Map<number, string>();
  private lookTapBegan: number = -1;
  private editFinger: number = -1;
  private editPoints: Map<number, TouchObject> = new Map<number, TouchObject>();
  private pinchFinger: number = -1;
  private pinchSpan: number = 0;
  private tapToEdit: boolean = false;
  private startX: number = 0;
  private startY: number = 0;
  @State private moved: boolean = false;
  private target: number = 0;

  aboutToAppear(): void { this.apply(); }
  aboutToDisappear(): void { this.release(); }
  private release(): void {
    if (this.nativeTouch) this.onNativeTouch(TouchType.Cancel, []);
    this.owners.clear(); this.pressed.clear(); this.stickX = this.stickY = 0;
    this.lookTapBegan = -1;
    this.clearGesture();
    if (!this.editing) this.controller?.gameInput(0,0,0,0);
  }
  private resize(): void { this.release(); this.apply(); }
  private apply(op: string = '', id: number = 0, key: number = 0, name: string = '', x: number = 0, y: number = 0, size: number = 0): void {
    if (!this.controller || this.viewWidth <= 0 || this.viewHeight <= 0) return;
    const store = this.controller.store;
    const saved = store.text('gameLayoutsV1', '');
    const q: LayoutRequest = { saved: saved, blankName: tr('空白布局'), op: op, id: id, key: key, name: name, x: x, y: y, size: size,
      w: this.viewWidth, h: this.viewHeight, first: store.number('gameAction0',32), second: store.number('gameAction1',82) };
    const result = bridge.mobileGameLayout(JSON.stringify(q));
    if (result.length === 0) return;
    const next = JSON.parse(result) as PadLayout;
    if (saved !== next.saved) store.put('gameLayoutsV1',next.saved);
    if (this.keyLabels.size === 0) {
      for (const option of next.keys) this.keyLabels.set(option.key, option.label);
    }
    if (['select', 'copy', 'remove', 'deleteProfile'].includes(op)) {
      this.clearGesture(); this.selectedId = 0;
    }
    if (op === 'addStick') this.selectedId = stickId;
    if (op === 'add' && next.controls.length > 0) this.selectedId = next.controls[next.controls.length - 1].id;
    this.layout = next;
  }
  private visibleX(c: PadControl): number { return this.dragId === c.id ? this.dragX : c.x; }
  private visibleY(c: PadControl): number { return this.dragId === c.id ? this.dragY : c.y; }
  private hit(x: number, y: number): PadControl | undefined {
    const controls = this.layout.controls;
    for (let i = controls.length - 1; i >= 0; --i) {
      const c = controls[i], dx = x - c.x, dy = y - c.y;
      if (dx*dx + dy*dy <= c.radius*c.radius) return c;
    }
    return undefined;
  }
  private stick(x: number, y: number): void {
    const c = this.layout.controls[0], dirs = this.layout.dirs;
    if (c?.id !== stickId) return;
    const travel = 46 * c.size / 100;
    const dx = (x-c.x)/travel, dy = (y-c.y)/travel, length = Math.max(1,Math.hypot(dx,dy));
    this.stickX = dx/length; this.stickY = dy/length;
    this.controller?.gameInput(stickId,this.stickX,this.stickY,dirs[0] | (dirs[1]<<8) | (dirs[2]<<16) | (dirs[3]<<24));
  }
  private camera(): number {
    if (this.pressed.has(lookId)) return lookId;
    for (const key of [-1,-2]) {
      let owner = 0;
      this.owners.forEach((contact: PadContact) => {
        if (contact.key === key && (!owner || contact.id < owner)) owner = contact.id;
      });
      if (owner) return owner;
    }
    return 0;
  }
  private clearGesture(): void {
    this.editPoints.clear();
    this.dragId = 0; this.editFinger = -1; this.pinchFinger = -1; this.pinchSize = 0;
  }
  private shownSize(c: PadControl): number {
    return c.id === this.selectedId && this.pinchSize > 0 ? this.pinchSize : c.size;
  }
  private radius(c: PadControl): number { return c.radius * this.shownSize(c) / c.size; }
  private badgeY(c: PadControl): number {
    const y = this.visibleY(c), r = this.radius(c);
    return y-r >= 20 ? y-r-20 : Math.min(this.viewHeight-20, y+r);
  }
  private editorTouch(event: TouchEvent): void {
    const fresh = this.editPoints.size === 0;
    for (const p of event.changedTouches) {
      if (event.type === TouchType.Down || this.editPoints.has(p.id)) this.editPoints.set(p.id, p);
    }
    if (event.type === TouchType.Down && fresh && event.changedTouches.length > 0) {
      const p = event.changedTouches[0], c = this.hit(p.x, p.y);
      this.editFinger = p.id; this.startX = p.x; this.startY = p.y; this.moved = false;
      this.tapToEdit = c !== undefined && c.id === this.selectedId;
      if (c) {
        this.selectedId = this.dragId = c.id; this.dragX = c.x; this.dragY = c.y;
      }
    }
    const first = this.editPoints.get(this.editFinger);
    if (first && event.type === TouchType.Down && this.pinchFinger < 0) {
      const second = event.changedTouches.find((p: TouchObject) => p.id !== first.id);
      if (second) {
        const c = this.layout.controls.find((c: PadControl) => c.id === this.selectedId) ??
          this.hit((first.x + second.x)/2, (first.y + second.y)/2) ?? this.hit(second.x, second.y);
        this.selectedId = c?.id ?? 0; this.dragId = 0;
        this.pinchFinger = second.id; this.pinchSpan = Math.max(1, Math.hypot(first.x-second.x, first.y-second.y));
        this.pinchSize = c?.size ?? 0;
      }
    }
    const up = event.type === TouchType.Up;
    const firstUp = up && event.changedTouches.some((p: TouchObject) => p.id === this.editFinger);
    const secondUp = up && event.changedTouches.some((p: TouchObject) => p.id === this.pinchFinger);
    if (first && this.pinchFinger >= 0) {
      const second = this.editPoints.get(this.pinchFinger);
      const c = this.layout.controls.find((c: PadControl) => c.id === this.selectedId);
      if (second && c) {
        const scaled = c.size * Math.hypot(first.x-second.x, first.y-second.y) / this.pinchSpan;
        this.pinchSize = Math.max(this.layout.minSize, Math.min(this.layout.maxSize, Math.round(scaled)));
        if ((firstUp || secondUp) && this.pinchSize !== c.size) this.apply('resize', c.id, 0, '', 0, 0, this.pinchSize);
      }
    } else if (first && this.dragId > 0) {
      const c = this.layout.controls.find((c: PadControl) => c.id === this.dragId);
      if (c) {
        this.moved = this.moved || Math.hypot(first.x-this.startX, first.y-this.startY) > 5;
        if (this.moved) { this.dragX = c.x+first.x-this.startX; this.dragY = c.y+first.y-this.startY; }
        if (firstUp && this.moved) this.apply('move', c.id, 0, '', this.dragX, this.dragY);
        else if (firstUp && this.tapToEdit) {
          this.target = c.id; this.draftSize = c.size; this.panel = c.id === stickId ? 'directions' : 'bind';
        }
      }
    } else if (firstUp) { this.selectedId = 0; }
    if (firstUp || secondUp) {
      this.editFinger = this.pinchFinger = -1; this.dragId = this.pinchSize = 0;
    }
    if (up) {
      for (const p of event.changedTouches) this.editPoints.delete(p.id);
    }
  }
  private touch(event: TouchEvent): void {
    if (event.type === TouchType.Cancel) { this.release(); return; }
    if (this.panel) return;
    if (this.editing) { this.editorTouch(event); return; }
    const nativePoints: TouchObject[] = [];
    const camera = event.type === TouchType.Move ? this.camera() : 0;
    const direct = event.sourceTool === SourceTool.Finger ||
      (event.source === SourceType.TouchScreen && event.sourceTool === SourceTool.Unknown);
    for (const p of event.changedTouches) {
      if (event.type === TouchType.Down) {
        const c = this.hit(p.x,p.y);
        if (!c && direct && this.nativeTouch) { nativePoints.push(p); continue; }
        const id = c?.id ?? lookId;
        if (this.pressed.has(id) || this.owners.has(p.id)) continue;
        this.owners.set(p.id, { id: id, key: c?.key ?? 0, x: p.x, y: p.y });
        this.pressed.add(id);
        if (id === lookId && direct && this.supportsNativeTouch) this.lookTapBegan = event.timestamp / 1_000_000;
        if (id === stickId) this.stick(p.x,p.y);
        else if (c) this.controller?.gameInput(id,1,0,c.key);
      } else {
        const contact = this.owners.get(p.id);
        if (!contact) {
          if (this.nativeTouch) nativePoints.push(p);
          continue;
        }
        const id = contact.id;
        if (event.type === TouchType.Up) {
          if (id === lookId && this.lookTapBegan >= 0) {
            if (event.timestamp / 1_000_000 - this.lookTapBegan <= 400 &&
                Math.hypot(p.x-contact.x, p.y-contact.y) <= tapSlop) this.onGameTap(contact.x,contact.y);
            this.lookTapBegan = -1;
          }
          this.owners.delete(p.id); this.pressed.delete(id);
          if (id === stickId) this.stickX = this.stickY = 0;
          if (id !== lookId) this.controller?.gameInput(id,0,0,0);
        } else if (event.type === TouchType.Move) {
          if (id === stickId) this.stick(p.x,p.y);
          const dx = p.x-contact.x, dy = p.y-contact.y;
          if (id === lookId && this.lookTapBegan >= 0) {
            if (Math.hypot(dx,dy) <= tapSlop) continue;
            this.lookTapBegan = -1;
          }
          if (id === camera && (dx || dy)) this.controller?.gameInput(lookId,2*dx,2*dy,0);
          contact.x = p.x; contact.y = p.y;
        }
      }
    }
    if (nativePoints.length > 0) this.onNativeTouch(event.type, nativePoints);
  }
  private keyName(k: number): string {
    if (k < 0) return k === -1 ? 'LMB' : k === -2 ? 'RMB' : 'MMB';
    return this.keyLabels.get(k) ?? '';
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
        if (this.panel === 'add' && this.layout.controls[0]?.id !== stickId) {
          Button(tr('方向摇杆')).height(36).onClick(() => { this.apply('addStick'); this.panel = ''; })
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
      Row({ space: 12 }) {
        if (this.panel === 'directions' || this.panel === 'bind') {
          Button(tr('删除')).height(36).onClick(() => { this.apply('remove',this.target); this.panel = ''; })
        }
        Button(tr('取消')).height(36).onClick(() => { this.panel = ''; })
      }
    }.width(Math.min(380,this.viewWidth-16)).height(Math.min(330,this.viewHeight-16))
      .justifyContent(FlexAlign.Center).padding(12).borderRadius(14).backgroundColor('#F1F3F5')
      .position({x:Math.max(8,(this.viewWidth-380)/2),y:Math.max(8,(this.viewHeight-330)/2)})
  }
  build() {
    Stack({ alignContent: Alignment.TopStart }) {
      ForEach(this.layout.controls,(c: PadControl) => {
        if (c.id === stickId) {
          Stack() {
            Row() {}.width(34*this.shownSize(c)/100).height(34*this.shownSize(c)/100)
              .borderRadius(17*this.shownSize(c)/100).backgroundColor('#BBFFFFFF')
              .translate({x:32*this.stickX*this.shownSize(c)/100,y:32*this.stickY*this.shownSize(c)/100})
          }.width(2*this.radius(c)).height(2*this.radius(c)).borderRadius(this.radius(c)).backgroundColor(c.id === this.selectedId ? '#E0202020' : '#88404448')
            .border({width:c.id === this.selectedId ? 3 : 1,color:c.id === this.selectedId ? '#FFD341' : '#BBFFFFFF'})
            .position({x:this.visibleX(c)-this.radius(c),y:this.visibleY(c)-this.radius(c)})
        } else {
          Text(this.keyName(c.key)).width(2*this.radius(c)).height(2*this.radius(c)).textAlign(TextAlign.Center).maxLines(1)
            .minFontSize(9*this.shownSize(c)/100).maxFontSize(13*this.shownSize(c)/100)
            .fontColor(Color.White).borderRadius(this.radius(c)).border({width:c.id === this.selectedId ? 3 : 1,color:c.id === this.selectedId ? '#FFD341' : '#BBFFFFFF'})
            .backgroundColor(c.id === this.selectedId ? '#E0202020' : this.pressed.has(c.id) ? '#BE335D79' : '#88404448')
            .position({x:this.visibleX(c)-this.radius(c),y:this.visibleY(c)-this.radius(c)})
        }
      },(c: PadControl) => JSON.stringify(c))
      ForEach(this.layout.controls.filter((c: PadControl) => c.id === this.selectedId), (c: PadControl) => {
        Text(this.shownSize(c) + '%').width(48).height(20).fontSize(13).fontWeight(FontWeight.Bold)
          .textAlign(TextAlign.Center).fontColor('#FFD341').backgroundColor(Color.Black).borderRadius(6)
          .position({x:Math.max(0, Math.min(this.viewWidth-48, this.visibleX(c)-24)), y:this.badgeY(c)})
          .hitTestBehavior(HitTestMode.None)
      }, (c: PadControl) => JSON.stringify(c))
      Column() {}.width('100%').height('100%').onTouch((event: TouchEvent) => this.touch(event))
      if (this.editing && !(this.dragId > 0 && this.moved) && this.pinchSize === 0) {
        Row({ space: 4 }) {
          Button('✓').width(44).height(44).padding(0)
            .accessibilityText(tr('完成')).backgroundColor('#BB404448')
            .onClick(() => { this.release(); this.selectedId = 0; this.editing = false; })
          Button(this.currentName()+' ▾').constraintSize({maxWidth:Math.max(44,Math.min(150,this.viewWidth-168))}).height(44).bindMenu(this.profileMenu(), { title: tr('布局方案') })
          Button('+').width(44).height(44).padding(0).accessibilityText(tr('添加控件'))
            .onClick(() => { this.target=0; this.panel='add'; })
          Button('⇅').width(44).height(44).padding(0).accessibilityText(tr('上下切换编辑栏'))
            .onClick(() => { this.toolsAtBottom = !this.toolsAtBottom; })
        }.position({x:12,y:this.toolsAtBottom ? Math.max(0,this.viewHeight-56) : 12})
        if (!this.panel) {
          Text(tr(this.layout.controls.length === 0 ? '点 + 添加控件，或点布局名称切换方案' : '轻点选中，双指缩放，再点编辑'))
            .constraintSize({ maxWidth: Math.max(0, this.viewWidth - 24) }).fontColor(Color.White).fontSize(12).backgroundColor('#AA30343A')
            .position({x:12,y:this.toolsAtBottom ? Math.max(0,this.viewHeight-76) : 60}).hitTestBehavior(HitTestMode.None)
        }
      }
      if (this.panel) { this.EditorPanel() }
    }.width('100%').height('100%')
  }
}
