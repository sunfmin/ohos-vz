import agentclient from 'libagentclient.so'
import { common } from '@kit.AbilityKit'
import { KeyboardAvoidMode } from '@kit.ArkUI'
import {
  AuditEntry,
  AuthInfo,
  ChatMessageItem,
  CoordinatorCounts,
  CoordinatorMessageItem,
  CoordinatorResponse,
  CoordinatorTaskCard,
  DiffLineItem,
  EvidenceHandoffItem,
  FileConflictItem,
  LockScreenTaskSlot,
  NetworkInfo,
  OverviewResponse,
  PendingConfirmationItem,
  PolicyRuleDisplay,
  PowerEventItem,
  PowerStatusInfo,
  ProjectProfileInfo,
  ProjectSummary,
  RememberedRuleItem,
  ScreenshotRefItem,
  SystemChangeItem,
  TaskDetail,
  TaskResponse,
  TaskSummary,
  TerminalEntryItem,
  ToolchainItem,
  WebServiceInfo,
  WebServiceResponse,
} from './Models'
import { DARK_PALETTE, LIGHT_PALETTE, Palette } from './Theme'

interface DispatchTaskSpec {
  project: string
  title: string
  goal: string
  prompt: string
  auto_start: boolean
}

@Entry
@Component
struct Home {
  @State private widthVp: number = 800
  @State private heightVp: number = 600
  @StorageLink('systemDark') private systemDark: boolean = false
  @StorageLink('forcedTheme') private forcedTheme: string = ''
  @StorageLink('requestedTaskId') private requestedTaskId: string = ''
  @StorageLink('requestedPanel') private requestedPanel: string = ''
  @StorageLink('requestedMode') private requestedMode: string = ''
  @StorageLink('requestedAuthOpen') @Watch('onAuthWant') private requestedAuthOpen: number = 0
  @StorageLink('wantRevision') @Watch('onWantChanged') private wantRevision: number = 0

  @State private viewMode: string = 'coordinator'  // coordinator | task
  @State private coordinatorEnabled: boolean = true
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
  @State private coordRightTab: string = 'power'       // power | conflicts | log
  @State private coordPortraitTab: string = 'board'    // board | power | conflicts | log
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
  @State private promptText: string = ''
  @State private terminalInput: string = ''
  @State private terminalNotice: string = ''
  @State private activeTab: string = 'chat'      // portrait task: chat | terminal | evidence | service | policy
  @State private rightTab: string = 'evidence'   // landscape task right pane: evidence | terminal | service | policy
  @State private webService: WebServiceInfo | null = null
  @State private projectProfile: ProjectProfileInfo | null = null
  @State private serviceLogs: string = ''
  @State private serviceNotice: string = ''
  @State private showAuthSheet: boolean = false
  @State private apiKeyInput: string = ''
  @State private authNotice: string = ''

  private pollTimer: number = -1
  private socketPath: string = ''
  private chatScroller: Scroller = new Scroller()
  private lastMsgCount: number = 0
  private wasAuthConfigured: boolean = false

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

  private ensureSocketPath(): string {
    if (!this.socketPath) {
      const files = this.getUIContext().getHostContext()!.filesDir
      this.socketPath = files + '/agent.sock'
    }
    return this.socketPath
  }

  private callDaemon(payload: string): string {
    return agentclient.request(this.ensureSocketPath(), payload)
  }

  private applyRequestedNavigation(): void {
    this.showAuthSheet = this.requestedAuthOpen > 0
    if (this.requestedMode === 'coordinator' && this.coordinatorEnabled) {
      this.viewMode = 'coordinator'
    } else if (this.requestedMode === 'task') {
      this.viewMode = 'task'
    }
    if (this.requestedPanel === 'power') {
      this.coordRightTab = 'power'
      this.coordPortraitTab = 'power'
    } else if (this.requestedPanel === 'conflicts') {
      this.coordRightTab = 'conflicts'
      this.coordPortraitTab = 'conflicts'
    } else if (this.requestedPanel === 'log' || this.requestedPanel === 'dispatch') {
      this.coordRightTab = 'log'
      this.coordPortraitTab = 'log'
    } else if (this.requestedPanel === 'board') {
      this.coordPortraitTab = 'board'
    } else if (this.requestedPanel === 'terminal') {
      this.activeTab = 'terminal'
      this.rightTab = 'terminal'
    } else if (this.requestedPanel === 'evidence') {
      this.activeTab = 'evidence'
      this.rightTab = 'evidence'
    } else if (this.requestedPanel === 'service') {
      this.viewMode = 'task'
      this.activeTab = 'service'
      this.rightTab = 'service'
    } else if (this.requestedPanel === 'policy') {
      this.activeTab = 'policy'
      this.rightTab = 'policy'
    } else if (this.requestedPanel === 'chat') {
      this.activeTab = 'chat'
    }
  }

  private onAuthWant(): void {
    this.showAuthSheet = this.requestedAuthOpen > 0
  }

  private onWantChanged(): void {
    this.applyRequestedNavigation()
    this.refreshAll()
  }

  onPageShow(): void {
    this.getUIContext().setKeyboardAvoidMode(KeyboardAvoidMode.RESIZE)
    this.applyRequestedNavigation()
    this.refreshAll()
    this.startPolling()
  }

  onPageHide(): void {
    this.stopPolling()
  }

  private startPolling(): void {
    if (this.pollTimer >= 0) return
    this.pollTimer = setInterval(() => {
      if (this.viewMode === 'coordinator') {
        this.refreshCoordinator()
      } else if (this.task) {
        this.refreshTask(this.task.task_id)
      } else {
        this.refreshAll()
      }
    }, 650)
  }

  private stopPolling(): void {
    if (this.pollTimer >= 0) {
      clearInterval(this.pollTimer)
      this.pollTimer = -1
    }
  }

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

      if (!this.coordinatorEnabled) {
        this.viewMode = 'task'
      } else if (this.requestedMode === 'coordinator') {
        this.viewMode = 'coordinator'
      } else if (this.requestedTaskId.length > 0 || this.requestedMode === 'task') {
        this.viewMode = 'task'
      }

