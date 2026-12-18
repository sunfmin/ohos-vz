import { Configuration, ConfigurationConstant, UIAbility, Want } from '@kit.AbilityKit';
import { BusinessError } from '@kit.BasicServicesKit';
import { window } from '@kit.ArkUI';

export default class EntryAbility extends UIAbility {
  private applyWant(want: Want): void {
    const theme = want.parameters?.['theme'];
    if (theme === 'dark' || theme === 'light') {
      AppStorage.setOrCreate('labForcedTheme', theme);
    } else if (theme === 'system') {
      AppStorage.setOrCreate('labForcedTheme', '');
    }
    const trial = want.parameters?.['trialBanner'];
    if (typeof trial === 'string') {
      AppStorage.setOrCreate('labTrialBanner', (trial === 'none' || trial === 'clear') ? '' : trial);
    }
    const failure = want.parameters?.['failureBanner'];
    if (typeof failure === 'string') {
      AppStorage.setOrCreate('labFailureBanner', (failure === 'none' || failure === 'clear') ? '' : failure);
    }
    AppStorage.setOrCreate('labWantRevision', Date.now());
  }

  onCreate(want: Want): void {
    const isDark = this.context.config.colorMode === ConfigurationConstant.ColorMode.COLOR_MODE_DARK;
    AppStorage.setOrCreate('labSystemDark', isDark);
    AppStorage.setOrCreate('labForcedTheme', '');
    AppStorage.setOrCreate('labTrialBanner', '');
    AppStorage.setOrCreate('labFailureBanner', '');
    this.applyWant(want);
  }

  onNewWant(want: Want): void {
    this.applyWant(want);
  }

  onConfigurationUpdate(newConfig: Configuration): void {
    const isDark = newConfig.colorMode === ConfigurationConstant.ColorMode.COLOR_MODE_DARK;
    AppStorage.setOrCreate('labSystemDark', isDark);
  }

  onWindowStageCreate(windowStage: window.WindowStage): void {
    windowStage.loadContent('pages/Index').catch((err: BusinessError) => {
      console.error('Failed to load pages/Index: ' + err.code);
    });
  }
}
