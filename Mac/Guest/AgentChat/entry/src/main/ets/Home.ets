import agentclient from 'libagentclient.so'
import { KeyboardAvoidMode } from '@kit.ArkUI'
import {
  AuditEntry,
  AuthInfo,
  ChatMessageItem,
  DiffLineItem,
  OverviewResponse,
  PendingConfirmationItem,
  PolicyRuleDisplay,
  ProjectSummary,
  TaskDetail,
  TaskResponse,
  TaskSummary,
} from './Models'
import { DARK_PALETTE, LIGHT_PALETTE, Palette } from './Theme'

@Entry
@Component
struct Home {
  @State private widthVp: number = 800
  @State private heightVp: number = 600
  @StorageLink('systemDark') private systemDark: boolean = false
  @StorageLink('forcedTheme') private forcedTheme: string = ''
  @StorageLink('requestedTaskId') private requestedTaskId: string = ''
  @StorageLink('requestedPanel') private requestedPanel: string = ''
  @StorageLink('requestedAuthOpen') @Watch('onAuthWant') private requestedAuthOpen: number = 0
  @StorageLink('wantRevision') @Watch('onWantChanged') private wantRevision: number = 0

  @State private auth: AuthInfo = {
    configured: false,
    method: 'none',
    summary: '正在连接设备侧 Codex 代理…',
    engine: 'codex',
    version: 'codex-cli 0.177.4',
  }
  @State private projects: ProjectSummary[] = []
  @State private tasks: TaskSummary[] = []
  @State private task: TaskDetail | null = null
  @State private running: boolean = false
  @State private daemonError: string = ''
  @State private promptText: string = ''
  @State private activeTab: string = 'chat'      // portrait: chat | evidence | policy
  @State private rightTab: string = 'evidence'   // landscape right pane: evidence | policy | projects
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

  private onAuthWant(): void {
    this.showAuthSheet = this.requestedAuthOpen > 0
  }

  private onWantChanged(): void {
    this.showAuthSheet = this.requestedAuthOpen > 0
    if (this.requestedPanel === 'evidence' || this.requestedPanel === 'policy' || this.requestedPanel === 'chat') {
      this.activeTab = this.requestedPanel
      if (this.requestedPanel === 'policy') this.rightTab = 'policy'
      if (this.requestedPanel === 'evidence') this.rightTab = 'evidence'
    }
    this.refreshAll()
  }

  onPageShow(): void {
    this.getUIContext().setKeyboardAvoidMode(KeyboardAvoidMode.RESIZE)
    if (this.requestedAuthOpen > 0) this.showAuthSheet = true
    if (this.requestedPanel === 'evidence' || this.requestedPanel === 'policy' || this.requestedPanel === 'chat') {
      this.activeTab = this.requestedPanel
      if (this.requestedPanel === 'policy') this.rightTab = 'policy'
      if (this.requestedPanel === 'evidence') this.rightTab = 'evidence'
    }
    this.refreshAll()
    this.startPolling()
  }

  onPageHide(): void {
    this.stopPolling()
  }

