import { Configuration, ConfigurationConstant, UIAbility, Want } from '@kit.AbilityKit'
import { BusinessError } from '@kit.BasicServicesKit'
import { window } from '@kit.ArkUI'

export default class EntryAbility extends UIAbility {
  private applyWant(want: Want): void {
    const theme = want.parameters?.['theme']
    if (theme === 'dark' || theme === 'light') {
      AppStorage.setOrCreate('previewForcedTheme', theme)
    } else if (theme === 'system') {
      AppStorage.setOrCreate('previewForcedTheme', '')
    }
    const mode = want.parameters?.['mode']
    if (typeof mode === 'string' && mode.length > 0) {
      if (mode === 'web' || mode === 'rfb') {
        AppStorage.setOrCreate('previewKind', mode)
      } else {
        AppStorage.setOrCreate('previewRequestedMode', mode)
      }
    }
    const project = want.parameters?.['project']
    if (typeof project === 'string' && project.length > 0) {
      AppStorage.setOrCreate('previewWebProject', project)
    }
    const url = want.parameters?.['url']
    if (typeof url === 'string' && url.length > 0) {
      AppStorage.setOrCreate('previewWebUrl', url)
    }
    const taskId = want.parameters?.['taskId']
    if (typeof taskId === 'string' && taskId.length > 0) {
      AppStorage.setOrCreate('previewTaskId', taskId)
    }
    AppStorage.setOrCreate('previewWantRevision', Date.now())
  }

  onCreate(want: Want): void {
    const isDark = this.context.config.colorMode === ConfigurationConstant.ColorMode.COLOR_MODE_DARK
    AppStorage.setOrCreate('previewSystemDark', isDark)
    this.applyWant(want)
  }

  onNewWant(want: Want): void {
    this.applyWant(want)
  }

  onConfigurationUpdate(newConfig: Configuration): void {
    const isDark = newConfig.colorMode === ConfigurationConstant.ColorMode.COLOR_MODE_DARK
    AppStorage.setOrCreate('previewSystemDark', isDark)
  }

  onWindowStageCreate(stage: window.WindowStage): void {
    stage.loadContent('Home').catch((error: BusinessError) => {
      console.error('Cannot load Preview Home: ' + error.code)
    })
  }
}
