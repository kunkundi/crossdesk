import { tr } from './Localization';
import { LengthMetricsUnit } from '@kit.ArkUI';
import { MobileTheme } from './MobileTheme';

// Vector geometry follows Android MobileUi.Icon; no font-dependent emoji glyphs.
@Component
export struct MobileIcon {
  @StorageProp('mobileTheme') @Watch('draw') private theme: MobileTheme = new MobileTheme();
  @Prop @Watch('draw') name: string = 'info';
  @Prop @Watch('draw') color: string = '';
  iconExtent: number = 22;
  private context: CanvasRenderingContext2D = new CanvasRenderingContext2D(new RenderingContextSettings(true), LengthMetricsUnit.PX);
  private paths(): string[] {
    switch (this.name) {
      case 'folder': return ["M2 19V5h7l3 3h10v11z"];
      case 'home': return ['M2 11L12 3l10 8M5 9v12h5v-7h4v7h5V9'];
      case 'drive': return ['M2 14l3-9h14l3 9M4 13h16q2 0 2 2v3q0 2-2 2H4q-2 0-2-2v-3q0-2 2-2ZM6 16.5h.01'];
      case 'up': return ['M5 11l7-7 7 7M12 4v16'];
      case 'upload': return ['M3 15v5h18v-5M12 3v12M6 9l6-6 6 6'];
      case 'download': return ['M3 15v5h18v-5M12 3v12M6 9l6 6 6-6'];
      case 'document': return ['M5 2h9l6 6v14H5ZM14 2v6h6M9 12h7M9 16h5'];
      case 'archive': return ['M3 7l9-5 9 5v10l-9 5-9-5ZM3 7l9 5 9-5M12 12v10M7.5 4.5l9 5'];
      case 'sheet': return ['M5 3h14q2 0 2 2v14q0 2-2 2H5q-2 0-2-2V5q0-2 2-2ZM3 9h18M3 15h18M10 9v12'];
      case 'film': return ['M5 4h14q3 0 3 3v10q0 3-3 3H5q-3 0-3-3V7q0-3 3-3ZM10 9l5 3-5 3Z'];
      case 'photo': return ['M4 3h16q2 0 2 2v14q0 2-2 2H4q-2 0-2-2V5q0-2 2-2ZM6 9a2 2 0 1 0 4 0a2 2 0 1 0-4 0M3 19l6-6 3 3 5-6 5 5'];
      case 'audiofile': return ['M9 17V6l11-3v11M9 17a3 2.5 0 1 0-6 0a3 2.5 0 1 0 6 0M20 14a3 2.5 0 1 0-6 0a3 2.5 0 1 0 6 0'];
      case 'gamepad': return ["M2 16L4 7L7 5H17L20 7L22 16L20 19L17 18L14 15H10L7 18L4 19Z", "M6 10h4M8 8v4M15 11h.01M18 9h.01"];
      case 'keyboard': return ["M5.0 5.0H19.0Q22.0 5.0 22.0 8.0V16.0Q22.0 19.0 19.0 19.0H5.0Q2.0 19.0 2.0 16.0V8.0Q2.0 5.0 5.0 5.0Z", "M6 9h.01M10 9h.01M14 9h.01M18 9h.01M6 12h.01M10 12h.01M14 12h.01M18 12h.01M7 16h10"];
      case 'envelope': return ["M4.0 5.0H20.0Q22.0 5.0 22.0 7.0V17.0Q22.0 19.0 20.0 19.0H4.0Q2.0 19.0 2.0 17.0V7.0Q2.0 5.0 4.0 5.0Z", "M3 6l9 7 9-7"];
      case 'settings': return ["M9.807,4.828L10.264,2.152L13.736,2.152L14.193,4.828L15.521,5.378L17.736,3.808L20.192,6.264L18.622,8.479L19.172,9.807L21.848,10.264L21.848,13.736L19.172,14.193L18.622,15.521L20.192,17.736L17.736,20.192L15.521,18.622L14.193,19.172L13.736,21.848L10.264,21.848L9.807,19.172L8.479,18.622L6.264,20.192L3.808,17.736L5.378,15.521L4.828,14.193L2.152,13.736L2.152,10.264L4.828,9.807L5.378,8.479L3.808,6.264L6.264,3.808L8.479,5.378Z", "M8.8 12.0a3.2 3.2 0 1 0 6.4 0a3.2 3.2 0 1 0 -6.4 0"];
      case 'rotate': return ['M9.5 5h5q1.5 0 1.5 1.5v11q0 1.5-1.5 1.5h-5Q8 19 8 17.5v-11Q8 5 9.5 5Z', 'M10 2a10 10 0 0 0-7 14l-1-4m1 4 3-3M14 22a10 10 0 0 0 7-14l1 4m-1-4-3 3'];
      case 'refresh': return ["M19.5 8A8 8 0 1 0 20 15M20 3v6h-6"];
      case 'chart': return ["M3 3v18h19M7 17v-4M12 17V8M18 17V4"];
      case 'arrow': return ["M4 12h16M14 6l6 6-6 6"];
      case 'command': return ['M9 6V18a3 3 0 1 1-3-3H18a3 3 0 1 1-3 3V6a3 3 0 1 1 3 3H6a3 3 0 1 1 3-3Z'];
      case 'muted': return ["M3 9h4l5-5v16l-5-5H3zM16 9l6 6m0-6-6 6"];
      case 'history': return ["M5.5 5.5a8.5 8.5 0 1 1-1 12M3 4v6h6M12 7v6l4 2"];
      case 'unlock': return ["M7.0 10.0H17.0Q19.0 10.0 19.0 12.0V20.0Q19.0 22.0 17.0 22.0H7.0Q5.0 22.0 5.0 20.0V12.0Q5.0 10.0 7.0 10.0Z", "M8 10V6a4 4 0 0 1 7.5-2M12 15v2"];
      case 'check': return ["M5 12l4 4L19 6"];
      case 'key_mapping':
        return ['M4 3h4q2 0 2 2v4q0 2-2 2H4q-2 0-2-2V5q0-2 2-2Z M16 13h4q2 0 2 2v4q0 2-2 2h-4q-2 0-2-2v-4q0-2 2-2Z',
          'M6 14v4h5m-3-3 3 3-3 3M18 10V6h-5m3 3-3-3 3-3'];
      case 'invert_wheel':
        return ['M1 9a6 6 0 0 1 12 0v6a6 6 0 0 1-12 0Z M7 6v4', 'M19 4v16M16 7l3-3 3 3M16 17l3 3 3-3'];
      case 'cursor_follow':
        return ['M1 2l11 7-5.5 1 3.5 7-3 1.5L4 12l-3 4Z', 'M14 13.5a4.5 4.5 0 0 1 9 0v4a4.5 4.5 0 0 1-9 0Z M18.5 11.5V14'];
      case 'cursor_lock':
        return ['M1 2l12 8-6 1 3 6-3 1.5L4 12l-3 4Z',
          'M14 16h4.5q1.5 0 1.5 1.5v3q0 1.5-1.5 1.5H14q-1.5 0-1.5-1.5v-3q0-1.5 1.5-1.5Z'];
      case 'cursor_shackle': return ['M14 16v-3.5a2.25 2.25 0 0 1 4.5 0V16'];
      case 'info': return ["M3.0 12.0a9.0 9.0 0 1 0 18.0 0a9.0 9.0 0 1 0 -18.0 0", "M12 10v7M12 6h.01"];
      case 'monitor_eye':
      case 'display': return ["M4.0 3.0H20.0Q22.0 3.0 22.0 5.0V15.0Q22.0 17.0 20.0 17.0H4.0Q2.0 17.0 2.0 15.0V5.0Q2.0 3.0 4.0 3.0Z", "M12 17v4M7 21h10"];
      case 'lock': return ["M7.0 10.0H17.0Q19.0 10.0 19.0 12.0V20.0Q19.0 22.0 17.0 22.0H7.0Q5.0 22.0 5.0 20.0V12.0Q5.0 10.0 7.0 10.0Z", "M8 10V6a4 4 0 0 1 8 0v4M12 15v2"];
      case 'eye': return ["M2 12c5-9 15-9 20 0-5 9-15 9-20 0z", "M9.0 12.0a3.0 3.0 0 1 0 6.0 0a3.0 3.0 0 1 0 -6.0 0"];
      case 'sliders': return ["M3 6h3m4 0h11M3 12h10m4 0h4M3 18h3m4 0h11", "M6.0 6.0a2.0 2.0 0 1 0 4.0 0a2.0 2.0 0 1 0 -4.0 0", "M13.0 12.0a2.0 2.0 0 1 0 4.0 0a2.0 2.0 0 1 0 -4.0 0", "M6.0 18.0a2.0 2.0 0 1 0 4.0 0a2.0 2.0 0 1 0 -4.0 0"];
      case 'close': return ["M6 6l12 12M18 6L6 18"];
      case 'eye_off': return ["M3 3l18 18M10 5c5-1 9 3 12 7a21 21 0 0 1-4 5M6 6a22 22 0 0 0-4 6c5 8 11 9 16 5M10 10a3 3 0 0 0 4 4"];
      case 'chevron': return ["M9 5l7 7-7 7"];
      case 'back': return ["M15 4l-8 8 8 8"];
      case 'mouse': return ["M12.0 2.0H12.0Q19.0 2.0 19.0 9.0V15.0Q19.0 22.0 12.0 22.0H12.0Q5.0 22.0 5.0 15.0V9.0Q5.0 2.0 12.0 2.0Z", "M12 3v7"];
      case 'clipboard': return ["M8 4H6a2 2 0 0 0-2 2v14a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2V6a2 2 0 0 0-2-2h-2", "M10.0 2.0H14.0Q16.0 2.0 16.0 4.0V5.0Q16.0 7.0 14.0 7.0H10.0Q8.0 7.0 8.0 5.0V4.0Q8.0 2.0 10.0 2.0Z"];
      case 'microphone': return ["M9 5a3 3 0 0 1 6 0v6a3 3 0 0 1-6 0zM5 11a7 7 0 0 0 14 0M12 18v4m-4 0h8"];
      case 'audio': return ["M3 9h4l5-5v16l-5-5H3zM17 6a8 8 0 0 1 0 12M15 9a4 4 0 0 1 0 6"];
      case 'key': return ["M2.0 8.0a5.0 5.0 0 1 0 10.0 0a5.0 5.0 0 1 0 -10.0 0", "M10.5 11.5L19 20m-4-4 3-3m0 6 3-3M6 7h.01"];
      default: return ['M12 10v7M12 6h.01'];
    }
  }
  private draw(): void {
    const ctx = this.context;
    // SVG path coordinates are pixels. Scale both geometry and stroke from the
    // 24-unit viewport into physical pixels, including the display density.
    const extent = this.getUIContext().vp2px(this.iconExtent);
    ctx.clearRect(0, 0, extent, extent); ctx.save(); ctx.scale(extent / 24, extent / 24);
    ctx.strokeStyle = this.color || this.theme.ink; ctx.fillStyle = this.color || this.theme.ink; ctx.lineWidth = 1.7; ctx.lineCap = 'round'; ctx.lineJoin = 'round';
    this.paths().forEach((data: string) => ctx.stroke(new Path2D(data, LengthMetricsUnit.PX)));
    if (this.name === 'monitor_eye') {
      const eye = 'M5 10Q12 2 19 10Q12 18 5 10Z M14.3 10a2.3 2.3 0 1 0-4.6 0a2.3 2.3 0 1 0 4.6 0Z M13 10a1 1 0 1 1-2 0a1 1 0 1 1 2 0Z';
      ctx.fill(new Path2D(eye, LengthMetricsUnit.PX));
    }
    ctx.restore();
  }
  build() {
    Canvas(this.context).width(this.iconExtent).height(this.iconExtent).onReady(() => this.draw())
      .hitTestBehavior(HitTestMode.None).accessibilityLevel('no')
  }
}
@Component
export struct MobileIconButton {
  @StorageProp('mobileTheme') private theme: MobileTheme = new MobileTheme();
  @Prop icon: string = 'close';
  @Prop label: string = '';
  iconExtent: number = 40;
  iconSize: number = 22;
  @Prop color: string = '';
  @Prop buttonFill: string = '';
  action: () => void = () => {};
  build() {
    Button({ type: ButtonType.Normal, stateEffect: true }) {
      MobileIcon({ name: this.icon, iconExtent: this.iconSize, color: this.color })
    }.width(this.iconExtent).height(this.iconExtent).padding(0).borderRadius(10).backgroundColor(this.buttonFill || this.theme.surface)
      .accessibilityText(this.label).onClick(this.action)
  }
}
@Component
export struct MobilePrimaryButton {
  @StorageProp('mobileTheme') private theme: MobileTheme = new MobileTheme();
  label: string = tr("连接");
  @Prop available: boolean = true;
  arrow: boolean = false;
  buttonHeight: number = 48;
  action: () => void = () => {};
  build() {
    Button({ type: ButtonType.Normal, stateEffect: true }) {
      Row({ space: 8 }) {
        Text(this.label).fontSize(16).minFontSize(11).maxFontSize(16).maxLines(2).textAlign(TextAlign.Center).fontWeight(600).fontColor(Color.White)
        if (this.arrow) { MobileIcon({ name: 'arrow', iconExtent: 18, color: '#FFFFFF' }) }
      }.justifyContent(FlexAlign.Center).width('100%')
    }.height(this.buttonHeight).width('100%').padding({ left: 12, right: 12 }).borderRadius(12)
      .linearGradient({ angle: 135, colors: [[this.theme.primary, 0], [this.theme.primaryEnd, 1]] })
      .enabled(this.available).opacity(this.available || this.theme.dark ? 1 : 0.45)
      .accessibilityText(this.label).onClick(this.action)
  }
}
@Component
export struct MobileSegment {
  @StorageProp('mobileTheme') private theme: MobileTheme = new MobileTheme();
  @Prop labels: string[] = [];
  @Prop @Watch('selectionChanged') selection: number = 0;
  @Prop available: boolean = true;
  changed: (index: number) => void = () => {};
  @State private selected: number = 0;
  @State private viewWidth: number = 1;
  aboutToAppear(): void { this.selected = this.selection; }
  private selectionChanged(): void { this.getUIContext().animateTo({ duration: 200, curve: Curve.EaseInOut }, () => this.selected = this.selection); }
  build() {
    Stack({ alignContent: Alignment.Start }) {
      Row() {}.width(Math.max(0, this.viewWidth - 4) / Math.max(1, this.labels.length)).height(28)
        .visibility(this.selection < 0 ? Visibility.Hidden : Visibility.Visible)
        .backgroundColor(this.theme.selection).borderRadius(7).shadow({ radius: 2, color: '#18000000', offsetY: 1 }).translate({ x: 2 + this.selected * Math.max(0, this.viewWidth - 4) / Math.max(1, this.labels.length) })
      Row() {
        ForEach(this.labels, (label: string, index: number) => {
          Text(label).fontSize(12).minFontSize(9).maxFontSize(12).maxLines(2).fontWeight(this.selection === index ? 600 : 400)
            .fontColor(this.selection === index ? this.theme.selectionText : this.theme.ink)
            .textAlign(TextAlign.Center).height(32).layoutWeight(1).enabled(this.available)
            .accessibilityLevel('yes').accessibilityText(label).accessibilitySelected(this.selection === index)
            .onClick(() => this.changed(index))
        }, (label: string) => label)
      }.padding({ left: 2, right: 2 }).width('100%')
    }.height(32).width('100%').backgroundColor(this.theme.control).borderRadius(9).opacity(this.available ? 1 : 0.5)
      .onAreaChange((_old: Area, next: Area) => this.viewWidth = Number(next.width))
  }
}
