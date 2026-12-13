import { common, ConfigurationConstant } from '@kit.AbilityKit';
import { window } from '@kit.ArkUI';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { MobileStore } from './MobileStore';

// Replace the palette as a unit so ArkUI can update the current page in place.
export class MobileTheme {
  readonly mode: string;
  readonly dark: boolean;
  readonly background: string;
  readonly surface: string;
  readonly input: string;
  readonly ink: string;
  readonly secondary: string;
  readonly mutedIcon: string;
  readonly line: string;
  readonly blue: string;
  readonly primary: string;
  readonly primaryEnd: string;
  readonly red: string;
  readonly green: string;
  readonly control: string;
  readonly selection: string;
  readonly selectionText: string;
  readonly dangerFill: string;
  readonly switchFill: string;
  readonly focusedInput: string;
  readonly selectedDisplay: string;
  readonly selectedControl: string;
  readonly toolbarButton: string;
  readonly keyboard: string;
  readonly characterKey: string;
  readonly specialKey: string;
  readonly activeKey: string;
  readonly mouseButton: string;
  readonly mouseBorder: string;
  readonly mouseTread: string;
  readonly orb: string;

  constructor(mode: string = 'system', dark: boolean = false) {
    this.mode = mode;
    this.dark = dark;
    this.background = dark ? '#18191B' : '#F2F2F7';
    this.surface = dark ? '#232427' : '#FFFFFF';
    this.input = dark ? '#2D2F33' : this.background;
    this.ink = dark ? '#ECEDEF' : '#1C1C1E';
    this.secondary = dark ? '#B2B5BD' : '#737378';
    this.mutedIcon = dark ? '#BCBFC6' : '#B7B7BD';
    this.line = dark ? '#393B40' : '#E2E2E7';
    this.blue = dark ? '#82ADFF' : '#2E7ADB';
    this.primary = dark ? '#3567DB' : this.blue;
    this.primaryEnd = dark ? this.primary : '#1F61C7';
    this.red = dark ? '#FF9799' : '#FF3B30';
    this.green = dark ? '#9AE1BC' : '#248A3D';
    this.control = dark ? '#303236' : '#E9E9EE';
    this.selection = dark ? this.primary : this.surface;
    this.selectionText = dark ? '#FFFFFF' : this.ink;
    this.dangerFill = dark ? '#D63026' : this.red;
    this.switchFill = dark ? this.primary : this.green;
    this.focusedInput = dark ? '#292C32' : this.input;
    this.selectedDisplay = dark ? '#24344F' : '#EDF4FC';
    this.selectedControl = dark ? '#24344F' : '#D5E7FF';
    this.toolbarButton = dark ? this.control : '#F0F0F2';
    this.keyboard = dark ? this.surface : '#D1D6DE';
    this.characterKey = dark ? '#43464B' : '#FFFFFF';
    this.specialKey = dark ? this.control : '#AFB8C5';
    this.activeKey = dark ? '#263C63' : '#9BC7F7';
    this.mouseButton = dark ? this.control : '#EDF0F4';
    this.mouseBorder = dark ? this.line : '#D4DAE2';
    this.mouseTread = dark ? this.secondary : '#B8303640';
    this.orb = dark ? this.surface : '#F5F5F7';
  }
}

export class MobileAppearance {
  static readonly preference: string = 'themeMode';
  static readonly modes: string[] = ['system', 'light', 'dark'];

  static prepare(context: common.UIAbilityContext): void {
    let mode = 'system';
    try {
      const stored = MobileStore.preferences(context).getSync(MobileAppearance.preference, mode);
      if (typeof stored === 'string' && MobileAppearance.modes.includes(stored)) mode = stored;
    } catch (error) {
      hilog.warn(0, 'CrossDesk', 'Unable to read theme: %{public}s', (error as Error).message);
    }
    MobileAppearance.update(mode, context.config.colorMode);
  }

  static update(mode: string, colorMode?: ConfigurationConstant.ColorMode): void {
    const dark = mode === 'dark' || (mode === 'system' && colorMode === ConfigurationConstant.ColorMode.COLOR_MODE_DARK);
    const current = AppStorage.get<MobileTheme>('mobileTheme');
    if (current?.mode !== mode || current.dark !== dark) {
      AppStorage.setOrCreate('mobileTheme', new MobileTheme(mode, dark));
    }
  }

  // setColorMode also updates native menus, dialogs and text editors. It requires a loaded window.
  static apply(context: common.UIAbilityContext, mode: string): void {
    const override = mode === 'dark' ? ConfigurationConstant.ColorMode.COLOR_MODE_DARK :
      mode === 'light' ? ConfigurationConstant.ColorMode.COLOR_MODE_LIGHT : ConfigurationConstant.ColorMode.COLOR_MODE_NOT_SET;
    try {
      context.getApplicationContext().setColorMode(override);
    } catch (error) {
      hilog.warn(0, 'CrossDesk', 'Unable to set application color mode: %{public}s', (error as Error).message);
    }
    MobileAppearance.update(mode, context.config.colorMode);
    MobileAppearance.syncBars(context.windowStage);
  }

  static async syncBars(stage: window.WindowStage): Promise<void> {
    const theme = AppStorage.get<MobileTheme>('mobileTheme');
    if (!theme) return;
    try {
      const win = stage.getMainWindowSync();
      await win.setWindowSystemBarProperties({
        statusBarColor: theme.background, statusBarContentColor: theme.ink,
        navigationBarColor: theme.background, navigationBarContentColor: theme.ink
      });
    } catch (error) {
      hilog.warn(0, 'CrossDesk', 'Unable to update system bars: %{public}s', (error as Error).message);
    }
  }
}