  private startPolling(): void {
    if (this.pollTimer >= 0) return
    this.pollTimer = setInterval(() => {
      if (this.task) {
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

  private refreshAll(): void {
    try {
      const raw = this.callDaemon('{"op":"get_overview"}')
      const resp = JSON.parse(raw) as OverviewResponse
      if (!resp.ok) {
        this.daemonError = resp.error ?? '无法连接设备侧代理服务'
        return
      }
      this.daemonError = ''
      if (resp.auth) this.auth = resp.auth
      this.projects = resp.projects ?? []
      this.tasks = resp.tasks ?? []

      const targetId = this.requestedTaskId.length > 0
        ? this.requestedTaskId
        : (this.task ? this.task.task_id : (resp.active_task_id ?? (this.tasks.length > 0 ? this.tasks[0].task_id : '')))
      if (targetId.length > 0) {
        this.refreshTask(targetId)
      } else if (this.projects.length > 0) {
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
      if (resp.auth) {
        if (!this.wasAuthConfigured && resp.auth.configured) {
          this.showAuthSheet = false
        }
        this.wasAuthConfigured = resp.auth.configured
        this.auth = resp.auth
      }
      if (resp.task) {
        const switched = this.task?.task_id !== resp.task.task_id
        this.task = resp.task
        if (switched || resp.task.messages.length !== this.lastMsgCount) {
          this.lastMsgCount = resp.task.messages.length
          setTimeout(() => { this.chatScroller.scrollEdge(Edge.Bottom) }, 60)
        }
      }
      this.running = resp.running === true
    } catch {
      this.daemonError = '读取任务失败'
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
    try {
      const resp = JSON.parse(this.callDaemon(JSON.stringify({
        op: 'stop_turn',
        task_id: this.task.task_id,
      }))) as TaskResponse
      if (resp.task) this.task = resp.task
      this.running = false
    } catch {
      // ignore
    }
  }

  private retryTurn(): void {
    if (!this.task) return
    try {
      const resp = JSON.parse(this.callDaemon(JSON.stringify({
        op: 'retry_turn',
        task_id: this.task.task_id,
      }))) as TaskResponse
      if (resp.auth) this.auth = resp.auth
      if (resp.task) this.task = resp.task
      this.running = resp.running === true
      if (!resp.ok && resp.error_code === 'auth_required') {
        this.showAuthSheet = true
      }
    } catch {
      this.daemonError = '重试失败'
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
    } catch {
      // ignore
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

  private statusLabel(status: string): string {
    switch (status) {
      case 'running': return '执行中'
      case 'completed': return '已完成'
      case 'failed': return '失败'
      case 'cancelled': return '已停止'
      case 'disconnected': return '连接中断'
      case 'auth_required': return '缺少授权'
      case 'waiting_confirm': return '等待确认'
      default: return '就绪'
    }
  }

  private statusColor(status: string): string {
    const p = this.palette()
    switch (status) {
      case 'completed': return p.ok
      case 'running': return p.accent
      case 'waiting_confirm': return p.warn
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
      case 'waiting_confirm': return p.warnBg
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
      { key: 'read_only', label: '只读检查项目文件', effect: r.read_only },
      { key: 'local_edit_exec', label: '本项目副本内编辑、构建与测试', effect: r.local_edit_exec },
      { key: 'git_commit', label: '本地 Git 提交', effect: r.git_commit },
      { key: 'external_write', label: '对外写入与 Git Push', effect: r.external_write },
      { key: 'sensitive_resource', label: '越界路径与敏感凭据', effect: r.sensitive_resource },
      { key: 'system_modify', label: '系统与应用管理操作', effect: r.system_modify },
    ]
  }

  private effectLabel(effect: string): string {
    if (effect === 'allow') return '允许'
    if (effect === 'ask') return '需确认'
    return '禁止'
  }

  private reversedAuditLog(): AuditEntry[] {
    if (!this.task) return []
    const out: AuditEntry[] = []
    for (let i = this.task.audit_log.length - 1; i >= 0; i--) {
      out.push(this.task.audit_log[i])
    }
    return out
  }

  private compactText(text: string, maxLines: number): string {
    const lines = text.split('\n')
    if (lines.length <= maxLines) return text
    return lines.slice(0, maxLines).join('\n') + `\n… (共 ${lines.length} 行)`
  }

  private diffLines(): DiffLineItem[] {
    const diff = this.task?.evidence.git_diff ?? ''
    if (!diff) return []
    const raw = diff.split('\n')
    const out: DiffLineItem[] = []
    for (let i = 0; i < raw.length && i < 120; i++) {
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

  @Builder
  headerBar() {
    Column({ space: 8 }) {
      Row({ space: 8 }) {
        Column({ space: 2 }) {
          Row({ space: 8 }) {
            Text('项目对话')
              .fontSize(18)
              .fontWeight(FontWeight.Bold)
              .fontColor(this.palette().text)
            Text(this.auth.version || 'Codex')
              .fontSize(11)
              .fontColor(this.palette().accentText)
              .backgroundColor(this.palette().accentBg)
              .padding({ left: 8, right: 8, top: 3, bottom: 3 })
              .borderRadius(10)
            if (this.task) {
              Text(this.statusLabel(this.task.status))
                .fontSize(11)
                .fontWeight(FontWeight.Medium)
                .fontColor(this.statusColor(this.task.status))
                .backgroundColor(this.statusBg(this.task.status))
                .padding({ left: 8, right: 8, top: 3, bottom: 3 })
                .borderRadius(10)
            }
          }
          if (this.task) {
            Text(`项目 ${this.task.project} · 仓库 ${this.task.repo_name} · 分支 ${this.task.branch}${this.task.base_commit ? ' (' + this.task.base_commit + ')' : ''} · uid=${this.task.evidence.device_uid}`)
              .fontSize(12)
              .fontColor(this.palette().textMuted)
              .maxLines(1)
          }
        }
        .alignItems(HorizontalAlign.Start)
        .layoutWeight(1)

        Button(this.auth.configured ? '已授权' : '配置授权')
          .height(34)
          .fontSize(12)
          .fontColor(this.auth.configured ? this.palette().ok : '#FFFFFF')
          .backgroundColor(this.auth.configured ? this.palette().okBg : this.palette().danger)
          .borderRadius(17)
          .onClick(() => { this.showAuthSheet = !this.showAuthSheet })

        Button(this.isDark() ? '浅色' : '深色')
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

      // Authorization boundary strip visible at all times.
      Row({ space: 6 }) {
        Text('授权边界')
          .fontSize(11)
          .fontWeight(FontWeight.Bold)
          .fontColor(this.palette().accentText)
        Text('默认仅允许当前项目副本内读写、构建与测试 · 阻止越权路径、敏感凭据与对外写入')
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
    .width('100%')
    .padding({ left: 14, right: 14, top: 10, bottom: 10 })
    .backgroundColor(this.palette().surface)
    .border({ width: { bottom: 1 }, color: this.palette().border })
  }

  @Builder
  authBannerOrSheet() {
    if (this.showAuthSheet || !this.auth.configured || this.task?.status === 'auth_required') {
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
  pendingConfirmationsView() {
    if (this.task && this.task.pending_confirmations.some((c: PendingConfirmationItem) => c.status === 'pending')) {
      Column({ space: 8 }) {
        ForEach(this.task.pending_confirmations.filter((c: PendingConfirmationItem) => c.status === 'pending'),
          (c: PendingConfirmationItem) => {
            Column({ space: 6 }) {
              Text(`待确认操作 · ${c.category_zh}`)
                .fontSize(13)
                .fontWeight(FontWeight.Bold)
                .fontColor(this.palette().warn)
              Text(c.reason)
                .fontSize(12)
                .fontColor(this.palette().text)
              Text(c.command)
                .fontSize(12)
                .fontFamily('monospace')
                .fontColor(this.palette().textMuted)
                .padding(8)
                .width('100%')
                .backgroundColor(this.palette().codeBg)
                .borderRadius(8)
              Row({ space: 8 }) {
                Button('拒绝')
                  .height(34)
                  .fontSize(12)
                  .fontColor(this.palette().danger)
                  .backgroundColor(this.palette().dangerBg)
                  .borderRadius(8)
                  .onClick(() => this.resolveConfirmation(c.id, 'reject'))
                Button('仅本次允许')
                  .height(34)
                  .fontSize(12)
                  .fontColor('#FFFFFF')
                  .backgroundColor(this.palette().accent)
                  .borderRadius(8)
                  .onClick(() => this.resolveConfirmation(c.id, 'approve_once'))
              }
            }
            .alignItems(HorizontalAlign.Start)
            .width('100%')
            .padding(12)
            .backgroundColor(this.palette().warnBg)
            .border({ width: 1, color: this.palette().warn })
            .borderRadius(12)
          }, (c: PendingConfirmationItem) => c.id + c.status)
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

      this.authBannerOrSheet()
      this.pendingConfirmationsView()

      if (this.task && (this.task.status === 'failed' || this.task.status === 'disconnected' || this.task.status === 'cancelled')) {
        Column({ space: 6 }) {
          Text(`${this.statusLabel(this.task.status)} · 已保留 ${this.task.completed_steps_count} 步已完成记录与 ${this.task.pending_confirmations_count} 项待确认`)
            .fontSize(12)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.palette().danger)
          if (this.task.last_error.length > 0) {
            Text(this.task.last_error)
              .fontSize(11)
              .fontFamily('monospace')
              .fontColor(this.palette().text)
          }
          Row({ space: 8 }) {
            Button('继续恢复 / 重试')
              .height(34)
              .fontSize(12)
              .fontColor('#FFFFFF')
              .backgroundColor(this.palette().accent)
              .borderRadius(8)
              .onClick(() => this.retryTurn())
            Button('压缩上下文')
              .height(34)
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
        .backgroundColor(this.palette().dangerBg)
        .border({ width: 1, color: this.palette().danger })
        .borderRadius(12)
      }

      Scroll(this.chatScroller) {
        Column({ space: 8 }) {
          if (this.task && this.task.compacted_summary.length > 0) {
            Column({ space: 4 }) {
              Text(`上下文压缩摘要（已压缩 ${this.task.compaction_count} 次）`)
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

      // Quick prompts + Composer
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
          TextInput({ text: this.promptText, placeholder: '用中文告诉 Codex 要修复什么…' })
            .layoutWeight(1)
            .height(44)
            .fontSize(14)
            .fontColor(this.palette().text)
            .placeholderColor(this.palette().textMuted)
            .backgroundColor(this.palette().surfaceAlt)
            .borderRadius(12)
            .onChange((v: string) => { this.promptText = v })
            .onSubmit(() => this.sendPrompt())

          if (this.running) {
            Button('停止')
              .height(44)
              .fontSize(14)
              .fontColor('#FFFFFF')
              .backgroundColor(this.palette().danger)
              .borderRadius(12)
              .onClick(() => this.stopTurn())
          } else {
            Button('发送')
              .height(44)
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

  @Builder
  evidencePane() {
    Scroll() {
      Column({ space: 10 }) {
        if (this.task) {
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
              Text(`基准版本：${this.task.active_handoff.base_release} · 候选版本：${this.task.active_handoff.candidate_release || '未生成'} · 方向：${this.task.active_handoff.orientation} (${this.task.active_handoff.sel_x},${this.task.active_handoff.sel_y} ${this.task.active_handoff.sel_w}×${this.task.active_handoff.sel_h})`)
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

          // Real Git Diff viewer (placed above verbose baseline stacktrace so diff is immediately visible)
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

          if (this.task.evidence.baseline_exit_code > 0 && this.task.evidence.baseline_output.length > 0) {
            Column({ space: 4 }) {
              Text('修复前失败原文')
                .fontSize(12)
                .fontWeight(FontWeight.Bold)
                .fontColor(this.palette().danger)
              Text(this.compactText(this.task.evidence.baseline_output, 12))
                .fontSize(11)
                .fontFamily('monospace')
                .fontColor(this.palette().text)
                .width('100%')
            }
            .alignItems(HorizontalAlign.Start)
            .width('100%')
            .padding(12)
            .backgroundColor(this.palette().surface)
            .border({ width: 1, color: this.palette().border })
            .borderRadius(12)
          }
        }
      }
      .width('100%')
    }
    .width('100%')
    .height('100%')
    .scrollBar(BarState.Auto)
  }

  @Builder
  policyPane() {
    Scroll() {
      Column({ space: 10 }) {
        Column({ space: 8 }) {
          Text('共享项目策略与执行边界')
            .fontSize(14)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.palette().text)
          Text(this.task?.policy.summary_zh ?? '默认仅允许在当前项目副本内读写、构建和测试。')
            .fontSize(12)
            .fontColor(this.palette().textMuted)

          ForEach(this.policyRulesList(), (rule: PolicyRuleDisplay) => {
            Row() {
              Text(rule.label)
                .fontSize(13)
                .fontColor(this.palette().text)
                .layoutWeight(1)
              Text(this.effectLabel(rule.effect))
                .fontSize(11)
                .fontWeight(FontWeight.Bold)
                .fontColor(rule.effect === 'allow' ? this.palette().ok
                  : rule.effect === 'ask' ? this.palette().warn : this.palette().danger)
                .backgroundColor(rule.effect === 'allow' ? this.palette().okBg
                  : rule.effect === 'ask' ? this.palette().warnBg : this.palette().dangerBg)
                .padding({ left: 8, right: 8, top: 3, bottom: 3 })
                .borderRadius(8)
            }
            .width('100%')
            .padding({ top: 6, bottom: 6 })
          }, (rule: PolicyRuleDisplay) => rule.key)
        }
        .alignItems(HorizontalAlign.Start)
        .width('100%')
        .padding(12)
        .backgroundColor(this.palette().surface)
        .border({ width: 1, color: this.palette().border })
        .borderRadius(12)

        Column({ space: 6 }) {
          Text(`执行审计记录 (${this.task?.audit_log.length ?? 0})`)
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
                Row() {
                  Text(entry.category_zh)
                    .fontSize(12)
                    .fontWeight(FontWeight.Bold)
                    .fontColor(this.palette().text)
                    .layoutWeight(1)
                  Text(this.effectLabel(entry.effect))
                    .fontSize(11)
                    .fontColor(entry.effect === 'allow' ? this.palette().ok
                      : entry.effect === 'ask' ? this.palette().warn : this.palette().danger)
                }
                .width('100%')
                Text(entry.reason)
                  .fontSize(11)
                  .fontColor(this.palette().textMuted)
                Text(entry.command)
                  .fontSize(11)
                  .fontFamily('monospace')
                  .fontColor(this.palette().text)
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

        // Project selector for binding a new independent task
        Column({ space: 6 }) {
          Text('项目工作区切换')
            .fontSize(14)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.palette().text)
          ForEach(this.projects, (proj: ProjectSummary) => {
            Row() {
              Column({ space: 2 }) {
                Text(proj.name)
                  .fontSize(13)
                  .fontWeight(FontWeight.Medium)
                  .fontColor(this.palette().text)
                Text(`分支 ${proj.branch} · uid=${proj.uid} · ${proj.default_test_cmd || '自定义测试'}`)
                  .fontSize(11)
                  .fontColor(this.palette().textMuted)
              }
              .alignItems(HorizontalAlign.Start)
              .layoutWeight(1)
              Button('新建任务')
                .height(32)
                .fontSize(12)
                .fontColor(this.palette().accentText)
                .backgroundColor(this.palette().accentBg)
                .borderRadius(8)
                .onClick(() => this.createTaskForProject(proj.name))
            }
            .width('100%')
            .padding(8)
            .backgroundColor(this.palette().surfaceAlt)
            .borderRadius(8)
          }, (proj: ProjectSummary) => proj.name)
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

  build() {
    Column() {
      this.headerBar()

      if (this.isLandscape()) {
        Row({ space: 12 }) {
          Column() {
            this.chatPane()
          }
          .layoutWeight(56)
          .height('100%')

          Column({ space: 8 }) {
            Row({ space: 6 }) {
              Button('测试与 Diff')
                .layoutWeight(1)
                .height(34)
                .fontSize(12)
                .fontColor(this.rightTab === 'evidence' ? '#FFFFFF' : this.palette().text)
                .backgroundColor(this.rightTab === 'evidence' ? this.palette().accent : this.palette().surface)
                .borderRadius(10)
                .onClick(() => { this.rightTab = 'evidence' })
              Button('授权与审计')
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
              } else {
                this.policyPane()
              }
            }
            .layoutWeight(1)
            .width('100%')
          }
          .layoutWeight(44)
          .height('100%')
        }
        .layoutWeight(1)
        .width('100%')
        .padding(12)
      } else {
        Column({ space: 8 }) {
          Row({ space: 6 }) {
            Button('对话')
              .layoutWeight(1)
              .height(34)
              .fontSize(12)
              .fontColor(this.activeTab === 'chat' ? '#FFFFFF' : this.palette().text)
              .backgroundColor(this.activeTab === 'chat' ? this.palette().accent : this.palette().surface)
              .borderRadius(10)
              .onClick(() => { this.activeTab = 'chat' })
            Button('测试与 Diff')
              .layoutWeight(1)
              .height(34)
              .fontSize(12)
              .fontColor(this.activeTab === 'evidence' ? '#FFFFFF' : this.palette().text)
              .backgroundColor(this.activeTab === 'evidence' ? this.palette().accent : this.palette().surface)
              .borderRadius(10)
              .onClick(() => { this.activeTab = 'evidence' })
            Button('授权边界')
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
            } else if (this.activeTab === 'evidence') {
              this.evidencePane()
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
    .width('100%')
    .height('100%')
    .backgroundColor(this.palette().bg)
    .onAreaChange((_: Area, area: Area) => {
      this.widthVp = Number(area.width)
      this.heightVp = Number(area.height)
    })
  }
}
