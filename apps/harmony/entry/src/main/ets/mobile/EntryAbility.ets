import { i18n } from '@kit.LocalizationKit';
import { setLanguageProvider } from './Localization';
import { Configuration, ConfigurationConstant, UIAbility } from '@kit.AbilityKit';
import { window } from '@kit.ArkUI';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { MobileTheme, MobileAppearance } from './MobileTheme';
import { MobileLifecycle } from './MobilePlatform';

export default class EntryAbility extends UIAbility {
  private stage?: window.WindowStage;

  onConfigurationUpdate(config: Configuration): void {
    const theme = AppStorage.get<MobileTheme>('mobileTheme');
    if (theme?.mode !== 'system' || config.colorMode === undefined ||
      config.colorMode === ConfigurationConstant.ColorMode.COLOR_MODE_NOT_SET) return;
    MobileAppearance.update('system', config.colorMode);
    if (this.stage) MobileAppearance.syncBars(this.stage);
  }

  onWindowStageCreate(stage: window.WindowStage): void {
    MobileAppearance.prepare(this.context);
    setLanguageProvider(() => i18n.System.getSystemLanguage());
    stage.loadContent('pages/Mobile', (error) => {
      if (error.code) {
        hilog.error(0, 'CrossDesk', 'Unable to load the main page: %{public}d', error.code);
        return;
      }
      this.stage = stage;
      MobileAppearance.apply(this.context, AppStorage.get<MobileTheme>('mobileTheme')?.mode ?? 'system');
    });
  }
  onWindowStageDestroy(): void { this.stage = undefined; }
  onBackground(): void { MobileLifecycle.background(); }
  onForeground(): void { MobileLifecycle.foreground(); }
  onDestroy(): void { MobileLifecycle.destroy(); }
}
