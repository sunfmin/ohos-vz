import agentclient from 'libagentclient.so'
import { common } from '@kit.AbilityKit'
import { KeyboardAvoidMode } from '@kit.ArkUI'
import { inputDevice } from '@kit.InputKit'
import {
  QUICK_APPS,
  SHORTCUT_HINTS,
  mapKeyCodeToShortcutAction,
  paneDisplayName,
  paneShortcutHint,
  parseUnifiedDiff,
} from './DesktopCatalog'
import {
  CONFIRM_SORT_ACTIVE_LABEL,
  CONFIRM_SORT_BADGE_TEXT,
  CONFIRM_SORT_BUTTON_LABEL,
  CONFIRM_SORT_ENTRY_ENABLED,
  DESKTOP_RELEASE_TAG,
  isTaskPendingConfirmation,
  sortTasksForDesktop,
} from './DesktopTaskSort'
import {
  AuditEntry,
  AuthInfo,
  ChatMessageItem,
  CoordinatorCounts,
  CoordinatorMessageItem,
  CoordinatorResponse,
  CoordinatorTaskCard,
  DesktopControlTargetItem,
  DesktopSelfUpdateResponse,
  DesktopSelfUpdateStateItem,
  DesktopStateResponse,
  DiffLineItem,
  EvidenceHandoffItem,
  FileConflictItem,
  FileListResponse,
  FileReadResponse,
  FileWriteResponse,
  LockScreenTaskSlot,
  NetworkInfo,
  OverviewResponse,
  PendingConfirmationItem,
  PolicyRuleDisplay,
  PowerEventItem,
  PowerStatusInfo,
  PreviewInfoItem,
  PreviewInfoResponse,
  ProjectProfileInfo,
  ProjectSummary,
  PtyStatusResponse,
  QuickAppEntry,
  RememberedRuleItem,
  ShortcutHintItem,
  SystemChangeItem,
  TaskDetail,
  TaskResponse,
  TaskSummary,
  TaskUiSessionItem,
  ToolchainItem,
  WebServiceInfo,
  WebServiceResponse,
  WorkspaceFileItem,
} from './Models'
import { DARK_PALETTE, LIGHT_PALETTE, MONO_FONT, Palette } from './Theme'

interface DispatchTaskSpec {
  project: string
  title: string
  goal: string
  prompt: string
  auto_start: boolean
}

interface SaveDesktopReq {
  op: string
  last_view_mode: string
  active_task_id: string
  tiled_mode: boolean
  open_panes: string[]
  focused_pane: string
  preview_project?: string
  task_session?: TaskUiSessionItem
}

@Entry
@Component
struct Home {
  @State private widthVp: number = 800
  @State private heightVp: number = 600
  @StorageLink('systemDark') private systemDark: boolean = false
  @StorageLink('forcedTheme') private forcedTheme: string = ''
  @StorageLink('requestedEntry') private requestedEntry: string = ''
  @StorageLink('requestedTaskId') private requestedTaskId: string = ''
  @StorageLink('requestedPanel') private requestedPanel: string = ''
  @StorageLink('requestedMode') private requestedMode: string = ''
  @StorageLink('requestedTile') private requestedTile: string = ''
  @StorageLink('requestedPanes') private requestedPanes: string = ''
  @StorageLink('requestedShortcuts') private requestedShortcuts: string = ''
  @StorageLink('requestedApps') private requestedApps: string = ''
  @StorageLink('requestedAuthOpen') @Watch('onAuthWant') private requestedAuthOpen: number = 0
  @StorageLink('requestedSelfMod') private requestedSelfMod: string = ''
  @StorageLink('requestedSelfModSelect') private requestedSelfModSelect: string = ''
  @StorageLink('requestedCandidateRelease') private requestedCandidateRelease: string = ''
  @StorageLink('requestedRecoveryReason') private requestedRecoveryReason: string = ''
  @StorageLink('currentBundleName') private currentBundleName: string = 'com.sunfmin.agent'
  @StorageLink('simulateCandidateHang') private simulateCandidateHang: boolean = false
  @StorageLink('wantRevision') @Watch('onWantChanged') private wantRevision: number = 0

  // Core Dev Desktop mode & peripheral state
  @State private devDesktopEnabled: boolean = true
  @State private viewMode: string = 'coordinator'  // coordinator | task
  @State private coordinatorEnabled: boolean = true
  @State private isColdBootEntry: boolean = false
  @State private keyboardConnected: boolean = false
  @State private keyboardSource: string = 'none'
  @State private hardwareKbdDetected: boolean = false
  @State private networkOffline: boolean = false
  @State private tiledMode: boolean = false
  @State private openPanes: string[] = []
  @State private savedPanes: string[] = ['terminal', 'editor']
  @State private focusedPane: string = 'chat'
  @State private portraitToolPane: string = 'terminal'
  @State private desktopNotice: string = ''

  // Overlays & secondary drawers (all reachable via touch & shortcuts)
  @State private showShortcutsModal: boolean = false
  @State private showAppsDrawer: boolean = false
  @State private showTaskSwitcher: boolean = false
  @State private showPolicyModal: boolean = false
  @State private showConflictsModal: boolean = false
  @State private showPowerModal: boolean = false
  @State private showServiceModal: boolean = false
  @State private showAuthSheet: boolean = false
  @State private showSelfModModal: boolean = false
  @State private showDesktopSelectOverlay: boolean = false

  // Owned Dev Desktop self-modification, separate system authorization & recovery state
  @State private desktopSelfUpdate: DesktopSelfUpdateStateItem | null = null
  @State private desktopControls: DesktopControlTargetItem[] = []
  @State private selfModPromptInput: string = '给我一个按需确认排序的任务入口'
  @State private selfModNotice: string = ''
  @State private selfModBusy: boolean = false
  @State private taskSortMode: string = 'default'
  @State private selDragStartX: number = 0
  @State private selDragStartY: number = 0
  @State private selDragCurX: number = 0
  @State private selDragCurY: number = 0
  @State private selDragging: boolean = false

  // Full-stack Web service state
  @State private webService: WebServiceInfo | null = null
  @State private projectProfile: ProjectProfileInfo | null = null
  @State private serviceLogs: string = ''
  @State private serviceNotice: string = ''

  // Coordinator & Task state
  @State private coordCounts: CoordinatorCounts = {
    total: 0,
    running: 0,
    waiting_human: 0,
    completed: 0,
    failed: 0,
    cancelled: 0,
    unresolved_conflicts: 0,
    pending_handoffs: 0,
  }
  @State private coordTasks: CoordinatorTaskCard[] = []
  @State private needsHumanTasks: CoordinatorTaskCard[] = []
  @State private coordMessages: CoordinatorMessageItem[] = []
  @State private coordConflicts: FileConflictItem[] = []
  @State private coordHandoffs: EvidenceHandoffItem[] = []
  @State private coordPromptInput: string = ''
  @State private coordNotice: string = ''
  @State private powerStatus: PowerStatusInfo | null = null
  @State private powerNotice: string = ''

  @State private auth: AuthInfo = {
    configured: false,
    method: 'none',
    summary: '正在连接设备侧 Codex 代理…',
    engine: 'codex',
    version: 'codex-cli 0.177.4',
  }
  @State private network: NetworkInfo = {
    online: true,
    mode: 'direct',
    interface: '',
    gateway: '',
    dns_configured: true,
    proxy_present: false,
    summary_zh: '本机网络检查中…',
  }
  @State private localActionNotice: string = ''
  @State private projects: ProjectSummary[] = []
  @State private tasks: TaskSummary[] = []
  @State private task: TaskDetail | null = null
  @State private systemChanges: SystemChangeItem[] = []
  @State private policyNotice: string = ''
  @State private running: boolean = false
  @State private daemonError: string = ''
  @State private apiKeyInput: string = ''
  @State private authNotice: string = ''

  // Per-task active workspace input state (strictly isolated per task_id via taskSessions map)
  @State private promptText: string = ''
  @State private draftCursor: number = 0
  @State private workspaceFiles: WorkspaceFileItem[] = []
  @State private editorFile: string = ''
  @State private editorBuffer: string = ''
  @State private editorSavedContent: string = ''
  @State private editorDirty: boolean = false
  @State private editorCursor: number = 0
  @State private editorNotice: string = ''

  // Persistent per-task PTY terminal state
  @State private ptyAlive: boolean = false
  @State private ptyPid: number = -1
  @State private ptyOutput: string = ''
  @State private ptyLastExit: number = -1
  @State private terminalInput: string = ''
  @State private terminalCursor: number = 0
  @State private terminalNotice: string = ''

  // Running live preview state (embedded RFB XComponent)
  @State private previewInfo: PreviewInfoItem = {
    project: '',
    supported: false,
    running: false,
    pid: -1,
    socket_ready: false,
    active_role: '',
    active_release: '',
    stable_release: '',
    candidate_release: '',
    clock: '',
    timer_status: '',
  }
  @State private previewSurfaceConnected: boolean = false
  @State private previewNotice: string = ''

  private pollTimer: number = -1
  private saveTimer: number = -1
  private socketPath: string = ''
  private filesDir: string = ''
  private bootSynced: boolean = false
  private lastMsgCount: number = 0
  private wasAuthConfigured: boolean = false
  private prevKbdConnected: boolean = false
  private taskSessions: Map<string, TaskUiSessionItem> = new Map<string, TaskUiSessionItem>()

  private chatScroller: Scroller = new Scroller()
  private terminalScroller: Scroller = new Scroller()
  private chatInputController: TextAreaController = new TextAreaController()
  private editorController: TextAreaController = new TextAreaController()
  private terminalInputController: TextInputController = new TextInputController()
  private draftInputFocused: boolean = false
  private editorInputFocused: boolean = false
  private restoringCursor: boolean = false

  private previewSurfaceController: XComponentController = new XComponentController()
  private previewLoaded: boolean = false
  private previewSurfaceActive: boolean = false
  private previewColsPx: number = 0
  private previewRowsPx: number = 0
  private inputListenerBound: boolean = false

  private isDark(): boolean {
    if (this.forcedTheme === 'dark') return true
    if (this.forcedTheme === 'light') return false
    return this.systemDark
  }

  private palette(): Palette {
    return this.isDark() ? DARK_PALETTE : LIGHT_PALETTE
  }

  private isLandscape(): boolean {
    return this.widthVp >= 720 && this.widthVp > this.heightVp
  }

  private ensureFilesDir(): string {
    if (!this.filesDir) {
      this.filesDir = this.getUIContext().getHostContext()!.filesDir
    }
    return this.filesDir
  }

  private ensureSocketPath(): string {
    if (!this.socketPath) {
      this.socketPath = this.ensureFilesDir() + '/agent.sock'
    }
    return this.socketPath
  }

  private callDaemon(payload: string): string {
    return agentclient.request(this.ensureSocketPath(), payload)
  }

  private activeTaskId(): string {
    return this.task ? this.task.task_id : ''
  }

  private hasPane(pane: string): boolean {
    return this.openPanes.indexOf(pane) >= 0
  }

  private pendingConfirmCount(): number {
    let n = 0
    if (this.task) {
      for (let i = 0; i < this.task.pending_confirmations.length; i++) {
        if (this.task.pending_confirmations[i].status === 'pending') n++
      }
    }
    return n
  }

  // ---- Input device monitoring (physical keyboard hotplug, never auto-jumps!) ----

  private probeHardwareKeyboards(): void {
    try {
      inputDevice.getDeviceList((err, ids: Array<number>) => {
        if (err || !ids) return
        let found = false
        let pending = ids.length
        if (pending === 0) {
          this.hardwareKbdDetected = false
          return
        }
        for (let i = 0; i < ids.length; i++) {
          inputDevice.getDeviceInfo(ids[i], (infoErr, info) => {
            if (!infoErr && info && info.sources) {
              for (let j = 0; j < info.sources.length; j++) {
                if (info.sources[j] === 'keyboard') {
                  found = true
                }
              }
            }
            pending--
            if (pending <= 0) {
              const prev = this.hardwareKbdDetected
              this.hardwareKbdDetected = found
              if (prev !== found) {
                this.onHardwareKeyboardTransition(found)
              }
            }
          })
        }
      })
    } catch {
      // Emulator environments may omit physical input devices; daemon state still tracks virtual keyboards.
    }
  }

  private bindInputDeviceListener(): void {
    if (this.inputListenerBound) return
    this.inputListenerBound = true
    try {
      inputDevice.on('change', () => {
        this.syncDesktopState(false)
      })
    } catch {
      this.inputListenerBound = false
    }
  }

  private unbindInputDeviceListener(): void {
    if (!this.inputListenerBound) return
    this.inputListenerBound = false
    try {
      inputDevice.off('change')
    } catch {
      // ignore
    }
  }

  private onHardwareKeyboardTransition(connected: boolean): void {
    if (connected) {
      // Policy: plugging in keyboard NEVER auto-jumps or auto-tiles.
      this.keyboardConnected = true
      this.keyboardSource = 'hardware'
      this.desktopNotice = '外接键盘已连接（保持当前对话，按 Ctrl+T 展开平铺工具，Ctrl+/ 查看快捷键）'
    } else {
      this.syncDesktopState(false)
    }
  }

  // ---- Per-task UI Session Isolation (Draft, Cursor, Editor, Terminal Draft) ----

  private snapshotCurrentTaskSession(): TaskUiSessionItem | null {
    const tid = this.activeTaskId()
    if (!tid) return null
    const snap: TaskUiSessionItem = {
      task_id: tid,
      draft_text: this.promptText,
      draft_cursor: this.draftCursor,
      editor_file: this.editorFile,
      editor_buffer: this.editorBuffer,
      editor_dirty: this.editorDirty,
      editor_cursor: this.editorCursor,
      terminal_input: this.terminalInput,
      terminal_cursor: this.terminalCursor,
      active_panel: this.portraitToolPane,
      updated_at: Date.now(),
    }
    this.taskSessions.set(tid, snap)
    return snap
  }

  private restoreTaskSession(tid: string): void {
    const saved = this.taskSessions.get(tid)
    if (saved) {
      this.promptText = saved.draft_text
      this.draftCursor = saved.draft_cursor
      this.editorFile = saved.editor_file
      this.editorBuffer = saved.editor_buffer
      this.editorDirty = saved.editor_dirty
      this.editorCursor = saved.editor_cursor
      this.terminalInput = saved.terminal_input
      this.terminalCursor = saved.terminal_cursor
      if (saved.active_panel && saved.active_panel !== 'chat') {
        this.portraitToolPane = saved.active_panel
      }
      this.restoringCursor = true
      setTimeout(() => {
        try {
          if (this.draftCursor > 0) this.chatInputController.caretPosition(this.draftCursor)
          if (this.editorCursor > 0) this.editorController.caretPosition(this.editorCursor)
        } catch {
          // ignore if widget not mounted
        }
        this.restoringCursor = false
      }, 90)
    } else {
      this.promptText = ''
      this.draftCursor = 0
      this.editorFile = ''
      this.editorBuffer = ''
      this.editorSavedContent = ''
      this.editorDirty = false
      this.editorCursor = 0
      this.terminalInput = ''
      this.terminalCursor = 0
    }
  }

  private schedulePersistDesktopState(): void {
    if (this.saveTimer >= 0) {
      clearTimeout(this.saveTimer)
    }
    this.saveTimer = setTimeout(() => {
      this.saveTimer = -1
      this.persistDesktopStateNow()
    }, 180)
  }

  private persistDesktopStateNow(): void {
    const snap = this.snapshotCurrentTaskSession()
    const payload: SaveDesktopReq = {
      op: 'save_desktop_state',
      last_view_mode: this.viewMode,
      active_task_id: this.activeTaskId(),
      tiled_mode: this.tiledMode,
      open_panes: this.openPanes,
      focused_pane: this.focusedPane,
    }
    if (this.task) {
      payload.preview_project = this.task.project
    }
    if (snap) {
      payload.task_session = snap
    }
    try {
      this.callDaemon(JSON.stringify(payload))
    } catch {
      // ignore transient error
    }
  }

  // ---- Desktop State Sync (Cold Boot vs Unlock, Keyboard Hotplug, Offline) ----

  private syncDesktopState(ackColdBoot: boolean): void {
    try {
      const raw = this.callDaemon(JSON.stringify({
        op: 'get_desktop_state',
        ack_cold_boot: ackColdBoot,
        task_id: this.activeTaskId(),
      }))
      const resp = JSON.parse(raw) as DesktopStateResponse
      if (!resp.ok || !resp.desktop) return

      const d = resp.desktop
      this.devDesktopEnabled = d.dev_desktop_enabled !== false
      this.networkOffline = d.network_offline === true

      const kbdNow = d.keyboard_connected === true
      const kbdWas = this.prevKbdConnected
      this.keyboardConnected = kbdNow
      this.keyboardSource = d.keyboard_source || 'none'
      this.prevKbdConnected = kbdNow

      if (kbdNow && !kbdWas && this.bootSynced) {
        // Explicit rule: plugging in keyboard NEVER auto-tiles or changes viewMode!
        this.desktopNotice = '外接键盘已连接（保持当前对话 · 按 Ctrl+T 平铺工具 · Ctrl+/ 快捷键）'
      } else if (!kbdNow && kbdWas && this.bootSynced) {
        // Unplugging keyboard collapses tiling back to AI conversation while preserving all task state!
        this.snapshotCurrentTaskSession()
        if (this.tiledMode) {
          this.savedPanes = this.openPanes.length > 0 ? this.openPanes.slice() : this.savedPanes
          this.tiledMode = false
          this.focusedPane = 'chat'
          this.stopPreviewSurface()
        }
        this.desktopNotice = '外接键盘已拔出：首屏回到纯 AI 对话（草稿、光标、任务、终端进程与预览均已保留）'
      }

      if (d.task_sessions) {
        const keys = Object.keys(d.task_sessions)
        for (let i = 0; i < keys.length; i++) {
          const k = keys[i]
          const remoteSess = d.task_sessions[k]
          const localSess = this.taskSessions.get(k)
          if (!localSess || (remoteSess.updated_at ?? 0) > (localSess.updated_at ?? 0)) {
            this.taskSessions.set(k, remoteSess)
            if (k === this.activeTaskId() && this.promptText.length === 0 && remoteSess.draft_text.length > 0) {
              this.promptText = remoteSess.draft_text
              this.draftCursor = remoteSess.draft_cursor
            }
          }
        }
      }

      if (!this.bootSynced) {
        this.bootSynced = true
        this.isColdBootEntry = d.cold_boot === true
        if (d.cold_boot) {
          // Cold boot ALWAYS opens Coordinator conversation with ONLY AI conversation (no auto-tiling).
          this.viewMode = this.coordinatorEnabled ? 'coordinator' : 'task'
          this.tiledMode = false
          this.openPanes = []
          this.focusedPane = 'chat'
        } else {
          // Unlock / resume in same boot restores last conversation & active task!
          this.viewMode = (d.last_view_mode === 'task' && d.active_task_id.length > 0) ? 'task' : 'coordinator'
          this.savedPanes = d.saved_panes.length > 0 ? d.saved_panes.slice() : ['terminal', 'editor']
          this.tiledMode = d.tiled_mode === true
          this.openPanes = d.open_panes.slice()
          this.focusedPane = d.focused_pane || 'chat'
          if (this.openPanes.length > 0) {
            this.portraitToolPane = this.openPanes[0]
          }
          if (d.active_task_id.length > 0 && !this.requestedTaskId) {
            this.restoreTaskSession(d.active_task_id)
            this.refreshTask(d.active_task_id)
          }
        }
      } else {
        // Respect daemon-side tiling changes (e.g. from ohagent / shortcut tests) without overwriting active draft.
        if (d.tiled_mode !== this.tiledMode) {
          this.tiledMode = d.tiled_mode
          this.openPanes = d.open_panes.slice()
          if (d.saved_panes.length > 0) this.savedPanes = d.saved_panes.slice()
          this.focusedPane = d.focused_pane || 'chat'
          if (!this.tiledMode) {
            this.stopPreviewSurface()
          } else {
            this.ensureActiveTiledToolsLoaded()
          }
        } else if (this.tiledMode && d.open_panes.join(',') !== this.openPanes.join(',')) {
          this.openPanes = d.open_panes.slice()
          if (this.openPanes.length > 0 && this.openPanes.indexOf(this.portraitToolPane) < 0) {
            this.portraitToolPane = this.openPanes[0]
          }
          this.ensureActiveTiledToolsLoaded()
        }
      }

      if (resp.active_pty && resp.active_pty.task_id === this.activeTaskId()) {
        this.ptyAlive = resp.active_pty.alive
        this.ptyPid = resp.active_pty.pid
        this.ptyLastExit = resp.active_pty.last_exit_code
      }
      if (resp.preview) {
        this.previewInfo = resp.preview
      }
      if (resp.desktop_self_update) {
        this.desktopSelfUpdate = resp.desktop_self_update
      }
      if (resp.desktop_controls) {
        this.desktopControls = resp.desktop_controls
      }
    } catch {
      // keep existing state when daemon is temporarily unreachable
    }
  }

  private isCandidateRuntime(): boolean {
    if (this.currentBundleName === 'com.sunfmin.agent.candidate') return true
    try {
      const ctx = this.getUIContext().getHostContext() as common.UIAbilityContext
      if (ctx && ctx.abilityInfo && ctx.abilityInfo.bundleName === 'com.sunfmin.agent.candidate') {
        this.currentBundleName = 'com.sunfmin.agent.candidate'
        return true
      }
    } catch {
      // ignore
    }
    return false
  }

  private sendCandidateHeartbeatIfNeeded(): void {
    if (!this.isCandidateRuntime()) return
    if (this.simulateCandidateHang) return
    try {
      const rel = this.requestedCandidateRelease.length > 0
        ? this.requestedCandidateRelease
        : (this.desktopSelfUpdate?.candidate_release ?? '')
      const raw = this.callDaemon(JSON.stringify({
        op: 'desktop_self_update_heartbeat',
        bundle: this.currentBundleName,
        release_id: rel,
      }))
      const resp = JSON.parse(raw) as DesktopSelfUpdateResponse
      if (resp.ok && resp.desktop_self_update) {
        this.desktopSelfUpdate = resp.desktop_self_update
      }
    } catch {
      // ignore transient socket bind race during candidate startup
    }
  }

  private refreshDesktopSelfUpdate(): void {
    try {
      const raw = this.callDaemon('{"op":"desktop_self_update_status"}')
      const resp = JSON.parse(raw) as DesktopSelfUpdateResponse
      if (resp.ok) {
        if (resp.desktop_self_update) this.desktopSelfUpdate = resp.desktop_self_update
        if (resp.controls) this.desktopControls = resp.controls
      }
    } catch {
      // keep previous state
    }
  }

  private openDesktopSelfMod(): void {
    this.showSelfModModal = true
    this.showDesktopSelectOverlay = false
    this.refreshDesktopSelfUpdate()
    try {
      const raw = this.callDaemon('{"op":"desktop_self_update_prove_recovery"}')
      const resp = JSON.parse(raw) as DesktopSelfUpdateResponse
      if (resp.ok && resp.desktop_self_update) {
        this.desktopSelfUpdate = resp.desktop_self_update
      }
    } catch {
      // ignore
    }
  }

  private prepareDesktopSelfMod(hasSel: boolean, x: number, y: number, w: number, h: number, controlId: string): void {
    this.selfModNotice = ''
    try {
      const raw = this.callDaemon(JSON.stringify({
        op: 'desktop_self_update_prepare',
        prompt: this.selfModPromptInput,
        has_selection: hasSel,
        x: Math.round(x),
        y: Math.round(y),
        w: Math.round(w),
        h: Math.round(h),
        viewport_width: Math.round(this.widthVp),
        viewport_height: Math.round(this.heightVp),
        control_id: controlId,
      }))
      const resp = JSON.parse(raw) as DesktopSelfUpdateResponse
      if (resp.ok && resp.desktop_self_update) {
        this.desktopSelfUpdate = resp.desktop_self_update
        this.showDesktopSelectOverlay = false
        this.showSelfModModal = true
        this.selfModNotice = '已锁定开发桌面控件与源码位置，可发起 AI 修改与回归验证'
      } else {
        this.selfModNotice = resp.error ?? '无法准备桌面自修改草稿'
      }
    } catch {
      this.selfModNotice = '连接设备侧守护进程失败'
    }
  }

  private generateDesktopSelfMod(): void {
    if (this.selfModBusy) return
    this.selfModBusy = true
    this.selfModNotice = '正在非特权沙箱内调用 AI 修改自有桌面源码并运行回归测试…'
    setTimeout(() => {
      try {
        const pid = this.desktopSelfUpdate?.proposal?.proposal_id ?? ''
        const raw = this.callDaemon(JSON.stringify({
          op: 'desktop_self_update_generate',
          proposal_id: pid,
          prompt: this.selfModPromptInput,
        }))
        const resp = JSON.parse(raw) as DesktopSelfUpdateResponse
        if (resp.ok && resp.desktop_self_update) {
          this.desktopSelfUpdate = resp.desktop_self_update
          const st = resp.desktop_self_update.proposal.status
          this.selfModNotice = st === 'ready_for_auth'
            ? '回归测试通过且已证明可恢复，请查看差异与风险后单独确认系统授权'
            : (resp.desktop_self_update.proposal.auth_reason || '生成未通过回归检查，稳定版未改动')
        } else {
          this.selfModNotice = resp.error ?? '桌面源码修改或回归测试失败'
        }
      } catch {
        this.selfModNotice = '生成候选变更时连接守护进程失败'
      } finally {
        this.selfModBusy = false
      }
    }, 30)
  }

