import { Configuration, ConfigurationConstant, UIAbility, Want } from '@kit.AbilityKit'
import { BusinessError } from '@kit.BasicServicesKit'
import { window } from '@kit.ArkUI'

export default class EntryAbility extends UIAbility {
  private shouldSimulateCrash: boolean = false

  private currentBundle(): string {
    return this.context.abilityInfo?.bundleName ?? this.context.applicationInfo?.name ?? 'com.sunfmin.agent'
  }

  private applyWant(want: Want): void {
    const bundle = this.currentBundle()
    AppStorage.setOrCreate('currentBundleName', bundle)

    const theme = want.parameters?.['theme']
    if (theme === 'dark' || theme === 'light') {
      AppStorage.setOrCreate('forcedTheme', theme)
    }
    const entry = want.parameters?.['entry']
    if (typeof entry === 'string' && entry.length > 0) {
      AppStorage.setOrCreate('requestedEntry', entry)
    }
    const taskId = want.parameters?.['taskId']
    if (typeof taskId === 'string' && taskId.length > 0) {
      AppStorage.setOrCreate('requestedTaskId', taskId)
    }
    const panel = want.parameters?.['panel']
    if (typeof panel === 'string' && panel.length > 0) {
      AppStorage.setOrCreate('requestedPanel', panel)
    }
    const mode = want.parameters?.['mode']
    if (mode === 'coordinator' || mode === 'task') {
      AppStorage.setOrCreate('requestedMode', mode)
    }
    const tile = want.parameters?.['tile']
    if (tile === 'yes' || tile === 'no') {
      AppStorage.setOrCreate('requestedTile', tile)
    }
    const panes = want.parameters?.['panes']
    if (typeof panes === 'string') {
      AppStorage.setOrCreate('requestedPanes', panes)
    }
    const openAuth = want.parameters?.['openAuth']
    if (openAuth === 'yes') {
      AppStorage.setOrCreate('requestedAuthOpen', 1)
    } else if (openAuth === 'no') {
      AppStorage.setOrCreate('requestedAuthOpen', 0)
    }
    const openShortcuts = want.parameters?.['openShortcuts']
    if (openShortcuts === 'yes' || openShortcuts === 'no') {
      AppStorage.setOrCreate('requestedShortcuts', openShortcuts)
    }
    const openApps = want.parameters?.['openApps']
    if (openApps === 'yes' || openApps === 'no') {
      AppStorage.setOrCreate('requestedApps', openApps)
    }
    const openSelfMod = want.parameters?.['openSelfMod']
    if (openSelfMod === 'yes' || openSelfMod === 'no') {
      AppStorage.setOrCreate('requestedSelfMod', openSelfMod)
    }
    const selfModSelect = want.parameters?.['selfModSelect']
    if (selfModSelect === 'yes' || selfModSelect === 'no') {
      AppStorage.setOrCreate('requestedSelfModSelect', selfModSelect)
    }
    const candRel = want.parameters?.['candidateRelease']
    if (typeof candRel === 'string' && candRel.length > 0) {
      AppStorage.setOrCreate('requestedCandidateRelease', candRel)
    }
    const recReason = want.parameters?.['recoveryReason']
    if (typeof recReason === 'string' && recReason.length > 0) {
      AppStorage.setOrCreate('requestedRecoveryReason', recReason)
    }

    // Isolated fault injection strictly limited to candidate channel testing (never stable).
    const fault = want.parameters?.['simulateFault']
    if (bundle === 'com.sunfmin.agent.candidate') {
      if (fault === 'crash') {
        this.shouldSimulateCrash = true
        AppStorage.setOrCreate('simulateCandidateHang', false)
      } else if (fault === 'hang') {
        this.shouldSimulateCrash = false
        AppStorage.setOrCreate('simulateCandidateHang', true)
      } else if (fault === 'none') {
        this.shouldSimulateCrash = false
        AppStorage.setOrCreate('simulateCandidateHang', false)
      }
    } else {
      this.shouldSimulateCrash = false
      AppStorage.setOrCreate('simulateCandidateHang', false)
    }

    AppStorage.setOrCreate('wantRevision', Date.now())
  }

  onCreate(want: Want): void {
    const isDark = this.context.config.colorMode === ConfigurationConstant.ColorMode.COLOR_MODE_DARK
    AppStorage.setOrCreate('systemDark', isDark)
    this.applyWant(want)
  }

  onNewWant(want: Want): void {
    this.applyWant(want)
    if (this.shouldSimulateCrash) {
      this.context.terminateSelf().catch(() => {})
    }
  }

  onConfigurationUpdate(newConfig: Configuration): void {
    const isDark = newConfig.colorMode === ConfigurationConstant.ColorMode.COLOR_MODE_DARK
    AppStorage.setOrCreate('systemDark', isDark)
  }

  onWindowStageCreate(stage: window.WindowStage): void {
    if (this.shouldSimulateCrash) {
      // Simulate candidate startup crash before UI mounts or sends startup heartbeat.
      this.context.terminateSelf().catch(() => {})
      return
    }
    stage.loadContent('Home').catch((error: BusinessError) => {
      console.error('Cannot load Dev Desktop Home: ' + error.code)
    })
  }
}
