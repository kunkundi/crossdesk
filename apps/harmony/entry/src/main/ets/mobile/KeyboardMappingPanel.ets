import bridge from 'libcrossdesk.so';
import { MobileController } from './MobileController';
import { MobileTheme } from './MobileTheme';
import { tr } from './Localization';

interface Replacement {
  source: number;
  target: number;
  enabled: boolean;
}

class MappingDraft {
  profile: string = '';
  sources: string[] = [];
  targets: string[] = [];
  selected: number[] = [];
  fromKeys: string[] = [];
  toKeys: string[] = [];
  rules: Replacement[] = [];
  canAdd: boolean = false;
  preset: number = 0;
}

interface EditRequest {
  op: string; row: number; index: number; profile: string; mac: boolean; swap: boolean;
  left: string; right: string;
}

@Component
export struct KeyboardMappingPanel {
  controller?: MobileController;
  close: () => void = () => {};
  @StorageProp('mobileTheme') private theme: MobileTheme = new MobileTheme();
  @State private draft: MappingDraft = new MappingDraft();
  @State private error: string = '';
  @State private device: boolean = false;
  @State private reset: boolean = false;
  @State private mac: boolean = false;

  aboutToAppear(): void {
    const c = this.controller;
    if (!c) return;
    this.device = c.store.has(c.mappingKey(true));
    this.mac = c.state.platform === 'macos';
    this.load(false);
  }

  private load(restore: boolean): void {
    const c = this.controller;
    if (!c) return;
    const platform = c.store.text(c.mappingKey(false));
    const profile = restore ? (this.device ? platform : '@plain') : c.store.text(c.mappingKey(true), platform);
    this.edit('load', -1, -1, profile);
    this.reset = restore && this.device;
  }

  private edit(op: string, index: number, row: number = -1, profile: string = this.draft.profile): void {
    if (op === 'preset' && index === 3) {
      this.draft.preset = index;
      return;
    }
    const request: EditRequest = { op: op, row: row, index: index, profile: profile, mac: this.mac,
      left: tr('左 {0}'), right: tr('右 {0}'),
      swap: this.mac && (this.controller?.state.swapMacCtrlCmd ?? false) };
    const next = JSON.parse(bridge.mobileKeyboardMapping(JSON.stringify(request))) as MappingDraft;
    if (!next.selected) {
      this.error = tr('保存失败，请重试');
      return;
    }
    this.draft = next;
    this.error = '';
    this.reset = false;
  }

  private save(): void {
    const c = this.controller;
    if (!c || this.error || !this.draft.selected.length) return;
    const key = c.mappingKey(this.device);
    try {
      if (this.reset) c.store.remove(key);
      else c.store.put(key, this.draft.profile);
      c.loadKeyboardMapping();
      this.close();
    } catch {
      this.error = tr('保存失败，请重试');
    }
  }

  @Builder
  Choice(values: string[], selected: number, changed: (n: number) => void) {
    Select(values.map((label: string): SelectOption => ({ value: label })))
      .value(values[selected] ?? '—').selected(selected).font({ size: 12 }).layoutWeight(1)
      .onSelect((n: number) => changed(n))
  }

  @Builder
  Modifier(row: number) {
    Row({ space: 8 }) {
      Text(this.draft.sources[row]).fontColor(this.theme.ink).fontSize(14).layoutWeight(1)
      Text('→').fontColor(this.theme.ink)
      this.Choice(this.draft.selected[row] === 3 ? this.draft.targets.concat([tr('自定义')]) : this.draft.targets,
        this.draft.selected[row], (index: number) => this.edit('key', index, row))
    }.width('100%')
  }

  private available(source: number): string[] {
    return this.draft.fromKeys.filter((label: string, i: number) =>
      i === source || !this.draft.rules.some((rule: Replacement) => rule.source === i));
  }

  @Builder
  Rule(row: number, rule: Replacement, options: string[]) {
    Column({ space: 4 }) {
      Row({ space: 4 }) {
        this.Choice(options, options.indexOf(this.draft.fromKeys[rule.source]),
          (n: number) => this.edit('source', this.draft.fromKeys.indexOf(options[n]), row))
        Text('→').fontColor(this.theme.ink)
        this.Choice(this.draft.toKeys, rule.target, (n: number) => this.edit('target', n, row))
      }.width('100%')
      Row({ space: 8 }) {
        Toggle({ type: ToggleType.Switch, isOn: rule.enabled })
          .accessibilityText(this.draft.fromKeys[rule.source] + ' → ' + this.draft.toKeys[rule.target])
          .onChange((on: boolean) => { if (on !== rule.enabled) this.edit('toggle', 0, row); })
        Blank()
        Button(tr('删除')).fontSize(12).backgroundColor(Color.Transparent).fontColor(this.theme.red)
          .onClick(() => this.edit('remove', 0, row))
      }.width('100%')
    }.width('100%')
  }

  build() {
    Column({ space: 10 }) {
      if (this.draft.selected.length === 3) {
        if (this.mac) {
          Row({ space: 8 }) {
            Text(tr('映射方案')).fontColor(this.theme.ink).fontSize(14)
            this.Choice([tr('原始按键'), tr('快捷键习惯'), tr('物理位置'), tr('自定义')],
              this.draft.preset, (index: number) => this.edit('preset', index))
          }.width('100%')
        }
        this.Modifier(0)
        this.Modifier(1)
        this.Modifier(2)
        Button('＋ ' + tr('添加替代规则')).fontSize(13).width('100%').enabled(this.draft.canAdd)
          .onClick(() => this.edit('add', 0))
        ForEach(this.draft.rules, (rule: Replacement, row: number) => {
          this.Rule(row, rule, this.available(rule.source))
        }, (rule: Replacement, row: number) => row + ':' + this.draft.profile)
      }
      if (this.error) { Text(this.error).fontSize(13).fontColor(Color.Red) }
      Text(this.device && !this.reset ? tr('仅此设备') : tr('部分快捷键可能只在本机生效，远端不会响应。'))
        .fontColor(this.theme.ink).fontSize(12)
      Row({ space: 6 }) {
        Button(tr('恢复默认')).fontSize(12).onClick(() => this.load(true))
        Blank()
        Button(tr('取消')).fontSize(12).onClick(() => this.close())
        Button(tr('保存')).fontSize(12).enabled(!this.error).onClick(() => this.save())
      }.width('100%')
    }.width('100%')
  }
}