  private authorizeDesktopSelfMod(action: string): void {
    const prop = this.desktopSelfUpdate?.proposal
    if (!prop || !prop.proposal_id || !prop.auth_request_id) {
      this.selfModNotice = '当前没有待单独授权的桌面候选变更'
      return
    }
    this.selfModBusy = true
    this.selfModNotice = action === 'approve'
      ? '已收到独立系统授权，正在设备端构建、签名并切换候选桌面通道…'
      : '正在处理桌面候选授权决定…'
    setTimeout(() => {
      try {
        const raw = this.callDaemon(JSON.stringify({
          op: 'desktop_self_update_authorize',
          proposal_id: prop.proposal_id,
          auth_request_id: prop.auth_request_id,
          action: action,
          explicit_system_confirm: action === 'approve',
          diff_sha256: prop.diff_sha256,
        }))
        const resp = JSON.parse(raw) as DesktopSelfUpdateResponse
        if (resp.desktop_self_update) {
          this.desktopSelfUpdate = resp.desktop_self_update
        }
        if (resp.ok) {
          this.selfModNotice = action === 'approve'
            ? `已激活候选桌面 ${resp.release_id ?? ''}（稳定版仍独立保留）`
            : '已拒绝或取消本次桌面更新，稳定桌面未受影响'
        } else {
          this.selfModNotice = resp.error ?? '桌面候选授权或构建未通过，已保持稳定桌面'
        }
      } catch {
        this.selfModNotice = '授权执行异常，稳定桌面未受影响'
      } finally {
        this.selfModBusy = false
      }
    }, 30)
  }

  private keepDesktopCandidate(): void {
    try {
      const raw = this.callDaemon('{"op":"desktop_self_update_keep"}')
      const resp = JSON.parse(raw) as DesktopSelfUpdateResponse
      if (resp.desktop_self_update) this.desktopSelfUpdate = resp.desktop_self_update
      this.selfModNotice = resp.ok ? '已保留当前候选桌面，重启后保持生效（稳定版仍独立可回退）' : (resp.error ?? '保留失败')
    } catch {
      this.selfModNotice = '保留候选版请求失败'
    }
  }

  private undoDesktopCandidate(): void {
    try {
      const raw = this.callDaemon('{"op":"desktop_self_update_rollback"}')
      const resp = JSON.parse(raw) as DesktopSelfUpdateResponse
      if (resp.desktop_self_update) this.desktopSelfUpdate = resp.desktop_self_update
      this.selfModNotice = resp.ok ? '已手动撤销并切回稳定版桌面，项目改动仍保留可查' : (resp.error ?? '撤销失败')
    } catch {
      this.selfModNotice = '手动撤销请求失败'
    }
  }

  private rescueDesktopStable(): void {
    try {
      const raw = this.callDaemon('{"op":"desktop_self_update_recover","reason":"manual_rescue"}')
      const resp = JSON.parse(raw) as DesktopSelfUpdateResponse
      if (resp.desktop_self_update) this.desktopSelfUpdate = resp.desktop_self_update
      this.selfModNotice = resp.ok ? '已触发独立救援通道并恢复稳定版桌面' : (resp.error ?? '救援恢复失败')
    } catch {
      this.selfModNotice = '触发救援通道失败'
    }
  }

  private orderedCoordTasks(): CoordinatorTaskCard[] {
    if (this.coordTasks.length === 0) return []
    return sortTasksForDesktop(this.coordTasks, this.taskSortMode)
  }

  private applyRequestedNavigation(): void {
    this.showAuthSheet = this.requestedAuthOpen > 0
    if (this.requestedShortcuts === 'yes') {
      this.showShortcutsModal = true
      this.requestedShortcuts = ''
    } else if (this.requestedShortcuts === 'no') {
      this.showShortcutsModal = false
      this.requestedShortcuts = ''
    }
    if (this.requestedApps === 'yes') {
      this.showAppsDrawer = true
      this.requestedApps = ''
    } else if (this.requestedApps === 'no') {
      this.showAppsDrawer = false
      this.requestedApps = ''
    }
    if (this.requestedSelfMod === 'yes') {
      this.requestedSelfMod = ''
      this.openDesktopSelfMod()
    } else if (this.requestedSelfMod === 'no') {
      this.requestedSelfMod = ''
      this.showSelfModModal = false
    }
    if (this.requestedSelfModSelect === 'yes') {
      this.requestedSelfModSelect = ''
      this.showSelfModModal = false
      this.showDesktopSelectOverlay = true
    } else if (this.requestedSelfModSelect === 'no') {
      this.requestedSelfModSelect = ''
      this.showDesktopSelectOverlay = false
    }
    if (this.requestedEntry === 'cold_boot') {
      this.viewMode = 'coordinator'
      this.tiledMode = false
      this.openPanes = []
      this.focusedPane = 'chat'
      this.requestedEntry = ''
    }
    if (this.requestedMode === 'coordinator' && this.coordinatorEnabled) {
      this.viewMode = 'coordinator'
    } else if (this.requestedMode === 'task') {
      this.viewMode = 'task'
    }
    if (this.requestedTaskId.length > 0) {
      const target = this.requestedTaskId
      this.requestedTaskId = ''
      this.switchToTask(target)
    }
    if (this.requestedTile === 'yes') {
      const wanted = this.requestedPanes.length > 0
        ? this.requestedPanes.split(',').filter((x: string) => x.length > 0)
        : ['terminal', 'editor', 'diff', 'preview']
      this.requestedTile = ''
      this.requestedPanes = ''
      this.setTilingExplicit(true, wanted)
    } else if (this.requestedTile === 'no') {
      this.requestedTile = ''
      this.requestedPanes = ''
      this.setTilingExplicit(false, [])
    }
    if (this.requestedPanel.length > 0) {
      const p = this.requestedPanel
      this.requestedPanel = ''
      if (p === 'terminal' || p === 'editor' || p === 'diff' || p === 'preview') {
        this.openToolPaneExplicit(p)
      } else if (p === 'power') {
        this.showPowerModal = true
        this.showPolicyModal = false
        this.showConflictsModal = false
        this.showServiceModal = false
      } else if (p === 'service') {
        this.showServiceModal = true
        this.showPowerModal = false
        this.showPolicyModal = false
        this.showConflictsModal = false
        if (this.task) this.refreshWebService(this.task.project)
      } else if (p === 'board') {
        this.showPowerModal = false
        this.showPolicyModal = false
        this.showConflictsModal = false
        this.showServiceModal = false
      } else if (p === 'policy') {
        this.showPolicyModal = true
      } else if (p === 'conflicts') {
        this.showConflictsModal = true
      } else if (p === 'evidence') {
        this.openToolPaneExplicit('diff')
      }
    }
  }

  private onAuthWant(): void {
    this.showAuthSheet = this.requestedAuthOpen > 0
  }

  private onWantChanged(): void {
    this.syncDesktopState(false)
    this.applyRequestedNavigation()
    this.refreshAll()
  }

  onPageShow(): void {
    this.getUIContext().setKeyboardAvoidMode(KeyboardAvoidMode.RESIZE)
    this.bindInputDeviceListener()
    this.syncDesktopState(!this.bootSynced)
    this.sendCandidateHeartbeatIfNeeded()
    this.applyRequestedNavigation()
    this.refreshAll()
    this.startPolling()
    if (this.tiledMode && this.hasPane('preview') && this.previewLoaded) {
      this.startPreviewSurface()
    }
  }

  onPageHide(): void {
    this.persistDesktopStateNow()
    this.stopPolling()
    this.stopPreviewSurface()
    this.unbindInputDeviceListener()
  }

  private startPolling(): void {
    if (this.pollTimer >= 0) return
    this.pollTimer = setInterval(() => {
      this.sendCandidateHeartbeatIfNeeded()
      this.syncDesktopState(false)
      if (this.viewMode === 'coordinator') {
        this.refreshCoordinator()
      } else if (this.task) {
        this.refreshTask(this.task.task_id)
        if (this.tiledMode && this.hasPane('terminal')) {
          this.refreshPtyStatus()
        }
        if (this.tiledMode && this.hasPane('preview')) {
          this.refreshPreviewInfo()
          this.previewSurfaceConnected = agentclient.previewConnected()
        }
      } else {
        this.refreshAll()
      }
    }, 750)
  }

  private stopPolling(): void {
    if (this.pollTimer >= 0) {
      clearInterval(this.pollTimer)
      this.pollTimer = -1
    }
  }

  // ---- Daemon Refresh Calls ----

  private refreshCoordinator(): void {
    try {
      const raw = this.callDaemon('{"op":"get_coordinator"}')
      const resp = JSON.parse(raw) as CoordinatorResponse
      if (!resp.ok) {
        this.daemonError = resp.error ?? '无法连接设备侧总管服务'
        return
      }
      this.daemonError = ''
      this.coordinatorEnabled = resp.coordinator_enabled !== false
      if (!this.coordinatorEnabled && this.viewMode === 'coordinator') {
        this.viewMode = 'task'
      }
      if (resp.auth) {
        if (!this.wasAuthConfigured && resp.auth.configured) this.showAuthSheet = false
        this.wasAuthConfigured = resp.auth.configured
        this.auth = resp.auth
      }
      if (resp.counts) this.coordCounts = resp.counts
      this.coordTasks = resp.tasks ?? []
      this.needsHumanTasks = resp.needs_human_tasks ?? []
      this.coordMessages = resp.messages ?? []
      this.coordConflicts = resp.conflicts ?? []
      this.coordHandoffs = resp.handoffs ?? []
      this.projects = resp.projects ?? []
      if (resp.system_changes) this.systemChanges = resp.system_changes
      if (resp.power) this.powerStatus = resp.power
    } catch {
      this.daemonError = '解析总管状态失败'
    }
  }

  private refreshAll(): void {
    this.refreshCoordinator()
    try {
      const raw = this.callDaemon('{"op":"get_overview"}')
      const resp = JSON.parse(raw) as OverviewResponse
      if (!resp.ok) {
        this.daemonError = resp.error ?? '无法连接设备侧代理服务'
        return
      }
      this.daemonError = ''
      this.coordinatorEnabled = resp.coordinator_enabled !== false
      if (resp.auth) this.auth = resp.auth
      if (resp.network) this.network = resp.network
      this.projects = resp.projects ?? []
      this.tasks = resp.tasks ?? []
      if (resp.system_changes) this.systemChanges = resp.system_changes
      if (resp.power) this.powerStatus = resp.power

      const targetId = this.task
        ? this.task.task_id
        : (resp.active_task_id && resp.active_task_id.length > 0
            ? resp.active_task_id
            : (this.tasks.length > 0 ? this.tasks[0].task_id : ''))
      if (targetId.length > 0) {
        const hadTask = this.task !== null
        this.refreshTask(targetId)
        if (!hadTask) {
          this.restoreTaskSession(targetId)
        }
      }
    } catch {
      this.daemonError = '解析设备代理状态失败'
    }
  }

  private refreshTask(taskId: string): void {
    try {
      const raw = this.callDaemon(JSON.stringify({ op: 'get_task', task_id: taskId }))
      const resp = JSON.parse(raw) as TaskResponse
      if (!resp.ok) {
        this.daemonError = resp.error ?? '读取任务状态失败'
        return
      }
      this.daemonError = ''
      if (resp.coordinator_enabled !== undefined) {
        this.coordinatorEnabled = resp.coordinator_enabled
      }
      if (resp.auth) {
        if (!this.wasAuthConfigured && resp.auth.configured) this.showAuthSheet = false
        this.wasAuthConfigured = resp.auth.configured
        this.auth = resp.auth
      }
      if (resp.network) this.network = resp.network
      if (resp.task) {
        const switched = this.task?.task_id !== resp.task.task_id
        this.task = resp.task
        if (switched || resp.task.messages.length !== this.lastMsgCount) {
          this.lastMsgCount = resp.task.messages.length
          setTimeout(() => { this.chatScroller.scrollEdge(Edge.Bottom) }, 60)
        }
      }
      if (resp.system_changes) this.systemChanges = resp.system_changes
      if (resp.power) this.powerStatus = resp.power
      this.running = resp.running === true
      if (this.task) {
        this.refreshWebService(this.task.project)
      }
    } catch {
      this.daemonError = '读取任务失败'
    }
  }

  private refreshWebService(projectName: string): void {
    if (!projectName) return
    try {
      const raw = this.callDaemon(JSON.stringify({
        op: 'get_web_service',
        project: projectName,
        tail: 80,
      }))
      const resp = JSON.parse(raw) as WebServiceResponse
      if (resp.ok) {
        this.webService = resp.service ?? null
        this.projectProfile = resp.profile ?? null
        this.serviceLogs = resp.logs_tail ?? ''
      }
    } catch {
      // ignore if project has no web service yet
    }
  }

  private controlWebService(op: string): void {
    if (!this.task) return
    this.serviceNotice = ''
    try {
      const raw = this.callDaemon(JSON.stringify({
        op: op,
        project: this.task.project,
      }))
      const resp = JSON.parse(raw) as WebServiceResponse
      if (resp.service) this.webService = resp.service
      if (resp.profile) this.projectProfile = resp.profile
      if (resp.logs_tail !== undefined) this.serviceLogs = resp.logs_tail
      if (!resp.ok) {
        this.serviceNotice = resp.error ?? '服务操作失败'
      } else {
        this.serviceNotice = op === 'stop_web_service'
          ? '已停止本地服务并清理全部子进程'
          : `本地服务已就绪：${resp.service?.url ?? ''}`
      }
    } catch {
      this.serviceNotice = '连接设备服务控制器失败'
    }
  }

  private openDeviceBrowser(): void {
    const project = this.task?.project ?? ''
    const url = this.webService?.url ?? 'http://127.0.0.1:3000'
    try {
      const ctx = this.getUIContext().getHostContext() as common.UIAbilityContext
      const params: Record<string, Object> = {
        'mode': 'web',
        'project': project,
        'url': url,
        'theme': this.isDark() ? 'dark' : 'light',
      }
      if (this.task) {
        params['taskId'] = this.task.task_id
      }
      ctx.startAbility({
        bundleName: 'com.sunfmin.preview',
        abilityName: 'EntryAbility',
        parameters: params,
      }).catch(() => {
        this.serviceNotice = '打开设备内浏览器失败'
      })
    } catch {
      this.serviceNotice = '无法调用设备内浏览器'
    }
  }

  // ---- Workspace Switching (Strict Isolation: Snapshot Old -> Load New) ----

  private switchToTask(taskId: string, preferredPane?: string): void {
    if (!taskId) return
    const prevId = this.activeTaskId()
    if (prevId && prevId !== taskId) {
      this.snapshotCurrentTaskSession()
      this.persistDesktopStateNow()
    }
    this.viewMode = 'task'
    this.showTaskSwitcher = false
    this.desktopNotice = ''
    this.refreshTask(taskId)
    if (prevId !== taskId) {
      if (!this.taskSessions.has(taskId)) {
        this.syncDesktopState(false)
      }
      this.restoreTaskSession(taskId)
      this.workspaceFiles = []
      this.ptyOutput = ''
      this.ptyPid = -1
      this.ptyAlive = false
    }
    if (preferredPane && (preferredPane === 'terminal' || preferredPane === 'editor' ||
      preferredPane === 'diff' || preferredPane === 'preview')) {
      this.openToolPaneExplicit(preferredPane)
    } else if (this.tiledMode) {
      this.ensureActiveTiledToolsLoaded()
    }
    this.persistDesktopStateNow()
  }

  private returnToCoordinator(): void {
    if (!this.coordinatorEnabled) return
    this.snapshotCurrentTaskSession()
    this.viewMode = 'coordinator'
    this.tiledMode = false
    this.focusedPane = 'chat'
    this.stopPreviewSurface()
    this.persistDesktopStateNow()
    this.refreshCoordinator()
  }

  // ---- Explicit Tiling Actions (Keyboard Shortcuts OR Touch Buttons) ----

  private ensureTaskSelectedForTiling(): boolean {
    if (this.task) {
      if (this.viewMode !== 'task') {
        this.viewMode = 'task'
      }
      return true
    }
    if (this.coordTasks.length > 0) {
      this.switchToTask(this.coordTasks[0].task_id)
      return true
    }
    if (this.tasks.length > 0) {
      this.switchToTask(this.tasks[0].task_id)
      return true
    }
    this.desktopNotice = '当前无任务：请先新建或分派任务，再展开该任务的平铺工具'
    return false
  }

  private setTilingExplicit(enabled: boolean, panes: string[]): void {
    if (enabled && !this.ensureTaskSelectedForTiling()) {
      return
    }
    this.desktopNotice = ''
    this.snapshotCurrentTaskSession()
    if (enabled) {
      const nextPanes = panes.length > 0
        ? panes.slice()
        : (this.openPanes.length > 0 ? this.openPanes.slice()
            : (this.savedPanes.length > 0 ? this.savedPanes.slice() : ['terminal', 'editor']))
      this.openPanes = nextPanes
      this.savedPanes = nextPanes.slice()
      this.tiledMode = true
      this.focusedPane = nextPanes[0]
      this.portraitToolPane = nextPanes[0]
      this.ensureActiveTiledToolsLoaded()
    } else {
      if (this.openPanes.length > 0) this.savedPanes = this.openPanes.slice()
      this.tiledMode = false
      this.focusedPane = 'chat'
      this.stopPreviewSurface()
    }
    try {
      this.callDaemon(JSON.stringify({
        op: 'toggle_tiling',
        enabled: this.tiledMode,
        panes: this.openPanes,
      }))
    } catch {
      // ignore
    }
    this.persistDesktopStateNow()
  }

  private openToolPaneExplicit(pane: string): void {
    if (!this.ensureTaskSelectedForTiling()) return
    this.snapshotCurrentTaskSession()
    if (!this.tiledMode) {
      this.tiledMode = true
      if (this.openPanes.indexOf(pane) < 0) {
        this.openPanes = [pane]
      }
    } else if (this.openPanes.indexOf(pane) < 0) {
      const next = this.openPanes.slice()
      next.push(pane)
      this.openPanes = next
    }
    this.savedPanes = this.openPanes.slice()
    this.focusedPane = pane
    this.portraitToolPane = pane
    this.ensureActiveTiledToolsLoaded()
    try {
      this.callDaemon(JSON.stringify({
        op: 'toggle_tiling',
        enabled: true,
        panes: this.openPanes,
      }))
    } catch {
      // ignore
    }
    this.persistDesktopStateNow()
  }

  private togglePaneInTile(pane: string): void {
    if (!this.ensureTaskSelectedForTiling()) return
    this.snapshotCurrentTaskSession()
    const idx = this.openPanes.indexOf(pane)
    if (this.tiledMode && idx >= 0) {
      const next = this.openPanes.filter((p: string) => p !== pane)
      this.openPanes = next
      if (pane === 'preview') this.stopPreviewSurface()
      if (next.length === 0) {
        this.tiledMode = false
        this.focusedPane = 'chat'
      } else {
        if (this.focusedPane === pane) this.focusedPane = next[0]
        if (this.portraitToolPane === pane) this.portraitToolPane = next[0]
        this.savedPanes = next.slice()
      }
    } else {
      this.openToolPaneExplicit(pane)
      return
    }
    try {
      this.callDaemon(JSON.stringify({
        op: 'toggle_tiling',
        enabled: this.tiledMode,
        panes: this.openPanes,
      }))
    } catch {
      // ignore
    }
    this.persistDesktopStateNow()
  }

  private ensureActiveTiledToolsLoaded(): void {
    if (!this.task) return
    if (this.hasPane('terminal')) {
      this.ensureTaskPtyOpen()
    }
    if (this.hasPane('editor')) {
      this.loadTaskFiles(true)
    }
    if (this.hasPane('diff')) {
      this.refreshTask(this.task.task_id)
    }
    if (this.hasPane('preview')) {
      this.refreshPreviewInfo()
      if (this.previewLoaded) this.startPreviewSurface()
    }
  }

  // ---- Real Workspace File Editor Operations ----

  private loadTaskFiles(autoOpenFirst: boolean): void {
    if (!this.task) return
    try {
      const raw = this.callDaemon(JSON.stringify({
        op: 'task_list_files',
        task_id: this.task.task_id,
      }))
      const resp = JSON.parse(raw) as FileListResponse
      if (!resp.ok) {
        this.editorNotice = resp.error ?? '读取工作区文件列表失败'
        return
      }
      this.workspaceFiles = resp.files ?? []
      if (autoOpenFirst && this.editorFile.length === 0 && this.workspaceFiles.length > 0) {
        // Prefer a real source file (e.g., src/*.zig) over config files.
        let pick = this.workspaceFiles[0].path
        for (let i = 0; i < this.workspaceFiles.length; i++) {
          const p = this.workspaceFiles[i].path
          if (p.startsWith('src/') && p.endsWith('.zig')) {
            pick = p
            break
          }
        }
        this.openEditorFile(pick)
      } else if (this.editorFile.length > 0 && !this.editorDirty) {
        this.openEditorFile(this.editorFile)
      }
    } catch {
      this.editorNotice = '文件列表请求失败'
    }
  }

  private openEditorFile(relPath: string): void {
    if (!this.task || !relPath) return
    try {
      const raw = this.callDaemon(JSON.stringify({
        op: 'task_read_file',
        task_id: this.task.task_id,
        path: relPath,
      }))
      const resp = JSON.parse(raw) as FileReadResponse
      if (!resp.ok) {
        this.editorNotice = resp.error ?? '打开文件失败'
        return
      }
      this.editorFile = relPath
      this.editorSavedContent = resp.content ?? ''
      this.editorBuffer = this.editorSavedContent
      this.editorDirty = false
      this.editorCursor = 0
      this.editorNotice = `已打开 ${relPath} (${resp.size ?? 0} B)`
      this.schedulePersistDesktopState()
    } catch {
      this.editorNotice = '读取文件内容异常'
    }
  }

  private saveEditorFile(): void {
    if (!this.task || !this.editorFile) {
      this.editorNotice = '请先在编辑器中打开一个文件'
      return
    }
    try {
      const raw = this.callDaemon(JSON.stringify({
        op: 'task_write_file',
        task_id: this.task.task_id,
        path: this.editorFile,
        content: this.editorBuffer,
      }))
      const resp = JSON.parse(raw) as FileWriteResponse
      if (!resp.ok) {
        this.editorNotice = resp.error ?? '保存文件失败'
        return
      }
      this.editorSavedContent = this.editorBuffer
      this.editorDirty = false
      this.editorNotice = `已保存到任务工作区 ${this.editorFile}，Git Diff 已刷新`
      if (resp.task) this.task = resp.task
      this.loadTaskFiles(false)
      this.persistDesktopStateNow()
    } catch {
      this.editorNotice = '保存文件异常'
    }
  }

  private revertEditorBuffer(): void {
    this.editorBuffer = this.editorSavedContent
    this.editorDirty = false
    this.editorNotice = '已撤销未保存修改'
    this.schedulePersistDesktopState()
  }

  // ---- Persistent Per-Task PTY Terminal Operations ----

  private ensureTaskPtyOpen(): void {
    if (!this.task) return
    try {
      const raw = this.callDaemon(JSON.stringify({
        op: 'task_pty_open',
        task_id: this.task.task_id,
      }))
      const resp = JSON.parse(raw) as PtyStatusResponse
      if (resp.ok) {
        this.ptyAlive = resp.alive === true
        this.ptyPid = resp.pid ?? -1
        this.ptyOutput = resp.output ?? ''
        this.ptyLastExit = resp.last_exit_code ?? -1
      } else {
        this.terminalNotice = resp.error ?? '启动任务持久终端失败'
      }
    } catch {
      this.terminalNotice = '连接任务终端失败'
    }
  }

  private refreshPtyStatus(): void {
    if (!this.task) return
    try {
      const raw = this.callDaemon(JSON.stringify({
        op: 'task_pty_status',
        task_id: this.task.task_id,
      }))
      const resp = JSON.parse(raw) as PtyStatusResponse
      if (resp.ok) {
        this.ptyAlive = resp.alive === true
        this.ptyPid = resp.pid ?? -1
        const nextOut = resp.output ?? ''
        if (nextOut !== this.ptyOutput) {
          this.ptyOutput = nextOut
          setTimeout(() => { this.terminalScroller.scrollEdge(Edge.Bottom) }, 50)
        }
        this.ptyLastExit = resp.last_exit_code ?? -1
      }
    } catch {
      // ignore transient poll error
    }
  }