      const targetId = this.requestedTaskId.length > 0
        ? this.requestedTaskId
        : (this.task ? this.task.task_id : (resp.active_task_id ?? (this.tasks.length > 0 ? this.tasks[0].task_id : '')))
      if (targetId.length > 0) {
        this.refreshTask(targetId)
      } else if (this.viewMode === 'task' && this.projects.length > 0) {
        this.createTaskForProject(this.projects[0].name)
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
        if (!this.wasAuthConfigured && resp.auth.configured) {
          this.showAuthSheet = false
        }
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

  private openTask(taskId: string, preferredPanel?: string): void {
    this.viewMode = 'task'
    if (preferredPanel === 'terminal') {
      this.activeTab = 'terminal'
      this.rightTab = 'terminal'
    } else if (preferredPanel === 'evidence') {
      this.activeTab = 'evidence'
      this.rightTab = 'evidence'
    } else if (preferredPanel === 'service') {
      this.activeTab = 'service'
      this.rightTab = 'service'
    } else if (preferredPanel === 'policy') {
      this.activeTab = 'policy'
      this.rightTab = 'policy'
    } else if (preferredPanel === 'chat') {
      this.activeTab = 'chat'
    }
    this.refreshTask(taskId)
  }

  private returnToCoordinator(): void {
    if (!this.coordinatorEnabled) return
    this.viewMode = 'coordinator'
    this.refreshCoordinator()
  }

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
        auto_start: true,
      },
      {
        project: primaryProj,
        title: `${primaryProj} · 同仓任务 B`,
        goal: '在独立工作副本中核验边界条件与回归测试',
        prompt: '在当前独立副本核验边界条件并运行测试。',
        auto_start: true,
      },
      {
        project: secondProj,
        title: `${secondProj} · 跨仓任务 C`,
        goal: '在另一仓库独立副本核对联动接口与界面状态',
        prompt: '检查跨仓联动状态并确认测试结果。',
        auto_start: true,
      },
    ]
    try {
      const resp = JSON.parse(this.callDaemon(JSON.stringify({
        op: 'coordinator_dispatch',
        prompt: customNote.length > 0 ? customNote : '派发两项同仓并行任务与一项跨仓任务',
        tasks: specs,
      }))) as CoordinatorResponse
      if (resp.ok) {
        this.coordPromptInput = ''
        this.coordNotice = `已派发 ${(resp.dispatched_task_ids ?? []).length} 项独立副本任务`
        this.refreshCoordinator()
      } else {
        this.coordNotice = resp.error ?? '派发并行任务失败'
      }
    } catch {
      this.coordNotice = '派发请求解析失败'
    }
  }

  private stopSpecificTask(taskId: string): void {
    try {
      const resp = JSON.parse(this.callDaemon(JSON.stringify({
        op: 'stop_turn',
        task_id: taskId,
      }))) as TaskResponse
      this.coordNotice = resp.ok ? `已单独停止任务 ${taskId}（其他任务未受影响）` : (resp.error ?? '停止失败')
      if (this.task && this.task.task_id === taskId && resp.task) {
        this.task = resp.task
        this.running = false
      }
      this.refreshCoordinator()
    } catch {
      this.coordNotice = '停止任务异常'
    }
  }

  private checkOrIntegrateTask(taskId: string): void {
    try {
      const resp = JSON.parse(this.callDaemon(JSON.stringify({
        op: 'integrate_task',
        task_id: taskId,
      }))) as TaskResponse
      if (resp.ok) {
        this.coordNotice = `任务 ${taskId} 无冲突改动已安全合并（原始未提交修改已保留）`
      } else if (resp.error_code === 'file_conflict') {
        this.coordNotice = '检测到同文件冲突，已阻止静默覆盖，请在「冲突与转交」中查看差异并选择保留方案'
        this.coordRightTab = 'conflicts'
        this.coordPortraitTab = 'conflicts'
      } else {
        this.coordNotice = resp.error ?? '合并检查失败'
      }
      this.refreshCoordinator()
      if (this.task && this.task.task_id === taskId) this.refreshTask(taskId)
    } catch {
      this.coordNotice = '合并检查异常'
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
        ? (resp.conflict?.resolution_note ?? '冲突已按人工选择解决')
        : (resp.error ?? '冲突解决失败')
      this.refreshCoordinator()
      if (this.task) this.refreshTask(this.task.task_id)
    } catch {
      this.coordNotice = '提交冲突选择异常'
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
        ? (action === 'approve' ? '跨项目证据转交已批准并投递至目标任务' : '已拒绝跨项目证据转交')
        : (resp.error ?? '处理证据转交失败')
      this.refreshCoordinator()
      if (this.task) this.refreshTask(this.task.task_id)
    } catch {
      this.coordNotice = '处理证据转交异常'
    }
  }

  private runTaskTerminal(cmdOverride?: string): void {
    if (!this.task) return
    const cmd = (cmdOverride ?? this.terminalInput).trim()
    if (!cmd) return
    try {
      const resp = JSON.parse(this.callDaemon(JSON.stringify({
        op: 'task_terminal_exec',
        task_id: this.task.task_id,
        command: cmd,
      }))) as TaskResponse
      if (resp.task) this.task = resp.task
      if (resp.ok) {
        if (!cmdOverride) this.terminalInput = ''
        this.terminalNotice = `命令退出码 ${resp.exit_code ?? 0}`
      } else {
        this.terminalNotice = resp.error ?? '执行命令失败'
      }
      this.refreshCoordinator()
    } catch {
      this.terminalNotice = '终端执行请求失败'
    }
  }

  private recoverCurrentTask(): void {
    if (!this.task) return
    try {
      const resp = JSON.parse(this.callDaemon(JSON.stringify({
        op: 'recover_task',
        task_id: this.task.task_id,
      }))) as TaskResponse
      if (resp.task) this.task = resp.task
      this.policyNotice = resp.ok
        ? `原工作区重连=${resp.workspace_reconnected ? '成功' : '未找到'} · 旧命令重发=${resp.replayed_commands ?? 0} · 授权状态已保留`
        : (resp.error ?? '恢复核验失败')
    } catch {
      this.policyNotice = '恢复核验异常'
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
        this.task = resp.task
        if (resp.auth) this.auth = resp.auth
        if (resp.system_changes) this.systemChanges = resp.system_changes
        this.daemonError = ''
        this.refreshOverviewList()
      } else {
        this.daemonError = resp.error ?? '创建项目任务失败'
      }
    } catch {
      this.daemonError = '创建任务响应异常'
    }
  }

  private refreshOverviewList(): void {
    try {
      const resp = JSON.parse(this.callDaemon('{"op":"get_overview"}')) as OverviewResponse
      if (resp.ok) {
        this.projects = resp.projects ?? []
        this.tasks = resp.tasks ?? []
        if (resp.auth) this.auth = resp.auth
      }
    } catch {
      // ignore
    }
  }

  private sendPrompt(text?: string): void {
    const prompt = (text ?? this.promptText).trim()
    if (!prompt || !this.task) return
    const raw = this.callDaemon(JSON.stringify({
      op: 'send_prompt',
      task_id: this.task.task_id,
      prompt: prompt,
    }))
    try {
      const resp = JSON.parse(raw) as TaskResponse
      if (resp.auth) this.auth = resp.auth
      if (resp.network) this.network = resp.network
      if (resp.task) this.task = resp.task
      this.running = resp.running === true
      if (!resp.ok && resp.error_code === 'auth_required') {
        this.showAuthSheet = true
      } else if (resp.ok) {
        this.promptText = ''
      }
    } catch {
      this.daemonError = '发送指令失败'
    }
  }

  private stopTurn(): void {
    if (!this.task) return
    this.stopSpecificTask(this.task.task_id)
  }

  private retryTurn(): void {
    if (!this.task) return
    try {
      const resp = JSON.parse(this.callDaemon(JSON.stringify({
        op: 'retry_turn',
        task_id: this.task.task_id,
      }))) as TaskResponse
      if (resp.auth) this.auth = resp.auth
      if (resp.network) this.network = resp.network
      if (resp.task) this.task = resp.task
      this.running = resp.running === true
      if (!resp.ok && resp.error_code === 'auth_required') {
        this.showAuthSheet = true
      }
    } catch {
      this.daemonError = '重试失败'
    }
  }

  private selectProject(projectName: string): void {
    try {
      const resp = JSON.parse(this.callDaemon(JSON.stringify({
        op: 'select_project',
        project: projectName,
      }))) as TaskResponse
      if (resp.auth) this.auth = resp.auth
      if (resp.network) this.network = resp.network
      if (resp.task) {
        this.task = resp.task
        this.localActionNotice = `已切换至项目 ${projectName}`
        this.refreshAll()
      } else if (!resp.ok && resp.error) {
        this.daemonError = resp.error
      }
    } catch {
      this.daemonError = '切换项目失败'
    }
  }

  private refreshGitOffline(): void {
    if (!this.task) return
    try {
      const resp = JSON.parse(this.callDaemon(JSON.stringify({
        op: 'refresh_git',
        task_id: this.task.task_id,
      }))) as TaskResponse
      if (resp.network) this.network = resp.network
      if (resp.task) {
        this.task = resp.task
        this.localActionNotice = '已刷新本机 Git 改动'
      }
    } catch {
      this.daemonError = '刷新改动失败'
    }
  }

  private runLocalTestOffline(): void {
    if (!this.task) return
    try {
      const resp = JSON.parse(this.callDaemon(JSON.stringify({
        op: 'run_local_test',
        task_id: this.task.task_id,
      }))) as TaskResponse
      if (resp.network) this.network = resp.network
      if (resp.task) this.task = resp.task
      this.localActionNotice = resp.ok ? '本机编译与测试通过' : '本机测试返回非零退出码'
    } catch {
      this.daemonError = '本机编译测试失败'
    }
  }

  private runAppActionOffline(action: string): void {
    if (!this.task) return
    try {
      const resp = JSON.parse(this.callDaemon(JSON.stringify({
        op: 'app_action',
        project: this.task.project,
        task_id: this.task.task_id,
        action: action,
      }))) as TaskResponse
      if (resp.network) this.network = resp.network
      if (resp.task) this.task = resp.task
      this.localActionNotice = resp.ok ? `本机应用操作 ${action} 成功` : (resp.error ?? `应用操作 ${action} 失败`)
    } catch {
      this.daemonError = `应用操作 ${action} 失败`
    }
  }

  private resolveHandoffTrial(op: string): void {
    if (!this.task) return
    try {
      const resp = JSON.parse(this.callDaemon(JSON.stringify({
        op: op,
        project: this.task.project,
        task_id: this.task.task_id,
        expected_candidate: this.task.active_handoff?.candidate_release ?? '',
      }))) as TaskResponse
      if (resp.task) this.task = resp.task
      else if (!resp.ok && resp.error) this.daemonError = resp.error
    } catch {
      this.daemonError = '候选版本操作失败'
    }
  }

  private handoffStatusLabel(st: string): string {
    switch (st) {
      case 'candidate_ready': return '候选版试用中'
      case 'kept': return '已保留为稳定版'
      case 'rolled_back': return '已撤回至稳定版'
      case 'building_candidate': return '正在构建候选版'
      case 'running': return 'AI 修复中'
      case 'stale_version': return '版本已过期'
      case 'disconnected': return '断网中断'
      case 'interrupted': return '试用中断已恢复'
      case 'failed': return '失败（保留稳定版）'
      default: return st
    }
  }

  private compactContext(): void {
    if (!this.task) return
    try {
      const resp = JSON.parse(this.callDaemon(JSON.stringify({
        op: 'compact_context',
        task_id: this.task.task_id,
      }))) as TaskResponse
      if (resp.task) this.task = resp.task
    } catch {
      // ignore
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
      if (!resp.ok && resp.error) {
        this.policyNotice = resp.error
      } else if (action === 'remember_project') {
        this.policyNotice = '已在当前项目内记住该作用域规则，可随时撤销'
      } else if (action === 'cancel') {
        this.policyNotice = '已取消待确认操作，不会在稍后自动执行'
      }
      this.refreshOverviewList()
      this.refreshCoordinator()
    } catch {
      // ignore
    }
  }

  private setProjectRule(category: string, effect: string): void {
    if (!this.task) return
    try {
      const resp = JSON.parse(this.callDaemon(JSON.stringify({
        op: 'set_project_rule',
        task_id: this.task.task_id,
        project: this.task.project,
        category: category,
        effect: effect,
      }))) as TaskResponse
      if (resp.task) this.task = resp.task
      this.policyNotice = resp.ok ? `已更新项目基础规则：${category} -> ${this.effectLabel(effect)}` : (resp.error ?? '更新规则失败')
      this.refreshOverviewList()
    } catch {
      this.policyNotice = '更新项目规则失败'
    }
  }

  private nextConfigurableEffect(cur: string): string {
    if (cur === 'allow') return 'ask'
    if (cur === 'ask') return 'deny'
    return 'allow'
  }

  private revokeProjectRule(ruleId: string): void {
    if (!this.task) return
    try {
      const resp = JSON.parse(this.callDaemon(JSON.stringify({
        op: 'revoke_project_rule',
        task_id: this.task.task_id,
        project: this.task.project,
        rule_id: ruleId,
      }))) as TaskResponse
      if (resp.task) this.task = resp.task
      this.policyNotice = resp.ok ? '已撤销该记住规则，对下一条命令立即生效' : (resp.error ?? '撤销失败')
      this.refreshOverviewList()
    } catch {
      this.policyNotice = '撤销规则失败'
    }
  }

  private resetProjectPolicy(): void {
    if (!this.task) return
    try {
      const resp = JSON.parse(this.callDaemon(JSON.stringify({
        op: 'reset_project_policy',
        task_id: this.task.task_id,
        project: this.task.project,
      }))) as TaskResponse
      if (resp.task) this.task = resp.task
      this.policyNotice = resp.ok ? '已撤销全部持久规则，回到保守默认策略' : (resp.error ?? '重置策略失败')
      this.refreshOverviewList()
    } catch {
      this.policyNotice = '重置策略失败'
    }
  }

  private resolveSystemChange(changeId: string, action: string): void {
    try {
      const resp = JSON.parse(this.callDaemon(JSON.stringify({
        op: 'system_resolve_change',
        change_id: changeId,
        action: action,
      }))) as TaskResponse
      if (resp.system_changes) this.systemChanges = resp.system_changes
      if (resp.task) this.task = resp.task
      this.policyNotice = resp.ok
        ? (action === 'approve_and_apply' ? '独立系统变更已生效并保存回退快照' : '已取消或拒绝系统变更')
        : (resp.error ?? '处理系统变更失败')
    } catch {
      this.policyNotice = '处理系统变更异常'
    }
  }

  private rollbackSystemChange(changeId: string): void {
    try {
      const resp = JSON.parse(this.callDaemon(JSON.stringify({
        op: 'system_rollback_change',
        change_id: changeId,
      }))) as TaskResponse
      if (resp.system_changes) this.systemChanges = resp.system_changes
      if (resp.task) this.task = resp.task
      this.policyNotice = resp.ok ? '已回退系统变更并恢复变更前快照' : (resp.error ?? '回退失败')
    } catch {
      this.policyNotice = '回退系统变更异常'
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
        this.authNotice = '已保存本机授权（敏感内容已隐藏）'
        this.showAuthSheet = false
        if (this.task) this.refreshTask(this.task.task_id)
        this.refreshCoordinator()
      } else {
        this.authNotice = resp.error ?? '保存授权失败'
      }
    } catch {
      this.authNotice = '写入授权异常'
    }
  }

  private startDeviceAuth(): void {
    try {
      const resp = JSON.parse(this.callDaemon('{"op":"auth_start_device"}')) as TaskResponse
      if (resp.auth) this.auth = resp.auth
      this.authNotice = resp.message ?? '请在终端运行 codex login --device-auth 完成登录'
    } catch {
      this.authNotice = '获取设备登录指引失败'
    }
  }

  private revokeAuth(): void {
    try {
      const resp = JSON.parse(this.callDaemon('{"op":"auth_revoke"}')) as TaskResponse
      if (resp.auth) this.auth = resp.auth
      this.authNotice = resp.message ?? '已撤销本机授权'
      if (this.task) this.refreshTask(this.task.task_id)
    } catch {
      this.authNotice = '撤销授权失败'
    }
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
      case 'disconnected': return '中断待恢复'
      case 'offline': return '离线待恢复'
      case 'auth_required': return '缺少授权'
      case 'waiting_confirm': return '等待授权'
      case 'waiting_conflict': return '冲突待决'
      case 'waiting_handoff': return '转交待审'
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

  private policyRulesList(): PolicyRuleDisplay[] {
    if (!this.task) return []
    const r = this.task.policy.rules
    return [
      { key: 'read_only', label: '只读检查项目文件', effect: r.read_only, configurable: true },
      { key: 'local_edit_exec', label: '本地编辑、构建与测试', effect: r.local_edit_exec, configurable: true },
      { key: 'git_commit', label: '本地 Git 提交', effect: r.git_commit, configurable: true },
      { key: 'external_write', label: '外部写入与 Git Push', effect: r.external_write, configurable: true },
      { key: 'sensitive_resource', label: '敏感资源与越界路径（硬边界）', effect: r.sensitive_resource, configurable: false },
      { key: 'system_modify', label: '系统与规则修改（需独立授权）', effect: r.system_modify, configurable: false },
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

  private shortId(id?: string): string {
    if (!id || id.length === 0) return 'pid-unknown'
    return id.length > 14 ? id.substring(0, 14) : id
  }

  private effectLabel(effect: string): string {
    if (effect === 'allow') return '允许'
    if (effect === 'ask') return '需确认'
    if (effect === 'revoked') return '已撤销'
    if (effect === 'expired') return '已超时'
    if (effect === 'cancelled') return '已取消'
    return '禁止'
  }

  private ruleSourceLabel(source?: string): string {
    switch (source) {
      case 'project_remembered': return '项目记住'
      case 'one_time': return '仅本次'
      case 'repo_stricter': return '仓库更严'
      case 'scope_mismatch': return '作用域变更'
      case 'system_separate': return '独立系统授权'
      case 'hard_boundary': return '硬边界拦截'
      case 'cross_project_check': return '跨项目校验'
      case 'cross_project_decision': return '跨项目审批'
      case 'same_project_check': return '同项目交接'
      case 'revoked': return '已撤销'
      case 'timeout': return '超时失效'
      case 'cancelled': return '用户取消'
      case 'rejected': return '用户拒绝'
      case 'project_base': return '项目规则'
      default: return '默认策略'
    }
  }

  private systemStatusLabel(status: string): string {
    switch (status) {
      case 'pending': return '待独立授权'
      case 'applied': return '已生效（可回退）'
      case 'rolled_back': return '已回退'
      case 'rejected': return '已拒绝'
      case 'cancelled': return '已取消'
      case 'expired': return '已超时'
      default: return status
    }
  }

  private conflictStatusLabel(status: string): string {
    switch (status) {
      case 'unresolved': return '冲突待裁决'
      case 'resolved_a': return '已采用 A'
      case 'resolved_b': return '已采用 B / 保留原改动'
      case 'kept_separate': return '已各自保留副本'
      default: return status
    }
  }

  private handoffApprovalLabel(status: string): string {
    switch (status) {
      case 'pending_approval': return '待人工批准'
      case 'approved': return '已投递'
      case 'rejected': return '已拒绝'
      case 'denied': return '校验拦截'
      default: return status
    }
  }

  private reversedAuditLog(): AuditEntry[] {
    if (!this.task) return []
    const out: AuditEntry[] = []
    for (let i = this.task.audit_log.length - 1; i >= 0; i--) {
      out.push(this.task.audit_log[i])
    }
    return out
  }

  private reversedCoordMessages(): CoordinatorMessageItem[] {
    const out: CoordinatorMessageItem[] = []
    for (let i = this.coordMessages.length - 1; i >= 0; i--) {
      out.push(this.coordMessages[i])
    }
    return out
  }

  private reversedTerminalHistory(): TerminalEntryItem[] {
    const list = this.task?.terminal_history ?? []
    const out: TerminalEntryItem[] = []
    for (let i = list.length - 1; i >= 0; i--) {
      out.push(list[i])
    }
    return out
  }

  private compactText(text: string, maxLines: number): string {
    const lines = text.split('\n')
    if (lines.length <= maxLines) return text
    return lines.slice(0, maxLines).join('\n') + `\n… (共 ${lines.length} 行)`
  }

  private parseDiffLines(diff: string, maxLines: number): DiffLineItem[] {
    if (!diff) return []
    const raw = diff.split('\n')
    const out: DiffLineItem[] = []
    for (let i = 0; i < raw.length && i < maxLines; i++) {
      const line = raw[i]
      let kind = 'ctx'
      if (line.startsWith('+++') || line.startsWith('---') || line.startsWith('diff ')) kind = 'meta'
      else if (line.startsWith('@@')) kind = 'hunk'
      else if (line.startsWith('+')) kind = 'add'
      else if (line.startsWith('-')) kind = 'del'
      out.push({ index: i, text: line, kind: kind })
    }
    return out
  }

  private diffLines(): DiffLineItem[] {
    return this.parseDiffLines(this.task?.evidence.git_diff ?? '', 120)
  }

  // ---- Shared Header ----

  @Builder
  headerBar() {
    Column({ space: 8 }) {
      Row({ space: 8 }) {
        if (this.viewMode === 'task' && this.coordinatorEnabled) {
          Button('← 总管')
            .id('btn_back_coordinator')
            .height(34)
            .fontSize(12)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.palette().accentText)
            .backgroundColor(this.palette().accentBg)
            .borderRadius(17)
            .onClick(() => this.returnToCoordinator())
        }

        Column({ space: 2 }) {
          Row({ space: 6 }) {
            Text(this.viewMode === 'coordinator' ? '总管工作台' : (this.task?.title || '项目对话'))
              .fontSize(17)
              .fontWeight(FontWeight.Bold)
              .fontColor(this.palette().text)
              .maxLines(1)
            Text(this.auth.version || 'Codex')
              .fontSize(11)
              .fontColor(this.palette().accentText)
              .backgroundColor(this.palette().accentBg)
              .padding({ left: 7, right: 7, top: 2, bottom: 2 })
              .borderRadius(9)
            Text(this.network.online ? (this.network.mode === 'proxy' ? '代理在线' : '本机直连') : '离线模式')
              .fontSize(11)
              .fontWeight(FontWeight.Medium)
              .fontColor(this.network.online ? this.palette().ok : this.palette().warn)
              .backgroundColor(this.network.online ? this.palette().okBg : this.palette().warnBg)
              .padding({ left: 7, right: 7, top: 2, bottom: 2 })
              .borderRadius(9)
            if (this.viewMode === 'coordinator') {
              Text(`并行 ${this.coordCounts.running} · 待拍板 ${this.coordCounts.waiting_human}`)
                .fontSize(11)
                .fontWeight(FontWeight.Medium)
                .fontColor(this.coordCounts.waiting_human > 0 ? this.palette().warn : this.palette().ok)
                .backgroundColor(this.coordCounts.waiting_human > 0 ? this.palette().warnBg : this.palette().okBg)
                .padding({ left: 7, right: 7, top: 2, bottom: 2 })
                .borderRadius(9)
            } else if (this.task) {
              Text(this.statusLabel(this.task.status))
                .fontSize(11)
                .fontWeight(FontWeight.Medium)
                .fontColor(this.statusColor(this.task.status))
                .backgroundColor(this.statusBg(this.task.status))
                .padding({ left: 7, right: 7, top: 2, bottom: 2 })
                .borderRadius(9)
            }
          }
          if (this.viewMode === 'coordinator') {
            Text(`总管协调 ${this.coordCounts.total} 项独立副本任务 · 冲突 ${this.coordCounts.unresolved_conflicts} · 转交待审 ${this.coordCounts.pending_handoffs} · 设备端执行`)
              .fontSize(11)
              .fontColor(this.palette().textMuted)
              .maxLines(1)
          } else if (this.task) {
            Text(`${this.task.isolated_workspace ? '独立副本 ' : ''}项目 ${this.task.project} (${this.shortId(this.task.policy.project_identity)}) · 分支 ${this.task.task_branch ?? this.task.branch} · 终端 ${this.task.terminal_id ?? 'default'} · uid=${this.task.evidence.device_uid}`)
              .fontSize(11)
              .fontColor(this.palette().textMuted)
              .maxLines(1)
          }
        }
        .alignItems(HorizontalAlign.Start)
        .layoutWeight(1)

        if (this.viewMode === 'task' && this.webService && this.webService.url.length > 0) {
          Button('设备浏览器')
            .id('btn_header_open_browser')
            .height(34)
            .fontSize(12)
            .fontWeight(FontWeight.Medium)
            .fontColor('#FFFFFF')
            .backgroundColor(this.palette().accent)
            .borderRadius(17)
            .padding({ left: 10, right: 10 })
            .onClick(() => this.openDeviceBrowser())
        }

        if (this.viewMode === 'coordinator' && this.task) {
          Button('当前任务')
            .id('btn_mode_task')
            .height(34)
            .fontSize(12)
            .fontColor(this.palette().text)
            .backgroundColor(this.palette().surfaceAlt)
            .borderRadius(17)
            .onClick(() => this.openTask(this.task!.task_id))
        }

        Button(this.auth.configured ? '已授权' : '配置授权')
          .height(34)
          .fontSize(12)
          .fontColor(this.auth.configured ? this.palette().ok : '#FFFFFF')
          .backgroundColor(this.auth.configured ? this.palette().okBg : this.palette().danger)
          .borderRadius(17)
          .onClick(() => { this.showAuthSheet = !this.showAuthSheet })

        Button(this.isDark() ? '浅色' : '深色')
          .id('btn_toggle_theme')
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

      if (this.powerStatus) {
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
        .borderRadius(10)
        .onClick(() => {
          if (this.viewMode === 'coordinator') {
            this.coordRightTab = 'power'
            this.coordPortraitTab = 'power'
          }
        })
      }

      if (!this.coordinatorEnabled) {
        Row({ space: 6 }) {
          Text('单会话模式')
            .fontSize(11)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.palette().warn)
          Text('总管分派已关闭（Undo），所有已建任务工作副本、终端与单会话恢复入口保持可用。')
            .fontSize(11)
            .fontColor(this.palette().text)
            .layoutWeight(1)
        }
        .width('100%')
        .padding({ left: 10, right: 10, top: 6, bottom: 6 })
        .backgroundColor(this.palette().warnBg)
        .borderRadius(10)
      } else if (this.viewMode === 'task') {
        Row({ space: 6 }) {
          Text('授权边界')
            .fontSize(11)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.palette().accentText)
          Text(this.task?.policy.summary_zh ?? '默认仅允许当前项目副本内读写、构建与测试 · 阻止越权路径、敏感凭据与对外写入')
            .fontSize(11)
            .fontColor(this.palette().textMuted)
            .layoutWeight(1)
            .maxLines(2)
        }
        .width('100%')
        .padding({ left: 10, right: 10, top: 6, bottom: 6 })
        .backgroundColor(this.palette().surfaceAlt)
        .borderRadius(10)
        .onClick(() => {
          if (this.isLandscape()) this.rightTab = 'policy'
          else this.activeTab = 'policy'
        })
      }
    }
    .width('100%')
    .padding({ left: 14, right: 14, top: 10, bottom: 10 })
    .backgroundColor(this.palette().surface)
    .border({ width: { bottom: 1 }, color: this.palette().border })
  }

  // ---- Coordinator Mode Views ----

  @Builder
  coordinatorTaskCardView(card: CoordinatorTaskCard) {
    Column({ space: 6 }) {
      Row({ space: 6 }) {
        Text(card.dispatch_kind === 'same_repo' ? '同仓并行' : '跨仓任务')
          .fontSize(10)
          .fontWeight(FontWeight.Bold)
          .fontColor(card.dispatch_kind === 'same_repo' ? this.palette().accentText : this.palette().ok)
          .backgroundColor(card.dispatch_kind === 'same_repo' ? this.palette().accentBg : this.palette().okBg)
          .padding({ left: 6, right: 6, top: 2, bottom: 2 })
          .borderRadius(6)
        Text(card.title)
          .fontSize(14)
          .fontWeight(FontWeight.Bold)
          .fontColor(this.palette().text)
          .layoutWeight(1)
          .maxLines(1)
        Text(this.statusLabel(card.status))
          .fontSize(11)
          .fontWeight(FontWeight.Bold)
          .fontColor(this.statusColor(card.status))
          .backgroundColor(this.statusBg(card.status))
          .padding({ left: 8, right: 8, top: 3, bottom: 3 })
          .borderRadius(8)
      }
      .width('100%')

      Text(`项目 ${card.project} · 分支 ${card.task_branch} · 终端 ${card.terminal_id} · 独立副本 ${card.isolated_workspace ? '已隔离' : '共享'}`)
        .fontSize(11)
        .fontColor(this.palette().textMuted)
        .maxLines(1)

      Text(card.real_progress_summary)
        .fontSize(12)
        .fontColor(this.palette().text)
        .maxLines(2)

      if ((card.pause_reason ?? '').length > 0 || card.draining_to_pause) {
        Column({ space: 3 }) {
          Text(card.draining_to_pause ? `收尾当前编译测试中：${card.pause_reason ?? ''}` : `暂停原因：${card.pause_reason ?? ''}`)
            .fontSize(11)
            .fontWeight(FontWeight.Bold)
            .fontColor(card.status === 'paused_suspend' || card.pause_reason_code === 'low_battery' || card.pause_reason_code === 'thermal_limit'
              ? this.palette().danger : this.palette().warn)
          if ((card.resume_hint ?? '').length > 0) {
            Text(`恢复方式：${card.resume_hint}`)
              .fontSize(11)
              .fontColor(this.palette().text)
          }
          if ((card.queued_rounds_count ?? 0) > 0) {
            Text(`检查点已保留待续轮次：${card.queued_rounds_count} 轮（不丢、不重复提交）`)
              .fontSize(10)
              .fontColor(this.palette().textMuted)
          }
        }
        .alignItems(HorizontalAlign.Start)
        .width('100%')
        .padding(8)
        .backgroundColor(card.status === 'paused_suspend' || card.pause_reason_code === 'low_battery' || card.pause_reason_code === 'thermal_limit'
          ? this.palette().dangerBg : this.palette().warnBg)
        .borderRadius(8)
      } else if (card.waiting_reason.length > 0) {
        Text(`等待人工原因：${card.waiting_reason}`)
          .fontSize(11)
          .fontWeight(FontWeight.Medium)
          .fontColor(this.palette().warn)
          .width('100%')
          .padding(7)
          .backgroundColor(this.palette().warnBg)
          .borderRadius(8)
      }

      Row({ space: 6 }) {
        Button('进入接手')
          .id(`btn_open_task_${card.task_id}`)
          .height(32)
          .fontSize(12)
          .fontColor('#FFFFFF')
          .backgroundColor(this.palette().accent)
          .borderRadius(8)
          .onClick(() => this.openTask(card.task_id))

        if (card.status === 'paused_power' || card.status === 'paused_suspend' || card.status === 'paused_manual') {
          Button('恢复任务')
            .id(`btn_resume_task_${card.task_id}`)
            .height(32)
            .fontSize(12)
            .fontColor('#FFFFFF')
            .backgroundColor(this.palette().ok)
            .borderRadius(8)
            .onClick(() => this.resumePausedTask(card.task_id))
        }

        if (card.status !== 'completed' && card.status !== 'cancelled') {
          Button(card.run_to_completion ? '跑到完成:开' : '跑到完成')
            .id(`btn_rtc_task_${card.task_id}`)
            .height(32)
            .fontSize(11)
            .fontColor(card.run_to_completion ? '#FFFFFF' : this.palette().accentText)
            .backgroundColor(card.run_to_completion ? this.palette().warn : this.palette().accentBg)
            .borderRadius(8)
            .onClick(() => this.toggleRunToCompletion(card.task_id, card.run_to_completion === true))
        }

        Button('终端')
          .height(32)
          .fontSize(12)
          .fontColor(this.palette().text)
          .backgroundColor(this.palette().surfaceAlt)
          .borderRadius(8)
          .onClick(() => this.openTask(card.task_id, 'terminal'))

        if (card.running) {
          Button('单独停止')
            .id(`btn_stop_task_${card.task_id}`)
            .height(32)
            .fontSize(12)
            .fontColor('#FFFFFF')
            .backgroundColor(this.palette().danger)
            .borderRadius(8)
            .onClick(() => this.stopSpecificTask(card.task_id))
        } else if (card.isolated_workspace) {
          Button('合并检查')
            .id(`btn_integrate_task_${card.task_id}`)
            .height(32)
            .fontSize(12)
            .fontColor(this.palette().accentText)
            .backgroundColor(this.palette().accentBg)
            .borderRadius(8)
            .onClick(() => this.checkOrIntegrateTask(card.task_id))
        }

        if (card.baseline_exit_code >= 0 || card.final_exit_code >= 0) {
          Text(`exit ${card.baseline_exit_code}->${card.final_exit_code}`)
            .fontSize(11)
            .fontFamily('monospace')
            .fontColor(card.final_exit_code === 0 ? this.palette().ok : this.palette().danger)
            .margin({ left: 4 })
        }
      }
      .width('100%')
    }
    .alignItems(HorizontalAlign.Start)
    .width('100%')
    .padding(12)
    .backgroundColor(this.palette().surface)
    .border({ width: 1, color: card.needs_human ? this.palette().warn : this.palette().border })
    .borderRadius(12)
  }

  @Builder
  coordinatorBoardPane() {
    Column({ space: 10 }) {
      if (this.daemonError.length > 0) {
        Text(this.daemonError)
          .fontSize(12)
          .fontColor(this.palette().danger)
          .padding(10)
          .width('100%')
          .backgroundColor(this.palette().dangerBg)
          .borderRadius(10)
      }
      if (this.coordNotice.length > 0) {
        Text(this.coordNotice)
          .fontSize(12)
          .fontColor(this.palette().accentText)
          .padding(9)
          .width('100%')
          .backgroundColor(this.palette().accentBg)
          .borderRadius(10)
      }

      this.authBannerOrSheet()

      Scroll() {
        Column({ space: 10 }) {
          // Top priority: tasks waiting on human decision so user finds & opens them in 1 tap.
          if (this.needsHumanTasks.length > 0) {
            Column({ space: 6 }) {
              Text(`需拍板任务 (${this.needsHumanTasks.length}) · 点击直接接手`)
                .fontSize(13)
                .fontWeight(FontWeight.Bold)
                .fontColor(this.palette().warn)
              ForEach(this.needsHumanTasks, (wt: CoordinatorTaskCard) => {
                Row({ space: 8 }) {
                  Column({ space: 2 }) {
                    Text(`${wt.title} · ${this.statusLabel(wt.status)}`)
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
                    .height(34)
                    .fontSize(12)
                    .fontColor('#FFFFFF')
                    .backgroundColor(this.palette().warn)
                    .borderRadius(8)
                    .onClick(() => this.openTask(wt.task_id))
                }
                .width('100%')
                .padding(9)
                .backgroundColor(this.palette().surface)
                .borderRadius(10)
              }, (wt: CoordinatorTaskCard) => `wait-${wt.task_id}-${wt.status}-${wt.waiting_reason}`)
            }
            .alignItems(HorizontalAlign.Start)
            .width('100%')
            .padding(10)
            .backgroundColor(this.palette().warnBg)
            .border({ width: 1, color: this.palette().warn })
            .borderRadius(12)
          }

          if (this.coordTasks.length === 0) {
            Column({ space: 6 }) {
              Text('暂无并行任务')
                .fontSize(14)
                .fontWeight(FontWeight.Bold)
                .fontColor(this.palette().text)
              Text('在下方输入总管任务或点击「一键派发 2同仓+1跨仓」，为每个 Agent 自动创建独立代码副本、终端与会话。')
                .fontSize(12)
                .fontColor(this.palette().textMuted)
            }
            .alignItems(HorizontalAlign.Start)
            .width('100%')
            .padding(14)
            .backgroundColor(this.palette().surface)
            .border({ width: 1, color: this.palette().border })
            .borderRadius(12)
          } else {
            ForEach(this.coordTasks, (card: CoordinatorTaskCard) => {
              this.coordinatorTaskCardView(card)
            }, (card: CoordinatorTaskCard) => `${card.task_id}-${card.status}-${card.running}-${card.updated_at}-${card.unresolved_conflicts_count}`)
          }
        }
        .width('100%')
        .padding({ bottom: 8 })
      }
      .layoutWeight(1)
      .width('100%')
      .scrollBar(BarState.Auto)

      // Coordinator dispatch bar
      Column({ space: 8 }) {
        Row({ space: 6 }) {
          Button('一键派发 2同仓+1跨仓')
            .id('btn_dispatch_demo')
            .height(30)
            .fontSize(11)
            .fontColor(this.palette().accentText)
            .backgroundColor(this.palette().accentBg)
            .borderRadius(15)
            .onClick(() => this.dispatchDefaultParallelSet())
          Button('扫描冲突')
            .height(30)
            .fontSize(11)
            .fontColor(this.palette().text)
            .backgroundColor(this.palette().surfaceAlt)
            .borderRadius(15)
            .onClick(() => {
              this.callDaemon('{"op":"check_conflicts"}')
              this.refreshCoordinator()
            })
        }
        .width('100%')

        Row({ space: 8 }) {
          TextInput({ text: this.coordPromptInput, placeholder: '在总管对话里输入并行目标，将派发独立副本任务…' })
            .layoutWeight(1)
            .height(42)
            .fontSize(13)
            .fontColor(this.palette().text)
            .placeholderColor(this.palette().textMuted)
            .backgroundColor(this.palette().surfaceAlt)
            .borderRadius(12)
            .onChange((v: string) => { this.coordPromptInput = v })
            .onSubmit(() => this.dispatchDefaultParallelSet())

          Button('派发')
            .id('btn_coord_send')
            .height(42)
            .fontSize(13)
            .fontColor('#FFFFFF')
            .backgroundColor(this.palette().accent)
            .borderRadius(12)
            .onClick(() => this.dispatchDefaultParallelSet())
        }
        .width('100%')
      }
      .width('100%')
      .padding(10)
      .backgroundColor(this.palette().surface)
      .border({ width: 1, color: this.palette().border })
      .borderRadius(14)
    }
    .width('100%')
    .height('100%')
  }

  @Builder
  conflictsAndHandoffsPane() {
    Scroll() {
      Column({ space: 10 }) {
        // Section 1: Same-file conflicts with unified diff & explicit resolution choices
        Column({ space: 8 }) {
          Text(`同文件冲突裁决 (${this.coordConflicts.length}) · 禁止静默覆盖`)
            .fontSize(14)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.palette().text)
          if (this.coordConflicts.length === 0) {
            Text('当前无同文件改动冲突；原始工作区未提交修改受保护。')
              .fontSize(12)
              .fontColor(this.palette().textMuted)
          } else {
            ForEach(this.coordConflicts, (cfl: FileConflictItem) => {
              Column({ space: 6 }) {
                Row({ space: 6 }) {
                  Text(cfl.file_path)
                    .fontSize(13)
                    .fontFamily('monospace')
                    .fontWeight(FontWeight.Bold)
                    .fontColor(this.palette().text)
                    .layoutWeight(1)
                  Text(this.conflictStatusLabel(cfl.status))
                    .fontSize(11)
                    .fontWeight(FontWeight.Bold)
                    .fontColor(cfl.status === 'unresolved' ? this.palette().danger : this.palette().ok)
                    .backgroundColor(cfl.status === 'unresolved' ? this.palette().dangerBg : this.palette().okBg)
                    .padding({ left: 7, right: 7, top: 2, bottom: 2 })
                    .borderRadius(6)
                }
                .width('100%')

                Text(`对比：A=${cfl.task_a_title} (${cfl.task_a_branch})  ↔  B=${cfl.task_b_title} (${cfl.task_b_branch})`)
                  .fontSize(11)
                  .fontColor(this.palette().textMuted)

                Column({ space: 1 }) {
                  ForEach(this.parseDiffLines(cfl.compare_diff, 40), (line: DiffLineItem) => {
                    Text(line.text.length > 0 ? line.text : ' ')
                      .fontSize(11)
                      .fontFamily('monospace')
                      .fontColor(line.kind === 'add' ? this.palette().ok
                        : line.kind === 'del' ? this.palette().danger
                        : line.kind === 'hunk' ? this.palette().accentText
                        : this.palette().text)
                      .width('100%')
                      .padding({ left: 6, right: 6, top: 1, bottom: 1 })
                      .backgroundColor(line.kind === 'add' ? this.palette().diffAddBg
                        : line.kind === 'del' ? this.palette().diffDelBg
                        : line.kind === 'hunk' ? this.palette().diffHunkBg
                        : Color.Transparent)
                  }, (line: DiffLineItem) => `${cfl.conflict_id}-d-${line.index}`)
                }
                .width('100%')
                .backgroundColor(this.palette().codeBg)
                .borderRadius(8)
                .clip(true)

                if (cfl.status === 'unresolved') {
                  Row({ space: 6 }) {
                    Button('采用 A')
                      .id(`btn_conflict_a_${cfl.conflict_id}`)
                      .height(32)
                      .fontSize(11)
                      .fontColor('#FFFFFF')
                      .backgroundColor(this.palette().accent)
                      .borderRadius(8)
                      .onClick(() => this.resolveConflict(cfl.conflict_id, 'choose_task_a'))
                    Button(cfl.task_b_id === 'primary_workspace' ? '保留原改动' : '采用 B')
                      .id(`btn_conflict_b_${cfl.conflict_id}`)
                      .height(32)
                      .fontSize(11)
                      .fontColor(this.palette().ok)
                      .backgroundColor(this.palette().okBg)
                      .borderRadius(8)
                      .onClick(() => this.resolveConflict(
                        cfl.conflict_id,
                        cfl.task_b_id === 'primary_workspace' ? 'keep_primary' : 'choose_task_b'
                      ))
                    Button('各自保留副本')
                      .id(`btn_conflict_sep_${cfl.conflict_id}`)
                      .height(32)
                      .fontSize(11)
                      .fontColor(this.palette().text)
                      .backgroundColor(this.palette().surfaceAlt)
                      .borderRadius(8)
                      .onClick(() => this.resolveConflict(cfl.conflict_id, 'keep_separate'))
                  }
                  .width('100%')
                } else if (cfl.resolution_note.length > 0) {
                  Text(cfl.resolution_note)
                    .fontSize(11)
                    .fontColor(this.palette().ok)
                }
              }
              .alignItems(HorizontalAlign.Start)
              .width('100%')
              .padding(10)
              .backgroundColor(cfl.status === 'unresolved' ? this.palette().warnBg : this.palette().surfaceAlt)
              .border({ width: 1, color: cfl.status === 'unresolved' ? this.palette().warn : this.palette().border })
              .borderRadius(10)
            }, (cfl: FileConflictItem) => `${cfl.conflict_id}-${cfl.status}`)
          }
        }
        .alignItems(HorizontalAlign.Start)
        .width('100%')
        .padding(12)
        .backgroundColor(this.palette().surface)
        .border({ width: 1, color: this.palette().border })
        .borderRadius(12)

        // Section 2: Task-scoped & Cross-project Evidence Handoffs
        Column({ space: 8 }) {
          Text(`按任务 / 跨项目证据转交 (${this.coordHandoffs.length})`)
            .fontSize(14)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.palette().text)
          if (this.coordHandoffs.length === 0) {
            Text('暂无证据转交记录；转交仅传递选中的截图、复现步骤与版本，跨项目先校验权限、来源和范围。')
              .fontSize(12)
              .fontColor(this.palette().textMuted)
          } else {
            ForEach(this.coordHandoffs, (hf: EvidenceHandoffItem) => {
              Column({ space: 5 }) {
                Row({ space: 6 }) {
                  Text(hf.cross_project ? '跨项目转交' : '同项目交接')
                    .fontSize(10)
                    .fontWeight(FontWeight.Bold)
                    .fontColor(hf.cross_project ? this.palette().warn : this.palette().accentText)
                    .backgroundColor(hf.cross_project ? this.palette().warnBg : this.palette().accentBg)
                    .padding({ left: 6, right: 6, top: 2, bottom: 2 })
                    .borderRadius(6)
                  Text(`${hf.source_project} → ${hf.target_project} (${hf.target_task_id})`)
                    .fontSize(12)
                    .fontWeight(FontWeight.Bold)
                    .fontColor(this.palette().text)
                    .layoutWeight(1)
                    .maxLines(1)
                  Text(this.handoffApprovalLabel(hf.status))
                    .fontSize(10)
                    .fontWeight(FontWeight.Bold)
                    .fontColor(hf.status === 'approved' ? this.palette().ok
                      : hf.status === 'pending_approval' ? this.palette().warn : this.palette().danger)
                }
                .width('100%')

                Row({ space: 6 }) {
                  Text(`来源:${hf.checks.source_ok ? '通过' : '拦截'}`)
                    .fontSize(10)
                    .fontColor(hf.checks.source_ok ? this.palette().ok : this.palette().danger)
                    .backgroundColor(hf.checks.source_ok ? this.palette().okBg : this.palette().dangerBg)
                    .padding({ left: 6, right: 6, top: 2, bottom: 2 })
                    .borderRadius(5)
                  Text(`范围:${hf.checks.scope_ok ? '通过' : '拦截'}`)
                    .fontSize(10)
                    .fontColor(hf.checks.scope_ok ? this.palette().ok : this.palette().danger)
                    .backgroundColor(hf.checks.scope_ok ? this.palette().okBg : this.palette().dangerBg)
                    .padding({ left: 6, right: 6, top: 2, bottom: 2 })
                    .borderRadius(5)
                  Text(`权限:${hf.checks.permission_ok ? '已允许' : (hf.status === 'pending_approval' ? '待批准' : '拦截')}`)
                    .fontSize(10)
                    .fontColor(hf.checks.permission_ok ? this.palette().ok
                      : hf.status === 'pending_approval' ? this.palette().warn : this.palette().danger)
                    .backgroundColor(hf.checks.permission_ok ? this.palette().okBg
                      : hf.status === 'pending_approval' ? this.palette().warnBg : this.palette().dangerBg)
                    .padding({ left: 6, right: 6, top: 2, bottom: 2 })
                    .borderRadius(5)
                }

                Text(`选中截图 ${hf.screenshots.length} 张 · 复现步骤 ${hf.repro_steps.length} 条 · 版本 ${hf.version.release || (hf.version.branch + '@' + hf.version.commit)}`)
                  .fontSize(11)
                  .fontColor(this.palette().text)
                if (hf.reason.length > 0) {
                  Text(hf.reason)
                    .fontSize(11)
                    .fontColor(this.palette().textMuted)
                }
                if (hf.status === 'pending_approval') {
                  Row({ space: 8 }) {
                    Button('批准转交')
                      .id(`btn_handoff_approve_${hf.handoff_id}`)
                      .height(30)
                      .fontSize(11)
                      .fontColor('#FFFFFF')
                      .backgroundColor(this.palette().accent)
                      .borderRadius(8)
                      .onClick(() => this.resolveHandoff(hf.handoff_id, 'approve'))
                    Button('拒绝')
                      .id(`btn_handoff_reject_${hf.handoff_id}`)
                      .height(30)
                      .fontSize(11)
                      .fontColor(this.palette().danger)
                      .backgroundColor(this.palette().dangerBg)
                      .borderRadius(8)
                      .onClick(() => this.resolveHandoff(hf.handoff_id, 'reject'))
                  }
                }
              }
              .alignItems(HorizontalAlign.Start)
              .width('100%')
              .padding(9)
              .backgroundColor(this.palette().surfaceAlt)
              .border({ width: 1, color: hf.status === 'pending_approval' ? this.palette().warn : this.palette().border })
              .borderRadius(10)
            }, (hf: EvidenceHandoffItem) => `${hf.handoff_id}-${hf.status}`)
          }
        }
        .alignItems(HorizontalAlign.Start)
        .width('100%')
        .padding(12)
        .backgroundColor(this.palette().surface)
        .border({ width: 1, color: this.palette().border })
        .borderRadius(12)
      }
      .width('100%')
    }
    .width('100%')
    .height('100%')
    .scrollBar(BarState.Auto)
  }

  @Builder
  coordinatorLogPane() {
    Scroll() {
      Column({ space: 8 }) {
        Text(`总管真实进展汇总 (${this.coordMessages.length})`)
          .fontSize(14)
          .fontWeight(FontWeight.Bold)
          .fontColor(this.palette().text)
        if (this.coordMessages.length === 0) {
          Text('暂无总管汇总消息。')
            .fontSize(12)
            .fontColor(this.palette().textMuted)
        } else {
          ForEach(this.reversedCoordMessages(), (m: CoordinatorMessageItem) => {
            Column({ space: 4 }) {
              Row({ space: 6 }) {
                Text(m.title)
                  .fontSize(12)
                  .fontWeight(FontWeight.Bold)
                  .fontColor(m.role === 'conflict' ? this.palette().danger
                    : m.role === 'handoff' ? this.palette().warn
                    : this.palette().text)
                  .layoutWeight(1)
                if (m.related_task_id.length > 0) {
                  Button('查看')
                    .height(24)
                    .fontSize(10)
                    .fontColor(this.palette().accentText)
                    .backgroundColor(this.palette().accentBg)
                    .borderRadius(6)
                    .onClick(() => this.openTask(m.related_task_id))
                }
              }
              .width('100%')
              Text(m.text)
                .fontSize(12)
                .fontColor(this.palette().text)
            }
            .alignItems(HorizontalAlign.Start)
            .width('100%')
            .padding(10)
            .backgroundColor(this.palette().surface)
            .border({ width: 1, color: this.palette().border })
            .borderRadius(10)
          }, (m: CoordinatorMessageItem) => `cm-${m.seq}-${m.role}`)
        }
      }
      .alignItems(HorizontalAlign.Start)
      .width('100%')
    }
    .width('100%')
    .height('100%')
    .scrollBar(BarState.Auto)
  }

  @Builder
  powerSchedulingPane() {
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

        // Card 1: Real hardware telemetry (strictly separated from VM simulation!)
        Column({ space: 6 }) {
          Row({ space: 6 }) {
            Text('真实设备供电与温控')
              .fontSize(14)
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
                .fontFamily('monospace')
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
        .padding(12)
        .backgroundColor(this.palette().surface)
        .border({ width: 1, color: this.palette().border })
        .borderRadius(12)

        // Card 2: VM Simulated State & Scheduling Policy (clearly separated from real hardware!)
        Column({ space: 6 }) {
          Row({ space: 6 }) {
            Text('VM 模拟状态与锁屏调度策略')
              .fontSize(14)
              .fontWeight(FontWeight.Bold)
              .fontColor(this.palette().text)
              .layoutWeight(1)
            Text(this.powerStatus?.simulated.active ? '模拟序列生效中' : '未启用模拟')
              .fontSize(10)
              .fontWeight(FontWeight.Bold)
              .fontColor(this.powerStatus?.simulated.active ? this.palette().accentText : this.palette().textMuted)
              .backgroundColor(this.powerStatus?.simulated.active ? this.palette().accentBg : this.palette().surfaceAlt)
              .padding({ left: 7, right: 7, top: 2, bottom: 2 })
              .borderRadius(6)
          }
          .width('100%')

          if (this.powerStatus) {
            Text(`当前三态分离：屏幕=${this.powerStatus.effective.screen_locked ? '已锁屏' : '已解锁'} · 系统休眠=${this.powerStatus.effective.system_suspended ? '强制休眠中' : '运行中'} · 暂停任务=${(this.powerStatus.task_counts?.paused_power ?? 0) + (this.powerStatus.task_counts?.paused_suspend ?? 0)} 项`)
              .fontSize(12)
              .fontColor(this.palette().text)
            Text(`有效输入：${this.powerStatus.effective.summary_zh} · 锁屏隐私：${this.powerStatus.policy.lock_screen_hide_content ? '默认隐藏项目内容' : '显示摘要'}`)
              .fontSize(11)
              .fontColor(this.palette().textMuted)
            Text(`规则：接电可继续；电池锁屏先收尾当前编译测试再暂停下一轮；单任务『跑到完成』不放开其他任务，且严格服从低电量（≤${this.powerStatus.policy.low_battery_threshold}%）、过热与系统休眠限制。`)
              .fontSize(11)
              .fontColor(this.palette().textMuted)

            Row({ space: 8 }) {
              Button(this.powerStatus.policy.background_continue_enabled ? '关闭后台续跑 (Undo)' : '开启后台续跑')
                .id('btn_toggle_bg_continue')
                .height(32)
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
        .padding(12)
        .backgroundColor(this.palette().surface)
        .border({ width: 1, color: this.palette().border })
        .borderRadius(12)

        // Card 3: Power & Lock Event Log
        Column({ space: 6 }) {
          Text(`供电、锁屏与休眠事件记录 (${this.powerStatus?.events.length ?? 0})`)
            .fontSize(14)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.palette().text)
          if (!this.powerStatus || this.powerStatus.events.length === 0) {
            Text('暂无供电或锁屏调度事件记录。')
              .fontSize(12)
              .fontColor(this.palette().textMuted)
          } else {
            ForEach(this.reversedPowerEvents(), (ev: PowerEventItem) => {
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
                    .fontFamily('monospace')
                    .fontWeight(FontWeight.Bold)
                    .fontColor(this.palette().text)
                    .layoutWeight(1)
                  Text(`${ev.elapsed_ms}ms`)
                    .fontSize(10)
                    .fontFamily('monospace')
                    .fontColor(this.palette().textMuted)
                }
                .width('100%')
                Text(ev.summary)
                  .fontSize(11)
                  .fontColor(this.palette().text)
                if (ev.affected_tasks.length > 0) {
                  Text(`受影响任务：${ev.affected_tasks.join(', ')}`)
                    .fontSize(10)
                    .fontFamily('monospace')
                    .fontColor(this.palette().textMuted)
                }
              }
              .alignItems(HorizontalAlign.Start)
              .width('100%')
              .padding(8)
              .backgroundColor(this.palette().surfaceAlt)
              .borderRadius(8)
            }, (ev: PowerEventItem) => `pev-${ev.seq}-${ev.timestamp_ms}`)
          }
        }
        .alignItems(HorizontalAlign.Start)
        .width('100%')
        .padding(12)
        .backgroundColor(this.palette().surface)
        .border({ width: 1, color: this.palette().border })
        .borderRadius(12)
      }
      .width('100%')
    }
    .width('100%')
    .height('100%')
    .align(Alignment.Top)
    .scrollBar(BarState.Auto)
  }

  @Builder
  lockScreenPrivacyView() {
    Column({ space: 12 }) {
      // Lock screen header (strictly NO project names, code, diffs, or prompts!)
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
        // Separated real vs simulated & honest background guarantee banner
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

      // Anonymous task progress slots (project content hidden by default!)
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

  // ---- Auth, Confirmations, Recovery Brief & Chat Views ----

  @Builder
  authBannerOrSheet() {
    if (this.showAuthSheet || !this.auth.configured || (this.viewMode === 'task' && this.task?.status === 'auth_required')) {
      Column({ space: 8 }) {
        Row() {
          Text(this.auth.configured ? 'Codex 本机授权管理' : '未检测到可用 Codex 授权')
            .fontSize(14)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.auth.configured ? this.palette().text : this.palette().danger)
            .layoutWeight(1)
          if (this.showAuthSheet) {
            Button('收起')
              .height(28)
              .fontSize(12)
              .fontColor(this.palette().textMuted)
              .backgroundColor(this.palette().surfaceAlt)
              .onClick(() => { this.showAuthSheet = false })
          }
        }
        .width('100%')

        Text(this.auth.summary)
          .fontSize(12)
          .fontColor(this.palette().textMuted)
          .width('100%')

        if (this.showAuthSheet || !this.auth.configured) {
          Row({ space: 8 }) {
            TextInput({ text: this.apiKeyInput, placeholder: '粘贴 OpenAI / Codex API Key（输入内容已隐藏，不写入日志）' })
              .type(InputType.Password)
              .layoutWeight(1)
              .height(40)
              .fontSize(13)
              .fontColor(this.palette().text)
              .placeholderColor(this.palette().textMuted)
              .backgroundColor(this.palette().surface)
              .borderRadius(10)
              .onChange((v: string) => { this.apiKeyInput = v })

            Button('保存 Key')
              .height(40)
              .fontSize(13)
              .fontColor('#FFFFFF')
              .backgroundColor(this.palette().accent)
              .borderRadius(10)
              .onClick(() => this.saveApiKey())
          }
          .width('100%')

          Row({ space: 8 }) {
            Button('设备码登录指引')
              .height(34)
              .fontSize(12)
              .fontColor(this.palette().accentText)
              .backgroundColor(this.palette().accentBg)
              .borderRadius(10)
              .onClick(() => this.startDeviceAuth())

            Button('重新检测授权')
              .height(34)
              .fontSize(12)
              .fontColor(this.palette().text)
              .backgroundColor(this.palette().surface)
              .borderRadius(10)
              .onClick(() => this.refreshAll())

            if (this.auth.configured) {
              Button('撤销本机授权')
                .height(34)
                .fontSize(12)
                .fontColor(this.palette().danger)
                .backgroundColor(this.palette().dangerBg)
                .borderRadius(10)
                .onClick(() => this.revokeAuth())
            }
          }
          .width('100%')

          if (this.authNotice.length > 0) {
            Text(this.authNotice)
              .fontSize(12)
              .fontColor(this.palette().accentText)
              .width('100%')
          }
        }
      }
      .width('100%')
      .padding(12)
      .backgroundColor(this.auth.configured ? this.palette().surfaceAlt : this.palette().dangerBg)
      .border({ width: 1, color: this.auth.configured ? this.palette().border : this.palette().danger })
      .borderRadius(12)
    }
  }

  @Builder
  recoveryBriefCard() {
    if (this.task && this.task.recovery_brief) {
      Column({ space: 5 }) {
        Row({ space: 6 }) {
          Text('工作恢复摘要（目标 · 决定 · 剩余 · 证据）')
            .fontSize(12)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.palette().accentText)
            .layoutWeight(1)
          Text(this.task.recovery_brief.workspace_reconnected ? '原工作区已重连' : '待重连')
            .fontSize(10)
            .fontColor(this.task.recovery_brief.workspace_reconnected ? this.palette().ok : this.palette().warn)
            .backgroundColor(this.task.recovery_brief.workspace_reconnected ? this.palette().okBg : this.palette().warnBg)
            .padding({ left: 6, right: 6, top: 2, bottom: 2 })
            .borderRadius(6)
          Text(`旧命令重发 ${this.task.recovery_brief.replayed_commands_on_recovery}`)
            .fontSize(10)
            .fontColor(this.palette().ok)
            .backgroundColor(this.palette().okBg)
            .padding({ left: 6, right: 6, top: 2, bottom: 2 })
            .borderRadius(6)
        }
        .width('100%')

        Text(`目标：${this.task.recovery_brief.goal}`)
          .fontSize(11)
          .fontColor(this.palette().text)
        if (this.task.recovery_brief.decisions.length > 0) {
          Text(`已做决定 (${this.task.recovery_brief.decisions.length})：${this.task.recovery_brief.decisions[this.task.recovery_brief.decisions.length - 1]}`)
            .fontSize(11)
            .fontColor(this.palette().textMuted)
            .maxLines(2)
        }
        if (this.task.recovery_brief.remaining_items.length > 0) {
          Text(`剩余事项 (${this.task.recovery_brief.remaining_items.length})：${this.task.recovery_brief.remaining_items[0]}`)
            .fontSize(11)
            .fontColor(this.palette().warn)
            .maxLines(2)
        }
        Text(`证据：${this.task.recovery_brief.evidence_summary} · 授权规则保留 ${this.task.recovery_brief.remembered_rules_count} 条`)
          .fontSize(11)
          .fontColor(this.palette().textMuted)
      }
      .alignItems(HorizontalAlign.Start)
      .width('100%')
      .padding(10)
      .backgroundColor(this.palette().surface)
      .border({ width: 1, color: this.palette().border })
      .borderRadius(12)
    }
  }

  @Builder
  pendingConfirmationsView() {
    if (this.task && this.task.pending_confirmations.some((c: PendingConfirmationItem) => c.status === 'pending')) {
      Column({ space: 8 }) {
        ForEach(this.task.pending_confirmations.filter((c: PendingConfirmationItem) => c.status === 'pending'),
          (c: PendingConfirmationItem) => {
            Column({ space: 6 }) {
              Row({ space: 6 }) {
                Text(`待确认操作 · ${c.category_zh}`)
                  .fontSize(13)
                  .fontWeight(FontWeight.Bold)
                  .fontColor(this.palette().warn)
                  .layoutWeight(1)
                Text('取消或超时不自动执行')
                  .fontSize(10)
                  .fontColor(this.palette().textMuted)
              }
              .width('100%')

              Text(`项目：${c.project ?? this.task?.project ?? ''} (${this.shortId(c.project_identity ?? this.task?.policy.project_identity)}) · 任务：${c.task_id ?? this.task?.task_id ?? ''}`)
                .fontSize(11)
                .fontColor(this.palette().textMuted)
                .width('100%')

              Text(`影响范围：${c.scope ?? this.task?.policy.workspace_root ?? ''}`)
                .fontSize(11)
                .fontWeight(FontWeight.Medium)
                .fontColor(this.palette().text)
                .width('100%')

              Text(c.reason)
                .fontSize(12)
                .fontColor(this.palette().text)
                .width('100%')

              Text(c.command)
                .fontSize(12)
                .fontFamily('monospace')
                .fontColor(this.palette().textMuted)
                .padding(8)
                .width('100%')
                .backgroundColor(this.palette().codeBg)
                .borderRadius(8)

              Row({ space: 6 }) {
                Button('仅本次允许')
                  .height(34)
                  .fontSize(12)
                  .fontColor('#FFFFFF')
                  .backgroundColor(this.palette().accent)
                  .borderRadius(8)
                  .onClick(() => this.resolveConfirmation(c.id, 'approve_once'))
                if (c.rememberable !== false) {
                  Button('项目内记住')
                    .height(34)
                    .fontSize(12)
                    .fontColor(this.palette().ok)
                    .backgroundColor(this.palette().okBg)
                    .borderRadius(8)
                    .onClick(() => this.resolveConfirmation(c.id, 'remember_project'))
                }
                Button('拒绝')
                  .height(34)
                  .fontSize(12)
                  .fontColor(this.palette().danger)
                  .backgroundColor(this.palette().dangerBg)
                  .borderRadius(8)
                  .onClick(() => this.resolveConfirmation(c.id, 'reject'))
                Button('取消')
                  .height(34)
                  .fontSize(12)
                  .fontColor(this.palette().text)
                  .backgroundColor(this.palette().surface)
                  .borderRadius(8)
                  .onClick(() => this.resolveConfirmation(c.id, 'cancel'))
              }
              .width('100%')
            }
            .alignItems(HorizontalAlign.Start)
            .width('100%')
            .padding(12)
            .backgroundColor(this.palette().warnBg)
            .border({ width: 1, color: this.palette().warn })
            .borderRadius(12)
          }, (c: PendingConfirmationItem) => `${c.id}-${c.status}-${c.scope_branch ?? ''}`)
      }
      .width('100%')
    }
  }

  @Builder
  messageCard(msg: ChatMessageItem) {
    Column({ space: 4 }) {
      Row({ space: 6 }) {
        Text(msg.title || msg.role)
          .fontSize(12)
          .fontWeight(FontWeight.Bold)
          .fontColor(msg.role === 'user' ? this.palette().userText
            : msg.role === 'error' || msg.role === 'policy' ? this.palette().danger
            : this.palette().text)
          .layoutWeight(1)
        if (msg.exit_code >= 0) {
          Text(`exit ${msg.exit_code}`)
            .fontSize(11)
            .fontColor(msg.exit_code === 0 ? this.palette().ok : this.palette().danger)
            .backgroundColor(msg.exit_code === 0 ? this.palette().okBg : this.palette().dangerBg)
            .padding({ left: 6, right: 6, top: 2, bottom: 2 })
            .borderRadius(6)
        }
      }
      .width('100%')

      if (msg.text.length > 0) {
        Text(msg.text)
          .fontSize(13)
          .fontColor(msg.role === 'user' ? this.palette().userText : this.palette().text)
          .width('100%')
      }
      if (msg.raw_error.length > 0) {
        Column({ space: 4 }) {
          Text('失败原文')
            .fontSize(11)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.palette().danger)
          Text(msg.raw_error)
            .fontSize(11)
            .fontFamily('monospace')
            .fontColor(this.palette().danger)
            .width('100%')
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
    .padding(11)
    .backgroundColor(msg.role === 'user' ? this.palette().userBubble
      : msg.role === 'error' ? this.palette().dangerBg
      : msg.role === 'compaction' ? this.palette().accentBg
      : this.palette().surface)
    .border({ width: 1, color: msg.role === 'user' ? this.palette().userBubble : this.palette().border })
    .borderRadius(12)
  }

  @Builder
  chatPane() {
    Column({ space: 8 }) {
      if (this.daemonError.length > 0) {
        Text(this.daemonError)
          .fontSize(12)
          .fontColor(this.palette().danger)
          .padding(10)
          .width('100%')
          .backgroundColor(this.palette().dangerBg)
          .borderRadius(10)
      }

      this.authBannerOrSheet()
      this.recoveryBriefCard()
      this.pendingConfirmationsView()

      if (this.task && (this.task.status === 'paused_power' || this.task.status === 'paused_suspend' ||
          this.task.status === 'paused_manual' || this.task.draining_to_pause)) {
        Column({ space: 6 }) {
          Text(`${this.statusLabel(this.task.draining_to_pause ? 'draining_to_pause' : this.task.status)} · ${this.task.pause_reason ?? this.task.waiting_reason ?? ''}`)
            .fontSize(12)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.task.status === 'paused_suspend' || this.task.pause_reason_code === 'low_battery' || this.task.pause_reason_code === 'thermal_limit'
              ? this.palette().danger : this.palette().warn)
          if ((this.task.resume_hint ?? '').length > 0) {
            Text(`恢复方式：${this.task.resume_hint}`)
              .fontSize(12)
              .fontColor(this.palette().text)
          }
          Row({ space: 8 }) {
            if (!this.task.draining_to_pause) {
              Button('恢复任务')
                .id('btn_resume_current_task')
                .height(32)
                .fontSize(12)
                .fontColor('#FFFFFF')
                .backgroundColor(this.palette().ok)
                .borderRadius(8)
                .onClick(() => this.resumePausedTask(this.task!.task_id))
            }
            Button(this.task.run_to_completion ? '关闭『跑到完成』' : '单项『跑到完成』')
              .id('btn_rtc_current_task')
              .height(32)
              .fontSize(12)
              .fontColor(this.task.run_to_completion ? '#FFFFFF' : this.palette().accentText)
              .backgroundColor(this.task.run_to_completion ? this.palette().warn : this.palette().accentBg)
              .borderRadius(8)
              .onClick(() => this.toggleRunToCompletion(this.task!.task_id, this.task!.run_to_completion === true))
          }
        }
        .alignItems(HorizontalAlign.Start)
        .width('100%')
        .padding(10)
        .backgroundColor(this.task.status === 'paused_suspend' || this.task.pause_reason_code === 'low_battery' || this.task.pause_reason_code === 'thermal_limit'
          ? this.palette().dangerBg : this.palette().warnBg)
        .border({
          width: 1,
          color: this.task.status === 'paused_suspend' || this.task.pause_reason_code === 'low_battery' || this.task.pause_reason_code === 'thermal_limit'
            ? this.palette().danger : this.palette().warn,
        })
        .borderRadius(12)
      }

      if (this.task && (this.task.status === 'offline' ||
          ((this.task.waiting_reason ?? '').length > 0 &&
           (this.task.status === 'failed' || this.task.status === 'disconnected' ||
            this.task.status === 'cancelled' || this.task.status === 'waiting_conflict' ||
            this.task.status === 'waiting_handoff')))) {
        Column({ space: 6 }) {
          Text(`${this.statusLabel(this.task.status)} · ${this.task.waiting_reason || '离线待恢复'}`)
            .fontSize(12)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.task.status === 'offline' || this.task.status === 'waiting_conflict' || this.task.status === 'waiting_handoff'
              ? this.palette().warn : this.palette().danger)
          if (this.task.last_error.length > 0) {
            Text(this.task.last_error)
              .fontSize(11)
              .fontFamily('monospace')
              .fontColor(this.palette().text)
          }
          Row({ space: 8 }) {
            Button(this.task.status === 'offline' ? '恢复网络后继续' : '继续恢复 / 重试')
              .height(32)
              .fontSize(12)
              .fontColor('#FFFFFF')
              .backgroundColor(this.palette().accent)
              .borderRadius(8)
              .onClick(() => this.retryTurn())
            Button('核验工作区重连')
              .id('btn_recover_task')
              .height(32)
              .fontSize(12)
              .fontColor(this.palette().text)
              .backgroundColor(this.palette().surface)
              .borderRadius(8)
              .onClick(() => this.recoverCurrentTask())
            Button('压缩上下文')
              .height(32)
              .fontSize(12)
              .fontColor(this.palette().text)
              .backgroundColor(this.palette().surface)
              .borderRadius(8)
              .onClick(() => this.compactContext())
          }
        }
        .alignItems(HorizontalAlign.Start)
        .width('100%')
        .padding(10)
        .backgroundColor(this.task.status === 'offline' || this.task.status === 'waiting_conflict' || this.task.status === 'waiting_handoff'
          ? this.palette().warnBg : this.palette().dangerBg)
        .border({
          width: 1,
          color: this.task.status === 'offline' || this.task.status === 'waiting_conflict' || this.task.status === 'waiting_handoff'
            ? this.palette().warn : this.palette().danger,
        })
        .borderRadius(12)
      }

      if (this.task) {
        Row({ space: 6 }) {
          Button('刷新改动')
            .height(30).fontSize(11).fontColor(this.palette().text)
            .backgroundColor(this.palette().surfaceAlt).borderRadius(8)
            .onClick(() => this.refreshGitOffline())
          Button('本机编译测试')
            .height(30).fontSize(11).fontColor(this.palette().accentText)
            .backgroundColor(this.palette().accentBg).borderRadius(8)
            .onClick(() => this.runLocalTestOffline())
          Button('试用预览')
            .height(30).fontSize(11).fontColor(this.palette().ok)
            .backgroundColor(this.palette().okBg).borderRadius(8)
            .onClick(() => this.runAppActionOffline('try'))
          Button('撤回版本')
            .height(30).fontSize(11).fontColor(this.palette().warn)
            .backgroundColor(this.palette().warnBg).borderRadius(8)
            .onClick(() => this.runAppActionOffline('rollback'))
        }
        .width('100%')
        if (this.localActionNotice.length > 0) {
          Text(this.localActionNotice)
            .fontSize(11)
            .fontColor(this.palette().textMuted)
            .width('100%')
        }
      }

      Scroll(this.chatScroller) {
        Column({ space: 8 }) {
          if (this.task && this.task.compacted_summary.length > 0) {
            Column({ space: 4 }) {
              Text(`上下文压缩摘要（已压缩 ${this.task.compaction_count} 次 · 授权状态已保留）`)
                .fontSize(11)
                .fontWeight(FontWeight.Bold)
                .fontColor(this.palette().accentText)
              Text(this.task.compacted_summary)
                .fontSize(12)
                .fontColor(this.palette().text)
            }
            .alignItems(HorizontalAlign.Start)
            .width('100%')
            .padding(10)
            .backgroundColor(this.palette().accentBg)
            .borderRadius(10)
          }

          if (this.task) {
            ForEach(this.task.messages, (msg: ChatMessageItem) => {
              this.messageCard(msg)
            }, (msg: ChatMessageItem) => `${this.task?.task_id ?? ''}-${msg.seq}-${msg.role}`)
          }
        }
        .width('100%')
        .padding({ bottom: 8 })
      }
      .layoutWeight(1)
      .width('100%')
      .scrollBar(BarState.Auto)

      Column({ space: 8 }) {
        Row({ space: 6 }) {
          Button('修复失败测试')
            .height(30)
            .fontSize(11)
            .fontColor(this.palette().accentText)
            .backgroundColor(this.palette().accentBg)
            .borderRadius(15)
            .onClick(() => this.sendPrompt('请修复这个项目的失败测试，只修改必要代码并重新运行原测试命令验证。'))
          Button('压缩上下文')
            .id('btn_compact_ctx')
            .height(30)
            .fontSize(11)
            .fontColor(this.palette().text)
            .backgroundColor(this.palette().surfaceAlt)
            .borderRadius(15)
            .onClick(() => this.compactContext())
          if (this.task && !this.running) {
            Button('重试')
              .height(30)
              .fontSize(11)
              .fontColor(this.palette().text)
              .backgroundColor(this.palette().surfaceAlt)
              .borderRadius(15)
              .onClick(() => this.retryTurn())
          }
        }
        .width('100%')

        Row({ space: 8 }) {
          TextInput({ text: this.promptText, placeholder: '直接向当前 Agent 发送中文干预指令…' })
            .layoutWeight(1)
            .height(42)
            .fontSize(14)
            .fontColor(this.palette().text)
            .placeholderColor(this.palette().textMuted)
            .backgroundColor(this.palette().surfaceAlt)
            .borderRadius(12)
            .onChange((v: string) => { this.promptText = v })
            .onSubmit(() => this.sendPrompt())

          if (this.running) {
            Button('停止')
              .height(42)
              .fontSize(14)
              .fontColor('#FFFFFF')
              .backgroundColor(this.palette().danger)
              .borderRadius(12)
              .onClick(() => this.stopTurn())
          } else {
            Button('发送')
              .height(42)
              .fontSize(14)
              .fontColor('#FFFFFF')
              .backgroundColor(this.palette().accent)
              .borderRadius(12)
              .onClick(() => this.sendPrompt())
          }
        }
        .width('100%')
      }
      .width('100%')
      .padding(10)
      .backgroundColor(this.palette().surface)
      .border({ width: 1, color: this.palette().border })
      .borderRadius(14)
    }
    .width('100%')
    .height('100%')
  }

  // ---- Task Independent Terminal Pane ----

  @Builder
  terminalPane() {
    Column({ space: 8 }) {
      Column({ space: 4 }) {
        Row({ space: 6 }) {
          Text(`独立终端 · ${this.task?.terminal_id ?? 'term'}`)
            .fontSize(14)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.palette().text)
            .layoutWeight(1)
          Text(this.task?.task_branch ?? this.task?.branch ?? 'main')
            .fontSize(11)
            .fontFamily('monospace')
            .fontColor(this.palette().accentText)
            .backgroundColor(this.palette().accentBg)
            .padding({ left: 7, right: 7, top: 2, bottom: 2 })
            .borderRadius(6)
        }
        .width('100%')
        Text(`工作目录：${this.task?.terminal_cwd ?? this.task?.evidence.workspace_path ?? '/workspace'}（独立副本，不干扰其他任务）`)
          .fontSize(11)
          .fontFamily('monospace')
          .fontColor(this.palette().textMuted)
          .maxLines(2)
        if (this.terminalNotice.length > 0) {
          Text(this.terminalNotice)
            .fontSize(11)
            .fontColor(this.palette().accentText)
        }
      }
      .alignItems(HorizontalAlign.Start)
      .width('100%')
      .padding(10)
      .backgroundColor(this.palette().surface)
      .border({ width: 1, color: this.palette().border })
      .borderRadius(12)

      Row({ space: 6 }) {
        Button('git status')
          .id('btn_term_status')
          .height(30)
          .fontSize(11)
          .fontColor(this.palette().accentText)
          .backgroundColor(this.palette().accentBg)
          .borderRadius(8)
          .onClick(() => this.runTaskTerminal('git status --short'))
        Button('git diff')
          .id('btn_term_diff')
          .height(30)
          .fontSize(11)
          .fontColor(this.palette().text)
          .backgroundColor(this.palette().surface)
          .borderRadius(8)
          .onClick(() => this.runTaskTerminal('git diff --stat'))
        Button('运行测试')
          .id('btn_term_test')
          .height(30)
          .fontSize(11)
          .fontColor(this.palette().ok)
          .backgroundColor(this.palette().okBg)
          .borderRadius(8)
          .onClick(() => this.runTaskTerminal(this.task?.evidence.test_command || 'zig build test'))
      }
      .width('100%')

      Row({ space: 6 }) {
        TextInput({ text: this.terminalInput, placeholder: '在当前任务独立副本执行命令…' })
          .layoutWeight(1)
          .height(38)
          .fontSize(13)
          .fontFamily('monospace')
          .fontColor(this.palette().text)
          .placeholderColor(this.palette().textMuted)
          .backgroundColor(this.palette().surface)
          .borderRadius(10)
          .onChange((v: string) => { this.terminalInput = v })
          .onSubmit(() => this.runTaskTerminal())
        Button('执行')
          .id('btn_term_run')
          .height(38)
          .fontSize(12)
          .fontColor('#FFFFFF')
          .backgroundColor(this.palette().accent)
          .borderRadius(10)
          .onClick(() => this.runTaskTerminal())
      }
      .width('100%')

      Scroll() {
        Column({ space: 8 }) {
          if (this.reversedTerminalHistory().length === 0) {
            Text('暂无终端命令输出；点击上方按钮或输入命令直接在该 Agent 的独立代码副本中运行。')
              .fontSize(12)
              .fontColor(this.palette().textMuted)
              .padding(10)
          } else {
            ForEach(this.reversedTerminalHistory(), (entry: TerminalEntryItem) => {
              Column({ space: 4 }) {
                Row({ space: 6 }) {
                  Text(`$ ${entry.command}`)
                    .fontSize(12)
                    .fontFamily('monospace')
                    .fontWeight(FontWeight.Bold)
                    .fontColor(this.palette().text)
                    .layoutWeight(1)
                  Text(`exit ${entry.exit_code}`)
                    .fontSize(10)
                    .fontColor(entry.exit_code === 0 ? this.palette().ok : this.palette().danger)
                    .backgroundColor(entry.exit_code === 0 ? this.palette().okBg : this.palette().dangerBg)
                    .padding({ left: 6, right: 6, top: 2, bottom: 2 })
                    .borderRadius(5)
                }
                .width('100%')
                Text(entry.output.length > 0 ? this.compactText(entry.output, 16) : '(无输出)')
                  .fontSize(11)
                  .fontFamily('monospace')
                  .fontColor(entry.policy_blocked ? this.palette().danger : this.palette().textMuted)
                  .width('100%')
              }
              .alignItems(HorizontalAlign.Start)
              .width('100%')
              .padding(10)
              .backgroundColor(this.palette().codeBg)
              .border({ width: 1, color: entry.policy_blocked ? this.palette().danger : this.palette().border })
              .borderRadius(10)
            }, (entry: TerminalEntryItem) => `${this.task?.task_id ?? ''}-term-${entry.seq}`)
          }
        }
        .width('100%')
      }
      .layoutWeight(1)
      .width('100%')
      .scrollBar(BarState.Auto)
    }
    .width('100%')
    .height('100%')
  }

  // ---- Task Evidence & Diff Pane ----

  @Builder
  evidencePane() {
    Scroll() {
      Column({ space: 10 }) {
        if (this.task) {
          // Attached handed-off screenshots, repro steps, and version info
          if (this.task.attached_evidence && this.task.attached_evidence.length > 0) {
            Column({ space: 6 }) {
              Text(`已按任务交接的选中证据 (${this.task.attached_evidence.length})`)
                .fontSize(14)
                .fontWeight(FontWeight.Bold)
                .fontColor(this.palette().text)
              ForEach(this.task.attached_evidence, (ev: EvidenceHandoffItem) => {
                Column({ space: 4 }) {
                  Text(`来源 ${ev.source_project} (${this.shortId(ev.source_project_identity)}) · 版本 ${ev.version.release || (ev.version.branch + '@' + ev.version.commit)}`)
                    .fontSize(11)
                    .fontWeight(FontWeight.Bold)
                    .fontColor(this.palette().accentText)
                  if (ev.screenshots.length > 0) {
                    ForEach(ev.screenshots, (s: ScreenshotRefItem, si: number) => {
                      Text(`截图 #${si + 1}：${s.caption || s.path} (${s.path})`)
                        .fontSize(11)
                        .fontFamily('monospace')
                        .fontColor(this.palette().text)
                    }, (s: ScreenshotRefItem, si: number) => `${ev.handoff_id}-s-${si}`)
                  }
                  if (ev.repro_steps.length > 0) {
                    Text(`复现步骤：${ev.repro_steps.join(' -> ')}`)
                      .fontSize(11)
                      .fontColor(this.palette().textMuted)
                  }
                }
                .alignItems(HorizontalAlign.Start)
                .width('100%')
                .padding(8)
                .backgroundColor(this.palette().surfaceAlt)
                .borderRadius(8)
              }, (ev: EvidenceHandoffItem) => `${ev.handoff_id}-${ev.status}`)
            }
            .alignItems(HorizontalAlign.Start)
            .width('100%')
            .padding(12)
            .backgroundColor(this.palette().surface)
            .border({ width: 1, color: this.palette().accent })
            .borderRadius(12)
          }

          if (this.task.active_handoff && this.task.active_handoff.turn_id.length > 0) {
            Column({ space: 6 }) {
              Row({ space: 8 }) {
                Text('应用圈选交接与候选版本')
                  .fontSize(14)
                  .fontWeight(FontWeight.Bold)
                  .fontColor(this.palette().text)
                  .layoutWeight(1)
                Text(this.handoffStatusLabel(this.task.active_handoff.trial_status))
                  .fontSize(11)
                  .fontWeight(FontWeight.Medium)
                  .fontColor(this.task.active_handoff.trial_status === 'kept' ? this.palette().ok
                    : this.task.active_handoff.trial_status === 'candidate_ready' ? this.palette().accentText
                    : this.palette().danger)
                  .backgroundColor(this.task.active_handoff.trial_status === 'kept' ? this.palette().okBg
                    : this.task.active_handoff.trial_status === 'candidate_ready' ? this.palette().accentBg
                    : this.palette().dangerBg)
                  .padding({ left: 8, right: 8, top: 3, bottom: 3 })
                  .borderRadius(8)
              }
              .width('100%')

              Text(`选区控件：${this.task.active_handoff.control_id || '局部区域'} (${this.task.active_handoff.control_label}) · ${this.task.active_handoff.source_file}:${this.task.active_handoff.source_line}`)
                .fontSize(12)
                .fontColor(this.palette().text)
              Text(`基准版本：${this.task.active_handoff.base_release} · 候选版本：${this.task.active_handoff.candidate_release || '未生成'}`)
                .fontSize(11)
                .fontColor(this.palette().textMuted)
              if (this.task.active_handoff.error_message.length > 0) {
                Text(this.task.active_handoff.error_message)
                  .fontSize(11)
                  .fontColor(this.palette().danger)
              }
              if (this.task.active_handoff.trial_status === 'candidate_ready') {
                Row({ space: 8 }) {
                  Button('保留候选版')
                    .height(34)
                    .fontSize(12)
                    .fontColor('#FFFFFF')
                    .backgroundColor(this.palette().ok)
                    .borderRadius(8)
                    .onClick(() => this.resolveHandoffTrial('keep_candidate'))
                  Button('撤回至稳定版')
                    .height(34)
                    .fontSize(12)
                    .fontColor('#FFFFFF')
                    .backgroundColor(this.palette().danger)
                    .borderRadius(8)
                    .onClick(() => this.resolveHandoffTrial('rollback_candidate'))
                }
              }
            }
            .alignItems(HorizontalAlign.Start)
            .width('100%')
            .padding(12)
            .backgroundColor(this.palette().surface)
            .border({ width: 1, color: this.palette().accent })
            .borderRadius(12)
          }

          // Test exit codes card
          Column({ space: 8 }) {
            Text('真实测试结果与设备侧证据')
              .fontSize(14)
              .fontWeight(FontWeight.Bold)
              .fontColor(this.palette().text)

            Row({ space: 8 }) {
              Column({ space: 2 }) {
                Text('修复前退出码')
                  .fontSize(11)
                  .fontColor(this.palette().textMuted)
                Text(this.task.evidence.baseline_exit_code >= 0 ? `exit ${this.task.evidence.baseline_exit_code}` : '待运行')
                  .fontSize(16)
                  .fontWeight(FontWeight.Bold)
                  .fontColor(this.task.evidence.baseline_exit_code === 0 ? this.palette().ok : this.palette().danger)
              }
              .layoutWeight(1)
              .padding(10)
              .backgroundColor(this.task.evidence.baseline_exit_code === 0 ? this.palette().okBg : this.palette().dangerBg)
              .borderRadius(10)

              Column({ space: 2 }) {
                Text('修复后退出码')
                  .fontSize(11)
                  .fontColor(this.palette().textMuted)
                Text(this.task.evidence.final_exit_code >= 0 ? `exit ${this.task.evidence.final_exit_code}` : '待验证')
                  .fontSize(16)
                  .fontWeight(FontWeight.Bold)
                  .fontColor(this.task.evidence.final_exit_code === 0 ? this.palette().ok
                    : this.task.evidence.final_exit_code > 0 ? this.palette().danger : this.palette().textMuted)
              }
              .layoutWeight(1)
              .padding(10)
              .backgroundColor(this.task.evidence.final_exit_code === 0 ? this.palette().okBg
                : this.task.evidence.final_exit_code > 0 ? this.palette().dangerBg : this.palette().surfaceAlt)
              .borderRadius(10)
            }
            .width('100%')

            Text(`测试命令：${this.task.evidence.test_command || '(未指定)'}`)
              .fontSize(12)
              .fontFamily('monospace')
              .fontColor(this.palette().text)
            Text(`设备执行：uid=${this.task.evidence.device_uid} · ${this.task.evidence.device_arch} · ${this.task.evidence.workspace_path}`)
              .fontSize(12)
              .fontColor(this.palette().textMuted)
            Text(`引擎：${this.task.evidence.engine_version || this.task.evidence.engine_name} · 命令数 ${this.task.evidence.commands_run}${this.task.evidence.codex_thread_id ? ' · 会话 ' + this.task.evidence.codex_thread_id.substring(0, 12) : ''}`)
              .fontSize(12)
              .fontColor(this.palette().textMuted)
          }
          .alignItems(HorizontalAlign.Start)
          .width('100%')
          .padding(12)
          .backgroundColor(this.palette().surface)
          .border({ width: 1, color: this.palette().border })
          .borderRadius(12)

          // Real Git Diff viewer
          Column({ space: 6 }) {
            Text('Git Diff（当前副本本地改动）')
              .fontSize(14)
              .fontWeight(FontWeight.Bold)
              .fontColor(this.palette().text)

            if (this.diffLines().length === 0) {
              Text('当前工作区暂无未提交差异。')
                .fontSize(12)
                .fontColor(this.palette().textMuted)
            } else {
              Column({ space: 1 }) {
                ForEach(this.diffLines(), (line: DiffLineItem) => {
                  Text(line.text.length > 0 ? line.text : ' ')
                    .fontSize(11)
                    .fontFamily('monospace')
                    .fontColor(line.kind === 'add' ? this.palette().ok
                      : line.kind === 'del' ? this.palette().danger
                      : line.kind === 'hunk' ? this.palette().accentText
                      : this.palette().text)
                    .width('100%')
                    .padding({ left: 6, right: 6, top: 2, bottom: 2 })
                    .backgroundColor(line.kind === 'add' ? this.palette().diffAddBg
                      : line.kind === 'del' ? this.palette().diffDelBg
                      : line.kind === 'hunk' ? this.palette().diffHunkBg
                      : Color.Transparent)
                }, (line: DiffLineItem) => `${this.task?.task_id ?? ''}-diff-${line.index}`)
              }
              .width('100%')
              .backgroundColor(this.palette().codeBg)
              .borderRadius(8)
              .clip(true)
            }
          }
          .alignItems(HorizontalAlign.Start)
          .width('100%')
          .padding(12)
          .backgroundColor(this.palette().surface)
          .border({ width: 1, color: this.palette().border })
          .borderRadius(12)
        }
      }
      .width('100%')
    }
    .width('100%')
    .height('100%')
    .scrollBar(BarState.Auto)
  }

  // ---- Task Policy & Audit Pane ----

  @Builder
  policyPane() {
    Scroll() {
      Column({ space: 10 }) {
        if (this.policyNotice.length > 0) {
          Text(this.policyNotice)
            .fontSize(12)
            .fontColor(this.palette().accentText)
            .padding(10)
            .width('100%')
            .backgroundColor(this.palette().accentBg)
            .borderRadius(10)
        }

        // Task switcher (works even when Coordinator is disabled — Undo single-session entry!)
        if (this.tasks.length > 0) {
          Column({ space: 6 }) {
            Text(`可恢复任务工作区 (${this.tasks.length})`)
              .fontSize(14)
              .fontWeight(FontWeight.Bold)
              .fontColor(this.palette().text)
            ForEach(this.tasks, (ts: TaskSummary) => {
              Row({ space: 8 }) {
                Column({ space: 2 }) {
                  Text(`${ts.title} · ${this.statusLabel(ts.status)}`)
                    .fontSize(12)
                    .fontWeight(FontWeight.Bold)
                    .fontColor(this.palette().text)
                  Text(`项目 ${ts.project} · 分支 ${ts.task_branch ?? ts.branch}`)
                    .fontSize(11)
                    .fontColor(this.palette().textMuted)
                }
                .alignItems(HorizontalAlign.Start)
                .layoutWeight(1)
                Button(this.task?.task_id === ts.task_id ? '当前' : '进入')
                  .height(30)
                  .fontSize(11)
                  .fontColor(this.task?.task_id === ts.task_id ? this.palette().ok : this.palette().accentText)
                  .backgroundColor(this.task?.task_id === ts.task_id ? this.palette().okBg : this.palette().accentBg)
                  .borderRadius(8)
                  .onClick(() => this.openTask(ts.task_id))
              }
              .width('100%')
              .padding(8)
              .backgroundColor(this.palette().surfaceAlt)
              .borderRadius(8)
            }, (ts: TaskSummary) => `ts-${ts.task_id}-${ts.status}`)
          }
          .alignItems(HorizontalAlign.Start)
          .width('100%')
          .padding(12)
          .backgroundColor(this.palette().surface)
          .border({ width: 1, color: this.palette().border })
          .borderRadius(12)
        }

        // Section 1: Trusted project identity & 6-category boundary rules
        Column({ space: 8 }) {
          Row() {
            Text('项目授权策略（按可信身份生效）')
              .fontSize(14)
              .fontWeight(FontWeight.Bold)
              .fontColor(this.palette().text)
              .layoutWeight(1)
            Button('恢复默认')
              .height(28)
              .fontSize(11)
              .fontColor(this.palette().danger)
              .backgroundColor(this.palette().dangerBg)
              .borderRadius(8)
              .onClick(() => this.resetProjectPolicy())
          }
          .width('100%')

          if (this.task) {
            Text(`项目 ${this.task.project} · 仓库 ${this.task.repo_name} · 可信身份 ${this.shortId(this.task.policy.project_identity)} · 分支 ${this.task.branch}`)
              .fontSize(11)
              .fontColor(this.palette().accentText)
              .width('100%')
          }

          if (this.task?.policy.repo_overlay?.found) {
            Column({ space: 4 }) {
              Text(`已遵守更严格的仓库规则 (${this.task.policy.repo_overlay.source_path})`)
                .fontSize(11)
                .fontWeight(FontWeight.Bold)
                .fontColor(this.palette().warn)
              if (this.task.policy.repo_overlay.protected_branches.length > 0) {
                Text(`受保护分支：${this.task.policy.repo_overlay.protected_branches.join(', ')}`)
                  .fontSize(11)
                  .fontColor(this.palette().textMuted)
              }
              if (this.task.policy.repo_overlay.escalation_warnings.length > 0) {
                ForEach(this.task.policy.repo_overlay.escalation_warnings, (w: string, i: number) => {
                  Text(`已阻止自行提权：${w}`)
                    .fontSize(11)
                    .fontColor(this.palette().danger)
                }, (w: string, i: number) => `warn-${i}-${w}`)
              }
            }
            .alignItems(HorizontalAlign.Start)
            .width('100%')
            .padding(8)
            .backgroundColor(this.palette().warnBg)
            .borderRadius(8)
          }

          ForEach(this.policyRulesList(), (rule: PolicyRuleDisplay) => {
            Row({ space: 6 }) {
              Text(rule.label)
                .fontSize(12)
                .fontColor(this.palette().text)
                .layoutWeight(1)
              if (rule.configurable) {
                Button(this.effectLabel(rule.effect))
                  .height(26)
                  .fontSize(11)
                  .fontWeight(FontWeight.Bold)
                  .fontColor(rule.effect === 'allow' ? this.palette().ok
                    : rule.effect === 'ask' ? this.palette().warn : this.palette().danger)
                  .backgroundColor(rule.effect === 'allow' ? this.palette().okBg
                    : rule.effect === 'ask' ? this.palette().warnBg : this.palette().dangerBg)
                  .borderRadius(8)
                  .onClick(() => this.setProjectRule(rule.key, this.nextConfigurableEffect(rule.effect)))
              } else {
                Text('锁定禁止')
                  .fontSize(11)
                  .fontWeight(FontWeight.Bold)
                  .fontColor(this.palette().danger)
                  .backgroundColor(this.palette().dangerBg)
                  .padding({ left: 8, right: 8, top: 4, bottom: 4 })
                  .borderRadius(8)
              }
            }
            .width('100%')
            .padding({ top: 4, bottom: 4 })
          }, (rule: PolicyRuleDisplay) => `${rule.key}-${rule.effect}`)
        }
        .alignItems(HorizontalAlign.Start)
        .width('100%')
        .padding(12)
        .backgroundColor(this.palette().surface)
        .border({ width: 1, color: this.palette().border })
        .borderRadius(12)

        // Section 2: Remembered project rules
        Column({ space: 6 }) {
          Text(`本项目已记住规则 (${this.activeRememberedRules().length})`)
            .fontSize(14)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.palette().text)
          if (this.activeRememberedRules().length === 0) {
            Text('当前无持久记住规则，按单项目保守默认策略执行。')
              .fontSize(12)
              .fontColor(this.palette().textMuted)
          } else {
            ForEach(this.activeRememberedRules(), (rr: RememberedRuleItem) => {
              Row({ space: 8 }) {
                Column({ space: 2 }) {
                  Text(`${rr.category_zh} · 分支 ${rr.scope_branch}`)
                    .fontSize(12)
                    .fontWeight(FontWeight.Bold)
                    .fontColor(this.palette().text)
                  Text(`作用域：${rr.scope_target || rr.scope_workspace}`)
                    .fontSize(11)
                    .fontFamily('monospace')
                    .fontColor(this.palette().textMuted)
                }
                .alignItems(HorizontalAlign.Start)
                .layoutWeight(1)
                Button('撤销')
                  .height(30)
                  .fontSize(11)
                  .fontColor(this.palette().danger)
                  .backgroundColor(this.palette().dangerBg)
                  .borderRadius(8)
                  .onClick(() => this.revokeProjectRule(rr.rule_id))
              }
              .width('100%')
              .padding(8)
              .backgroundColor(this.palette().surfaceAlt)
              .borderRadius(8)
            }, (rr: RememberedRuleItem) => `${rr.rule_id}-${rr.revoked}`)
          }
        }
        .alignItems(HorizontalAlign.Start)
        .width('100%')
        .padding(12)
        .backgroundColor(this.palette().surface)
        .border({ width: 1, color: this.palette().border })
        .borderRadius(12)

        // Section 3: Independent system changes
        Column({ space: 6 }) {
          Text(`独立系统变更与回退 (${this.systemChanges.length})`)
            .fontSize(14)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.palette().text)
          if (this.systemChanges.length === 0) {
            Text('暂无待审批或已应用的系统变更。')
              .fontSize(12)
              .fontColor(this.palette().textMuted)
          } else {
            ForEach(this.systemChanges, (sc: SystemChangeItem) => {
              Column({ space: 4 }) {
                Row({ space: 6 }) {
                  Text(sc.title)
                    .fontSize(12)
                    .fontWeight(FontWeight.Bold)
                    .fontColor(this.palette().text)
                    .layoutWeight(1)
                  Text(this.systemStatusLabel(sc.status))
                    .fontSize(11)
                    .fontColor(sc.status === 'applied' ? this.palette().ok
                      : sc.status === 'pending' ? this.palette().warn : this.palette().textMuted)
                }
                .width('100%')
                Text(`影响范围：${sc.scope}`)
                  .fontSize(11)
                  .fontColor(this.palette().textMuted)
                if (sc.status === 'pending') {
                  Row({ space: 6 }) {
                    Button('独立批准并应用')
                      .height(30)
                      .fontSize(11)
                      .fontColor('#FFFFFF')
                      .backgroundColor(this.palette().accent)
                      .borderRadius(8)
                      .onClick(() => this.resolveSystemChange(sc.change_id, 'approve_and_apply'))
                    Button('拒绝')
                      .height(30)
                      .fontSize(11)
                      .fontColor(this.palette().danger)
                      .backgroundColor(this.palette().dangerBg)
                      .borderRadius(8)
                      .onClick(() => this.resolveSystemChange(sc.change_id, 'reject'))
                  }
                } else if (sc.status === 'applied' && sc.rollback_available) {
                  Button('一键回退系统快照')
                    .height(30)
                    .fontSize(11)
                    .fontColor(this.palette().danger)
                    .backgroundColor(this.palette().dangerBg)
                    .borderRadius(8)
                    .onClick(() => this.rollbackSystemChange(sc.change_id))
                }
              }
              .alignItems(HorizontalAlign.Start)
              .width('100%')
              .padding(8)
              .backgroundColor(this.palette().surfaceAlt)
              .borderRadius(8)
            }, (sc: SystemChangeItem) => `${sc.change_id}-${sc.status}-${sc.rollback_available}`)
          }
        }
        .alignItems(HorizontalAlign.Start)
        .width('100%')
        .padding(12)
        .backgroundColor(this.palette().surface)
        .border({ width: 1, color: this.palette().border })
        .borderRadius(12)

        // Section 4: Redacted human-readable audit log
        Column({ space: 6 }) {
          Text(`审核与拦截记录 (${this.task?.audit_log.length ?? 0})`)
            .fontSize(14)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.palette().text)
          if (!this.task || this.task.audit_log.length === 0) {
            Text('暂无策略拦截或审批记录。')
              .fontSize(12)
              .fontColor(this.palette().textMuted)
          } else {
            ForEach(this.reversedAuditLog(), (entry: AuditEntry, idx: number) => {
              Column({ space: 3 }) {
                Row({ space: 6 }) {
                  Text(entry.category_zh)
                    .fontSize(12)
                    .fontWeight(FontWeight.Bold)
                    .fontColor(this.palette().text)
                    .layoutWeight(1)
                  Text(this.ruleSourceLabel(entry.rule_source))
                    .fontSize(10)
                    .fontColor(this.palette().accentText)
                    .backgroundColor(this.palette().accentBg)
                    .padding({ left: 6, right: 6, top: 2, bottom: 2 })
                    .borderRadius(6)
                  Text(this.effectLabel(entry.effect))
                    .fontSize(11)
                    .fontWeight(FontWeight.Bold)
                    .fontColor(entry.effect === 'allow' ? this.palette().ok
                      : entry.effect === 'ask' ? this.palette().warn : this.palette().danger)
                }
                .width('100%')
                Text(entry.reason)
                  .fontSize(11)
                  .fontColor(this.palette().text)
                Text(entry.command)
                  .fontSize(11)
                  .fontFamily('monospace')
                  .fontColor(this.palette().textMuted)
              }
              .alignItems(HorizontalAlign.Start)
              .width('100%')
              .padding(8)
              .backgroundColor(this.palette().surfaceAlt)
              .borderRadius(8)
            }, (entry: AuditEntry, idx: number) => `${this.task?.task_id ?? ''}-aud-${idx}-${entry.timestamp_ms}`)
          }
        }
        .alignItems(HorizontalAlign.Start)
        .width('100%')
        .padding(12)
        .backgroundColor(this.palette().surface)
        .border({ width: 1, color: this.palette().border })
        .borderRadius(12)
        // Section 5: Project selector showing distinct trusted identities
        Column({ space: 6 }) {
          Text('项目工作区切换（按可信身份隔离）')
            .fontSize(14)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.palette().text)
          ForEach(this.projects, (proj: ProjectSummary) => {
            Row() {
              Column({ space: 2 }) {
                Text(`${proj.name} · 仓库 ${proj.repo_name ?? proj.repo_subdir}`)
                  .fontSize(13)
                  .fontWeight(FontWeight.Medium)
                  .fontColor(this.palette().text)
                Text(`身份 ${this.shortId(proj.project_identity)} · 分支 ${proj.branch} · uid=${proj.uid} · 记住 ${proj.remembered_rules_count ?? 0} 条`)
                  .fontSize(11)
                  .fontColor(this.palette().textMuted)
              }
              .alignItems(HorizontalAlign.Start)
              .layoutWeight(1)
              Row({ space: 6 }) {
                Button('切换项目')
                  .height(32)
                  .fontSize(12)
                  .fontColor('#FFFFFF')
                  .backgroundColor(this.palette().accent)
                  .borderRadius(8)
                  .onClick(() => this.selectProject(proj.name))
                Button('新建任务')
                  .height(32)
                  .fontSize(12)
                  .fontColor(this.palette().accentText)
                  .backgroundColor(this.palette().accentBg)
                  .borderRadius(8)
                  .onClick(() => this.createTaskForProject(proj.name))
              }
            }
            .width('100%')
            .padding(8)
            .backgroundColor(this.palette().surfaceAlt)
            .borderRadius(8)
          }, (proj: ProjectSummary) => `${proj.name}-${proj.project_identity ?? ''}-${proj.remembered_rules_count ?? 0}`)
        }
        .alignItems(HorizontalAlign.Start)
        .width('100%')
        .padding(12)
        .backgroundColor(this.palette().surface)
        .border({ width: 1, color: this.palette().border })
        .borderRadius(12)
      }
      .width('100%')
    }
    .align(Alignment.TopStart)
    .width('100%')
    .height('100%')
    .scrollBar(BarState.Auto)
  }

  @Builder
  servicePane() {
    Scroll() {
      Column({ space: 10 }) {
        // Section 1: Local loopback web service status & controls
        Column({ space: 6 }) {
          Row({ space: 8 }) {
            Text('本地服务与环回端口')
              .fontSize(14)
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
          }
          .width('100%')

          if (this.webService && this.webService.url.length > 0) {
            Text(`地址：${this.webService.url}（默认仅本机 127.0.0.1，不对外暴露）`)
              .id('text_service_url')
              .fontSize(12)
              .fontFamily('monospace')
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
        .backgroundColor(this.palette().surface)
        .border({ width: 1, color: this.palette().border })
        .borderRadius(12)

        // Section 2: Toolchain & lockfile profile + missing-dependency diagnostics
        if (this.projectProfile !== null) {
          Column({ space: 6 }) {
            Text(`工具链与依赖（${this.projectProfile.stack_summary || this.projectProfile.kind}）`)
              .fontSize(13)
              .fontWeight(FontWeight.Bold)
              .fontColor(this.palette().text)
            if (this.projectProfile.lockfiles.length > 0) {
              Text(`锁文件：${this.projectProfile.lockfiles.join(', ')}`)
                .fontSize(11)
                .fontFamily('monospace')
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
          .backgroundColor(this.palette().surface)
          .border({ width: 1, color: this.palette().border })
          .borderRadius(12)
        }

        // Section 3: Live local service logs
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
              .backgroundColor(this.palette().surfaceAlt)
              .borderRadius(8)
              .onClick(() => { if (this.task) this.refreshWebService(this.task.project) })
          }
          .width('100%')

          Scroll() {
            Text(this.serviceLogs.length > 0 ? this.serviceLogs : '(尚无服务输出日志)')
              .id('text_service_logs')
              .fontSize(11)
              .fontFamily('monospace')
              .fontColor(this.palette().text)
              .width('100%')
          }
          .width('100%')
          .constraintSize({ minHeight: 120, maxHeight: 280 })
          .padding(8)
          .backgroundColor(this.palette().codeBg)
          .borderRadius(8)
        }
        .alignItems(HorizontalAlign.Start)
        .width('100%')
        .padding(12)
        .backgroundColor(this.palette().surface)
        .border({ width: 1, color: this.palette().border })
        .borderRadius(12)
      }
      .width('100%')
    }
    .align(Alignment.TopStart)
    .width('100%')
    .height('100%')
    .scrollBar(BarState.Auto)
  }

  build() {
    Column() {
      if (this.isLockPrivacyActive()) {
        this.lockScreenPrivacyView()
      } else {
        this.headerBar()

        if (this.viewMode === 'coordinator' && this.coordinatorEnabled) {
          if (this.isLandscape()) {
            Row({ space: 12 }) {
              Column() {
                this.coordinatorBoardPane()
              }
              .layoutWeight(54)
              .height('100%')

              Column({ space: 8 }) {
                Row({ space: 6 }) {
                  Button('供电与锁屏')
                    .id('btn_coord_tab_power')
                    .layoutWeight(1)
                    .height(34)
                    .fontSize(12)
                    .fontColor(this.coordRightTab === 'power' ? '#FFFFFF' : this.palette().text)
                    .backgroundColor(this.coordRightTab === 'power' ? this.palette().accent : this.palette().surface)
                    .borderRadius(10)
                    .onClick(() => { this.coordRightTab = 'power' })
                  Button(`冲突与转交 (${this.coordCounts.unresolved_conflicts + this.coordCounts.pending_handoffs})`)
                    .id('btn_coord_tab_conflicts')
                    .layoutWeight(1)
                    .height(34)
                    .fontSize(12)
                    .fontColor(this.coordRightTab === 'conflicts' ? '#FFFFFF' : this.palette().text)
                    .backgroundColor(this.coordRightTab === 'conflicts' ? this.palette().accent : this.palette().surface)
                    .borderRadius(10)
                    .onClick(() => { this.coordRightTab = 'conflicts' })
                  Button('进展日志')
                    .id('btn_coord_tab_log')
                    .layoutWeight(1)
                    .height(34)
                    .fontSize(12)
                    .fontColor(this.coordRightTab === 'log' ? '#FFFFFF' : this.palette().text)
                    .backgroundColor(this.coordRightTab === 'log' ? this.palette().accent : this.palette().surface)
                    .borderRadius(10)
                    .onClick(() => { this.coordRightTab = 'log' })
                }
                .width('100%')

                Column() {
                  if (this.coordRightTab === 'power') {
                    this.powerSchedulingPane()
                  } else if (this.coordRightTab === 'conflicts') {
                    this.conflictsAndHandoffsPane()
                  } else {
                    this.coordinatorLogPane()
                  }
                }
                .layoutWeight(1)
                .width('100%')
              }
              .layoutWeight(46)
              .height('100%')
            }
            .layoutWeight(1)
            .width('100%')
            .padding(12)
          } else {
            Column({ space: 8 }) {
              Row({ space: 6 }) {
                Button('任务')
                  .id('btn_coord_tab_board')
                  .layoutWeight(1)
                  .height(34)
                  .fontSize(12)
                  .fontColor(this.coordPortraitTab === 'board' ? '#FFFFFF' : this.palette().text)
                  .backgroundColor(this.coordPortraitTab === 'board' ? this.palette().accent : this.palette().surface)
                  .borderRadius(10)
                  .onClick(() => { this.coordPortraitTab = 'board' })
                Button('供电锁屏')
                  .id('btn_coord_tab_power_p')
                  .layoutWeight(1)
                  .height(34)
                  .fontSize(12)
                  .fontColor(this.coordPortraitTab === 'power' ? '#FFFFFF' : this.palette().text)
                  .backgroundColor(this.coordPortraitTab === 'power' ? this.palette().accent : this.palette().surface)
                  .borderRadius(10)
                  .onClick(() => { this.coordPortraitTab = 'power' })
                Button(`冲突 (${this.coordCounts.unresolved_conflicts + this.coordCounts.pending_handoffs})`)
                  .id('btn_coord_tab_conflicts_p')
                  .layoutWeight(1)
                  .height(34)
                  .fontSize(12)
                  .fontColor(this.coordPortraitTab === 'conflicts' ? '#FFFFFF' : this.palette().text)
                  .backgroundColor(this.coordPortraitTab === 'conflicts' ? this.palette().accent : this.palette().surface)
                  .borderRadius(10)
                  .onClick(() => { this.coordPortraitTab = 'conflicts' })
                Button('日志')
                  .id('btn_coord_tab_log_p')
                  .layoutWeight(1)
                  .height(34)
                  .fontSize(12)
                  .fontColor(this.coordPortraitTab === 'log' ? '#FFFFFF' : this.palette().text)
                  .backgroundColor(this.coordPortraitTab === 'log' ? this.palette().accent : this.palette().surface)
                  .borderRadius(10)
                  .onClick(() => { this.coordPortraitTab = 'log' })
              }
              .width('100%')

              Column() {
                if (this.coordPortraitTab === 'board') {
                  this.coordinatorBoardPane()
                } else if (this.coordPortraitTab === 'power') {
                  this.powerSchedulingPane()
                } else if (this.coordPortraitTab === 'conflicts') {
                  this.conflictsAndHandoffsPane()
                } else {
                  this.coordinatorLogPane()
                }
              }
              .layoutWeight(1)
              .width('100%')
            }
            .layoutWeight(1)
            .width('100%')
            .padding(10)
          }
        } else {
          if (this.isLandscape()) {
            Row({ space: 12 }) {
              Column() {
                this.chatPane()
              }
              .layoutWeight(54)
              .height('100%')

              Column({ space: 8 }) {
                Row({ space: 6 }) {
                  Button('证据与 Diff')
                    .id('btn_tab_evidence')
                    .layoutWeight(1)
                    .height(34)
                    .fontSize(12)
                    .fontColor(this.rightTab === 'evidence' ? '#FFFFFF' : this.palette().text)
                    .backgroundColor(this.rightTab === 'evidence' ? this.palette().accent : this.palette().surface)
                    .borderRadius(10)
                    .onClick(() => { this.rightTab = 'evidence' })
                  Button('独立终端')
                    .id('btn_tab_terminal')
                    .layoutWeight(1)
                    .height(34)
                    .fontSize(12)
                    .fontColor(this.rightTab === 'terminal' ? '#FFFFFF' : this.palette().text)
                    .backgroundColor(this.rightTab === 'terminal' ? this.palette().accent : this.palette().surface)
                    .borderRadius(10)
                    .onClick(() => { this.rightTab = 'terminal' })
                  Button('服务日志')
                    .id('tab_service_landscape')
                    .layoutWeight(1)
                    .height(34)
                    .fontSize(12)
                    .fontColor(this.rightTab === 'service' ? '#FFFFFF' : this.palette().text)
                    .backgroundColor(this.rightTab === 'service' ? this.palette().accent : this.palette().surface)
                    .borderRadius(10)
                    .onClick(() => {
                      this.rightTab = 'service'
                      if (this.task) this.refreshWebService(this.task.project)
                    })
                  Button('授权与任务')
                    .id('btn_tab_policy')
                    .layoutWeight(1)
                    .height(34)
                    .fontSize(12)
                    .fontColor(this.rightTab === 'policy' ? '#FFFFFF' : this.palette().text)
                    .backgroundColor(this.rightTab === 'policy' ? this.palette().accent : this.palette().surface)
                    .borderRadius(10)
                    .onClick(() => { this.rightTab = 'policy' })
                }
                .width('100%')

                Column() {
                  if (this.rightTab === 'evidence') {
                    this.evidencePane()
                  } else if (this.rightTab === 'terminal') {
                    this.terminalPane()
                  } else if (this.rightTab === 'service') {
                    this.servicePane()
                  } else {
                    this.policyPane()
                  }
                }
                .layoutWeight(1)
                .width('100%')
              }
              .layoutWeight(46)
              .height('100%')
            }
            .layoutWeight(1)
            .width('100%')
            .padding(12)
          } else {
            Column({ space: 8 }) {
              Row({ space: 6 }) {
                Button('对话')
                  .id('btn_tab_chat')
                  .layoutWeight(1)
                  .height(34)
                  .fontSize(12)
                  .fontColor(this.activeTab === 'chat' ? '#FFFFFF' : this.palette().text)
                  .backgroundColor(this.activeTab === 'chat' ? this.palette().accent : this.palette().surface)
                  .borderRadius(10)
                  .onClick(() => { this.activeTab = 'chat' })
                Button('终端')
                  .id('btn_tab_terminal_p')
                  .layoutWeight(1)
                  .height(34)
                  .fontSize(12)
                  .fontColor(this.activeTab === 'terminal' ? '#FFFFFF' : this.palette().text)
                  .backgroundColor(this.activeTab === 'terminal' ? this.palette().accent : this.palette().surface)
                  .borderRadius(10)
                  .onClick(() => { this.activeTab = 'terminal' })
                Button('证据')
                  .id('btn_tab_evidence_p')
                  .layoutWeight(1)
                  .height(34)
                  .fontSize(12)
                  .fontColor(this.activeTab === 'evidence' ? '#FFFFFF' : this.palette().text)
                  .backgroundColor(this.activeTab === 'evidence' ? this.palette().accent : this.palette().surface)
                  .borderRadius(10)
                  .onClick(() => { this.activeTab = 'evidence' })
                Button('服务')
                  .id('tab_service_portrait')
                  .layoutWeight(1)
                  .height(34)
                  .fontSize(12)
                  .fontColor(this.activeTab === 'service' ? '#FFFFFF' : this.palette().text)
                  .backgroundColor(this.activeTab === 'service' ? this.palette().accent : this.palette().surface)
                  .borderRadius(10)
                  .onClick(() => {
                    this.activeTab = 'service'
                    if (this.task) this.refreshWebService(this.task.project)
                  })
                Button('授权')
                  .id('btn_tab_policy_p')
                  .layoutWeight(1)
                  .height(34)
                  .fontSize(12)
                  .fontColor(this.activeTab === 'policy' ? '#FFFFFF' : this.palette().text)
                  .backgroundColor(this.activeTab === 'policy' ? this.palette().accent : this.palette().surface)
                  .borderRadius(10)
                  .onClick(() => { this.activeTab = 'policy' })
              }
              .width('100%')

              Column() {
                if (this.activeTab === 'chat') {
                  this.chatPane()
                } else if (this.activeTab === 'terminal') {
                  this.terminalPane()
                } else if (this.activeTab === 'evidence') {
                  this.evidencePane()
                } else if (this.activeTab === 'service') {
                  this.servicePane()
                } else {
                  this.policyPane()
                }
              }
              .layoutWeight(1)
              .width('100%')
            }
            .layoutWeight(1)
            .width('100%')
            .padding(10)
          }
        }
      }
    }
    .width('100%')
    .height('100%')
    .backgroundColor(this.palette().bg)
    .onAreaChange((_: Area, area: Area) => {
      this.widthVp = Number(area.width)
      this.heightVp = Number(area.height)
    })
  }
}
