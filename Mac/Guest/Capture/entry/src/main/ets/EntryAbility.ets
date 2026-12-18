import { Configuration, ConfigurationConstant, UIAbility, Want } from '@kit.AbilityKit'
import { BusinessError } from '@kit.BasicServicesKit'
import { window } from '@kit.ArkUI'

export default class EntryAbility extends UIAbility {
  private applyWant(want: Want): void {
    const theme = want.parameters?.['theme']
    if (theme === 'dark' || theme === 'light') {
      AppStorage.setOrCreate('captureForcedTheme', theme)
    } else if (theme === 'system') {
      AppStorage.setOrCreate('captureForcedTheme', '')
    }
    const sid = want.parameters?.['sessionId']
    if (typeof sid === 'string' && sid.length > 0) {
      AppStorage.setOrCreate('captureRequestedSessionId', sid)
    }
    const src = want.parameters?.['source']
    if (typeof src === 'string' && src.length > 0) {
      AppStorage.setOrCreate('captureRequestedSource', src)
    }
    AppStorage.setOrCreate('captureWantRevision', Date.now())
  }

  onCreate(want: Want): void {
    const isDark = this.context.config.colorMode === ConfigurationConstant.ColorMode.COLOR_MODE_DARK
    AppStorage.setOrCreate('captureSystemDark', isDark)
    this.applyWant(want)
  }

  onNewWant(want: Want): void {
    this.applyWant(want)
  }

  onConfigurationUpdate(newConfig: Configuration): void {
    const isDark = newConfig.colorMode === ConfigurationConstant.ColorMode.COLOR_MODE_DARK
    AppStorage.setOrCreate('captureSystemDark', isDark)
  }

  onWindowStageCreate(stage: window.WindowStage): void {
    stage.loadContent('Home').catch((error: BusinessError) => {
      console.error('Cannot load Capture Home: ' + error.code)
    })
  }
}