  private runTaskPtyCommand(cmdOverride?: string): void {
    if (!this.task) return
    const cmd = (cmdOverride ?? this.terminalInput).trim()
    if (!cmd) return
    try {
      const raw = this.callDaemon(JSON.stringify({
        op: 'task_pty_exec',
        task_id: this.task.task_id,
        command: cmd,
      }))
      const resp = JSON.parse(raw) as PtyStatusResponse
      if (resp.task) this.task = resp.task
      if (resp.ok) {
        if (!cmdOverride) {
          this.terminalInput = ''
          this.terminalCursor = 0
        }
        this.ptyAlive = resp.alive === true
        this.ptyPid = resp.pid ?? this.ptyPid
        this.ptyOutput = resp.output ?? this.ptyOutput
        this.ptyLastExit = resp.exit_code ?? 0
        this.terminalNotice = `退出码 ${resp.exit_code ?? 0} · 进程 PID ${this.ptyPid} 保持运行`
        setTimeout(() => { this.terminalScroller.scrollEdge(Edge.Bottom) }, 50)
      } else {
        this.terminalNotice = resp.error ?? '终端执行受限或失败'
      }
      this.persistDesktopStateNow()
    } catch {
      this.terminalNotice = '执行终端命令异常'
    }
  }

  private sendPtyInterrupt(): void {
    if (!this.task) return
    try {
      const raw = this.callDaemon(JSON.stringify({
        op: 'task_pty_write',
        task_id: this.task.task_id,
        data: '\u0003',
      }))
      const resp = JSON.parse(raw) as PtyStatusResponse
      if (resp.ok) {
        this.ptyOutput = resp.output ?? this.ptyOutput
        this.terminalNotice = '已向当前任务终端发送 Ctrl+C'
      }
    } catch {
      this.terminalNotice = '发送中断信号失败'
    }
  }

  // ---- Embedded Live Running Preview Operations ----

  private refreshPreviewInfo(): void {
    if (!this.task) return
    try {
      const raw = this.callDaemon(JSON.stringify({
        op: 'task_preview_info',
        task_id: this.task.task_id,
      }))
      const resp = JSON.parse(raw) as PreviewInfoResponse
      if (resp.ok && resp.preview) {
        this.previewInfo = resp.preview
      }
    } catch {
      // ignore
    }
  }

  private startTaskPreview(): void {
    if (!this.task) return
    this.previewNotice = '正在启动设备端实时预览…'
    try {
      const raw = this.callDaemon(JSON.stringify({
        op: 'task_preview_start',
        task_id: this.task.task_id,
      }))
      const resp = JSON.parse(raw) as PreviewInfoResponse
      if (resp.ok && resp.preview) {
        this.previewInfo = resp.preview
        this.previewNotice = resp.preview.running
          ? `预览进程 PID ${resp.preview.pid} 运行中`
          : '该项目无独立界面二进制，已展示最新测试运行输出'
        if (resp.preview.running && this.previewLoaded) {
          this.startPreviewSurface()
        }
      } else {
        this.previewNotice = resp.error ?? '启动预览失败'
      }
    } catch {
      this.previewNotice = '启动预览异常'
    }
  }

  private startPreviewSurface(): void {
    if (!this.previewLoaded || this.previewSurfaceActive) return
    try {
      const id = this.previewSurfaceController.getXComponentSurfaceId()
      agentclient.previewOpen(id, this.ensureFilesDir())
      if (this.previewColsPx > 0 && this.previewRowsPx > 0) {
        agentclient.previewSize(this.previewColsPx, this.previewRowsPx)
      }
      this.previewSurfaceActive = true
    } catch {
      this.previewSurfaceActive = false
    }
  }

  private stopPreviewSurface(): void {
    if (!this.previewSurfaceActive) return
    this.previewSurfaceActive = false
    this.previewSurfaceConnected = false
    try {
      agentclient.previewClose()
    } catch {
      // ignore
    }
  }

  // ---- Keyboard Shortcut Dispatcher (Works on Physical Device AND Emulator) ----

  private executeShortcutAction(action: string): void {
    switch (action) {
      case 'toggle_tiling':
        this.setTilingExplicit(!this.tiledMode, [])
        break
      case 'focus_chat':
        this.focusedPane = 'chat'
        this.persistDesktopStateNow()
        break
      case 'pane_terminal':
        this.openToolPaneExplicit('terminal')
        break
      case 'pane_editor':
        this.openToolPaneExplicit('editor')
        break
      case 'pane_diff':
        this.openToolPaneExplicit('diff')
        break
      case 'pane_preview':
        this.openToolPaneExplicit('preview')
        break
      case 'save_editor':
        if (!this.hasPane('editor')) this.openToolPaneExplicit('editor')
        this.saveEditorFile()
        break
      case 'run_tests':
        if (this.task) {
          if (!this.hasPane('terminal')) this.openToolPaneExplicit('terminal')
          this.runTaskPtyCommand(this.task.evidence.test_command || 'zig build test')
        }
        break
      case 'open_switcher':
        this.showTaskSwitcher = !this.showTaskSwitcher
        this.showAppsDrawer = false
        this.showShortcutsModal = false
        break
      case 'open_apps':
        this.showAppsDrawer = !this.showAppsDrawer
        this.showTaskSwitcher = false
        this.showShortcutsModal = false
        break
      case 'toggle_shortcuts':
        this.showShortcutsModal = !this.showShortcutsModal
        this.showAppsDrawer = false
        this.showTaskSwitcher = false
        break
      case 'escape':
        if (this.showShortcutsModal || this.showAppsDrawer || this.showTaskSwitcher ||
          this.showPolicyModal || this.showConflictsModal || this.showPowerModal ||
          this.showServiceModal || this.showAuthSheet) {
          this.showShortcutsModal = false
          this.showAppsDrawer = false
          this.showTaskSwitcher = false
          this.showPolicyModal = false
          this.showConflictsModal = false
          this.showPowerModal = false
          this.showServiceModal = false
          this.showAuthSheet = false
        } else if (this.tiledMode) {
          this.setTilingExplicit(false, [])
        }
        break
      default:
        break
    }
  }

  private handleGlobalKeyEvent(ev: KeyEvent): void {
    if (ev.type !== KeyType.Down) return
    let hasCtrl = false
    let hasAlt = false
    try {
      if (ev.getModifierKeyState) {
        hasCtrl = ev.getModifierKeyState(['Ctrl'])
        hasAlt = ev.getModifierKeyState(['Alt'])
      }
    } catch {
      // ignore if modifier query unavailable
    }
    const action = mapKeyCodeToShortcutAction(ev.keyCode, hasCtrl, hasAlt)
    if (action.length > 0) {
      this.executeShortcutAction(action)
    }
  }

  // ---- App Launch, Native Desktop, and Undo (Disable Dev Desktop) ----

  private launchGuestApp(bundle: string, ability: string, title: string): void {
    this.persistDesktopStateNow()
    this.showAppsDrawer = false
    try {
      const ctx = this.getUIContext().getHostContext() as common.UIAbilityContext
      ctx.startAbility({ bundleName: bundle, abilityName: ability }).catch(() => {
        this.desktopNotice = `无法打开 ${title} (${bundle})`
      })
    } catch {
      this.desktopNotice = `启动 ${title} 异常`
    }
  }

  private openNativeDesktop(): void {
    this.persistDesktopStateNow()
    this.showAppsDrawer = false
    try {
      const raw = this.callDaemon('{"op":"open_native_desktop"}')
      const resp = JSON.parse(raw) as DesktopStateResponse
      if (!resp.ok) {
        this.desktopNotice = resp.error ?? '切换系统原桌面失败'
      }
    } catch {
      this.desktopNotice = '切换系统原桌面异常'
    }
  }

  private toggleDevDesktopMode(enabled: boolean): void {
    this.persistDesktopStateNow()
    try {
      const raw = this.callDaemon(JSON.stringify({
        op: 'set_dev_desktop_mode',
        enabled: enabled,
      }))
      const resp = JSON.parse(raw) as DesktopStateResponse
      this.devDesktopEnabled = enabled
      this.desktopNotice = resp.message ?? (enabled ? '已启用开发桌面' : '已退出开发桌面（Undo）')
      if (!enabled) {
        this.launchGuestApp('com.sunfmin.desktop', 'EntryAbility', '应用桌面')
      }
    } catch {
      this.desktopNotice = '切换开发桌面模式失败'
    }
  }

  // ---- Coordinator, Task, Policy, Auth Operations ----

  private dispatchDefaultParallelSet(): void {
    if (this.projects.length === 0) {
      this.coordNotice = '未找到可分派的项目工作区'
      return
    }
    const primaryProj = this.projects[0].name
    const secondProj = this.projects.length > 1 ? this.projects[1].name : primaryProj
    const customNote = this.coordPromptInput.trim()
    const specs: DispatchTaskSpec[] = [
      {
        project: primaryProj,
        title: `${primaryProj} · 同仓任务 A`,
        goal: '在独立工作副本中分析并修复主功能缺陷',
        prompt: customNote.length > 0 ? `${customNote}（同仓任务 A）` : '检查当前项目副本并修复失败测试。',
        auto_start: !this.networkOffline && this.auth.configured,
      },
      {
        project: secondProj,
        title: `${secondProj} · 跨仓任务 B`,
        goal: '在另一仓库独立副本核对联动接口与界面状态',
        prompt: '检查跨仓联动状态并确认测试结果。',
        auto_start: !this.networkOffline && this.auth.configured,
      },
    ]
    try {
      const resp = JSON.parse(this.callDaemon(JSON.stringify({
        op: 'coordinator_dispatch',
        prompt: customNote.length > 0 ? customNote : '派发并行独立副本任务',
        tasks: specs,
      }))) as CoordinatorResponse
      if (resp.ok) {
        this.coordPromptInput = ''
        this.coordNotice = `已派发 ${(resp.dispatched_task_ids ?? []).length} 项独立副本任务`
        this.refreshAll()
      } else {
        this.coordNotice = resp.error ?? '派发并行任务失败'
      }
    } catch {
      this.coordNotice = '派发请求解析失败'
    }
  }

  private createTaskForProject(projectName: string): void {
    const raw = this.callDaemon(JSON.stringify({
      op: 'create_task',
      project: projectName,
      run_baseline: true,
    }))
    try {
      const resp = JSON.parse(raw) as TaskResponse
      if (resp.ok && resp.task) {
        this.showTaskSwitcher = false
        this.switchToTask(resp.task.task_id)
        this.refreshAll()
      } else {
        this.daemonError = resp.error ?? '创建项目任务失败'
      }
    } catch {
      this.daemonError = '创建任务响应异常'
    }
  }

  private sendPrompt(text?: string): void {
    const prompt = (text ?? this.promptText).trim()
    if (!prompt || !this.task) return
    if (this.isOfflineEffective()) {
      this.desktopNotice = '当前为无网络离线模式：已保留草稿，本地编辑器、终端、Diff 与预览可继续使用'
      return
    }
    const raw = this.callDaemon(JSON.stringify({
      op: 'send_prompt',
      task_id: this.task.task_id,
      prompt: prompt,
    }))
    try {
      const resp = JSON.parse(raw) as TaskResponse
      if (resp.auth) this.auth = resp.auth
      if (resp.network) this.network = resp.network
      if (resp.power) this.powerStatus = resp.power
      if (resp.task) this.task = resp.task
      this.running = resp.running === true
      if (!resp.ok && resp.error_code === 'auth_required') {
        this.showAuthSheet = true
      } else if (resp.ok) {
        this.promptText = ''
        this.draftCursor = 0
        this.persistDesktopStateNow()
      }
    } catch {
      this.daemonError = '发送指令失败'
    }
  }

  private stopSpecificTask(taskId: string): void {
    try {
      const resp = JSON.parse(this.callDaemon(JSON.stringify({
        op: 'stop_turn',
        task_id: taskId,
      }))) as TaskResponse
      this.coordNotice = resp.ok ? `已单独停止任务 ${taskId}` : (resp.error ?? '停止失败')
      if (this.task && this.task.task_id === taskId && resp.task) {
        this.task = resp.task
        this.running = false
      }
      this.refreshCoordinator()
    } catch {
      this.coordNotice = '停止任务异常'
    }
  }

  private resolveConfirmation(confirmId: string, action: string): void {
    if (!this.task) return
    try {
      const resp = JSON.parse(this.callDaemon(JSON.stringify({
        op: 'resolve_confirmation',
        task_id: this.task.task_id,
        confirmation_id: confirmId,
        action: action,
      }))) as TaskResponse
      if (resp.task) this.task = resp.task
      this.policyNotice = resp.ok
        ? (action === 'remember_project' ? '已在当前项目记住该规则' : '已处理待确认操作')
        : (resp.error ?? '确认操作失败')
      this.refreshCoordinator()
    } catch {
      this.policyNotice = '提交确认操作异常'
    }
  }

  private resolveConflict(conflictId: string, choice: string): void {
    try {
      const resp = JSON.parse(this.callDaemon(JSON.stringify({
        op: 'resolve_conflict',
        conflict_id: conflictId,
        choice: choice,
      }))) as TaskResponse
      this.coordNotice = resp.ok
        ? (resp.conflict?.resolution_note ?? '冲突已解决')
        : (resp.error ?? '冲突解决失败')
      this.refreshCoordinator()
    } catch {
      this.coordNotice = '冲突解决异常'
    }
  }

  private resolveHandoff(handoffId: string, action: string): void {
    try {
      const resp = JSON.parse(this.callDaemon(JSON.stringify({
        op: 'resolve_handoff',
        handoff_id: handoffId,
        action: action,
      }))) as TaskResponse
      this.coordNotice = resp.ok
        ? (action === 'approve' ? '已批准跨项目证据转交' : '已拒绝跨项目证据转交')
        : (resp.error ?? '处理转交失败')
      this.refreshCoordinator()
    } catch {
      this.coordNotice = '处理转交异常'
    }
  }

  private recoverCurrentTask(): void {
    if (!this.task) {
      this.refreshAll()
      return
    }
    try {
      const resp = JSON.parse(this.callDaemon(JSON.stringify({
        op: 'recover_task',
        task_id: this.task.task_id,
      }))) as TaskResponse
      if (resp.task) this.task = resp.task
      this.desktopNotice = resp.ok
        ? `故障恢复完成：工作区重连=${resp.workspace_reconnected ? '成功' : '未找到'} · 重发旧命令=${resp.replayed_commands ?? 0}`
        : (resp.error ?? '恢复失败')
    } catch {
      this.desktopNotice = '恢复请求异常'
    }
  }

  private saveApiKey(): void {
    const key = this.apiKeyInput.trim()
    this.apiKeyInput = ''
    if (key.length < 8) {
      this.authNotice = '请输入有效的 API Key（长度至少 8 位）'
      return
    }
    try {
      const resp = JSON.parse(this.callDaemon(JSON.stringify({
        op: 'auth_set_api_key',
        api_key: key,
      }))) as TaskResponse
      if (resp.auth) this.auth = resp.auth
      if (resp.ok) {
        this.authNotice = '已保存本机授权'
        this.showAuthSheet = false
        this.refreshAll()
      } else {
        this.authNotice = resp.error ?? '保存授权失败'
      }
    } catch {
      this.authNotice = '写入授权异常'
    }
  }

  private revokeAuth(): void {
    try {
      const resp = JSON.parse(this.callDaemon('{"op":"auth_revoke"}')) as TaskResponse
      if (resp.auth) this.auth = resp.auth
      this.authNotice = resp.message ?? '已撤销本机授权'
    } catch {
      this.authNotice = '撤销授权失败'
    }
  }

  private isOfflineEffective(): boolean {
    return this.networkOffline || !this.network.online
  }

  private isLockPrivacyActive(): boolean {
    if (!this.powerStatus) return false
    return this.powerStatus.lock_screen_summary.privacy_hidden === true
  }

  private toggleRunToCompletion(taskId: string, curEnabled: boolean): void {
    try {
      const resp = JSON.parse(this.callDaemon(JSON.stringify({
        op: 'set_task_run_to_completion',
        task_id: taskId,
        enabled: !curEnabled,
      }))) as TaskResponse
      if (resp.power) this.powerStatus = resp.power
      if (resp.task && this.task && this.task.task_id === taskId) this.task = resp.task
      this.powerNotice = resp.ok
        ? (!curEnabled
          ? `已仅对 ${taskId} 开启『跑到完成』（其他任务不受放开，服从低电量/温控/系统休眠）`
          : `已关闭 ${taskId} 的『跑到完成』例外`)
        : (resp.error ?? '更新单项例外失败')
      this.refreshCoordinator()
    } catch {
      this.powerNotice = '更新单项例外异常'
    }
  }

  private resumePausedTask(taskId: string): void {
    try {
      const resp = JSON.parse(this.callDaemon(JSON.stringify({
        op: 'resume_task',
        task_id: taskId,
      }))) as TaskResponse
      if (resp.power) this.powerStatus = resp.power
      if (resp.task && this.task && this.task.task_id === taskId) this.task = resp.task
      this.powerNotice = resp.ok
        ? `已从检查点恢复任务 ${taskId}（已完成步骤不重放）`
        : (resp.error ?? '当前供电/系统限制暂不允许恢复')
      this.refreshCoordinator()
    } catch {
      this.powerNotice = '恢复任务异常'
    }
  }

  private toggleBackgroundContinue(): void {
    const cur = this.powerStatus?.policy.background_continue_enabled !== false
    try {
      const resp = JSON.parse(this.callDaemon(JSON.stringify({
        op: 'set_background_continue',
        enabled: !cur,
      }))) as TaskResponse
      if (resp.power) this.powerStatus = resp.power
      this.powerNotice = resp.message ?? (!cur ? '已重新开启后台续跑' : '已关闭后台续跑（Undo）')
      this.refreshCoordinator()
    } catch {
      this.powerNotice = '切换后台续跑策略异常'
    }
  }

  private unlockFromLockScreen(): void {
    try {
      const resp = JSON.parse(this.callDaemon(JSON.stringify({
        op: 'report_power_event',
        event: 'screen_unlock',
        origin: 'simulated',
      }))) as TaskResponse
      if (resp.power) this.powerStatus = resp.power
      this.refreshAll()
    } catch {
      this.daemonError = '解锁请求失败'
    }
  }

  private telemetryOriginLabel(origin: string): string {
    switch (origin) {
      case 'real_hardware': return '真实硬件数据'
      case 'vm_simulated': return 'VM 模拟事件'
      case 'mixed_real_and_simulated': return '真实硬件 + VM 模拟分列'
      default: return '无硬件电源节点'
    }
  }

  private powerSourceLabel(src: string): string {
    if (src === 'ac') return '接电供电'
    if (src === 'battery') return '电池供电'
    return '供电未知'
  }

  private thermalLabel(lvl: string): string {
    switch (lvl) {
      case 'normal': return '温度正常'
      case 'warm': return '温度偏高'
      case 'hot': return '过热暂停'
      case 'critical': return '严重过热'
      default: return '温控未上报'
    }
  }

  private reversedPowerEvents(): PowerEventItem[] {
    const list = this.powerStatus?.events ?? []
    const out: PowerEventItem[] = []
    for (let i = list.length - 1; i >= 0; i--) {
      out.push(list[i])
    }
    return out
  }

  private statusLabel(status: string): string {
    switch (status) {
      case 'running': return '执行中'
      case 'draining_to_pause': return '收尾中→暂停'
      case 'paused_power': return '供电暂停'
      case 'paused_suspend': return '休眠暂停'
      case 'paused_manual': return '已暂停'
      case 'completed': return '已完成'
      case 'failed': return '失败'
      case 'cancelled': return '已停止'
      case 'disconnected': return '待恢复'
      case 'offline': return '离线待恢复'
      case 'auth_required': return '缺授权'
      case 'waiting_confirm': return '待确认'
      case 'waiting_conflict': return '待裁决'
      case 'waiting_handoff': return '待审转交'
      default: return '就绪'
    }
  }

  private statusColor(status: string): string {
    const p = this.palette()
    switch (status) {
      case 'completed': return p.ok
      case 'running': return p.accent
      case 'draining_to_pause':
      case 'paused_power':
      case 'paused_manual':
      case 'waiting_confirm':
      case 'waiting_conflict':
      case 'waiting_handoff':
      case 'offline': return p.warn
      case 'paused_suspend':
      case 'auth_required':
      case 'failed':
      case 'disconnected': return p.danger
      default: return p.textMuted
    }
  }

  private statusBg(status: string): string {
    const p = this.palette()
    switch (status) {
      case 'completed': return p.okBg
      case 'running': return p.accentBg
      case 'draining_to_pause':
      case 'paused_power':
      case 'paused_manual':
      case 'waiting_confirm':
      case 'waiting_conflict':
      case 'waiting_handoff':
      case 'offline': return p.warnBg
      case 'paused_suspend':
      case 'auth_required':
      case 'failed':
      case 'disconnected': return p.dangerBg
      default: return p.surfaceAlt
    }
  }

  private diffLines(): DiffLineItem[] {
    return parseUnifiedDiff(this.task?.evidence.git_diff ?? '', 120)
  }

  private policyRulesList(): PolicyRuleDisplay[] {
    if (!this.task) return []
    const r = this.task.policy.rules
    return [
      { key: 'read_only', label: '只读检查项目文件', effect: r.read_only, configurable: true },
      { key: 'local_edit_exec', label: '本地编辑、构建与测试', effect: r.local_edit_exec, configurable: true },
      { key: 'git_commit', label: '本地 Git 提交', effect: r.git_commit, configurable: true },
      { key: 'external_write', label: '外部写入与 Git Push', effect: r.external_write, configurable: true },
      { key: 'sensitive_resource', label: '敏感资源与越界路径（硬边界）', effect: r.sensitive_resource, configurable: false },
      { key: 'system_modify', label: '系统与规则修改（独立授权）', effect: r.system_modify, configurable: false },
    ]
  }

  private activeRememberedRules(): RememberedRuleItem[] {
    const list = this.task?.policy.remembered_rules ?? []
    const out: RememberedRuleItem[] = []
    for (let i = 0; i < list.length; i++) {
      if (!list[i].revoked) out.push(list[i])
    }
    return out
  }

  private reversedAuditLog(): AuditEntry[] {
    if (!this.task) return []
    const out: AuditEntry[] = []
    for (let i = this.task.audit_log.length - 1; i >= 0; i--) out.push(this.task.audit_log[i])
    return out
  }

  private reversedCoordMessages(): CoordinatorMessageItem[] {
    const out: CoordinatorMessageItem[] = []
    for (let i = this.coordMessages.length - 1; i >= 0; i--) out.push(this.coordMessages[i])
    return out
  }

  // ---- Unified UI Helpers ----

  @Builder
  keycapBadge(label: string) {
    Text(label)
      .fontSize(10)
      .fontFamily(MONO_FONT)
      .fontWeight(FontWeight.Medium)
      .fontColor(this.palette().kbdText)
      .backgroundColor(this.palette().kbdBg)
      .border({ width: 1, color: this.palette().kbdBorder })
      .padding({ left: 5, right: 5, top: 1, bottom: 1 })
      .borderRadius(5)
  }

  // ---- Top Bar: Project & Task + Peripheral/Status + Apps & Native Desktop + Tiling ----

