import { Configuration, ConfigurationConstant, UIAbility, Want } from '@kit.AbilityKit'
import { BusinessError } from '@kit.BasicServicesKit'
import { window } from '@kit.ArkUI'

export default class EntryAbility extends UIAbility {
  private mainWin: window.Window | null = null

  private applyWant(want: Want): void {
    const theme = want.parameters?.['theme']
    if (theme === 'dark' || theme === 'light') {
      AppStorage.setOrCreate('memoForcedTheme', theme)
    } else if (theme === 'system') {
      AppStorage.setOrCreate('memoForcedTheme', '')
    }
    const priv = want.parameters?.['privacy']
    if (priv === 'on' || priv === 'off') {
      const enabled = priv === 'on'
      AppStorage.setOrCreate('memoPrivacyMode', enabled)
      this.applyPrivacy(enabled)
    }
  }

  private applyPrivacy(enabled: boolean): void {
    if (!this.mainWin) return
    this.mainWin.setWindowPrivacyMode(enabled).catch(() => {})
  }

  onCreate(want: Want): void {
    const isDark = this.context.config.colorMode === ConfigurationConstant.ColorMode.COLOR_MODE_DARK
    AppStorage.setOrCreate('memoSystemDark', isDark)
    AppStorage.setOrCreate('memoPrivacyMode', false)
    this.applyWant(want)
  }

  onNewWant(want: Want): void {
    this.applyWant(want)
  }

  onConfigurationUpdate(newConfig: Configuration): void {
    const isDark = newConfig.colorMode === ConfigurationConstant.ColorMode.COLOR_MODE_DARK
    AppStorage.setOrCreate('memoSystemDark', isDark)
  }

  onWindowStageCreate(stage: window.WindowStage): void {
    stage.getMainWindow().then((win: window.Window) => {
      this.mainWin = win
      const enabled = AppStorage.get<boolean>('memoPrivacyMode') === true
      this.applyPrivacy(enabled)
    }).catch(() => {})
    stage.loadContent('Home').catch((error: BusinessError) => {
      console.error('Cannot load MemoBoard Home: ' + error.code)
    })
  }
}
