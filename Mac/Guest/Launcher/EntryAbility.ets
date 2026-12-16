import { UIAbility, Want } from '@kit.AbilityKit'
import { BusinessError } from '@kit.BasicServicesKit'
import { window } from '@kit.ArkUI'

export default class EntryAbility extends UIAbility {
  onWindowStageCreate(stage: window.WindowStage): void {
    stage.loadContent('Home').catch((error: BusinessError) => {
      console.error('Cannot load Home: ' + error.code)
    })
  }

  onNewWant(want: Want): void {
    // A drop can arrive while Home is already in the foreground.
    if (want.parameters?.['refreshTiles'] === 'yes') {
      AppStorage.setOrCreate('catalogRevision', Date.now())
    }
  }
}