  @Builder
  topBar() {
    Column({ space: 6 }) {
      Row({ space: 6 }) {
        if (this.viewMode === 'task' && this.coordinatorEnabled) {
          Button('← 总管')
            .id('btn_back_coordinator')
            .height(32)
            .fontSize(12)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.palette().accentText)
            .backgroundColor(this.palette().accentBg)
            .borderRadius(16)
            .padding({ left: 10, right: 10 })
            .onClick(() => this.returnToCoordinator())
        }

        // Clear Project & Task identity (1-tap switches workspace)
        Column({ space: 2 }) {
          Row({ space: 6 }) {
            Text(this.viewMode === 'coordinator'
              ? '总管对话'
              : `项目 ${this.task?.project ?? '未选择'}`)
              .id('text_header_project')
              .fontSize(15)
              .fontWeight(FontWeight.Bold)
              .fontColor(this.palette().text)
              .maxLines(1)

            Text(this.viewMode === 'coordinator'
              ? (this.coordTasks.length > 0 ? `${this.coordTasks.length} 项任务` : '无任务')
              : (this.task ? this.task.title : '无任务'))
              .id('text_header_task')
              .fontSize(12)
              .fontWeight(FontWeight.Medium)
              .fontColor(this.palette().accentText)
              .backgroundColor(this.palette().accentBg)
              .padding({ left: 8, right: 8, top: 2, bottom: 2 })
              .borderRadius(9)
              .maxLines(1)

            if (this.task && this.viewMode === 'task') {
              Text(this.statusLabel(this.task.status))
                .id('badge_task_status')
                .fontSize(11)
                .fontWeight(FontWeight.Medium)
                .fontColor(this.statusColor(this.task.status))
                .backgroundColor(this.statusBg(this.task.status))
                .padding({ left: 7, right: 7, top: 2, bottom: 2 })
                .borderRadius(9)
            }

            if (this.isOfflineEffective()) {
              Text('无网络 · 离线')
                .id('badge_offline')
                .fontSize(10)
                .fontWeight(FontWeight.Bold)
                .fontColor(this.palette().danger)
                .backgroundColor(this.palette().dangerBg)
                .padding({ left: 6, right: 6, top: 2, bottom: 2 })
                .borderRadius(8)
            }

            if (this.isCandidateRuntime()) {
              Text(`候选版 · ${DESKTOP_RELEASE_TAG}`)
                .id('badge_candidate_channel')
                .fontSize(10)
                .fontWeight(FontWeight.Bold)
                .fontColor('#FFFFFF')
                .backgroundColor(this.palette().warn)
                .padding({ left: 6, right: 6, top: 2, bottom: 2 })
                .borderRadius(8)
            }

            if (this.pendingConfirmCount() > 0 || this.coordCounts.waiting_human > 0) {
              Text(`待确认 ${Math.max(this.pendingConfirmCount(), this.coordCounts.waiting_human)}`)
                .id('badge_pending_confirm')
                .fontSize(10)
                .fontWeight(FontWeight.Bold)
                .fontColor(this.palette().warn)
                .backgroundColor(this.palette().warnBg)
                .padding({ left: 6, right: 6, top: 2, bottom: 2 })
                .borderRadius(8)
            }
          }

          Row({ space: 6 }) {
            Text(this.keyboardConnected
              ? `外接键盘已连接 · 焦点:${paneDisplayName(this.focusedPane)}`
              : '纯触控 · 首屏仅显示 AI 对话')
              .id('text_keyboard_status')
              .fontSize(11)
              .fontColor(this.keyboardConnected ? this.palette().ok : this.palette().textMuted)
              .maxLines(1)
            if (this.task && this.viewMode === 'task') {
              Text(`· 分支 ${this.task.task_branch ?? this.task.branch}${this.ptyAlive ? ` · 终端 PID ${this.ptyPid}` : ''}`)
                .fontSize(11)
                .fontFamily(MONO_FONT)
                .fontColor(this.palette().textMuted)
                .maxLines(1)
            }
          }
        }
        .alignItems(HorizontalAlign.Start)
        .layoutWeight(1)
        .onClick(() => { this.showTaskSwitcher = !this.showTaskSwitcher })

        Button(this.tiledMode ? '收起平铺' : '平铺工具')
          .id('btn_toggle_tiling')
          .height(32)
          .fontSize(12)
          .fontWeight(FontWeight.Bold)
          .fontColor(this.tiledMode ? '#FFFFFF' : this.palette().accentText)
          .backgroundColor(this.tiledMode ? this.palette().accent : this.palette().accentBg)
          .borderRadius(16)
          .padding({ left: 10, right: 10 })
          .keyboardShortcut('t', [ModifierKey.CTRL], () => this.executeShortcutAction('toggle_tiling'))
          .onClick(() => this.setTilingExplicit(!this.tiledMode, []))

        Button('改桌面')
          .id('btn_self_modify_desktop')
          .height(32)
          .fontSize(12)
          .fontWeight(FontWeight.Medium)
          .fontColor(this.palette().warn)
          .backgroundColor(this.palette().warnBg)
          .borderRadius(16)
          .padding({ left: 9, right: 9 })
          .onClick(() => this.openDesktopSelfMod())

        Button('快捷键')
          .id('btn_shortcuts')
          .height(32)
          .fontSize(12)
          .fontColor(this.palette().text)
          .backgroundColor(this.palette().surfaceAlt)
          .borderRadius(16)
          .padding({ left: 9, right: 9 })
          .keyboardShortcut('/', [ModifierKey.CTRL], () => this.executeShortcutAction('toggle_shortcuts'))
          .onClick(() => this.executeShortcutAction('toggle_shortcuts'))

        Button('应用')
          .id('btn_apps_drawer')
          .height(32)
          .fontSize(12)
          .fontColor(this.palette().text)
          .backgroundColor(this.palette().surfaceAlt)
          .borderRadius(16)
          .padding({ left: 9, right: 9 })
          .keyboardShortcut('g', [ModifierKey.CTRL], () => this.executeShortcutAction('open_apps'))
          .onClick(() => this.executeShortcutAction('open_apps'))

        if (this.isLandscape()) {
          Button('原桌面')
            .id('btn_native_desktop')
            .height(32)
            .fontSize(12)
            .fontColor(this.palette().text)
            .backgroundColor(this.palette().surfaceAlt)
            .borderRadius(16)
            .padding({ left: 9, right: 9 })
            .onClick(() => this.openNativeDesktop())
        }

        Button(this.isDark() ? '浅色' : '深色')
          .id('btn_toggle_theme')
          .height(32)
          .fontSize(12)
          .fontColor(this.palette().text)
          .backgroundColor(this.palette().surfaceAlt)
          .borderRadius(16)
          .padding({ left: 9, right: 9 })
          .onClick(() => {
            this.forcedTheme = this.isDark() ? 'light' : 'dark'
          })
      }
      .width('100%')

      if (this.daemonError.length > 0) {
        Row({ space: 8 }) {
          Text(`故障恢复：${this.daemonError}`)
            .id('text_daemon_error')
            .fontSize(11)
            .fontColor(this.palette().danger)
            .layoutWeight(1)
          Button('重试重连')
            .id('btn_recover_daemon')
            .height(26)
            .fontSize(11)
            .fontColor('#FFFFFF')
            .backgroundColor(this.palette().danger)
            .borderRadius(8)
            .onClick(() => {
              this.syncDesktopState(false)
              this.refreshAll()
              this.recoverCurrentTask()
            })
        }
        .width('100%')
        .padding({ left: 10, right: 10, top: 5, bottom: 5 })
        .backgroundColor(this.palette().dangerBg)
        .borderRadius(8)
      }

      if (this.powerStatus && (this.powerStatus.simulated.active ||
        this.powerStatus.effective.system_suspended ||
        this.powerStatus.effective.low_battery ||
        this.powerStatus.effective.thermal_limited ||
        (this.powerStatus.task_counts?.paused_power ?? 0) > 0 ||
        (this.powerStatus.task_counts?.paused_suspend ?? 0) > 0)) {
        Row({ space: 6 }) {
          Text(this.powerStatus.effective.summary_zh)
            .fontSize(11)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.powerStatus.effective.system_suspended || this.powerStatus.effective.low_battery || this.powerStatus.effective.thermal_limited
              ? this.palette().danger
              : (this.powerStatus.effective.power_source === 'ac' ? this.palette().ok : this.palette().warn))
            .maxLines(1)
            .layoutWeight(1)
          Text(this.telemetryOriginLabel(this.powerStatus.effective.telemetry_origin))
            .fontSize(10)
            .fontColor(this.palette().accentText)
            .backgroundColor(this.palette().accentBg)
            .padding({ left: 6, right: 6, top: 2, bottom: 2 })
            .borderRadius(6)
          if (!this.powerStatus.effective.background_execution_guaranteed) {
            Text('不保证后台永不中断')
              .fontSize(10)
              .fontColor(this.palette().warn)
              .backgroundColor(this.palette().warnBg)
              .padding({ left: 6, right: 6, top: 2, bottom: 2 })
              .borderRadius(6)
          }
        }
        .width('100%')
        .padding({ left: 10, right: 10, top: 5, bottom: 5 })
        .backgroundColor(this.powerStatus.effective.system_suspended || this.powerStatus.effective.low_battery || this.powerStatus.effective.thermal_limited
          ? this.palette().dangerBg : this.palette().surfaceAlt)
        .borderRadius(8)
        .onClick(() => { this.showPowerModal = true })
      }

      if (this.isOfflineEffective()) {
        Text('当前处于无网络状态：远程模型对话暂不可用，但本机文件编辑、持久终端、Git Diff、测试与运行预览均保持可用。')
          .id('text_offline_banner')
          .fontSize(11)
          .fontColor(this.palette().warn)
          .width('100%')
          .padding({ left: 10, right: 10, top: 5, bottom: 5 })
          .backgroundColor(this.palette().warnBg)
          .borderRadius(8)
      }

      if (this.desktopNotice.length > 0) {
        Row({ space: 6 }) {
          Text(this.desktopNotice)
            .id('text_desktop_notice')
            .fontSize(11)
            .fontColor(this.palette().accentText)
            .layoutWeight(1)
            .maxLines(2)
          Text('✕')
            .fontSize(11)
            .fontColor(this.palette().textMuted)
            .padding({ left: 6, right: 4 })
            .onClick(() => { this.desktopNotice = '' })
        }
        .width('100%')
        .padding({ left: 10, right: 10, top: 5, bottom: 5 })
        .backgroundColor(this.palette().accentBg)
        .borderRadius(8)
      }
    }
    .width('100%')
    .padding({ left: 12, right: 12, top: 8, bottom: 8 })
    .backgroundColor(this.palette().surface)
    .border({ width: { bottom: 1 }, color: this.palette().border })
  }

  // ---- Compact Touch & Keyboard Tool Strip (Always Reachable, Never Auto-Opens Panes) ----

  @Builder
  toolStrip() {
    Scroll() {
      Row({ space: 6 }) {
        Button(this.hasPane('terminal') && this.tiledMode ? '终端 ●' : '终端')
          .id('btn_tool_terminal')
          .height(30)
          .fontSize(11)
          .fontWeight(FontWeight.Medium)
          .fontColor(this.hasPane('terminal') && this.tiledMode ? '#FFFFFF' : this.palette().text)
          .backgroundColor(this.hasPane('terminal') && this.tiledMode ? this.palette().accent : this.palette().surfaceAlt)
          .borderRadius(15)
          .padding({ left: 10, right: 10 })
          .keyboardShortcut('1', [ModifierKey.CTRL], () => this.executeShortcutAction('pane_terminal'))
          .onClick(() => this.togglePaneInTile('terminal'))

        Button(this.hasPane('editor') && this.tiledMode ? '编辑器 ●' : '编辑器')
          .id('btn_tool_editor')
          .height(30)
          .fontSize(11)
          .fontWeight(FontWeight.Medium)
          .fontColor(this.hasPane('editor') && this.tiledMode ? '#FFFFFF' : this.palette().text)
          .backgroundColor(this.hasPane('editor') && this.tiledMode ? this.palette().accent : this.palette().surfaceAlt)
          .borderRadius(15)
          .padding({ left: 10, right: 10 })
          .keyboardShortcut('2', [ModifierKey.CTRL], () => this.executeShortcutAction('pane_editor'))
          .onClick(() => this.togglePaneInTile('editor'))

        Button(this.hasPane('diff') && this.tiledMode ? 'Diff ●' : 'Diff')
          .id('btn_tool_diff')
          .height(30)
          .fontSize(11)
          .fontWeight(FontWeight.Medium)
          .fontColor(this.hasPane('diff') && this.tiledMode ? '#FFFFFF' : this.palette().text)
          .backgroundColor(this.hasPane('diff') && this.tiledMode ? this.palette().accent : this.palette().surfaceAlt)
          .borderRadius(15)
          .padding({ left: 10, right: 10 })
          .keyboardShortcut('3', [ModifierKey.CTRL], () => this.executeShortcutAction('pane_diff'))
          .onClick(() => this.togglePaneInTile('diff'))

        Button(this.hasPane('preview') && this.tiledMode ? '运行预览 ●' : '运行预览')
          .id('btn_tool_preview')
          .height(30)
          .fontSize(11)
          .fontWeight(FontWeight.Medium)
          .fontColor(this.hasPane('preview') && this.tiledMode ? '#FFFFFF' : this.palette().text)
          .backgroundColor(this.hasPane('preview') && this.tiledMode ? this.palette().accent : this.palette().surfaceAlt)
          .borderRadius(15)
          .padding({ left: 10, right: 10 })
          .keyboardShortcut('4', [ModifierKey.CTRL], () => this.executeShortcutAction('pane_preview'))
          .onClick(() => this.togglePaneInTile('preview'))

        Button('四窗平铺')
          .id('btn_tool_tile_all')
          .height(30)
          .fontSize(11)
          .fontColor(this.palette().accentText)
          .backgroundColor(this.palette().accentBg)
          .borderRadius(15)
          .padding({ left: 10, right: 10 })
          .onClick(() => this.setTilingExplicit(true, ['terminal', 'editor', 'diff', 'preview']))

        Button('切换任务')
          .id('btn_tool_switcher')
          .height(30)
          .fontSize(11)
          .fontColor(this.palette().text)
          .backgroundColor(this.palette().surfaceAlt)
          .borderRadius(15)
          .padding({ left: 10, right: 10 })
          .keyboardShortcut('k', [ModifierKey.CTRL], () => this.executeShortcutAction('open_switcher'))
          .onClick(() => { this.showTaskSwitcher = true })

        if (this.task) {
          Button('服务日志')
            .id('btn_tool_service')
            .height(30)
            .fontSize(11)
            .fontColor(this.webService?.status === 'running' ? this.palette().ok : this.palette().text)
            .backgroundColor(this.webService?.status === 'running' ? this.palette().okBg : this.palette().surfaceAlt)
            .borderRadius(15)
            .padding({ left: 10, right: 10 })
            .onClick(() => {
              this.showServiceModal = true
              if (this.task) this.refreshWebService(this.task.project)
            })
        }

        if (this.webService && this.webService.url.length > 0) {
          Button('设备浏览器')
            .id('btn_header_open_browser')
            .height(30)
            .fontSize(11)
            .fontWeight(FontWeight.Medium)
            .fontColor('#FFFFFF')
            .backgroundColor(this.palette().accent)
            .borderRadius(15)
            .padding({ left: 10, right: 10 })
            .onClick(() => this.openDeviceBrowser())
        }

        if (this.task) {
          Button('授权审计')
            .id('btn_tool_policy')
            .height(30)
            .fontSize(11)
            .fontColor(this.palette().text)
            .backgroundColor(this.palette().surfaceAlt)
            .borderRadius(15)
            .padding({ left: 10, right: 10 })
            .onClick(() => { this.showPolicyModal = true })
        }

        if (this.powerStatus) {
          Button('供电锁屏')
            .id('btn_tool_power')
            .height(30)
            .fontSize(11)
            .fontColor(this.powerStatus.effective.low_battery || this.powerStatus.effective.thermal_limited || this.powerStatus.effective.system_suspended
              ? this.palette().danger : this.palette().text)
            .backgroundColor(this.powerStatus.effective.low_battery || this.powerStatus.effective.thermal_limited || this.powerStatus.effective.system_suspended
              ? this.palette().dangerBg : this.palette().surfaceAlt)
            .borderRadius(15)
            .padding({ left: 10, right: 10 })
            .onClick(() => { this.showPowerModal = true })
        }

        if (this.coordConflicts.length > 0 || this.coordHandoffs.length > 0) {
          Button(`冲突转交 (${this.coordCounts.unresolved_conflicts + this.coordCounts.pending_handoffs})`)
            .id('btn_tool_conflicts')
            .height(30)
            .fontSize(11)
            .fontColor(this.palette().warn)
            .backgroundColor(this.palette().warnBg)
            .borderRadius(15)
            .padding({ left: 10, right: 10 })
            .onClick(() => { this.showConflictsModal = true })
        }

        if (this.keyboardConnected) {
          this.keycapBadge('Ctrl+T 平铺')
          this.keycapBadge('Ctrl+1-4 工具')
          this.keycapBadge('Ctrl+/ 快捷键')
        }
      }
    }
    .scrollable(ScrollDirection.Horizontal)
    .scrollBar(BarState.Off)
    .align(Alignment.Start)
    .width('100%')
  }

  // ---- Coordinator Conversation View (Cold Boot First Screen = Conversation Only) ----

  @Builder
  coordinatorConversationPane() {
    Column({ space: 10 }) {
      Scroll() {
        Column({ space: 10 }) {
          // First-open / Cold boot greeting card
          Column({ space: 4 }) {
            Row({ space: 6 }) {
              Text('开发桌面 · 总管对话')
                .fontSize(14)
                .fontWeight(FontWeight.Bold)
                .fontColor(this.palette().text)
                .layoutWeight(1)
              Text(this.isColdBootEntry ? '冷启动进入' : '上次现场恢复')
                .id('badge_entry_reason')
                .fontSize(10)
                .fontColor(this.palette().accentText)
                .backgroundColor(this.palette().accentBg)
                .padding({ left: 7, right: 7, top: 2, bottom: 2 })
                .borderRadius(8)
            }
            .width('100%')
            Text('纯触控首屏仅展示 AI 对话；插入键盘不会打断当前对话，按 Ctrl+T 或点「平铺工具」可随时展开当前任务的终端、编辑器、Diff 与运行预览。')
              .fontSize(12)
              .fontColor(this.palette().textMuted)
              .width('100%')
          }
          .alignItems(HorizontalAlign.Start)
          .width('100%')
          .padding(12)
          .backgroundColor(this.palette().surface)
          .border({ width: 1, color: this.palette().border })
          .borderRadius(12)

          // Waiting-on-human tasks highlighted for 1-tap takeover
          if (this.needsHumanTasks.length > 0) {
            Column({ space: 6 }) {
              Text(`待确认 / 需拍板任务 (${this.needsHumanTasks.length})`)
                .fontSize(13)
                .fontWeight(FontWeight.Bold)
                .fontColor(this.palette().warn)
              ForEach(this.needsHumanTasks, (wt: CoordinatorTaskCard) => {
                Row({ space: 8 }) {
                  Column({ space: 2 }) {
                    Text(`${wt.project} · ${wt.title}`)
                      .fontSize(12)
                      .fontWeight(FontWeight.Bold)
                      .fontColor(this.palette().text)
                    Text(wt.waiting_reason)
                      .fontSize(11)
                      .fontColor(this.palette().warn)
                      .maxLines(2)
                  }
                  .alignItems(HorizontalAlign.Start)
                  .layoutWeight(1)
                  Button('立即接手')
                    .id(`btn_open_waiting_${wt.task_id}`)
                    .height(30)
                    .fontSize(11)
                    .fontColor('#FFFFFF')
                    .backgroundColor(this.palette().warn)
                    .borderRadius(8)
                    .onClick(() => this.switchToTask(wt.task_id))
                }
                .width('100%')
                .padding(8)
                .backgroundColor(this.palette().surface)
                .borderRadius(8)
              }, (wt: CoordinatorTaskCard) => `wait-${wt.task_id}-${wt.status}`)
            }
            .alignItems(HorizontalAlign.Start)
            .width('100%')
            .padding(10)
            .backgroundColor(this.palette().warnBg)
            .border({ width: 1, color: this.palette().warn })
            .borderRadius(12)
          }

          // Empty state (无任务) OR active task cards
          if (this.coordTasks.length === 0 && this.tasks.length === 0) {
            Column({ space: 8 }) {
              Text('当前尚无任务')
                .id('text_empty_tasks')
                .fontSize(14)
                .fontWeight(FontWeight.Bold)
                .fontColor(this.palette().text)
              Text('在下方直接向总管发消息分派任务，或一键为当前项目创建任务工作区。所有项目代码与测试均在设备侧非特权沙箱运行。')
                .fontSize(12)
                .fontColor(this.palette().textMuted)
              Row({ space: 8 }) {
                if (this.projects.length > 0) {
                  Button(`为 ${this.projects[0].name} 新建任务`)
                    .id('btn_empty_create_task')
                    .height(34)
                    .fontSize(12)
                    .fontColor('#FFFFFF')
                    .backgroundColor(this.palette().accent)
                    .borderRadius(10)
                    .onClick(() => this.createTaskForProject(this.projects[0].name))
                }
                Button('派发并行任务')
                  .id('btn_empty_dispatch')
                  .height(34)
                  .fontSize(12)
                  .fontColor(this.palette().accentText)
                  .backgroundColor(this.palette().accentBg)
                  .borderRadius(10)
                  .onClick(() => this.dispatchDefaultParallelSet())
              }
            }
            .alignItems(HorizontalAlign.Start)
            .width('100%')
            .padding(14)
            .backgroundColor(this.palette().surface)
            .border({ width: 1, color: this.palette().border })
            .borderRadius(12)
          } else {
            Column({ space: 8 }) {
              Row({ space: 8 }) {
                Text('活跃任务会话（点击进入同一任务对话与按需平铺）')
                  .id('coord_task_header')
                  .fontSize(12)
                  .fontWeight(FontWeight.Bold)
                  .fontColor(this.palette().textMuted)
                  .layoutWeight(1)
                if (CONFIRM_SORT_ENTRY_ENABLED) {
                  Button(this.taskSortMode === 'confirm_first' ? CONFIRM_SORT_ACTIVE_LABEL : CONFIRM_SORT_BUTTON_LABEL)
                    .id('btn_confirm_sort_tasks')
                    .height(28)
                    .fontSize(11)
                    .fontWeight(FontWeight.Bold)
                    .fontColor(this.taskSortMode === 'confirm_first' ? '#FFFFFF' : this.palette().warn)
                    .backgroundColor(this.taskSortMode === 'confirm_first' ? this.palette().warn : this.palette().warnBg)
                    .borderRadius(8)
                    .padding({ left: 9, right: 9 })
                    .onClick(() => {
                      this.taskSortMode = this.taskSortMode === 'confirm_first' ? 'default' : 'confirm_first'
                    })
                }
              }
              .width('100%')
              .alignItems(VerticalAlign.Center)
              ForEach(this.orderedCoordTasks(), (card: CoordinatorTaskCard) => {
                Column({ space: 6 }) {
                  Row({ space: 8 }) {
                    Column({ space: 3 }) {
                      Row({ space: 6 }) {
                        Text(card.project)
                          .fontSize(11)
                          .fontWeight(FontWeight.Bold)
                          .fontColor(this.palette().accentText)
                          .backgroundColor(this.palette().accentBg)
                          .padding({ left: 6, right: 6, top: 1, bottom: 1 })
                          .borderRadius(6)
                        Text(card.title)
                          .fontSize(13)
                          .fontWeight(FontWeight.Bold)
                          .fontColor(this.palette().text)
                          .layoutWeight(1)
                          .maxLines(1)
                        Text(this.statusLabel(card.draining_to_pause ? 'draining_to_pause' : card.status))
                          .fontSize(10)
                          .fontColor(this.statusColor(card.draining_to_pause ? 'draining_to_pause' : card.status))
                          .backgroundColor(this.statusBg(card.draining_to_pause ? 'draining_to_pause' : card.status))
                          .padding({ left: 6, right: 6, top: 2, bottom: 2 })
                          .borderRadius(6)
                        if (CONFIRM_SORT_ENTRY_ENABLED && this.taskSortMode === 'confirm_first' && isTaskPendingConfirmation(card)) {
                          Text(CONFIRM_SORT_BADGE_TEXT)
                            .id(`badge_confirm_priority_${card.task_id}`)
                            .fontSize(10)
                            .fontWeight(FontWeight.Bold)
                            .fontColor('#FFFFFF')
                            .backgroundColor(this.palette().warn)
                            .padding({ left: 5, right: 5, top: 2, bottom: 2 })
                            .borderRadius(6)
                        }
                      }
                      .width('100%')
                      Text(`分支 ${card.task_branch} · ${card.real_progress_summary}`)
                        .fontSize(11)
                        .fontColor(this.palette().textMuted)
                        .maxLines(1)
                    }
                    .alignItems(HorizontalAlign.Start)
                    .layoutWeight(1)

                    Button('进入对话')
                      .id(`btn_open_task_${card.task_id}`)
                      .height(32)
                      .fontSize(12)
                      .fontColor('#FFFFFF')
                      .backgroundColor(this.palette().accent)
                      .borderRadius(8)
                      .onClick(() => this.switchToTask(card.task_id))
                  }
                  .width('100%')

                  if ((card.pause_reason ?? '').length > 0 || card.draining_to_pause) {
                    Column({ space: 2 }) {
                      Text(card.draining_to_pause
                        ? `收尾当前编译测试中：${card.pause_reason ?? ''}`
                        : `暂停原因：${card.pause_reason ?? ''}`)
                        .fontSize(11)
                        .fontWeight(FontWeight.Bold)
                        .fontColor(card.status === 'paused_suspend' || card.pause_reason_code === 'low_battery' || card.pause_reason_code === 'thermal_limit'
                          ? this.palette().danger : this.palette().warn)
                      if ((card.resume_hint ?? '').length > 0) {
                        Text(`恢复方式：${card.resume_hint}`)
                          .fontSize(11)
                          .fontColor(this.palette().text)
                      }
                    }
                    .alignItems(HorizontalAlign.Start)
                    .width('100%')
                    .padding(7)
                    .backgroundColor(card.status === 'paused_suspend' || card.pause_reason_code === 'low_battery' || card.pause_reason_code === 'thermal_limit'
                      ? this.palette().dangerBg : this.palette().warnBg)
                    .borderRadius(8)
                  }

                  if (card.status === 'paused_power' || card.status === 'paused_suspend' || card.status === 'paused_manual' || card.run_to_completion) {
                    Row({ space: 6 }) {
                      if (card.status === 'paused_power' || card.status === 'paused_suspend' || card.status === 'paused_manual') {
                        Button('恢复任务')
                          .id(`btn_resume_task_${card.task_id}`)
                          .height(28)
                          .fontSize(11)
                          .fontColor('#FFFFFF')
                          .backgroundColor(this.palette().ok)
                          .borderRadius(8)
                          .onClick(() => this.resumePausedTask(card.task_id))
                      }
                      if (card.status !== 'completed' && card.status !== 'cancelled') {
                        Button(card.run_to_completion ? '跑到完成:开' : '跑到完成')
                          .id(`btn_rtc_task_${card.task_id}`)
                          .height(28)
                          .fontSize(11)
                          .fontColor(card.run_to_completion ? '#FFFFFF' : this.palette().accentText)
                          .backgroundColor(card.run_to_completion ? this.palette().warn : this.palette().accentBg)
                          .borderRadius(8)
                          .onClick(() => this.toggleRunToCompletion(card.task_id, card.run_to_completion === true))
                      }
                    }
                    .width('100%')
                  }
                }
                .width('100%')
                .padding(10)
                .backgroundColor(this.palette().surface)
                .border({ width: 1, color: card.needs_human ? this.palette().warn : this.palette().border })
                .borderRadius(12)
              }, (card: CoordinatorTaskCard) => `${card.task_id}-${card.status}-${card.draining_to_pause ? 1 : 0}-${card.run_to_completion ? 1 : 0}-${card.updated_at}`)

              // Also list standalone (non-coordinator) tasks if present
              if (this.coordTasks.length === 0 && this.tasks.length > 0) {
                ForEach(this.tasks, (ts: TaskSummary) => {
                  Row({ space: 8 }) {
                    Column({ space: 2 }) {
                      Text(`${ts.project} · ${ts.title}`)
                        .fontSize(13)
                        .fontWeight(FontWeight.Bold)
                        .fontColor(this.palette().text)
                      Text(`分支 ${ts.task_branch ?? ts.branch} · ${this.statusLabel(ts.status)}`)
                        .fontSize(11)
                        .fontColor(this.palette().textMuted)
                    }
                    .alignItems(HorizontalAlign.Start)
                    .layoutWeight(1)
                    Button('进入对话')
                      .id(`btn_open_task_${ts.task_id}`)
                      .height(32)
                      .fontSize(12)
                      .fontColor('#FFFFFF')
                      .backgroundColor(this.palette().accent)
                      .borderRadius(8)
                      .onClick(() => this.switchToTask(ts.task_id))
                  }
                  .width('100%')
                  .padding(10)
                  .backgroundColor(this.palette().surface)
                  .border({ width: 1, color: this.palette().border })
                  .borderRadius(12)
                }, (ts: TaskSummary) => `ts-${ts.task_id}-${ts.updated_at}`)
              }
            }
            .alignItems(HorizontalAlign.Start)
            .width('100%')
          }

          // Coordinator conversation transcript
          if (this.coordMessages.length > 0) {
            Column({ space: 6 }) {
              Text('总管对话记录')
                .fontSize(12)
                .fontWeight(FontWeight.Bold)
                .fontColor(this.palette().textMuted)
              ForEach(this.reversedCoordMessages().slice(0, 8), (cm: CoordinatorMessageItem) => {
                Column({ space: 3 }) {
                  Text(cm.title)
                    .fontSize(12)
                    .fontWeight(FontWeight.Bold)
                    .fontColor(cm.role === 'user' ? this.palette().accent : this.palette().text)
                  Text(cm.text)
                    .fontSize(12)
                    .fontColor(this.palette().text)
                }
                .alignItems(HorizontalAlign.Start)
                .width('100%')
                .padding(10)
                .backgroundColor(this.palette().surface)
                .border({ width: 1, color: this.palette().border })
                .borderRadius(10)
              }, (cm: CoordinatorMessageItem) => `cm-${cm.seq}`)
            }
            .alignItems(HorizontalAlign.Start)
            .width('100%')
          }
        }
        .width('100%')
        .padding({ bottom: 8 })
      }
      .layoutWeight(1)
      .width('100%')
      .align(Alignment.TopStart)
      .scrollBar(BarState.Auto)

      if (this.coordNotice.length > 0) {
        Text(this.coordNotice)
          .fontSize(11)
          .fontColor(this.palette().accentText)
          .width('100%')
      }

      // Coordinator prompt composer
      Row({ space: 8 }) {
        TextInput({
          text: this.coordPromptInput,
          placeholder: '给总管下达目标，或点右侧派发并行任务…',
        })
          .id('input_coord_prompt')
          .layoutWeight(1)
          .height(42)
          .fontSize(13)
          .fontColor(this.palette().text)
          .placeholderColor(this.palette().textMuted)
          .backgroundColor(this.palette().surface)
          .border({ width: 1, color: this.palette().border })
          .borderRadius(12)
          .onChange((v: string) => { this.coordPromptInput = v })
          .onSubmit(() => this.dispatchDefaultParallelSet())

        Button('派发任务')
          .id('btn_dispatch_demo')
          .height(42)
          .fontSize(13)
          .fontWeight(FontWeight.Bold)
          .fontColor('#FFFFFF')
          .backgroundColor(this.palette().accent)
          .borderRadius(12)
          .padding({ left: 14, right: 14 })
          .onClick(() => this.dispatchDefaultParallelSet())
      }
      .width('100%')
    }
    .width('100%')
    .height('100%')
  }

  // ---- Task AI Conversation Pane (Draft + Cursor Preserved Across Rotate / Unplug / Switch) ----

  @Builder
  taskConversationPane() {
    Column({ space: 8 }) {
      if (this.tiledMode) {
        Row({ space: 6 }) {
          Text('AI 对话')
            .fontSize(12)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.focusedPane === 'chat' ? this.palette().accent : this.palette().text)
          if (this.focusedPane === 'chat') {
            Text('焦点')
              .fontSize(10)
              .fontColor('#FFFFFF')
              .backgroundColor(this.palette().accent)
              .padding({ left: 6, right: 6, top: 1, bottom: 1 })
              .borderRadius(6)
          }
          Blank()
          this.keycapBadge('Ctrl+0')
        }
        .width('100%')
      }

      // Paused / Draining power-aware status card
      if (this.task && (this.task.status === 'paused_power' || this.task.status === 'paused_suspend' ||
          this.task.status === 'paused_manual' || this.task.draining_to_pause)) {
        Column({ space: 5 }) {
          Text(`${this.statusLabel(this.task.draining_to_pause ? 'draining_to_pause' : this.task.status)} · ${this.task.pause_reason ?? this.task.waiting_reason ?? ''}`)
            .fontSize(12)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.task.status === 'paused_suspend' || this.task.pause_reason_code === 'low_battery' || this.task.pause_reason_code === 'thermal_limit'
              ? this.palette().danger : this.palette().warn)
          if ((this.task.resume_hint ?? '').length > 0) {
            Text(`恢复方式：${this.task.resume_hint}`)
              .fontSize(11)
              .fontColor(this.palette().text)
          }
          Row({ space: 8 }) {
            if (!this.task.draining_to_pause) {
              Button('恢复任务')
                .id('btn_resume_current_task')
                .height(28)
                .fontSize(11)
                .fontColor('#FFFFFF')
                .backgroundColor(this.palette().ok)
                .borderRadius(8)
                .onClick(() => this.resumePausedTask(this.task!.task_id))
            }
            Button(this.task.run_to_completion ? '关闭『跑到完成』' : '单项『跑到完成』')
              .id('btn_rtc_current_task')
              .height(28)
              .fontSize(11)
              .fontColor(this.task.run_to_completion ? '#FFFFFF' : this.palette().accentText)
              .backgroundColor(this.task.run_to_completion ? this.palette().warn : this.palette().accentBg)
              .borderRadius(8)
              .onClick(() => this.toggleRunToCompletion(this.task!.task_id, this.task!.run_to_completion === true))
          }
        }
        .alignItems(HorizontalAlign.Start)
        .width('100%')
        .padding(9)
        .backgroundColor(this.task.status === 'paused_suspend' || this.task.pause_reason_code === 'low_battery' || this.task.pause_reason_code === 'thermal_limit'
          ? this.palette().dangerBg : this.palette().warnBg)
        .border({
          width: 1,
          color: this.task.status === 'paused_suspend' || this.task.pause_reason_code === 'low_battery' || this.task.pause_reason_code === 'thermal_limit'
            ? this.palette().danger : this.palette().warn,
        })
        .borderRadius(10)
      }

      // Pending confirmations surfaced inline
      if (this.task && this.pendingConfirmCount() > 0) {
        Column({ space: 6 }) {
          ForEach(this.task.pending_confirmations, (pc: PendingConfirmationItem) => {
            if (pc.status === 'pending') {
              Column({ space: 5 }) {
                Row({ space: 6 }) {
                  Text(`待人工确认 · ${pc.category_zh}`)
                    .fontSize(12)
                    .fontWeight(FontWeight.Bold)
                    .fontColor(this.palette().warn)
                    .layoutWeight(1)
                  Text(`分支 ${pc.scope_branch ?? this.task?.branch ?? ''}`)
                    .fontSize(10)
                    .fontFamily(MONO_FONT)
                    .fontColor(this.palette().textMuted)
                }
                .width('100%')
                Text(pc.command)
                  .fontSize(11)
                  .fontFamily(MONO_FONT)
                  .fontColor(this.palette().text)
                  .padding(6)
                  .width('100%')
                  .backgroundColor(this.palette().codeBg)
                  .borderRadius(6)
                Text(pc.reason)
                  .fontSize(11)
                  .fontColor(this.palette().textMuted)
                Row({ space: 6 }) {
                  Button('仅允许本次')
                    .id(`btn_confirm_once_${pc.id}`)
                    .height(28)
                    .fontSize(11)
                    .fontColor('#FFFFFF')
                    .backgroundColor(this.palette().accent)
                    .borderRadius(8)
                    .onClick(() => this.resolveConfirmation(pc.id, 'approve_once'))
                  if (pc.rememberable !== false) {
                    Button('本项目记住')
                      .id(`btn_confirm_remember_${pc.id}`)
                      .height(28)
                      .fontSize(11)
                      .fontColor(this.palette().ok)
                      .backgroundColor(this.palette().okBg)
                      .borderRadius(8)
                      .onClick(() => this.resolveConfirmation(pc.id, 'remember_project'))
                  }
                  Button('拒绝')
                    .id(`btn_confirm_reject_${pc.id}`)
                    .height(28)
                    .fontSize(11)
                    .fontColor(this.palette().danger)
                    .backgroundColor(this.palette().dangerBg)
                    .borderRadius(8)
                    .onClick(() => this.resolveConfirmation(pc.id, 'reject'))
                }
              }
              .alignItems(HorizontalAlign.Start)
              .width('100%')
              .padding(9)
              .backgroundColor(this.palette().warnBg)
              .border({ width: 1, color: this.palette().warn })
              .borderRadius(10)
            }
          }, (pc: PendingConfirmationItem) => `${pc.id}-${pc.status}`)
        }
        .width('100%')
      }

      // Conversation messages list
      Scroll(this.chatScroller) {
        Column({ space: 8 }) {
          if (!this.task) {
            Text('请选择或创建一个任务开始对话。')
              .fontSize(13)
              .fontColor(this.palette().textMuted)
              .padding(14)
          } else if (this.task.messages.length === 0) {
            Column({ space: 4 }) {
              Text(`任务已就绪 · ${this.task.project}`)
                .fontSize(13)
                .fontWeight(FontWeight.Bold)
                .fontColor(this.palette().text)
              Text(`工作区 ${this.task.evidence.workspace_path}（分支 ${this.task.task_branch ?? this.task.branch}）。输入需求与 AI 对话，或按 Ctrl+T / 点击下方工具条按需平铺终端、编辑器、Diff 与运行预览。`)
                .fontSize(12)
                .fontColor(this.palette().textMuted)
            }
            .alignItems(HorizontalAlign.Start)
            .width('100%')
            .padding(12)
            .backgroundColor(this.palette().surface)
            .border({ width: 1, color: this.palette().border })
            .borderRadius(10)
          } else {
            ForEach(this.task.messages, (msg: ChatMessageItem) => {
              Column({ space: 3 }) {
                Row({ space: 6 }) {
                  Text(msg.title || (msg.role === 'user' ? '开发者' : 'AI 助手'))
                    .fontSize(11)
                    .fontWeight(FontWeight.Bold)
                    .fontColor(msg.role === 'user' ? this.palette().userText : this.palette().accentText)
                    .layoutWeight(1)
                  if (msg.exit_code >= 0) {
                    Text(`exit ${msg.exit_code}`)
                      .fontSize(10)
                      .fontFamily(MONO_FONT)
                      .fontColor(msg.exit_code === 0 ? this.palette().ok : this.palette().danger)
                  }
                }
                .width('100%')
                Text(msg.text)
                  .fontSize(12)
                  .fontColor(msg.role === 'user' ? this.palette().userText : this.palette().text)
                  .width('100%')
              }
              .alignItems(HorizontalAlign.Start)
              .width('100%')
              .padding(10)
              .backgroundColor(msg.role === 'user' ? this.palette().userBubble : this.palette().surface)
              .border({ width: msg.role === 'user' ? 0 : 1, color: this.palette().border })
              .borderRadius(10)
            }, (msg: ChatMessageItem) => `${this.task?.task_id ?? ''}-m-${msg.seq}`)
          }
        }
        .width('100%')
      }
      .layoutWeight(1)
      .width('100%')
      .align(Alignment.TopStart)
      .scrollBar(BarState.Auto)

      // Draft composer with cursor tracking (strictly per-task!)
      Column({ space: 5 }) {
        Row({ space: 6 }) {
          Text(`草稿 · 光标 ${this.draftCursor}`)
            .id('text_draft_cursor')
            .fontSize(10)
            .fontFamily(MONO_FONT)
            .fontColor(this.palette().textMuted)
            .layoutWeight(1)
          if (this.running && this.task) {
            Button('停止')
              .id('btn_stop_turn')
              .height(26)
              .fontSize(11)
              .fontColor('#FFFFFF')
              .backgroundColor(this.palette().danger)
              .borderRadius(8)
              .onClick(() => this.stopSpecificTask(this.task!.task_id))
          }
        }
        .width('100%')

        Row({ space: 8 }) {
          TextArea({
            text: this.promptText,
            placeholder: this.networkOffline
              ? '当前离线（草稿会保留，本地编辑器/终端/Diff/预览可用）…'
              : '对当前任务发消息（旋转、插拔键盘、切任务均保留草稿与光标）…',
            controller: this.chatInputController,
          })
            .id('input_task_draft')
            .layoutWeight(1)
            .height(54)
            .fontSize(13)
            .fontColor(this.palette().text)
            .placeholderColor(this.palette().textMuted)
            .backgroundColor(this.palette().surface)
            .border({ width: 1, color: this.focusedPane === 'chat' ? this.palette().focusRing : this.palette().border })
            .borderRadius(10)
            .onFocus(() => {
              this.focusedPane = 'chat'
              this.draftInputFocused = true
            })
            .onBlur(() => { this.draftInputFocused = false })
            .onChange((v: string) => {
              if (v !== this.promptText) {
                this.promptText = v
                this.schedulePersistDesktopState()
              }
            })
            .onTextSelectionChange((_start: number, end: number) => {
              if (this.draftInputFocused && !this.restoringCursor) {
                this.draftCursor = end
                this.schedulePersistDesktopState()
              }
            })

          Button('发送')
            .id('btn_send_prompt')
            .height(54)
            .fontSize(13)
            .fontWeight(FontWeight.Bold)
            .fontColor('#FFFFFF')
            .backgroundColor(this.networkOffline ? this.palette().textMuted : this.palette().accent)
            .borderRadius(10)
            .padding({ left: 14, right: 14 })
            .onClick(() => this.sendPrompt())
        }
        .width('100%')
      }
      .width('100%')
    }
    .width('100%')
    .height('100%')
    .padding(this.tiledMode ? 8 : 0)
    .backgroundColor(this.tiledMode && this.focusedPane === 'chat' ? this.palette().focusBg : Color.Transparent)
    .border({
      width: this.tiledMode ? (this.focusedPane === 'chat' ? 2 : 1) : 0,
      color: this.focusedPane === 'chat' ? this.palette().focusRing : this.palette().border,
    })
    .borderRadius(this.tiledMode ? 12 : 0)
  }

  // ---- Tiled Tool Pane 1: Persistent Per-Task PTY Terminal ----

  @Builder
  tiledTerminalPane() {
    Column({ space: 6 }) {
      Row({ space: 4 }) {
        Text('终端')
          .fontSize(12)
          .fontWeight(FontWeight.Bold)
          .fontColor(this.focusedPane === 'terminal' ? this.palette().accent : this.palette().text)
        Text(this.ptyAlive ? `PID ${this.ptyPid}` : '待启动')
          .id('badge_pty_pid')
          .fontSize(10)
          .fontFamily(MONO_FONT)
          .fontColor(this.ptyAlive ? this.palette().ok : this.palette().textMuted)
          .backgroundColor(this.ptyAlive ? this.palette().okBg : this.palette().surfaceAlt)
          .padding({ left: 5, right: 5, top: 2, bottom: 2 })
          .borderRadius(6)
        if (this.ptyLastExit >= 0) {
          Text(`rc=${this.ptyLastExit}`)
            .id('badge_pty_exit')
            .fontSize(10)
            .fontFamily(MONO_FONT)
            .fontColor(this.ptyLastExit === 0 ? this.palette().ok : this.palette().danger)
        }
        Blank()
        this.keycapBadge(paneShortcutHint('terminal'))
        Button('测试')
          .id('btn_pty_run_test')
          .height(24)
          .fontSize(10)
          .fontColor('#FFFFFF')
          .backgroundColor(this.palette().accent)
          .borderRadius(6)
          .padding({ left: 7, right: 7 })
          .keyboardShortcut('r', [ModifierKey.CTRL], () => this.executeShortcutAction('run_tests'))
          .onClick(() => this.runTaskPtyCommand(this.task?.evidence.test_command || 'zig build test'))
        Button('中断')
          .id('btn_pty_ctrl_c')
          .height(24)
          .fontSize(10)
          .fontColor(this.palette().danger)
          .backgroundColor(this.palette().dangerBg)
          .borderRadius(6)
          .padding({ left: 7, right: 7 })
          .onClick(() => this.sendPtyInterrupt())
      }
      .width('100%')

      Scroll(this.terminalScroller) {
        Text(this.ptyOutput.length > 0
          ? this.ptyOutput
          : `任务 ${this.task?.task_id ?? ''} 独立持久终端已就绪（非特权沙箱 ${this.task?.evidence.workspace_path ?? ''}）。\n输入命令运行，进程 PID 与环境变量在旋转、拔键盘、切任务期间保持存活。`)
          .id('text_pty_output')
          .fontSize(11)
          .fontFamily(MONO_FONT)
          .fontColor(this.palette().text)
          .width('100%')
      }
      .layoutWeight(1)
      .width('100%')
      .align(Alignment.TopStart)
      .padding(8)
      .backgroundColor(this.palette().codeBg)
      .borderRadius(8)
      .scrollBar(BarState.Auto)

      if (this.terminalNotice.length > 0) {
        Text(this.terminalNotice)
          .id('text_pty_notice')
          .fontSize(10)
          .fontColor(this.palette().accentText)
          .width('100%')
          .maxLines(1)
      }

      Row({ space: 6 }) {
        TextInput({
          text: this.terminalInput,
          placeholder: '输入命令，例如 zig build test 或 echo $$',
          controller: this.terminalInputController,
        })
          .id('input_pty_cmd')
          .layoutWeight(1)
          .height(34)
          .fontSize(12)
          .fontFamily(MONO_FONT)
          .fontColor(this.palette().text)
          .placeholderColor(this.palette().textMuted)
          .backgroundColor(this.palette().surfaceAlt)
          .borderRadius(8)
          .onFocus(() => { this.focusedPane = 'terminal' })
          .onChange((v: string) => {
            this.terminalInput = v
            this.schedulePersistDesktopState()
          })
          .onTextSelectionChange((_s: number, e: number) => {
            this.terminalCursor = e
          })
          .onSubmit(() => this.runTaskPtyCommand())

        Button('执行')
          .id('btn_pty_exec')
          .height(34)
          .fontSize(12)
          .fontColor('#FFFFFF')
          .backgroundColor(this.palette().accent)
          .borderRadius(8)
          .onClick(() => this.runTaskPtyCommand())
      }
      .width('100%')
    }
    .width('100%')
    .height('100%')
    .padding(8)
    .backgroundColor(this.focusedPane === 'terminal' ? this.palette().focusBg : this.palette().surface)
    .border({
      width: this.focusedPane === 'terminal' ? 2 : 1,
      color: this.focusedPane === 'terminal' ? this.palette().focusRing : this.palette().border,
    })
    .borderRadius(12)
    .onClick(() => { this.focusedPane = 'terminal' })
  }

  // ---- Tiled Tool Pane 2: Real Workspace File Editor ----

  @Builder
  tiledEditorPane() {
    Column({ space: 6 }) {
      Row({ space: 6 }) {
        Text('真实文件编辑器')
          .fontSize(12)
          .fontWeight(FontWeight.Bold)
          .fontColor(this.focusedPane === 'editor' ? this.palette().accent : this.palette().text)
        if (this.editorFile.length > 0) {
          Text(this.editorFile + (this.editorDirty ? ' ●' : ''))
            .id('text_editor_filename')
            .fontSize(11)
            .fontFamily(MONO_FONT)
            .fontColor(this.editorDirty ? this.palette().warn : this.palette().accentText)
            .maxLines(1)
        }
        Blank()
        Text(`光标 ${this.editorCursor}`)
          .id('text_editor_cursor')
          .fontSize(10)
          .fontFamily(MONO_FONT)
          .fontColor(this.palette().textMuted)
        this.keycapBadge(paneShortcutHint('editor'))
        Button('保存')
          .id('btn_editor_save')
          .height(24)
          .fontSize(10)
          .fontColor('#FFFFFF')
          .backgroundColor(this.editorDirty ? this.palette().ok : this.palette().accent)
          .borderRadius(6)
          .keyboardShortcut('s', [ModifierKey.CTRL], () => this.executeShortcutAction('save_editor'))
          .onClick(() => this.saveEditorFile())
        if (this.editorDirty) {
          Button('还原')
            .id('btn_editor_revert')
            .height(24)
            .fontSize(10)
            .fontColor(this.palette().text)
            .backgroundColor(this.palette().surfaceAlt)
            .borderRadius(6)
            .onClick(() => this.revertEditorBuffer())
        }
      }
      .width('100%')

      // File selector strip
      Scroll() {
        Row({ space: 5 }) {
          ForEach(this.workspaceFiles.slice(0, 24), (wf: WorkspaceFileItem) => {
            Button(wf.path + (wf.modified ? ' *' : ''))
              .height(24)
              .fontSize(10)
              .fontFamily(MONO_FONT)
              .fontColor(this.editorFile === wf.path ? '#FFFFFF' : this.palette().text)
              .backgroundColor(this.editorFile === wf.path ? this.palette().accent : this.palette().surfaceAlt)
              .borderRadius(6)
              .padding({ left: 8, right: 8 })
              .onClick(() => this.openEditorFile(wf.path))
          }, (wf: WorkspaceFileItem) => `${wf.path}-${wf.modified}`)
        }
      }
      .scrollable(ScrollDirection.Horizontal)
      .scrollBar(BarState.Off)
      .align(Alignment.Start)
      .width('100%')

      TextArea({
        text: this.editorBuffer,
        placeholder: '从上方选择任务工作区内的真实源码文件进行编辑…',
        controller: this.editorController,
      })
        .id('input_editor_content')
        .layoutWeight(1)
        .width('100%')
        .fontSize(11)
        .fontFamily(MONO_FONT)
        .fontColor(this.palette().text)
        .backgroundColor(this.palette().codeBg)
        .borderRadius(8)
        .onFocus(() => {
          this.focusedPane = 'editor'
          this.editorInputFocused = true
        })
        .onBlur(() => { this.editorInputFocused = false })
        .onChange((v: string) => {
          if (v !== this.editorBuffer) {
            this.editorBuffer = v
            this.editorDirty = (v !== this.editorSavedContent)
            this.schedulePersistDesktopState()
          }
        })
        .onTextSelectionChange((_start: number, end: number) => {
          if (this.editorInputFocused && !this.restoringCursor) {
            this.editorCursor = end
            this.schedulePersistDesktopState()
          }
        })

      if (this.editorNotice.length > 0) {
        Text(this.editorNotice)
          .id('text_editor_notice')
          .fontSize(10)
          .fontColor(this.palette().accentText)
          .width('100%')
          .maxLines(1)
      }
    }
    .width('100%')
    .height('100%')
    .padding(8)
    .backgroundColor(this.focusedPane === 'editor' ? this.palette().focusBg : this.palette().surface)
    .border({
      width: this.focusedPane === 'editor' ? 2 : 1,
      color: this.focusedPane === 'editor' ? this.palette().focusRing : this.palette().border,
    })
    .borderRadius(12)
    .onClick(() => { this.focusedPane = 'editor' })
  }

  // ---- Tiled Tool Pane 3: Live Unified Git Diff + Test Evidence ----

  @Builder
  tiledDiffPane() {
    Column({ space: 6 }) {
      Row({ space: 6 }) {
        Text('Git Diff 与测试')
          .fontSize(12)
          .fontWeight(FontWeight.Bold)
          .fontColor(this.focusedPane === 'diff' ? this.palette().accent : this.palette().text)
        if (this.task) {
          Text(`测试 ${this.task.evidence.baseline_exit_code}->${this.task.evidence.final_exit_code}`)
            .id('badge_diff_exit')
            .fontSize(10)
            .fontFamily(MONO_FONT)
            .fontColor(this.task.evidence.final_exit_code === 0 ? this.palette().ok : this.palette().danger)
            .backgroundColor(this.task.evidence.final_exit_code === 0 ? this.palette().okBg : this.palette().dangerBg)
            .padding({ left: 6, right: 6, top: 2, bottom: 2 })
            .borderRadius(6)
        }
        Blank()
        this.keycapBadge(paneShortcutHint('diff'))
        Button('刷新')
          .height(24)
          .fontSize(10)
          .fontColor(this.palette().text)
          .backgroundColor(this.palette().surfaceAlt)
          .borderRadius(6)
          .onClick(() => { if (this.task) this.refreshTask(this.task.task_id) })
      }
      .width('100%')

      Scroll() {
        Column({ space: 2 }) {
          if (this.diffLines().length === 0) {
            Text('当前工作区尚无未提交 Diff。在左侧编辑器修改一行并保存，此处会实时展示真实 git diff。')
              .id('text_diff_empty')
              .fontSize(11)
              .fontColor(this.palette().textMuted)
              .padding(8)
          } else {
            ForEach(this.diffLines(), (dl: DiffLineItem) => {
              Text(dl.text)
                .fontSize(11)
                .fontFamily(MONO_FONT)
                .fontColor(dl.kind === 'add' ? this.palette().ok
                  : dl.kind === 'del' ? this.palette().danger
                  : dl.kind === 'hunk' ? this.palette().accent
                  : this.palette().text)
                .backgroundColor(dl.kind === 'add' ? this.palette().diffAddBg
                  : dl.kind === 'del' ? this.palette().diffDelBg
                  : dl.kind === 'hunk' ? this.palette().diffHunkBg
                  : Color.Transparent)
                .width('100%')
                .padding({ left: 6, right: 6, top: 1, bottom: 1 })
            }, (dl: DiffLineItem) => `d-${dl.index}-${dl.text.length}`)
          }
        }
        .alignItems(HorizontalAlign.Start)
        .width('100%')
      }
      .layoutWeight(1)
      .width('100%')
      .align(Alignment.TopStart)
      .backgroundColor(this.palette().codeBg)
      .borderRadius(8)
      .scrollBar(BarState.Auto)
    }
    .width('100%')
    .height('100%')
    .padding(8)
    .backgroundColor(this.focusedPane === 'diff' ? this.palette().focusBg : this.palette().surface)
    .border({
      width: this.focusedPane === 'diff' ? 2 : 1,
      color: this.focusedPane === 'diff' ? this.palette().focusRing : this.palette().border,
    })
    .borderRadius(12)
    .onClick(() => { this.focusedPane = 'diff' })
  }

  // ---- Tiled Tool Pane 4: Live Embedded Running Preview (RFB XComponent) ----

  @Builder
  tiledPreviewPane() {
    Column({ space: 6 }) {
      Row({ space: 6 }) {
        Text('运行预览')
          .fontSize(12)
          .fontWeight(FontWeight.Bold)
          .fontColor(this.focusedPane === 'preview' ? this.palette().accent : this.palette().text)
        Text(this.previewInfo.running
          ? `PID ${this.previewInfo.pid}${this.previewInfo.clock ? ` · ${this.previewInfo.clock}` : ''}`
          : (this.previewInfo.supported ? '未运行' : 'CLI 项目'))
          .id('badge_preview_pid')
          .fontSize(10)
          .fontFamily(MONO_FONT)
          .fontColor(this.previewInfo.running ? this.palette().ok : this.palette().textMuted)
          .backgroundColor(this.previewInfo.running ? this.palette().okBg : this.palette().surfaceAlt)
          .padding({ left: 6, right: 6, top: 2, bottom: 2 })
          .borderRadius(6)
        Blank()
        this.keycapBadge(paneShortcutHint('preview'))
        if (this.previewInfo.supported) {
          Button(this.previewInfo.running ? '刷新' : '启动预览')
            .id('btn_preview_start')
            .height(24)
            .fontSize(10)
            .fontColor('#FFFFFF')
            .backgroundColor(this.palette().accent)
            .borderRadius(6)
            .onClick(() => this.startTaskPreview())
        }
        Button('独立窗口')
          .id('btn_preview_standalone')
          .height(24)
          .fontSize(10)
          .fontColor(this.palette().text)
          .backgroundColor(this.palette().surfaceAlt)
          .borderRadius(6)
          .onClick(() => this.launchGuestApp('com.sunfmin.preview', 'EntryAbility', '独立应用预览'))
      }
      .width('100%')

      if (this.previewInfo.running && this.previewInfo.socket_ready) {
        Stack() {
          XComponent({
            id: 'tiled_preview_surface',
            type: XComponentType.SURFACE,
            controller: this.previewSurfaceController,
          })
            .width('100%')
            .height('100%')
            .onLoad(() => {
              this.previewLoaded = true
              this.startPreviewSurface()
            })
            .onDestroy(() => {
              this.previewLoaded = false
              this.stopPreviewSurface()
            })
            .onAreaChange((_: Area, area: Area) => {
              const ui = this.getUIContext()
              this.previewColsPx = Math.max(1, Math.round(ui.vp2px(Number(area.width))))
              this.previewRowsPx = Math.max(1, Math.round(ui.vp2px(Number(area.height))))
              if (this.previewSurfaceActive) {
                agentclient.previewSize(this.previewColsPx, this.previewRowsPx)
              }
            })
            .onTouch((e: TouchEvent) => {
              if (!e.changedTouches.length || !this.previewSurfaceActive) return
              const p = e.changedTouches[0]
              const ui = this.getUIContext()
              agentclient.previewTouch(
                Math.round(ui.vp2px(p.x)),
                Math.round(ui.vp2px(p.y)),
                e.type === TouchType.Up || e.type === TouchType.Cancel ? 0 : 1,
              )
            })

          if (!this.previewSurfaceConnected) {
            Text(`正在连接实时画面 (${this.previewInfo.project})…`)
              .fontSize(11)
              .fontColor('#FFFFFF')
              .padding(8)
              .backgroundColor('#99000000')
              .borderRadius(8)
          }
        }
        .layoutWeight(1)
        .width('100%')
        .backgroundColor('#101622')
        .borderRadius(8)
        .clip(true)
      } else {
        Scroll() {
          Column({ space: 6 }) {
            Text(this.previewInfo.supported
              ? `项目 ${this.previewInfo.project} 支持实时应用预览（版本 ${this.previewInfo.active_release || '待构建'}），点击上方「启动预览」在设备内运行。`
              : `当前项目 ${this.task?.project ?? ''} 为命令行/库项目，最新运行输出：`)
              .fontSize(11)
              .fontColor(this.palette().textMuted)
              .width('100%')
            Text(this.task?.evidence.final_output || this.task?.evidence.baseline_output || '暂无运行输出，按 Ctrl+R 运行测试。')
              .fontSize(11)
              .fontFamily(MONO_FONT)
              .fontColor(this.palette().text)
              .width('100%')
          }
          .alignItems(HorizontalAlign.Start)
          .width('100%')
          .padding(8)
        }
        .layoutWeight(1)
        .width('100%')
        .backgroundColor(this.palette().codeBg)
        .borderRadius(8)
      }

      if (this.previewNotice.length > 0) {
        Text(this.previewNotice)
          .fontSize(10)
          .fontColor(this.palette().accentText)
          .width('100%')
          .maxLines(1)
      }
    }
    .width('100%')
    .height('100%')
    .padding(8)
    .backgroundColor(this.focusedPane === 'preview' ? this.palette().focusBg : this.palette().surface)
    .border({
      width: this.focusedPane === 'preview' ? 2 : 1,
      color: this.focusedPane === 'preview' ? this.palette().focusRing : this.palette().border,
    })
    .borderRadius(12)
    .onClick(() => { this.focusedPane = 'preview' })
  }

  @Builder
  renderPaneByName(pane: string) {
    if (pane === 'terminal') {
      this.tiledTerminalPane()
    } else if (pane === 'editor') {
      this.tiledEditorPane()
    } else if (pane === 'diff') {
      this.tiledDiffPane()
    } else {
      this.tiledPreviewPane()
    }
  }

  // ---- Landscape Multi-Pane Tiling Grid (1, 2, 3, or 4 simultaneous panes!) ----

  @Builder
  landscapeTiledTools() {
    if (this.openPanes.length <= 2) {
      Column({ space: 8 }) {
        ForEach(this.openPanes.length > 0 ? this.openPanes : ['terminal'], (pane: string) => {
          Column() { this.renderPaneByName(pane) }.layoutWeight(1).width('100%')
        }, (pane: string) => `lp-${pane}`)
      }
      .width('100%')
      .height('100%')
    } else {
      Column({ space: 8 }) {
        Row({ space: 8 }) {
          ForEach(this.openPanes.slice(0, 2), (pane: string) => {
            Column() { this.renderPaneByName(pane) }.layoutWeight(1).height('100%')
          }, (pane: string) => `lpt-${pane}`)
        }
        .layoutWeight(1)
        .width('100%')

        Row({ space: 8 }) {
          ForEach(this.openPanes.slice(2, 4), (pane: string) => {
            Column() { this.renderPaneByName(pane) }.layoutWeight(1).height('100%')
          }, (pane: string) => `lpb-${pane}`)
        }
        .layoutWeight(1)
        .width('100%')
      }
      .width('100%')
      .height('100%')
    }
  }

  // ---- Overlays: Discoverable Shortcuts, Apps & Native Desktop, Task Switcher, Policy, Auth ----

  @Builder
  shortcutsOverlay() {
    if (this.showShortcutsModal) {
      Column() {
        Column({ space: 8 }) {
          Row({ space: 8 }) {
            Text('快捷键与命令面板（触控点击同样生效）')
              .fontSize(15)
              .fontWeight(FontWeight.Bold)
              .fontColor(this.palette().text)
              .layoutWeight(1)
            Button('关闭')
              .id('btn_close_shortcuts')
              .height(30)
              .fontSize(12)
              .fontColor(this.palette().text)
              .backgroundColor(this.palette().surfaceAlt)
              .borderRadius(8)
              .onClick(() => { this.showShortcutsModal = false })
          }
          .width('100%')

          Text('设备端物理键盘与模拟器宿主键盘均发送真实 OpenHarmony 快捷键（Ctrl / Alt），不依赖 Mac 菜单。')
            .fontSize(11)
            .fontColor(this.palette().textMuted)
            .width('100%')

          Scroll() {
            Column({ space: 6 }) {
              ForEach(SHORTCUT_HINTS, (item: ShortcutHintItem) => {
                Row({ space: 10 }) {
                  this.keycapBadge(item.keys)
                  Column({ space: 2 }) {
                    Text(item.title)
                      .fontSize(12)
                      .fontWeight(FontWeight.Bold)
                      .fontColor(this.palette().text)
                    Text(item.desc)
                      .fontSize(11)
                      .fontColor(this.palette().textMuted)
                  }
                  .alignItems(HorizontalAlign.Start)
                  .layoutWeight(1)
                  Button('执行')
                    .height(26)
                    .fontSize(11)
                    .fontColor(this.palette().accentText)
                    .backgroundColor(this.palette().accentBg)
                    .borderRadius(6)
                    .onClick(() => {
                      this.showShortcutsModal = false
                      this.executeShortcutAction(item.action)
                    })
                }
                .width('100%')
                .padding(8)
                .backgroundColor(this.palette().surfaceAlt)
                .borderRadius(8)
              }, (item: ShortcutHintItem) => item.action)
            }
            .width('100%')
          }
          .layoutWeight(1)
          .width('100%')
        }
        .width(Math.min(560, this.widthVp - 28))
        .height(Math.min(520, this.heightVp - 48))
        .padding(14)
        .backgroundColor(this.palette().surface)
        .border({ width: 1, color: this.palette().border })
        .borderRadius(14)
      }
      .width('100%')
      .height('100%')
      .justifyContent(FlexAlign.Center)
      .backgroundColor('#80000000')
    }
  }

  @Builder
  appsDrawerOverlay() {
    if (this.showAppsDrawer) {
      Column() {
        Column({ space: 8 }) {
          Row({ space: 8 }) {
            Text('应用入口、原桌面与开发模式')
              .fontSize(15)
              .fontWeight(FontWeight.Bold)
              .fontColor(this.palette().text)
              .layoutWeight(1)
            Button('关闭')
              .id('btn_close_apps')
              .height(30)
              .fontSize(12)
              .fontColor(this.palette().text)
              .backgroundColor(this.palette().surfaceAlt)
              .borderRadius(8)
              .onClick(() => { this.showAppsDrawer = false })
          }
          .width('100%')

          Scroll() {
            Column({ space: 6 }) {
              ForEach(QUICK_APPS, (app: QuickAppEntry) => {
                Row({ space: 8 }) {
                  Column({ space: 2 }) {
                    Text(app.title)
                      .fontSize(13)
                      .fontWeight(FontWeight.Bold)
                      .fontColor(this.palette().text)
                    Text(app.subtitle)
                      .fontSize(11)
                      .fontColor(this.palette().textMuted)
                  }
                  .alignItems(HorizontalAlign.Start)
                  .layoutWeight(1)
                  Button('打开')
                    .id(`btn_launch_${app.id}`)
                    .height(30)
                    .fontSize(12)
                    .fontColor('#FFFFFF')
                    .backgroundColor(this.palette().accent)
                    .borderRadius(8)
                    .onClick(() => this.launchGuestApp(app.bundle, app.ability, app.title))
                }
                .width('100%')
                .padding(9)
                .backgroundColor(this.palette().surfaceAlt)
                .borderRadius(10)
              }, (app: QuickAppEntry) => app.id)

              Row({ space: 8 }) {
                Button('切换系统原桌面')
                  .id('btn_drawer_native_home')
                  .layoutWeight(1)
                  .height(36)
                  .fontSize(12)
                  .fontColor(this.palette().text)
                  .backgroundColor(this.palette().surfaceAlt)
                  .borderRadius(10)
                  .onClick(() => this.openNativeDesktop())

                Button('配置 Codex 授权')
                  .id('btn_drawer_auth')
                  .layoutWeight(1)
                  .height(36)
                  .fontSize(12)
                  .fontColor(this.palette().accentText)
                  .backgroundColor(this.palette().accentBg)
                  .borderRadius(10)
                  .onClick(() => {
                    this.showAppsDrawer = false
                    this.showAuthSheet = true
                  })
              }
              .width('100%')

              Button(this.devDesktopEnabled ? '退出开发桌面（Undo，回自适应 Home）' : '重新启用开发桌面')
                .id('btn_undo_dev_desktop')
                .width('100%')
                .height(38)
                .fontSize(12)
                .fontWeight(FontWeight.Bold)
                .fontColor(this.devDesktopEnabled ? this.palette().danger : '#FFFFFF')
                .backgroundColor(this.devDesktopEnabled ? this.palette().dangerBg : this.palette().ok)
                .borderRadius(10)
                .onClick(() => this.toggleDevDesktopMode(!this.devDesktopEnabled))
            }
            .width('100%')
          }
          .layoutWeight(1)
          .width('100%')
        }
        .width(Math.min(520, this.widthVp - 28))
        .height(Math.min(540, this.heightVp - 48))
        .padding(14)
        .backgroundColor(this.palette().surface)
        .border({ width: 1, color: this.palette().border })
        .borderRadius(14)
      }
      .width('100%')
      .height('100%')
      .justifyContent(FlexAlign.Center)
      .backgroundColor('#80000000')
    }
  }

  @Builder
  taskSwitcherOverlay() {
    if (this.showTaskSwitcher) {
      Column() {
        Column({ space: 8 }) {
          Row({ space: 8 }) {
            Text('项目与任务切换（切工作区不串输入）')
              .fontSize(15)
              .fontWeight(FontWeight.Bold)
              .fontColor(this.palette().text)
              .layoutWeight(1)
            Button('关闭')
              .id('btn_close_switcher')
              .height(30)
              .fontSize(12)
              .fontColor(this.palette().text)
              .backgroundColor(this.palette().surfaceAlt)
              .borderRadius(8)
              .onClick(() => { this.showTaskSwitcher = false })
          }
          .width('100%')

          Scroll() {
            Column({ space: 6 }) {
              Button('回到总管对话')
                .id('btn_switch_coordinator')
                .width('100%')
                .height(36)
                .fontSize(12)
                .fontColor(this.palette().accentText)
                .backgroundColor(this.palette().accentBg)
                .borderRadius(10)
                .onClick(() => {
                  this.showTaskSwitcher = false
                  this.returnToCoordinator()
                })

              ForEach(this.tasks, (ts: TaskSummary) => {
                Row({ space: 8 }) {
                  Column({ space: 2 }) {
                    Text(`${ts.project} · ${ts.title}`)
                      .fontSize(12)
                      .fontWeight(FontWeight.Bold)
                      .fontColor(this.palette().text)
                    Text(`ID ${ts.task_id} · 分支 ${ts.task_branch ?? ts.branch}`)
                      .fontSize(10)
                      .fontFamily(MONO_FONT)
                      .fontColor(this.palette().textMuted)
                  }
                  .alignItems(HorizontalAlign.Start)
                  .layoutWeight(1)
                  Button(this.task?.task_id === ts.task_id ? '当前' : '切换')
                    .id(`btn_switch_task_${ts.task_id}`)
                    .height(28)
                    .fontSize(11)
                    .fontColor('#FFFFFF')
                    .backgroundColor(this.task?.task_id === ts.task_id ? this.palette().ok : this.palette().accent)
                    .borderRadius(8)
                    .onClick(() => this.switchToTask(ts.task_id))
                }
                .width('100%')
                .padding(8)
                .backgroundColor(this.palette().surfaceAlt)
                .borderRadius(8)
              }, (ts: TaskSummary) => `sw-${ts.task_id}-${ts.updated_at}`)

              if (this.projects.length > 0) {
                Text('新建项目任务')
                  .fontSize(11)
                  .fontWeight(FontWeight.Bold)
                  .fontColor(this.palette().textMuted)
                  .margin({ top: 4 })
                ForEach(this.projects, (p: ProjectSummary) => {
                  Button(`+ 新建 ${p.name} 任务`)
                    .width('100%')
                    .height(34)
                    .fontSize(12)
                    .fontColor(this.palette().text)
                    .backgroundColor(this.palette().surfaceAlt)
                    .borderRadius(8)
                    .onClick(() => this.createTaskForProject(p.name))
                }, (p: ProjectSummary) => `new-${p.name}`)
              }
            }
            .alignItems(HorizontalAlign.Start)
            .width('100%')
          }
          .layoutWeight(1)
          .width('100%')
        }
        .width(Math.min(500, this.widthVp - 28))
        .height(Math.min(480, this.heightVp - 48))
        .padding(14)
        .backgroundColor(this.palette().surface)
        .border({ width: 1, color: this.palette().border })
        .borderRadius(14)
      }
      .width('100%')
      .height('100%')
      .justifyContent(FlexAlign.Center)
      .backgroundColor('#80000000')
    }
  }

  @Builder
  policyAndAuthOverlays() {
    if (this.showPolicyModal && this.task) {
      Column() {
        Column({ space: 8 }) {
          Row() {
            Text(`项目授权与审计 · ${this.task.project}`)
              .fontSize(15)
              .fontWeight(FontWeight.Bold)
              .fontColor(this.palette().text)
              .layoutWeight(1)
            Button('关闭')
              .height(30)
              .fontSize(12)
              .fontColor(this.palette().text)
              .backgroundColor(this.palette().surfaceAlt)
              .borderRadius(8)
              .onClick(() => { this.showPolicyModal = false })
          }
          .width('100%')
          Scroll() {
            Column({ space: 6 }) {
              Text(this.task.policy.summary_zh)
                .fontSize(12)
                .fontColor(this.palette().accentText)
              ForEach(this.policyRulesList(), (r: PolicyRuleDisplay) => {
                Row() {
                  Text(r.label).fontSize(12).fontColor(this.palette().text).layoutWeight(1)
                  Text(r.effect).fontSize(11).fontFamily(MONO_FONT).fontColor(this.palette().accent)
                }
                .width('100%')
                .padding(7)
                .backgroundColor(this.palette().surfaceAlt)
                .borderRadius(8)
              }, (r: PolicyRuleDisplay) => `${r.key}-${r.effect}`)

              Text(`记住规则 ${this.activeRememberedRules().length} 条 · 审计记录 ${this.task.audit_log.length} 条`)
                .fontSize(11)
                .fontColor(this.palette().textMuted)
              ForEach(this.reversedAuditLog().slice(0, 10), (ae: AuditEntry, idx: number) => {
                Text(`[${ae.effect}] ${ae.category_zh}: ${ae.reason}`)
                  .fontSize(11)
                  .fontColor(this.palette().text)
                  .width('100%')
                  .padding(6)
                  .backgroundColor(this.palette().codeBg)
                  .borderRadius(6)
              }, (ae: AuditEntry, idx: number) => `a-${idx}-${ae.timestamp_ms}`)
            }
            .alignItems(HorizontalAlign.Start)
            .width('100%')
          }
          .layoutWeight(1)
          .width('100%')
        }
        .width(Math.min(520, this.widthVp - 28))
        .height(Math.min(480, this.heightVp - 48))
        .padding(14)
        .backgroundColor(this.palette().surface)
        .border({ width: 1, color: this.palette().border })
        .borderRadius(14)
      }
      .width('100%')
      .height('100%')
      .justifyContent(FlexAlign.Center)
      .backgroundColor('#80000000')
    }

    if (this.showConflictsModal) {
      Column() {
        Column({ space: 8 }) {
          Row() {
            Text('同文件冲突与跨项目转交')
              .fontSize(15)
              .fontWeight(FontWeight.Bold)
              .fontColor(this.palette().text)
              .layoutWeight(1)
            Button('关闭')
              .height(30)
              .fontSize(12)
              .fontColor(this.palette().text)
              .backgroundColor(this.palette().surfaceAlt)
              .borderRadius(8)
              .onClick(() => { this.showConflictsModal = false })
          }
          .width('100%')
          Scroll() {
            Column({ space: 8 }) {
              ForEach(this.coordConflicts, (cf: FileConflictItem) => {
                Column({ space: 4 }) {
                  Text(`${cf.file_path} · ${cf.status}`)
                    .fontSize(12)
                    .fontWeight(FontWeight.Bold)
                    .fontColor(this.palette().warn)
                  if (cf.status === 'unresolved') {
                    Row({ space: 6 }) {
                      Button('采用 A')
                        .height(28).fontSize(11).fontColor('#FFFFFF').backgroundColor(this.palette().accent).borderRadius(6)
                        .onClick(() => this.resolveConflict(cf.conflict_id, 'keep_a'))
                      Button('采用 B')
                        .height(28).fontSize(11).fontColor(this.palette().text).backgroundColor(this.palette().surfaceAlt).borderRadius(6)
                        .onClick(() => this.resolveConflict(cf.conflict_id, 'keep_b'))
                      Button('各自保留')
                        .height(28).fontSize(11).fontColor(this.palette().text).backgroundColor(this.palette().surfaceAlt).borderRadius(6)
                        .onClick(() => this.resolveConflict(cf.conflict_id, 'keep_separate'))
                    }
                  }
                }
                .alignItems(HorizontalAlign.Start)
                .width('100%')
                .padding(8)
                .backgroundColor(this.palette().surfaceAlt)
                .borderRadius(8)
              }, (cf: FileConflictItem) => `${cf.conflict_id}-${cf.status}`)

              ForEach(this.coordHandoffs, (hf: EvidenceHandoffItem) => {
                Column({ space: 4 }) {
                  Text(`${hf.source_project} -> ${hf.target_project} · ${hf.status}`)
                    .fontSize(12)
                    .fontWeight(FontWeight.Bold)
                    .fontColor(this.palette().text)
                  if (hf.status === 'pending_approval') {
                    Row({ space: 6 }) {
                      Button('批准转交')
                        .height(28).fontSize(11).fontColor('#FFFFFF').backgroundColor(this.palette().ok).borderRadius(6)
                        .onClick(() => this.resolveHandoff(hf.handoff_id, 'approve'))
                      Button('拒绝')
                        .height(28).fontSize(11).fontColor(this.palette().danger).backgroundColor(this.palette().dangerBg).borderRadius(6)
                        .onClick(() => this.resolveHandoff(hf.handoff_id, 'reject'))
                    }
                  }
                }
                .alignItems(HorizontalAlign.Start)
                .width('100%')
                .padding(8)
                .backgroundColor(this.palette().surfaceAlt)
                .borderRadius(8)
              }, (hf: EvidenceHandoffItem) => `${hf.handoff_id}-${hf.status}`)
            }
            .width('100%')
          }
          .layoutWeight(1)
          .width('100%')
        }
        .width(Math.min(520, this.widthVp - 28))
        .height(Math.min(480, this.heightVp - 48))
        .padding(14)
        .backgroundColor(this.palette().surface)
        .border({ width: 1, color: this.palette().border })
        .borderRadius(14)
      }
      .width('100%')
      .height('100%')
      .justifyContent(FlexAlign.Center)
      .backgroundColor('#80000000')
    }

    if (this.showAuthSheet) {
      Column() {
        Column({ space: 8 }) {
          Row() {
            Text('本机 Codex 授权配置')
              .fontSize(15)
              .fontWeight(FontWeight.Bold)
              .fontColor(this.palette().text)
              .layoutWeight(1)
            Button('关闭')
              .height(30).fontSize(12).fontColor(this.palette().text).backgroundColor(this.palette().surfaceAlt).borderRadius(8)
              .onClick(() => { this.showAuthSheet = false })
          }
          .width('100%')
          Text(this.auth.summary)
            .fontSize(12)
            .fontColor(this.palette().textMuted)
          TextInput({ text: this.apiKeyInput, placeholder: '输入 API Key（仅保存在设备侧 0600 目录）' })
            .type(InputType.Password)
            .height(40)
            .fontColor(this.palette().text)
            .backgroundColor(this.palette().surfaceAlt)
            .borderRadius(8)
            .onChange((v: string) => { this.apiKeyInput = v })
          Row({ space: 8 }) {
            Button('保存授权')
              .layoutWeight(1).height(36).fontSize(12).fontColor('#FFFFFF').backgroundColor(this.palette().accent).borderRadius(8)
              .onClick(() => this.saveApiKey())
            Button('撤销授权')
              .layoutWeight(1).height(36).fontSize(12).fontColor(this.palette().danger).backgroundColor(this.palette().dangerBg).borderRadius(8)
              .onClick(() => this.revokeAuth())
          }
          .width('100%')
          if (this.authNotice.length > 0) {
            Text(this.authNotice).fontSize(11).fontColor(this.palette().accentText)
          }
        }
        .width(Math.min(460, this.widthVp - 28))
        .padding(14)
        .backgroundColor(this.palette().surface)
        .border({ width: 1, color: this.palette().border })
        .borderRadius(14)
      }
      .width('100%')
      .height('100%')
      .justifyContent(FlexAlign.Center)
      .backgroundColor('#80000000')
    }
  }

  @Builder
  webServiceOverlay() {
    if (this.showServiceModal) {
      Column() {
        Column({ space: 10 }) {
          Row({ space: 8 }) {
            Text('本地服务、工具链与日志')
              .fontSize(15)
              .fontWeight(FontWeight.Bold)
              .fontColor(this.palette().text)
              .layoutWeight(1)
            Text(this.webService?.status === 'running' ? '运行中'
              : this.webService?.status === 'failed' ? '启动失败' : '已停止')
              .id('badge_service_status')
              .fontSize(11)
              .fontWeight(FontWeight.Bold)
              .fontColor(this.webService?.status === 'running' ? this.palette().ok
                : this.webService?.status === 'failed' ? this.palette().danger : this.palette().textMuted)
              .backgroundColor(this.webService?.status === 'running' ? this.palette().okBg
                : this.webService?.status === 'failed' ? this.palette().dangerBg : this.palette().surfaceAlt)
              .padding({ left: 8, right: 8, top: 3, bottom: 3 })
              .borderRadius(8)
            Button('关闭')
              .id('btn_close_service_modal')
              .height(28)
              .fontSize(11)
              .fontColor(this.palette().text)
              .backgroundColor(this.palette().surfaceAlt)
              .borderRadius(8)
              .onClick(() => { this.showServiceModal = false })
          }
          .width('100%')

          Scroll() {
            Column({ space: 10 }) {
              Column({ space: 6 }) {
                if (this.webService && this.webService.url.length > 0) {
                  Text(`地址：${this.webService.url}（默认仅本机 127.0.0.1，不对外暴露）`)
                    .id('text_service_url')
                    .fontSize(12)
                    .fontFamily(MONO_FONT)
                    .fontColor(this.palette().accentText)
                  if (this.webService.port_conflict_resolved) {
                    Text(`端口避让：偏好端口 ${this.webService.preferred_port} 已被 ${this.webService.conflict_owner || '其他项目'} 占用，自动分配 ${this.webService.assigned_port}`)
                      .id('text_port_conflict')
                      .fontSize(11)
                      .fontColor(this.palette().warn)
                      .backgroundColor(this.palette().warnBg)
                      .padding(6)
                      .borderRadius(6)
                      .width('100%')
                  }
                } else {
                  Text('当前项目未启动本地 Web 服务。导入或准备全栈项目后可在此启动并查看日志。')
                    .fontSize(12)
                    .fontColor(this.palette().textMuted)
                }

                if (this.webService && this.webService.last_error && this.webService.last_error.length > 0) {
                  Text(`服务错误：${this.webService.last_error}`)
                    .id('text_service_error')
                    .fontSize(11)
                    .fontColor(this.palette().danger)
                    .backgroundColor(this.palette().dangerBg)
                    .padding(6)
                    .borderRadius(6)
                    .width('100%')
                }

                if (this.serviceNotice.length > 0) {
                  Text(this.serviceNotice)
                    .fontSize(11)
                    .fontColor(this.palette().accentText)
                    .width('100%')
                }

                Row({ space: 6 }) {
                  Button(this.webService?.status === 'running' ? '重跑服务' : '启动服务')
                    .id('btn_service_start_or_restart')
                    .height(34)
                    .layoutWeight(1)
                    .fontSize(12)
                    .fontColor('#FFFFFF')
                    .backgroundColor(this.palette().accent)
                    .borderRadius(8)
                    .onClick(() => this.controlWebService(
                      this.webService?.status === 'running' ? 'restart_web_service' : 'start_web_service'))
                  Button('停止')
                    .id('btn_service_stop')
                    .height(34)
                    .fontSize(12)
                    .fontColor(this.palette().danger)
                    .backgroundColor(this.palette().dangerBg)
                    .borderRadius(8)
                    .padding({ left: 12, right: 12 })
                    .onClick(() => this.controlWebService('stop_web_service'))
                  Button('打开设备浏览器')
                    .id('btn_open_device_browser')
                    .height(34)
                    .layoutWeight(1)
                    .fontSize(12)
                    .fontWeight(FontWeight.Medium)
                    .fontColor('#FFFFFF')
                    .backgroundColor(this.palette().ok)
                    .borderRadius(8)
                    .onClick(() => this.openDeviceBrowser())
                }
                .width('100%')
              }
              .alignItems(HorizontalAlign.Start)
              .width('100%')
              .padding(12)
              .backgroundColor(this.palette().surfaceAlt)
              .borderRadius(10)

              if (this.projectProfile !== null) {
                Column({ space: 6 }) {
                  Text(`工具链与依赖（${this.projectProfile.stack_summary || this.projectProfile.kind}）`)
                    .fontSize(13)
                    .fontWeight(FontWeight.Bold)
                    .fontColor(this.palette().text)
                  if (this.projectProfile.lockfiles.length > 0) {
                    Text(`锁文件：${this.projectProfile.lockfiles.join(', ')}`)
                      .fontSize(11)
                      .fontFamily(MONO_FONT)
                      .fontColor(this.palette().textMuted)
                  }
                  ForEach(this.projectProfile.toolchains, (tc: ToolchainItem) => {
                    Row({ space: 6 }) {
                      Text(`${tc.lang} (${tc.spec})`)
                        .fontSize(11)
                        .fontWeight(FontWeight.Medium)
                        .fontColor(this.palette().text)
                        .layoutWeight(1)
                      Text(tc.satisfied ? `已就绪 ${tc.resolved}` : '缺失')
                        .fontSize(11)
                        .fontColor(tc.satisfied ? this.palette().ok : this.palette().danger)
                        .backgroundColor(tc.satisfied ? this.palette().okBg : this.palette().dangerBg)
                        .padding({ left: 6, right: 6, top: 2, bottom: 2 })
                        .borderRadius(6)
                    }
                    .width('100%')
                  }, (tc: ToolchainItem) => `${tc.lang}-${tc.spec}-${tc.resolved}`)

                  if (this.projectProfile.missing_deps.length > 0) {
                    Column({ space: 4 }) {
                      Text('缺少依赖提示')
                        .fontSize(12)
                        .fontWeight(FontWeight.Bold)
                        .fontColor(this.palette().danger)
                      ForEach(this.projectProfile.missing_deps, (md: string, idx: number) => {
                        Text(md)
                          .fontSize(11)
                          .fontColor(this.palette().text)
                          .width('100%')
                      }, (md: string, idx: number) => `md-${idx}`)
                    }
                    .alignItems(HorizontalAlign.Start)
                    .width('100%')
                    .padding(8)
                    .backgroundColor(this.palette().dangerBg)
                    .borderRadius(8)
                  }
                }
                .alignItems(HorizontalAlign.Start)
                .width('100%')
                .padding(12)
                .backgroundColor(this.palette().surfaceAlt)
                .borderRadius(10)
              }

              Column({ space: 6 }) {
                Row() {
                  Text('服务实时日志')
                    .fontSize(13)
                    .fontWeight(FontWeight.Bold)
                    .fontColor(this.palette().text)
                    .layoutWeight(1)
                  Button('刷新日志')
                    .id('btn_refresh_service_logs')
                    .height(28)
                    .fontSize(11)
                    .fontColor(this.palette().text)
                    .backgroundColor(this.palette().surface)
                    .borderRadius(8)
                    .onClick(() => { if (this.task) this.refreshWebService(this.task.project) })
                }
                .width('100%')

                Scroll() {
                  Text(this.serviceLogs.length > 0 ? this.serviceLogs : '(尚无服务输出日志)')
                    .id('text_service_logs')
                    .fontSize(11)
                    .fontFamily(MONO_FONT)
                    .fontColor(this.palette().text)
                    .width('100%')
                }
                .width('100%')
                .constraintSize({ minHeight: 120, maxHeight: 260 })
                .padding(8)
                .backgroundColor(this.palette().codeBg)
                .borderRadius(8)
              }
              .alignItems(HorizontalAlign.Start)
              .width('100%')
              .padding(12)
              .backgroundColor(this.palette().surfaceAlt)
              .borderRadius(10)
            }
            .width('100%')
          }
          .align(Alignment.TopStart)
          .layoutWeight(1)
          .width('100%')
          .scrollBar(BarState.Auto)
        }
        .width('92%')
        .constraintSize({ maxWidth: 680, maxHeight: '88%' })
        .padding(14)
        .backgroundColor(this.palette().surface)
        .border({ width: 1, color: this.palette().border })
        .borderRadius(14)
      }
      .width('100%')
      .height('100%')
      .justifyContent(FlexAlign.Center)
      .alignItems(HorizontalAlign.Center)
      .backgroundColor('#88000000')
    }
  }

  // ---- Lock-Screen Privacy Shield & Power-Aware Scheduling Overlay ----

  @Builder
  powerSchedulingOverlay() {
    if (this.showPowerModal) {
      Column() {
        Column({ space: 10 }) {
          Row() {
            Text('供电、锁屏与休眠调度')
              .fontSize(15)
              .fontWeight(FontWeight.Bold)
              .fontColor(this.palette().text)
              .layoutWeight(1)
            Button('关闭')
              .id('btn_close_power_modal')
              .height(28)
              .fontSize(11)
              .fontColor(this.palette().text)
              .backgroundColor(this.palette().surfaceAlt)
              .borderRadius(8)
              .onClick(() => { this.showPowerModal = false })
          }
          .width('100%')

          Scroll() {
            Column({ space: 10 }) {
              if (this.powerNotice.length > 0) {
                Text(this.powerNotice)
                  .fontSize(12)
                  .fontColor(this.palette().accentText)
                  .padding(9)
                  .width('100%')
                  .backgroundColor(this.palette().accentBg)
                  .borderRadius(10)
              }

              Column({ space: 6 }) {
                Row({ space: 6 }) {
                  Text('真实设备供电与温控')
                    .fontSize(13)
                    .fontWeight(FontWeight.Bold)
                    .fontColor(this.palette().text)
                    .layoutWeight(1)
                  Text(this.powerStatus?.real_hardware.available ? '硬件已读取' : '未检测到真实电池')
                    .fontSize(10)
                    .fontWeight(FontWeight.Bold)
                    .fontColor(this.powerStatus?.real_hardware.available ? this.palette().ok : this.palette().warn)
                    .backgroundColor(this.powerStatus?.real_hardware.available ? this.palette().okBg : this.palette().warnBg)
                    .padding({ left: 7, right: 7, top: 2, bottom: 2 })
                    .borderRadius(6)
                }
                .width('100%')
                if (this.powerStatus) {
                  Text(`来源：${this.powerStatus.real_hardware.source} · 供电：${this.powerSourceLabel(this.powerStatus.real_hardware.power_source)} · 电量：${this.powerStatus.real_hardware.battery_percent >= 0 ? this.powerStatus.real_hardware.battery_percent + '%' : '未上报'} · 温控：${this.thermalLabel(this.powerStatus.real_hardware.thermal_level)}`)
                    .fontSize(12)
                    .fontColor(this.palette().text)
                  if (this.powerStatus.real_hardware.suspend_supported) {
                    Text(`系统休眠接口 (/sys/power/state)：${this.powerStatus.real_hardware.suspend_modes}`)
                      .fontSize(11)
                      .fontFamily(MONO_FONT)
                      .fontColor(this.palette().textMuted)
                  }
                  Text(this.powerStatus.effective.guarantee_note)
                    .fontSize(11)
                    .fontColor(this.palette().warn)
                    .width('100%')
                    .padding(8)
                    .backgroundColor(this.palette().warnBg)
                    .borderRadius(8)
                }
              }
              .alignItems(HorizontalAlign.Start)
              .width('100%')
              .padding(10)
              .backgroundColor(this.palette().surfaceAlt)
              .borderRadius(10)

              Column({ space: 6 }) {
                Row({ space: 6 }) {
                  Text('VM 模拟状态与锁屏调度策略')
                    .fontSize(13)
                    .fontWeight(FontWeight.Bold)
                    .fontColor(this.palette().text)
                    .layoutWeight(1)
                  Text(this.powerStatus?.simulated.active ? '模拟序列生效中' : '未启用模拟')
                    .fontSize(10)
                    .fontWeight(FontWeight.Bold)
                    .fontColor(this.powerStatus?.simulated.active ? this.palette().accentText : this.palette().textMuted)
                    .backgroundColor(this.powerStatus?.simulated.active ? this.palette().accentBg : this.palette().surface)
                    .padding({ left: 7, right: 7, top: 2, bottom: 2 })
                    .borderRadius(6)
                }
                .width('100%')
                if (this.powerStatus) {
                  Text(`三态分离：屏幕=${this.powerStatus.effective.screen_locked ? '已锁屏' : '已解锁'} · 系统休眠=${this.powerStatus.effective.system_suspended ? '强制休眠中' : '运行中'} · 暂停任务=${(this.powerStatus.task_counts?.paused_power ?? 0) + (this.powerStatus.task_counts?.paused_suspend ?? 0)} 项`)
                    .fontSize(12)
                    .fontColor(this.palette().text)
                  Text(`有效输入：${this.powerStatus.effective.summary_zh} · 锁屏隐私：${this.powerStatus.policy.lock_screen_hide_content ? '默认隐藏项目内容' : '显示摘要'}`)
                    .fontSize(11)
                    .fontColor(this.palette().textMuted)
                  Row({ space: 8 }) {
                    Button(this.powerStatus.policy.background_continue_enabled ? '关闭后台续跑 (Undo)' : '开启后台续跑')
                      .id('btn_toggle_bg_continue')
                      .height(30)
                      .fontSize(11)
                      .fontColor(this.powerStatus.policy.background_continue_enabled ? this.palette().danger : '#FFFFFF')
                      .backgroundColor(this.powerStatus.policy.background_continue_enabled ? this.palette().dangerBg : this.palette().accent)
                      .borderRadius(8)
                      .onClick(() => this.toggleBackgroundContinue())
                  }
                }
              }
              .alignItems(HorizontalAlign.Start)
              .width('100%')
              .padding(10)
              .backgroundColor(this.palette().surfaceAlt)
              .borderRadius(10)

              Column({ space: 6 }) {
                Text(`供电、锁屏与休眠事件记录 (${this.powerStatus?.events.length ?? 0})`)
                  .fontSize(13)
                  .fontWeight(FontWeight.Bold)
                  .fontColor(this.palette().text)
                if (!this.powerStatus || this.powerStatus.events.length === 0) {
                  Text('暂无供电或锁屏调度事件记录。')
                    .fontSize(12)
                    .fontColor(this.palette().textMuted)
                } else {
                  ForEach(this.reversedPowerEvents().slice(0, 12), (ev: PowerEventItem) => {
                    Column({ space: 3 }) {
                      Row({ space: 6 }) {
                        Text(ev.origin === 'real_hardware' ? '真实硬件' : (ev.origin === 'policy' ? '策略变更' : 'VM模拟'))
                          .fontSize(10)
                          .fontWeight(FontWeight.Bold)
                          .fontColor(ev.origin === 'real_hardware' ? this.palette().ok
                            : (ev.origin === 'policy' ? this.palette().warn : this.palette().accentText))
                          .backgroundColor(ev.origin === 'real_hardware' ? this.palette().okBg
                            : (ev.origin === 'policy' ? this.palette().warnBg : this.palette().accentBg))
                          .padding({ left: 6, right: 6, top: 2, bottom: 2 })
                          .borderRadius(5)
                        Text(ev.event_type)
                          .fontSize(11)
                          .fontFamily(MONO_FONT)
                          .fontWeight(FontWeight.Bold)
                          .fontColor(this.palette().text)
                          .layoutWeight(1)
                        Text(`${ev.elapsed_ms}ms`)
                          .fontSize(10)
                          .fontFamily(MONO_FONT)
                          .fontColor(this.palette().textMuted)
                      }
                      .width('100%')
                      Text(ev.summary)
                        .fontSize(11)
                        .fontColor(this.palette().text)
                      if (ev.affected_tasks.length > 0) {
                        Text(`受影响任务：${ev.affected_tasks.join(', ')}`)
                          .fontSize(10)
                          .fontFamily(MONO_FONT)
                          .fontColor(this.palette().textMuted)
                      }
                    }
                    .alignItems(HorizontalAlign.Start)
                    .width('100%')
                    .padding(8)
                    .backgroundColor(this.palette().surface)
                    .borderRadius(8)
                  }, (ev: PowerEventItem) => `pev-${ev.seq}-${ev.timestamp_ms}`)
                }
              }
              .alignItems(HorizontalAlign.Start)
              .width('100%')
              .padding(10)
              .backgroundColor(this.palette().surfaceAlt)
              .borderRadius(10)
            }
            .width('100%')
          }
          .layoutWeight(1)
          .width('100%')
          .align(Alignment.TopStart)
        }
        .width(Math.min(540, this.widthVp - 28))
        .height(Math.min(540, this.heightVp - 36))
        .padding(14)
        .backgroundColor(this.palette().surface)
        .border({ width: 1, color: this.palette().border })
        .borderRadius(14)
      }
      .width('100%')
      .height('100%')
      .justifyContent(FlexAlign.Center)
      .backgroundColor('#80000000')
    }
  }

  @Builder
  lockScreenPrivacyView() {
    Column({ space: 12 }) {
      Row({ space: 8 }) {
        Column({ space: 3 }) {
          Row({ space: 6 }) {
            Text(this.powerStatus?.lock_screen_summary.header ?? '已锁屏 · 项目内容默认隐藏')
              .fontSize(18)
              .fontWeight(FontWeight.Bold)
              .fontColor(this.palette().text)
            Text(this.telemetryOriginLabel(this.powerStatus?.effective.telemetry_origin ?? 'unavailable'))
              .fontSize(11)
              .fontColor(this.palette().accentText)
              .backgroundColor(this.palette().accentBg)
              .padding({ left: 7, right: 7, top: 2, bottom: 2 })
              .borderRadius(8)
          }
          Text(this.powerStatus?.effective.summary_zh ?? '锁屏中')
            .fontSize(13)
            .fontWeight(FontWeight.Medium)
            .fontColor(this.powerStatus?.effective.system_suspended || this.powerStatus?.effective.low_battery || this.powerStatus?.effective.thermal_limited
              ? this.palette().danger : this.palette().warn)
        }
        .alignItems(HorizontalAlign.Start)
        .layoutWeight(1)

        Button(this.isDark() ? '浅色' : '深色')
          .id('btn_toggle_theme_lock')
          .height(34)
          .fontSize(12)
          .fontColor(this.palette().text)
          .backgroundColor(this.palette().surfaceAlt)
          .borderRadius(17)
          .onClick(() => {
            this.forcedTheme = this.isDark() ? 'light' : 'dark'
          })
      }
      .width('100%')
      .padding(14)
      .backgroundColor(this.palette().surface)
      .border({ width: 1, color: this.palette().border })
      .borderRadius(14)

      if (this.powerStatus) {
        Column({ space: 5 }) {
          Text(`真实硬件：${this.powerStatus.real_hardware.available ? this.powerSourceLabel(this.powerStatus.real_hardware.power_source) : '未检测到电池节点'}  |  VM模拟：${this.powerStatus.simulated.active ? this.powerSourceLabel(this.powerStatus.simulated.power_source) : '未启用'}`)
            .fontSize(12)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.palette().text)
          Text(this.powerStatus.effective.guarantee_note)
            .fontSize(11)
            .fontColor(this.powerStatus.effective.system_suspended || this.powerStatus.effective.low_battery || this.powerStatus.effective.thermal_limited
              ? this.palette().danger : this.palette().warn)
        }
        .alignItems(HorizontalAlign.Start)
        .width('100%')
        .padding(12)
        .backgroundColor(this.powerStatus.effective.system_suspended || this.powerStatus.effective.low_battery || this.powerStatus.effective.thermal_limited
          ? this.palette().dangerBg : this.palette().warnBg)
        .border({
          width: 1,
          color: this.powerStatus.effective.system_suspended || this.powerStatus.effective.low_battery || this.powerStatus.effective.thermal_limited
            ? this.palette().danger : this.palette().warn,
        })
        .borderRadius(12)
      }

      Scroll() {
        Column({ space: 8 }) {
          if ((this.powerStatus?.lock_screen_summary.slots.length ?? 0) === 0) {
            Text('当前无活动任务；项目名称、代码、差异与对话内容已在锁屏下隐藏。')
              .fontSize(13)
              .fontColor(this.palette().textMuted)
              .padding(14)
              .width('100%')
              .backgroundColor(this.palette().surface)
              .borderRadius(12)
          } else {
            ForEach(this.powerStatus?.lock_screen_summary.slots ?? [], (slot: LockScreenTaskSlot) => {
              Column({ space: 6 }) {
                Row({ space: 6 }) {
                  Text(slot.slot_label)
                    .fontSize(14)
                    .fontWeight(FontWeight.Bold)
                    .fontColor(this.palette().text)
                  Text('项目内容已隐藏')
                    .fontSize(10)
                    .fontColor(this.palette().textMuted)
                    .backgroundColor(this.palette().surfaceAlt)
                    .padding({ left: 6, right: 6, top: 2, bottom: 2 })
                    .borderRadius(6)
                  if (slot.run_to_completion) {
                    Text('单项跑到完成')
                      .fontSize(10)
                      .fontWeight(FontWeight.Bold)
                      .fontColor('#FFFFFF')
                      .backgroundColor(this.palette().warn)
                      .padding({ left: 6, right: 6, top: 2, bottom: 2 })
                      .borderRadius(6)
                  }
                  Blank()
                  Text(this.statusLabel(slot.draining_to_pause ? 'draining_to_pause' : slot.status))
                    .fontSize(11)
                    .fontWeight(FontWeight.Bold)
                    .fontColor(this.statusColor(slot.draining_to_pause ? 'draining_to_pause' : slot.status))
                    .backgroundColor(this.statusBg(slot.draining_to_pause ? 'draining_to_pause' : slot.status))
                    .padding({ left: 8, right: 8, top: 3, bottom: 3 })
                    .borderRadius(8)
                }
                .width('100%')

                Text(`已完成 ${slot.completed_steps_count} 步 · 待续 ${slot.queued_rounds_count} 轮 · 阶段 ${slot.active_phase} · 累计耗时 ${slot.elapsed_ms} ms`)
                  .fontSize(11)
                  .fontColor(this.palette().textMuted)

                if (slot.pause_reason.length > 0) {
                  Text(`暂停原因：${slot.pause_reason}`)
                    .fontSize(12)
                    .fontWeight(FontWeight.Medium)
                    .fontColor(slot.status === 'paused_suspend' || slot.pause_reason_code === 'low_battery' || slot.pause_reason_code === 'thermal_limit'
                      ? this.palette().danger : this.palette().warn)
                }
                if (slot.resume_hint.length > 0) {
                  Text(`恢复方式：${slot.resume_hint}`)
                    .fontSize(11)
                    .fontColor(this.palette().text)
                }
              }
              .alignItems(HorizontalAlign.Start)
              .width('100%')
              .padding(12)
              .backgroundColor(this.palette().surface)
              .border({ width: 1, color: this.palette().border })
              .borderRadius(12)
            }, (slot: LockScreenTaskSlot) => `lslot-${slot.slot_index}-${slot.status}-${slot.draining_to_pause}-${slot.queued_rounds_count}`)
          }
        }
        .width('100%')
      }
      .layoutWeight(1)
      .width('100%')
      .align(Alignment.Top)
      .scrollBar(BarState.Auto)

      Row({ space: 10 }) {
        Button('解锁查看项目详情')
          .id('btn_unlock_privacy')
          .layoutWeight(1)
          .height(42)
          .fontSize(14)
          .fontWeight(FontWeight.Bold)
          .fontColor('#FFFFFF')
          .backgroundColor(this.palette().accent)
          .borderRadius(12)
          .onClick(() => this.unlockFromLockScreen())
      }
      .width('100%')
    }
    .width('100%')
    .height('100%')
    .padding(14)
    .backgroundColor(this.palette().bg)
  }

  @Builder
  desktopChannelBanner() {
    if (this.isCandidateRuntime()) {
      Row({ space: 8 }) {
        Column({ space: 2 }) {
          Text(this.simulateCandidateHang
            ? '候选桌面故障模拟 · 无响应冻结态（看门狗将自动回退稳定版）'
            : (this.desktopSelfUpdate?.trial_pending
              ? `候选桌面试用中 · ${this.desktopSelfUpdate?.candidate_release || DESKTOP_RELEASE_TAG}（稳定版独立保留）`
              : `候选桌面已保留 · ${this.desktopSelfUpdate?.kept_release || this.desktopSelfUpdate?.candidate_release || DESKTOP_RELEASE_TAG}`))
            .id('banner_candidate_trial_text')
            .fontSize(12)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.simulateCandidateHang ? this.palette().danger : this.palette().warn)
            .maxLines(1)
          Text(`当前包 ${this.currentBundleName} · 独立稳定版 com.sunfmin.agent 与自适应 Home 均未覆盖`)
            .fontSize(10)
            .fontColor(this.palette().textMuted)
            .maxLines(1)
        }
        .alignItems(HorizontalAlign.Start)
        .layoutWeight(1)

        if (this.desktopSelfUpdate?.trial_pending) {
          Button('保留此版')
            .id('btn_desktop_keep')
            .height(30)
            .fontSize(11)
            .fontWeight(FontWeight.Bold)
            .fontColor('#FFFFFF')
            .backgroundColor(this.palette().ok)
            .borderRadius(8)
            .onClick(() => this.keepDesktopCandidate())
        }
        Button('手动撤销')
          .id('btn_desktop_undo')
          .height(30)
          .fontSize(11)
          .fontColor(this.palette().text)
          .backgroundColor(this.palette().surface)
          .borderRadius(8)
          .onClick(() => this.undoDesktopCandidate())
        Button('救援')
          .id('btn_desktop_rescue')
          .height(30)
          .fontSize(11)
          .fontColor('#FFFFFF')
          .backgroundColor(this.palette().danger)
          .borderRadius(8)
          .onClick(() => this.rescueDesktopStable())
      }
      .id('banner_candidate_trial')
      .width('100%')
      .padding({ left: 10, right: 10, top: 7, bottom: 7 })
      .backgroundColor(this.simulateCandidateHang ? this.palette().dangerBg : this.palette().warnBg)
      .border({ width: 1, color: this.simulateCandidateHang ? this.palette().danger : this.palette().warn })
      .borderRadius(10)
    } else if (this.desktopSelfUpdate &&
      ((this.desktopSelfUpdate.last_recovery && this.desktopSelfUpdate.last_recovery.reason.length > 0) ||
        this.desktopSelfUpdate.last_error.length > 0 ||
        this.requestedRecoveryReason.length > 0)) {
      Row({ space: 8 }) {
        Column({ space: 2 }) {
          Text(this.desktopSelfUpdate.last_recovery && this.desktopSelfUpdate.last_recovery.reason.length > 0
            ? `已恢复稳定桌面（${this.desktopSelfUpdate.last_recovery.reason}）· ${this.desktopSelfUpdate.last_recovery.from_version} → ${this.desktopSelfUpdate.last_recovery.to_version} · 用时 ${this.desktopSelfUpdate.last_recovery.duration_ms}ms`
            : `候选桌面拦截保护：${this.desktopSelfUpdate.last_error || this.requestedRecoveryReason}`)
            .id('banner_desktop_recovery_text')
            .fontSize(11)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.palette().danger)
            .maxLines(2)
          if (this.desktopSelfUpdate.last_recovery && this.desktopSelfUpdate.last_recovery.recovery_command.length > 0) {
            Text(`恢复命令: ${this.desktopSelfUpdate.last_recovery.recovery_command} · 项目与账户均完好`)
              .fontSize(10)
              .fontFamily(MONO_FONT)
              .fontColor(this.palette().textMuted)
              .maxLines(1)
          }
        }
        .alignItems(HorizontalAlign.Start)
        .layoutWeight(1)

        Button('自修改详情')
          .id('btn_open_recovery_detail')
          .height(28)
          .fontSize(11)
          .fontColor(this.palette().text)
          .backgroundColor(this.palette().surface)
          .borderRadius(8)
          .onClick(() => this.openDesktopSelfMod())
      }
      .id('banner_desktop_recovery')
      .width('100%')
      .padding({ left: 10, right: 10, top: 6, bottom: 6 })
      .backgroundColor(this.palette().dangerBg)
      .border({ width: 1, color: this.palette().danger })
      .borderRadius(10)
    }
  }

  @Builder
  desktopSelectOverlay() {
    if (this.showDesktopSelectOverlay) {
      Stack() {
        Column({ space: 10 }) {
          Row({ space: 8 }) {
            Text('圈选开发桌面控件（点击控件卡片或在下方区域拖拽框选）')
              .id('text_desktop_select_hint')
              .fontSize(13)
              .fontWeight(FontWeight.Bold)
              .fontColor('#FFFFFF')
              .layoutWeight(1)
            Button('取消圈选')
              .id('btn_cancel_desktop_select')
              .height(30)
              .fontSize(11)
              .fontColor('#FFFFFF')
              .backgroundColor(this.palette().danger)
              .borderRadius(8)
              .onClick(() => { this.showDesktopSelectOverlay = false })
          }
          .width('100%')
          .padding(10)
          .backgroundColor('#CC111827')
          .borderRadius(10)

          Column({ space: 8 }) {
            ForEach(this.desktopControls.length > 0 ? this.desktopControls : [
              {
                id: 'coord_task_header',
                label: '活跃任务会话栏（按需确认排序入口）',
                description: '活跃任务列表标题栏与按需确认排序切换逻辑',
                source_file: 'entry/src/main/ets/DesktopTaskSort.ets',
                source_line: 1,
                norm_rect: { nx: 0.02, ny: 0.42, nw: 0.96, nh: 0.36 },
              } as DesktopControlTargetItem,
              {
                id: 'desktop_topbar',
                label: '开发桌面顶栏',
                description: '顶部模式徽标、主题、应用抽屉、改桌面与授权入口',
                source_file: 'entry/src/main/ets/Home.ets',
                source_line: 1785,
                norm_rect: { nx: 0.0, ny: 0.0, nw: 1.0, nh: 0.12 },
              } as DesktopControlTargetItem,
            ], (ctrl: DesktopControlTargetItem) => {
              Row({ space: 8 }) {
                Column({ space: 2 }) {
                  Text(ctrl.label)
                    .fontSize(13)
                    .fontWeight(FontWeight.Bold)
                    .fontColor('#FFFFFF')
                  Text(`${ctrl.source_file}:${ctrl.source_line} · ${ctrl.description}`)
                    .fontSize(11)
                    .fontFamily(MONO_FONT)
                    .fontColor('#E5E7EB')
                    .maxLines(1)
                }
                .alignItems(HorizontalAlign.Start)
                .layoutWeight(1)
                Button('选中此控件')
                  .id(`btn_select_ctrl_${ctrl.id}`)
                  .height(30)
                  .fontSize(11)
                  .fontColor('#FFFFFF')
                  .backgroundColor(this.palette().accent)
                  .borderRadius(8)
                  .onClick(() => {
                    this.prepareDesktopSelfMod(
                      true,
                      ctrl.norm_rect.nx * this.widthVp,
                      ctrl.norm_rect.ny * this.heightVp,
                      ctrl.norm_rect.nw * this.widthVp,
                      ctrl.norm_rect.nh * this.heightVp,
                      ctrl.id
                    )
                  })
              }
              .width('100%')
              .padding(10)
              .backgroundColor('#B31F2937')
              .border({ width: 2, color: this.palette().warn })
              .borderRadius(10)
            }, (ctrl: DesktopControlTargetItem) => `dctrl-${ctrl.id}`)
          }
          .width('100%')
        }
        .width('100%')
        .height('100%')
        .padding(14)
        .backgroundColor('#77000000')
        .gesture(
          PanGesture()
            .onActionStart((ev: GestureEvent) => {
              this.selDragging = true
              this.selDragStartX = ev.fingerList[0]?.localX ?? 0
              this.selDragStartY = ev.fingerList[0]?.localY ?? 0
              this.selDragCurX = this.selDragStartX
              this.selDragCurY = this.selDragStartY
            })
            .onActionUpdate((ev: GestureEvent) => {
              this.selDragCurX = ev.fingerList[0]?.localX ?? this.selDragCurX
              this.selDragCurY = ev.fingerList[0]?.localY ?? this.selDragCurY
            })
            .onActionEnd(() => {
              this.selDragging = false
              const x = Math.min(this.selDragStartX, this.selDragCurX)
              const y = Math.min(this.selDragStartY, this.selDragCurY)
              const w = Math.max(24, Math.abs(this.selDragCurX - this.selDragStartX))
              const h = Math.max(24, Math.abs(this.selDragCurY - this.selDragStartY))
              this.prepareDesktopSelfMod(true, x, y, w, h, '')
            })
        )
      }
      .width('100%')
      .height('100%')
    }
  }

  @Builder
  selfModifyOverlay() {
    if (this.showSelfModModal) {
      Column() {
        Column({ space: 8 }) {
          Row({ space: 8 }) {
            Column({ space: 2 }) {
              Text('开发桌面自修改与候选试用（独立系统授权）')
                .id('text_self_mod_title')
                .fontSize(15)
                .fontWeight(FontWeight.Bold)
                .fontColor(this.palette().text)
              Text(`当前通道：${this.isCandidateRuntime() ? '候选版 com.sunfmin.agent.candidate' : '稳定版 com.sunfmin.agent'} · 版本 ${DESKTOP_RELEASE_TAG}`)
                .fontSize(11)
                .fontFamily(MONO_FONT)
                .fontColor(this.palette().textMuted)
            }
            .alignItems(HorizontalAlign.Start)
            .layoutWeight(1)

            Button('关闭')
              .id('btn_close_self_mod')
              .height(30)
              .fontSize(12)
              .fontColor(this.palette().text)
              .backgroundColor(this.palette().surfaceAlt)
              .borderRadius(8)
              .onClick(() => { this.showSelfModModal = false })
          }
          .width('100%')

          Scroll() {
            Column({ space: 8 }) {
              // 1. Recoverability proof card (must pass before switching)
              Column({ space: 4 }) {
                Text(this.desktopSelfUpdate?.last_proof?.proved
                  ? '可恢复性预检已通过（先证明可恢复再允许切换）'
                  : '可恢复性预检待确认（未证明可恢复前禁止切换）')
                  .id('text_recoverability_proof')
                  .fontSize(12)
                  .fontWeight(FontWeight.Bold)
                  .fontColor(this.desktopSelfUpdate?.last_proof?.proved ? this.palette().ok : this.palette().danger)
                Text(`稳定版：${this.desktopSelfUpdate?.last_proof?.stable_bundle ?? 'com.sunfmin.agent'} (${this.desktopSelfUpdate?.last_proof?.stable_version ?? '1.0.0'}) · 救援入口：${this.desktopSelfUpdate?.last_proof?.rescue_entry ?? 'com.sunfmin.desktop'}`)
                  .fontSize(11)
                  .fontColor(this.palette().text)
                Text(`独立恢复命令：${this.desktopSelfUpdate?.last_proof?.recovery_command ?? '/data/tools/ohdesktop recover'}`)
                  .fontSize(10)
                  .fontFamily(MONO_FONT)
                  .fontColor(this.palette().textMuted)
              }
              .alignItems(HorizontalAlign.Start)
              .width('100%')
              .padding(10)
              .backgroundColor(this.desktopSelfUpdate?.last_proof?.proved ? this.palette().okBg : this.palette().dangerBg)
              .border({ width: 1, color: this.desktopSelfUpdate?.last_proof?.proved ? this.palette().ok : this.palette().danger })
              .borderRadius(10)

              // 2. Circle-select control + natural language prompt
              Column({ space: 6 }) {
                if (this.desktopSelfUpdate?.proposal?.selection_summary) {
                  Text(this.desktopSelfUpdate.proposal.selection_summary)
                    .id('text_self_mod_selection')
                    .fontSize(11)
                    .fontFamily(MONO_FONT)
                    .fontColor(this.palette().accentText)
                    .width('100%')
                }
                TextInput({ text: this.selfModPromptInput, placeholder: '例如：给我一个按需确认排序的任务入口' })
                  .id('input_desktop_self_mod_prompt')
                  .height(38)
                  .fontSize(12)
                  .fontColor(this.palette().text)
                  .backgroundColor(this.palette().surfaceAlt)
                  .borderRadius(8)
                  .onChange((val: string) => { this.selfModPromptInput = val })
                Row({ space: 8 }) {
                  Button('圈选桌面控件')
                    .id('btn_desktop_circle_select')
                    .height(34)
                    .fontSize(12)
                    .fontColor(this.palette().accentText)
                    .backgroundColor(this.palette().accentBg)
                    .borderRadius(8)
                    .onClick(() => {
                      this.showSelfModModal = false
                      this.showDesktopSelectOverlay = true
                    })
                  Button(this.selfModBusy ? '执行中…' : 'AI 修改并运行回归')
                    .id('btn_desktop_generate')
                    .layoutWeight(1)
                    .height(34)
                    .fontSize(12)
                    .fontWeight(FontWeight.Bold)
                    .fontColor('#FFFFFF')
                    .backgroundColor(this.palette().accent)
                    .borderRadius(8)
                    .enabled(!this.selfModBusy)
                    .onClick(() => this.generateDesktopSelfMod())
                }
                .width('100%')
              }
              .width('100%')
              .padding(10)
              .backgroundColor(this.palette().surfaceAlt)
              .borderRadius(10)

              if (this.selfModNotice.length > 0) {
                Text(this.selfModNotice)
                  .id('text_self_mod_notice')
                  .fontSize(11)
                  .fontWeight(FontWeight.Medium)
                  .fontColor(this.palette().warn)
                  .width('100%')
              }

              // 3. Diff, regression result, risk list & explicit separate system authorization
              if (this.desktopSelfUpdate && this.desktopSelfUpdate.proposal &&
                this.desktopSelfUpdate.proposal.proposal_id.length > 0) {
                Column({ space: 6 }) {
                  Row({ space: 6 }) {
                    Text(`提案 ${this.desktopSelfUpdate.proposal.proposal_id} · 状态 ${this.desktopSelfUpdate.proposal.status}`)
                      .fontSize(12)
                      .fontWeight(FontWeight.Bold)
                      .fontColor(this.palette().text)
                      .layoutWeight(1)
                    Text(this.desktopSelfUpdate.proposal.test_passed
                      ? `回归通过 (exit ${this.desktopSelfUpdate.proposal.test_exit_code})`
                      : `回归状态 (exit ${this.desktopSelfUpdate.proposal.test_exit_code})`)
                      .id('badge_desktop_test_status')
                      .fontSize(10)
                      .fontWeight(FontWeight.Bold)
                      .fontColor(this.desktopSelfUpdate.proposal.test_passed ? this.palette().ok : this.palette().danger)
                      .backgroundColor(this.desktopSelfUpdate.proposal.test_passed ? this.palette().okBg : this.palette().dangerBg)
                      .padding({ left: 6, right: 6, top: 2, bottom: 2 })
                      .borderRadius(6)
                  }
                  .width('100%')

                  if (this.desktopSelfUpdate.proposal.risks.length > 0) {
                    Column({ space: 3 }) {
                      Text('风险与隔离声明（普通项目授权与全局推荐设置均不可代替本次系统授权）')
                        .fontSize(11)
                        .fontWeight(FontWeight.Bold)
                        .fontColor(this.palette().warn)
                      ForEach(this.desktopSelfUpdate.proposal.risks, (rk: string, idx: number) => {
                        Text(`• ${rk}`)
                          .fontSize(11)
                          .fontColor(this.palette().text)
                          .width('100%')
                      }, (rk: string, idx: number) => `rk-${idx}-${rk.length}`)
                    }
                    .alignItems(HorizontalAlign.Start)
                    .width('100%')
                    .padding(8)
                    .backgroundColor(this.palette().warnBg)
                    .borderRadius(8)
                  }

                  if (this.desktopSelfUpdate.proposal.diff_text.length > 0) {
                    Column({ space: 2 }) {
                      Text(`源码差异预览（${this.desktopSelfUpdate.proposal.changed_files.join(', ')}）`)
                        .fontSize(11)
                        .fontWeight(FontWeight.Bold)
                        .fontColor(this.palette().textMuted)
                      ForEach(parseUnifiedDiff(this.desktopSelfUpdate.proposal.diff_text, 24), (dl: DiffLineItem) => {
                        Text(dl.text)
                          .fontSize(10)
                          .fontFamily(MONO_FONT)
                          .fontColor(dl.kind === 'add' ? this.palette().ok : (dl.kind === 'del' ? this.palette().danger : this.palette().text))
                          .width('100%')
                      }, (dl: DiffLineItem) => `dd-${dl.index}-${dl.kind}`)
                    }
                    .alignItems(HorizontalAlign.Start)
                    .width('100%')
                    .padding(8)
                    .backgroundColor(this.palette().codeBg)
                    .borderRadius(8)
                  }

                  // Separate system_modify authorization buttons
                  Row({ space: 8 }) {
                    Button('单独授权并构建试用候选版')
                      .id('btn_desktop_authorize')
                      .layoutWeight(1)
                      .height(36)
                      .fontSize(12)
                      .fontWeight(FontWeight.Bold)
                      .fontColor('#FFFFFF')
                      .backgroundColor(this.desktopSelfUpdate.proposal.status === 'ready_for_auth' &&
                        this.desktopSelfUpdate.proposal.proof.proved
                        ? this.palette().warn : this.palette().border)
                      .borderRadius(8)
                      .enabled(!this.selfModBusy &&
                        this.desktopSelfUpdate.proposal.status === 'ready_for_auth' &&
                        this.desktopSelfUpdate.proposal.proof.proved)
                      .onClick(() => this.authorizeDesktopSelfMod('approve'))
                    Button('拒绝')
                      .id('btn_desktop_reject')
                      .height(36)
                      .fontSize(12)
                      .fontColor(this.palette().danger)
                      .backgroundColor(this.palette().dangerBg)
                      .borderRadius(8)
                      .enabled(!this.selfModBusy && this.desktopSelfUpdate.proposal.status === 'ready_for_auth')
                      .onClick(() => this.authorizeDesktopSelfMod('reject'))
                    Button('取消')
                      .id('btn_desktop_cancel')
                      .height(36)
                      .fontSize(12)
                      .fontColor(this.palette().text)
                      .backgroundColor(this.palette().surfaceAlt)
                      .borderRadius(8)
                      .enabled(!this.selfModBusy && this.desktopSelfUpdate.proposal.status === 'ready_for_auth')
                      .onClick(() => this.authorizeDesktopSelfMod('cancel'))
                  }
                  .width('100%')
                }
                .alignItems(HorizontalAlign.Start)
                .width('100%')
                .padding(10)
                .backgroundColor(this.palette().surface)
                .border({ width: 1, color: this.palette().border })
                .borderRadius(10)
              }

              // 4. Always-available keep / manual undo / independent rescue & recovery record
              Row({ space: 8 }) {
                if (this.desktopSelfUpdate?.active_channel === 'candidate') {
                  Button('保留候选版')
                    .id('btn_desktop_keep_modal')
                    .height(32)
                    .fontSize(11)
                    .fontColor('#FFFFFF')
                    .backgroundColor(this.palette().ok)
                    .borderRadius(8)
                    .onClick(() => this.keepDesktopCandidate())
                }
                Button('手动撤销回稳定版')
                  .id('btn_desktop_undo_modal')
                  .height(32)
                  .fontSize(11)
                  .fontColor(this.palette().text)
                  .backgroundColor(this.palette().surfaceAlt)
                  .borderRadius(8)
                  .onClick(() => this.undoDesktopCandidate())
                Button('独立救援恢复')
                  .id('btn_desktop_rescue_modal')
                  .height(32)
                  .fontSize(11)
                  .fontColor('#FFFFFF')
                  .backgroundColor(this.palette().danger)
                  .borderRadius(8)
                  .onClick(() => this.rescueDesktopStable())
              }
              .width('100%')

              if (this.desktopSelfUpdate?.last_recovery && this.desktopSelfUpdate.last_recovery.reason.length > 0) {
                Column({ space: 2 }) {
                  Text(`最近恢复记录：${this.desktopSelfUpdate.last_recovery.reason}（用时 ${this.desktopSelfUpdate.last_recovery.duration_ms}ms）`)
                    .fontSize(11)
                    .fontWeight(FontWeight.Bold)
                    .fontColor(this.palette().text)
                  Text(`版本变化：${this.desktopSelfUpdate.last_recovery.from_version} → ${this.desktopSelfUpdate.last_recovery.to_version}`)
                    .fontSize(10)
                    .fontFamily(MONO_FONT)
                    .fontColor(this.palette().textMuted)
                  Text(`恢复命令：${this.desktopSelfUpdate.last_recovery.recovery_command}`)
                    .fontSize(10)
                    .fontFamily(MONO_FONT)
                    .fontColor(this.palette().textMuted)
                }
                .alignItems(HorizontalAlign.Start)
                .width('100%')
                .padding(8)
                .backgroundColor(this.palette().surfaceAlt)
                .borderRadius(8)
              }
            }
            .alignItems(HorizontalAlign.Start)
            .width('100%')
          }
          .layoutWeight(1)
          .width('100%')
        }
        .width(Math.min(620, this.widthVp - 24))
        .height(Math.min(580, this.heightVp - 36))
        .padding(14)
        .backgroundColor(this.palette().surface)
        .border({ width: 1, color: this.palette().border })
        .borderRadius(14)
      }
      .width('100%')
      .height('100%')
      .justifyContent(FlexAlign.Center)
      .backgroundColor('#80000000')
    }
  }

  // ---- Root Layout: Default = Conversation Only; Explicit Trigger = Tiled Workspace ----

  build() {
    Stack() {
      if (this.isLockPrivacyActive()) {
        this.lockScreenPrivacyView()
      } else {
        Column() {
          this.topBar()

        Column({ space: 8 }) {
          this.desktopChannelBanner()
          this.toolStrip()

          if (!this.tiledMode) {
            // Conversation-only default workspace (pure touch OR keyboard attached before explicit tiling!)
            Column() {
              if (this.viewMode === 'coordinator' && this.coordinatorEnabled) {
                this.coordinatorConversationPane()
              } else {
                this.taskConversationPane()
              }
            }
            .layoutWeight(1)
            .width('100%')
          } else if (this.isLandscape()) {
            // Landscape explicit tiling: Left = Conversation, Right = 1..4 simultaneous tiled tools
            Row({ space: 10 }) {
              Column() {
                this.taskConversationPane()
              }
              .layoutWeight(42)
              .height('100%')

              Column() {
                this.landscapeTiledTools()
              }
              .layoutWeight(58)
              .height('100%')
            }
            .layoutWeight(1)
            .width('100%')
          } else {
            // Portrait explicit tiling: Top = Conversation, Bottom = Active Tiled Tool with 1-tap tabs
            Column({ space: 8 }) {
              Column() {
                this.taskConversationPane()
              }
              .layoutWeight(46)
              .width('100%')

              Column({ space: 6 }) {
                Row({ space: 6 }) {
                  ForEach(['terminal', 'editor', 'diff', 'preview'], (pane: string) => {
                    Button(paneDisplayName(pane))
                      .id(`btn_portrait_pane_${pane}`)
                      .layoutWeight(1)
                      .height(28)
                      .fontSize(11)
                      .fontColor(this.portraitToolPane === pane ? '#FFFFFF' : this.palette().text)
                      .backgroundColor(this.portraitToolPane === pane ? this.palette().accent : this.palette().surfaceAlt)
                      .borderRadius(8)
                      .onClick(() => {
                        this.portraitToolPane = pane
                        this.focusedPane = pane
                        if (this.openPanes.indexOf(pane) < 0) {
                          const next = this.openPanes.slice()
                          next.push(pane)
                          this.openPanes = next
                        }
                        this.ensureActiveTiledToolsLoaded()
                      })
                  }, (pane: string) => `pp-${pane}`)
                }
                .width('100%')

                Column() {
                  this.renderPaneByName(this.portraitToolPane)
                }
                .layoutWeight(1)
                .width('100%')
              }
              .layoutWeight(54)
              .width('100%')
            }
            .layoutWeight(1)
            .width('100%')
          }
        }
        .layoutWeight(1)
        .width('100%')
        .padding(10)
      }
      .width('100%')
      .height('100%')
      .backgroundColor(this.palette().bg)

        this.shortcutsOverlay()
        this.appsDrawerOverlay()
        this.taskSwitcherOverlay()
        this.policyAndAuthOverlays()
        this.powerSchedulingOverlay()
        this.selfModifyOverlay()
        this.desktopSelectOverlay()
        this.webServiceOverlay()
      }
    }
    .width('100%')
    .height('100%')
    .onKeyEvent((ev: KeyEvent) => this.handleGlobalKeyEvent(ev))
    .onAreaChange((_: Area, area: Area) => {
      this.widthVp = Number(area.width)
      this.heightVp = Number(area.height)
    })
  }
}
