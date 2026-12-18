import preview from 'libpreview.so'
import { common } from '@kit.AbilityKit'
import { KeyboardAvoidMode } from '@kit.ArkUI'

interface RectDto {
  x: number
  y: number
  w: number
  h: number
}

interface ControlMatchDto {
  id: string
  label: string
  action: string
  source_file: string
  source_line: number
  rect: RectDto
}

interface SelectionDraftDto {
  draft_id: string
  project: string
  repo_path: string
  base_release: string
  base_stable: string
  base_role: string
  base_git_head: string
  base_git_dirty: boolean
  viewport_w: number
  viewport_h: number
  controls_vw: number
  controls_vh: number
  orientation: string
  viewport_rect: RectDto
  control_rect: RectDto
  has_match: boolean
  matched_control?: ControlMatchDto
  source_snippet: string
  timer_status: string
  clock: string
  theme: string
  primary_align: string
  target_task_id: string
  evidence_summary_zh: string
}

interface SceneDto {
  project: string
  active_role: string
  active_release: string
  stable_release: string
  candidate_release: string
  git_head: string
  git_dirty: boolean
}

interface CurrentDto {
  active: string
  active_release: string
  stable: string
  candidate: string
  last_error: string
}

interface HandoffRecordDto {
  turn_id: string
  draft_id: string
  instruction: string
  control_id: string
  control_label: string
  source_file: string
  source_line: number
  orientation: string
  base_release: string
  base_stable: string
  candidate_release: string
  kept_release: string
  trial_status: string
  turn_diff: string
  error_message: string
  test_exit_code: number
}

interface ChatMsgDto {
  seq: number
  role: string
  title: string
  text: string
  raw_error: string
  exit_code: number
}

interface EvidenceDto {
  final_exit_code: number
  git_diff: string
  git_status: string
  test_command: string
}

interface TaskDto {
  task_id: string
  project: string
  branch: string
  status: string
  last_error: string
  active_handoff?: HandoffRecordDto
  evidence?: EvidenceDto
  messages?: ChatMsgDto[]
}

interface AuthDto {
  configured: boolean
  summary: string
  version: string
}

interface PreviewStatusResp {
  ok: boolean
  error?: string
  error_code?: string
  handoff_enabled?: boolean
  project?: string
  running?: boolean
  scene?: SceneDto
  current?: CurrentDto
  task?: TaskDto
  auth?: AuthDto
}

interface PrepareSelectionResp {
  ok: boolean
  error?: string
  error_code?: string
  draft?: SelectionDraftDto
}

interface ActionResp {
  ok: boolean
  error?: string
  error_code?: string
  kept_release?: string
  stable_release?: string
  skipped_duplicate?: boolean
  task?: TaskDto
  current?: CurrentDto
  scene?: SceneDto
}

interface AgentReq {
  op: string
  draft_id?: string
  instruction?: string
  task_id?: string
  expected_candidate?: string
  x?: number
  y?: number
  w?: number
  h?: number
  viewport_w?: number
  viewport_h?: number
}

interface DiffRow {
  idx: number
  line: string
  kind: string
}

interface PreviewPalette {
  bg: string
  surface: string
  surfaceAlt: string
  border: string
  text: string
  textMuted: string
  accent: string
  accentBg: string
  ok: string
  okBg: string
  warn: string
  warnBg: string
  danger: string
  dangerBg: string
  codeBg: string
}

const LIGHT_PAL: PreviewPalette = {
  bg: '#F4F7FB',
  surface: '#FFFFFF',
  surfaceAlt: '#EEF3FA',
  border: '#D5E0EE',
  text: '#131E30',
  textMuted: '#5B6982',
  accent: '#2563EB',
  accentBg: '#E6F0FF',
  ok: '#059669',
  okBg: '#E7F8F1',
  warn: '#B45309',
  warnBg: '#FEF3C7',
  danger: '#DC2626',
  dangerBg: '#FEE2E2',
  codeBg: '#F1F5F9',
}

const DARK_PAL: PreviewPalette = {
  bg: '#0F172A',
  surface: '#1E293B',
  surfaceAlt: '#273549',
  border: '#3B4D66',
  text: '#F8FAFC',
  textMuted: '#94A3B8',
  accent: '#3B82F6',
  accentBg: '#1E3A5F',
  ok: '#10B981',
  okBg: '#123A2E',
  warn: '#F59E0B',
  warnBg: '#422B0D',
  danger: '#F87171',
  dangerBg: '#451A1A',
  codeBg: '#0B1220',
}

@Entry
@Component
struct Home {
  private surface: XComponentController = new XComponentController()
  private loaded: boolean = false
  private visible: boolean = false
  private rfbTimer: number = -1
  private pollTimer: number = -1
  private filesDir: string = ''
  private columnsPx: number = 0
  private rowsPx: number = 0
  private surfaceWidthVp: number = 0
  private surfaceHeightVp: number = 0

  // Freehand/drag selection stroke bounds in vp relative to the XComponent surface.
  private dragActive: boolean = false
  private dragMinX: number = 0
  private dragMinY: number = 0
  private dragMaxX: number = 0
  private dragMaxY: number = 0

  @StorageLink('previewSystemDark') private systemDark: boolean = false
  @StorageLink('previewForcedTheme') private forcedTheme: string = ''
  @StorageLink('previewRequestedMode') private requestedMode: string = ''
  @StorageLink('previewWantRevision') @Watch('onWantRevision') private wantRevision: number = 0

  @State private connected: boolean = false
  @State private handoffEnabled: boolean = true
  @State private daemonOnline: boolean = false
  @State private mode: string = 'normal' // normal | selecting | preview | working
  @State private hasBox: boolean = false
  @State private selBoxX: number = 0
  @State private selBoxY: number = 0
  @State private selBoxW: number = 0
  @State private selBoxH: number = 0

  @State private draft: SelectionDraftDto | null = null
  @State private instructionText: string = ''
  @State private scene: SceneDto | null = null
  @State private current: CurrentDto | null = null
  @State private task: TaskDto | null = null
  @State private auth: AuthDto | null = null
  @State private running: boolean = false
  @State private showDiff: boolean = false
  @State private noticeBanner: string = ''
  @State private errorTitle: string = ''
  @State private errorDetail: string = ''
  @State private lastSeenHandoffStatus: string = ''
  @State private lastSeenHandoffTurn: string = ''

  private isDark(): boolean {
    if (this.forcedTheme === 'dark') return true
    if (this.forcedTheme === 'light') return false
    return this.systemDark
  }

  private pal(): PreviewPalette {
    return this.isDark() ? DARK_PAL : LIGHT_PAL
  }

  private isLandscape(): boolean {
    return this.surfaceWidthVp > this.surfaceHeightVp && this.surfaceWidthVp >= 600
  }

  private ensureFilesDir(): string {
    if (!this.filesDir) {
      this.filesDir = this.getUIContext().getHostContext()!.filesDir
    }
    return this.filesDir
  }

  private callAgent(payloadObj: AgentReq): string {
    const sock = this.ensureFilesDir() + '/agent.sock'
    return preview.request(sock, JSON.stringify(payloadObj))
  }

  private onWantRevision(): void {
    if (this.requestedMode === 'selecting' && this.handoffEnabled) {
      this.enterSelecting()
    } else if (this.requestedMode === 'normal') {
      this.mode = 'normal'
      this.hasBox = false
    }
    this.pollStatus()
  }

  private start(): void {
    if (!this.visible || !this.loaded || this.rfbTimer >= 0) return
    const files = this.ensureFilesDir()
    preview.open(this.surface.getXComponentSurfaceId(), files)
    preview.size(this.columnsPx, this.rowsPx)
    this.rfbTimer = setInterval(() => {
      this.connected = preview.connected()
    }, 250)
    this.pollStatus()
    if (this.pollTimer < 0) {
      this.pollTimer = setInterval(() => {
        this.pollStatus()
      }, 650)
    }
  }

  private stop(): void {
    if (this.rfbTimer >= 0) {
      clearInterval(this.rfbTimer)
      this.rfbTimer = -1
    }
    if (this.pollTimer >= 0) {
      clearInterval(this.pollTimer)
      this.pollTimer = -1
    }
    preview.close()
    this.connected = false
  }

  onPageShow(): void {
    this.getUIContext().setKeyboardAvoidMode(KeyboardAvoidMode.RESIZE)
    this.visible = true
    this.start()
  }

  onPageHide(): void {
    this.visible = false
    this.stop()
  }

  private pollStatus(): void {
    try {
      const raw = this.callAgent({ op: 'get_preview_status' })
      const resp = JSON.parse(raw) as PreviewStatusResp
      if (!resp.ok) {
        this.daemonOnline = false
        return
      }
      this.daemonOnline = true
      this.handoffEnabled = resp.handoff_enabled !== false
      if (!this.handoffEnabled && (this.mode === 'selecting' || this.mode === 'preview')) {
        this.mode = 'normal'
        this.draft = null
        this.hasBox = false
      }
      this.scene = resp.scene ?? null
      this.current = resp.current ?? null
      this.task = resp.task ?? null
      this.auth = resp.auth ?? null
      this.running = resp.running === true

      const hh = this.task?.active_handoff
      if (hh && hh.turn_id) {
        const changed = hh.turn_id !== this.lastSeenHandoffTurn || hh.trial_status !== this.lastSeenHandoffStatus
        if (changed) {
          this.lastSeenHandoffTurn = hh.turn_id
          this.lastSeenHandoffStatus = hh.trial_status
          if (hh.trial_status === 'candidate_ready') {
            this.mode = 'normal'
            this.hasBox = false
            this.errorTitle = ''
            this.errorDetail = ''
            this.noticeBanner = `候选版本 ${hh.candidate_release} 已在原处启动，请试用后选择保留或撤回`
          } else if (hh.trial_status === 'failed' || hh.trial_status === 'disconnected' ||
                     hh.trial_status === 'offline' ||
                     hh.trial_status === 'stale_version' || hh.trial_status === 'interrupted') {
            this.mode = 'normal'
            this.hasBox = false
            this.errorTitle = hh.trial_status === 'stale_version' ? '版本已过期（稳定版未替换）'
              : hh.trial_status === 'offline' ? '设备离线（稳定版未替换）'
              : hh.trial_status === 'disconnected' ? '连接中断（稳定版未替换）'
              : hh.trial_status === 'interrupted' ? '试用已中断（已恢复稳定版）'
              : '修复或测试失败（稳定版未替换）'
            this.errorDetail = hh.error_message || this.task?.last_error || '稳定版保持运行，未重放修改。'
          } else if (hh.trial_status === 'cancelled') {
            this.mode = 'normal'
            this.hasBox = false
            this.noticeBanner = '已停止执行，稳定版保持运行'
          }
        }
      }
      if (!this.running && this.mode === 'working') {
        this.mode = 'normal'
        this.hasBox = false
      }
    } catch {
      this.daemonOnline = false
    }
  }

  private enterSelecting(): void {
    if (!this.handoffEnabled) return
    this.mode = 'selecting'
    this.draft = null
    this.hasBox = false
    this.dragActive = false
    this.errorTitle = ''
    this.errorDetail = ''
    this.noticeBanner = ''
  }

  private cancelSelectionDraft(): void {
    const id = this.draft?.draft_id ?? ''
    try {
      this.callAgent({ op: 'cancel_selection', draft_id: id })
    } catch {
      // ignore
    }
    this.draft = null
    this.instructionText = ''
    this.hasBox = false
    this.mode = 'normal'
    this.noticeBanner = '已取消选区，未向模型发送任何请求'
  }

  private prepareSelectionFromBox(): void {
    const ui = this.getUIContext()
    const xPx = Math.max(0, Math.round(ui.vp2px(this.selBoxX)))
    const yPx = Math.max(0, Math.round(ui.vp2px(this.selBoxY)))
    const wPx = Math.max(4, Math.round(ui.vp2px(this.selBoxW)))
    const hPx = Math.max(4, Math.round(ui.vp2px(this.selBoxH)))
    const vpW = Math.max(1, this.columnsPx)
    const vpH = Math.max(1, this.rowsPx)

    try {
      const raw = this.callAgent({
        op: 'prepare_selection',
        x: xPx,
        y: yPx,
        w: wPx,
        h: hPx,
        viewport_w: vpW,
        viewport_h: vpH,
      })
      const resp = JSON.parse(raw) as PrepareSelectionResp
      if (!resp.ok || !resp.draft) {
        this.mode = 'normal'
        this.hasBox = false
        this.errorTitle = '无法生成选区预览'
        this.errorDetail = resp.error ?? '请确认应用预览与设备代理均已运行'
        return
      }
      this.draft = resp.draft
      this.mode = 'preview'
      this.errorTitle = ''
      this.errorDetail = ''
    } catch {
      this.mode = 'normal'
      this.hasBox = false
      this.errorTitle = '选区解析失败'
      this.errorDetail = '设备侧代理服务暂时不可用'
    }
  }

  private submitSelectionFix(): void {
    if (!this.draft) return
    const text = this.instructionText.trim()
    if (!text) {
      this.errorTitle = '请输入修改指令'
      this.errorDetail = '例如：把这个按钮移到左边，计时别停'
      return
    }
    try {
      const raw = this.callAgent({
        op: 'submit_selection_fix',
        draft_id: this.draft.draft_id,
        instruction: text,
      })
      const resp = JSON.parse(raw) as ActionResp
      if (!resp.ok) {
        this.mode = 'normal'
        this.hasBox = false
        this.draft = null
        this.errorTitle = resp.error_code === 'stale_version'
          ? '版本已过期（稳定版未替换）'
          : resp.error_code === 'auth_required'
            ? '缺少 Codex 授权（未发送）'
            : '提交修复失败（稳定版未替换）'
        this.errorDetail = resp.error ?? '请重新圈选后再试'
        return
      }
      this.instructionText = ''
      this.draft = null
      this.mode = 'working'
      this.running = true
      this.errorTitle = ''
      this.errorDetail = ''
      this.noticeBanner = '已将局部证据与当前版本交给设备侧真实 Codex，正在分析、修改与测试…'
      if (resp.task) {
        this.task = resp.task
        if (resp.task.active_handoff) {
          this.lastSeenHandoffTurn = resp.task.active_handoff.turn_id
          this.lastSeenHandoffStatus = resp.task.active_handoff.trial_status
        }
      }
    } catch {
      this.mode = 'normal'
      this.errorTitle = '提交失败'
      this.errorDetail = '无法连接设备侧代理服务'
    }
  }

  private stopWorking(): void {
    if (!this.task) return
    try {
      this.callAgent({ op: 'stop_turn', task_id: this.task.task_id })
    } catch {
      // ignore
    }
    this.pollStatus()
  }

  private keepCandidate(): void {
    const expected = this.current?.candidate ?? ''
    try {
      const raw = this.callAgent({
        op: 'keep_candidate',
        expected_candidate: expected,
      })
      const resp = JSON.parse(raw) as ActionResp
      if (!resp.ok) {
        this.errorTitle = '保留候选版本失败'
        this.errorDetail = resp.error ?? '请刷新后重试'
        return
      }
      this.showDiff = false
      this.errorTitle = ''
      this.errorDetail = ''
      this.noticeBanner = `已保留为稳定版 ${resp.kept_release ?? expected}，计时与编辑已保持`
      this.pollStatus()
    } catch {
      this.errorTitle = '保留失败'
      this.errorDetail = '无法连接设备侧代理服务'
    }
  }

  private rollbackCandidate(): void {
    const expected = this.current?.candidate ?? ''
    try {
      const raw = this.callAgent({
        op: 'rollback_candidate',
        expected_candidate: expected,
      })
      const resp = JSON.parse(raw) as ActionResp
      if (!resp.ok) {
        this.errorTitle = '撤回候选版本失败'
        this.errorDetail = resp.error ?? '请刷新后重试'
        return
      }
      this.showDiff = false
      this.errorTitle = ''
      this.errorDetail = ''
      this.noticeBanner = `已撤回至稳定版 ${resp.stable_release ?? ''}，原有编辑与计时状态未丢`
      this.pollStatus()
    } catch {
      this.errorTitle = '撤回失败'
      this.errorDetail = '无法连接设备侧代理服务'
    }
  }

  private openAgentChat(): void {
    try {
      const ctx = this.getUIContext().getHostContext() as common.UIAbilityContext
      const params: Record<string, Object> = {}
      if (this.task) {
        params['taskId'] = this.task.task_id
        params['panel'] = 'evidence'
      }
      ctx.startAbility({
        bundleName: 'com.sunfmin.agent',
        abilityName: 'EntryAbility',
        parameters: params,
      }).catch(() => {})
    } catch {
      // ignore
    }
  }

  private isCandidateActive(): boolean {
    return (this.current?.active === 'candidate' && (this.current?.candidate?.length ?? 0) > 0)
  }

  private latestProgressText(): string {
    const msgs = this.task?.messages ?? []
    if (msgs.length === 0) return '等待设备侧 Codex 输出进展…'
    const last = msgs[msgs.length - 1]
    return `${last.title}${last.text ? '：' + last.text.split('\n')[0] : ''}`
  }

  private activeDiffRows(): DiffRow[] {
    const raw = this.task?.active_handoff?.turn_diff || this.task?.evidence?.git_diff || ''
    if (!raw) return []
    const lines = raw.split('\n')
    const out: DiffRow[] = []
    for (let i = 0; i < lines.length && out.length < 60; i++) {
      const l = lines[i]
      if (l.startsWith('index ') || l.startsWith('--- ') || l.startsWith('+++ ')) continue
      let kind = 'ctx'
      if (l.startsWith('diff ')) kind = 'meta'
      else if (l.startsWith('@@')) kind = 'hunk'
      else if (l.startsWith('+')) kind = 'add'
      else if (l.startsWith('-')) kind = 'del'
      out.push({ idx: i, line: l, kind: kind })
    }
    return out
  }

  private shortRelease(rel: string): string {
    if (!rel) return '未构建'
    return rel.length > 16 ? rel.slice(0, 16) : rel
  }

  @Builder
  topStudioBar() {
    Row({ space: 8 }) {
      Text('应用预览')
        .fontSize(14)
        .fontWeight(FontWeight.Bold)
        .fontColor(this.pal().text)

      if (this.current && this.current.active_release) {
        Text((this.isCandidateActive() ? '试用 ' : '稳定 ') + this.shortRelease(this.current.active_release))
          .id('badge_release')
          .fontSize(11)
          .fontWeight(FontWeight.Medium)
          .fontColor(this.isCandidateActive() ? '#FFFFFF' : this.pal().ok)
          .backgroundColor(this.isCandidateActive() ? this.pal().accent : this.pal().okBg)
          .padding({ left: 8, right: 8, top: 3, bottom: 3 })
          .borderRadius(10)
          .maxLines(1)
      }

      Blank()

      if (this.handoffEnabled && this.mode === 'normal' && !this.running && !this.isCandidateActive()) {
        Button('圈选修复')
          .id('btn_select_fix')
          .height(34)
          .fontSize(12)
          .fontWeight(FontWeight.Medium)
          .fontColor('#FFFFFF')
          .backgroundColor(this.pal().accent)
          .borderRadius(17)
          .padding({ left: 12, right: 12 })
          .onClick(() => this.enterSelecting())
      } else if (this.mode === 'selecting') {
        Button('取消圈选')
          .id('btn_cancel_select')
          .height(34)
          .fontSize(12)
          .fontColor(this.pal().danger)
          .backgroundColor(this.pal().dangerBg)
          .borderRadius(17)
          .padding({ left: 12, right: 12 })
          .onClick(() => this.cancelSelectionDraft())
      }

      Button('对话')
        .id('btn_open_chat')
        .height(34)
        .fontSize(12)
        .fontColor(this.pal().text)
        .backgroundColor(this.pal().surfaceAlt)
        .borderRadius(17)
        .padding({ left: 10, right: 10 })
        .onClick(() => this.openAgentChat())

      Button(this.isDark() ? '浅色' : '深色')
        .id('btn_toggle_theme')
        .height(34)
        .fontSize(12)
        .fontColor(this.pal().text)
        .backgroundColor(this.pal().surfaceAlt)
        .borderRadius(17)
        .padding({ left: 10, right: 10 })
        .onClick(() => {
          this.forcedTheme = this.isDark() ? 'light' : 'dark'
        })
    }
    .width('100%')
    .height(48)
    .padding({ left: 12, right: 12 })
    .backgroundColor(this.pal().surface)
    .border({ width: { bottom: 1 }, color: this.pal().border })
  }

  @Builder
  selectionPreviewSheet() {
    if (this.mode === 'preview' && this.draft !== null) {
      Column({ space: 8 }) {
        Row({ space: 8 }) {
          Text('确认圈选证据与修改目标')
            .fontSize(14)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.pal().text)
            .layoutWeight(1)
          Text('本地预览 · 未发给模型')
            .id('badge_draft_local')
            .fontSize(11)
            .fontColor(this.pal().warn)
            .backgroundColor(this.pal().warnBg)
            .padding({ left: 8, right: 8, top: 3, bottom: 3 })
            .borderRadius(8)
        }
        .width('100%')

        Text(this.draft.evidence_summary_zh)
          .id('text_draft_summary')
          .fontSize(12)
          .fontWeight(FontWeight.Medium)
          .fontColor(this.pal().accent)
          .width('100%')

        Text(`项目 ${this.draft.project} · 目标任务 ${this.draft.target_task_id} · 选区 (${this.draft.control_rect.x},${this.draft.control_rect.y} ${this.draft.control_rect.w}×${this.draft.control_rect.h})`)
          .fontSize(11)
          .fontColor(this.pal().textMuted)
          .width('100%')

        if (this.draft.source_snippet.length > 0) {
          Scroll() {
            Text(this.draft.source_snippet.split('\n').slice(0, 8).join('\n'))
              .fontSize(11)
              .fontFamily('monospace')
              .fontColor(this.pal().text)
              .width('100%')
          }
          .width('100%')
          .constraintSize({ maxHeight: this.isLandscape() ? 78 : 96 })
          .padding(8)
          .backgroundColor(this.pal().codeBg)
          .borderRadius(8)
        }

        TextInput({
          text: this.instructionText,
          placeholder: '输入修改要求，例如：把这个按钮移到左边，计时别停',
        })
          .id('input_instruction')
          .width('100%')
          .height(42)
          .fontSize(13)
          .fontColor(this.pal().text)
          .placeholderColor(this.pal().textMuted)
          .backgroundColor(this.pal().surfaceAlt)
          .borderRadius(10)
          .onChange((v: string) => { this.instructionText = v })
          .onSubmit(() => this.submitSelectionFix())

        Row({ space: 10 }) {
          Button('取消')
            .id('btn_cancel_draft')
            .height(40)
            .layoutWeight(1)
            .fontSize(13)
            .fontColor(this.pal().text)
            .backgroundColor(this.pal().surfaceAlt)
            .borderRadius(10)
            .onClick(() => this.cancelSelectionDraft())

          Button('确认发送给 AI 修复')
            .id('btn_confirm_fix')
            .height(40)
            .layoutWeight(2)
            .fontSize(13)
            .fontWeight(FontWeight.Medium)
            .fontColor('#FFFFFF')
            .backgroundColor(this.pal().accent)
            .borderRadius(10)
            .onClick(() => this.submitSelectionFix())
        }
        .width('100%')
      }
      .width('100%')
      .padding(12)
      .backgroundColor(this.pal().surface)
      .border({ width: { top: 2 }, color: this.pal().accent })
    }
  }

  @Builder
  workingDock() {
    if (this.mode === 'working' || this.running) {
      Row({ space: 10 }) {
        Column({ space: 3 }) {
          Text(this.task?.active_handoff?.trial_status === 'building_candidate'
            ? '正在构建候选版本并原地切换…'
            : '真实 AI 正在设备工作区修改并测试…')
            .id('text_working_title')
            .fontSize(13)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.pal().accent)
          Text(this.latestProgressText())
            .fontSize(11)
            .fontColor(this.pal().textMuted)
            .maxLines(2)
        }
        .alignItems(HorizontalAlign.Start)
        .layoutWeight(1)

        Button('停止')
          .id('btn_stop_turn')
          .height(34)
          .fontSize(12)
          .fontColor(this.pal().danger)
          .backgroundColor(this.pal().dangerBg)
          .borderRadius(10)
          .onClick(() => this.stopWorking())
      }
      .width('100%')
      .padding(12)
      .backgroundColor(this.pal().accentBg)
      .border({ width: { top: 1 }, color: this.pal().accent })
    }
  }

  @Builder
  candidateTrialDock() {
    if (this.isCandidateActive() && !this.running) {
      Column({ space: 8 }) {
        Row({ space: 8 }) {
          Column({ space: 2 }) {
            Row({ space: 6 }) {
              Text(`原处试用候选版 ${this.shortRelease(this.current?.candidate ?? '')}`)
                .id('text_trial_title')
                .fontSize(13)
                .fontWeight(FontWeight.Bold)
                .fontColor(this.pal().text)
              if ((this.task?.active_handoff?.test_exit_code ?? -1) === 0 ||
                  (this.task?.evidence?.final_exit_code ?? -1) === 0) {
                Text('测试通过 exit 0')
                  .fontSize(11)
                  .fontColor(this.pal().ok)
                  .backgroundColor(this.pal().okBg)
                  .padding({ left: 6, right: 6, top: 2, bottom: 2 })
                  .borderRadius(6)
              }
            }
            Text(`稳定版仍保留为 ${this.shortRelease(this.current?.stable ?? '')} · 可直接操作上方应用验证计时与交互`)
              .fontSize(11)
              .fontColor(this.pal().textMuted)
              .maxLines(1)
          }
          .alignItems(HorizontalAlign.Start)
          .layoutWeight(1)

          Button(this.showDiff ? '收起差异' : '代码差异')
            .id('btn_toggle_diff')
            .height(34)
            .fontSize(12)
            .fontColor(this.pal().text)
            .backgroundColor(this.pal().surfaceAlt)
            .borderRadius(8)
            .onClick(() => { this.showDiff = !this.showDiff })
        }
        .width('100%')

        if (this.showDiff) {
          Scroll() {
            Column({ space: 2 }) {
              if (this.activeDiffRows().length === 0) {
                Text('(暂无工作区 diff)').fontSize(11).fontColor(this.pal().textMuted)
              } else {
                ForEach(this.activeDiffRows(), (row: DiffRow) => {
                  Text(row.line)
                    .fontSize(11)
                    .fontFamily('monospace')
                    .fontColor(row.kind === 'add' ? this.pal().ok
                      : row.kind === 'del' ? this.pal().danger
                      : row.kind === 'hunk' ? this.pal().accent
                      : this.pal().text)
                    .width('100%')
                }, (row: DiffRow) => `d-${row.idx}`)
              }
            }
            .width('100%')
          }
          .width('100%')
          .constraintSize({ maxHeight: 130 })
          .padding(8)
          .backgroundColor(this.pal().codeBg)
          .borderRadius(8)
        }

        Row({ space: 10 }) {
          Button('保留')
            .id('btn_keep_candidate')
            .height(40)
            .layoutWeight(1)
            .fontSize(13)
            .fontWeight(FontWeight.Bold)
            .fontColor('#FFFFFF')
            .backgroundColor(this.pal().ok)
            .borderRadius(10)
            .onClick(() => this.keepCandidate())

          Button('撤回')
            .id('btn_rollback_candidate')
            .height(40)
            .layoutWeight(1)
            .fontSize(13)
            .fontWeight(FontWeight.Bold)
            .fontColor('#FFFFFF')
            .backgroundColor(this.pal().danger)
            .borderRadius(10)
            .onClick(() => this.rollbackCandidate())
        }
        .width('100%')
      }
      .width('100%')
      .padding(12)
      .backgroundColor(this.pal().surface)
      .border({ width: { top: 2 }, color: this.pal().accent })
    }
  }

  @Builder
  errorOrNoticeStrip() {
    if (this.errorTitle.length > 0) {
      Column({ space: 6 }) {
        Row({ space: 8 }) {
          Text(this.errorTitle)
            .id('text_error_title')
            .fontSize(13)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.pal().danger)
            .layoutWeight(1)
          Button('关闭')
            .id('btn_dismiss_error')
            .height(28)
            .fontSize(11)
            .fontColor(this.pal().text)
            .backgroundColor(this.pal().surface)
            .borderRadius(8)
            .onClick(() => {
              this.errorTitle = ''
              this.errorDetail = ''
            })
        }
        .width('100%')

        Text(this.errorDetail)
          .id('text_error_detail')
          .fontSize(11)
          .fontColor(this.pal().text)
          .maxLines(4)
          .width('100%')
      }
      .width('100%')
      .padding(10)
      .backgroundColor(this.pal().dangerBg)
      .border({ width: { bottom: 1 }, color: this.pal().danger })
    } else if (this.noticeBanner.length > 0 && this.mode === 'normal' && !this.running) {
      Row({ space: 8 }) {
        Text(this.noticeBanner)
          .id('text_notice')
          .fontSize(12)
          .fontColor(this.pal().ok)
          .layoutWeight(1)
          .maxLines(2)
        Button('知道了')
          .height(26)
          .fontSize(11)
          .fontColor(this.pal().textMuted)
          .backgroundColor(this.pal().surface)
          .borderRadius(8)
          .onClick(() => { this.noticeBanner = '' })
      }
      .width('100%')
      .padding({ left: 12, right: 12, top: 6, bottom: 6 })
      .backgroundColor(this.pal().okBg)
      .border({ width: { bottom: 1 }, color: this.pal().ok })
    }
  }

  build() {
    Column() {
      this.topStudioBar()
      this.errorOrNoticeStrip()

      Stack({ alignContent: Alignment.TopStart }) {
        XComponent({ id: 'preview', type: XComponentType.SURFACE, controller: this.surface })
          .width('100%')
          .height('100%')
          .onLoad(() => {
            this.loaded = true
            this.start()
          })
          .onDestroy(() => {
            this.loaded = false
            this.stop()
          })
          .onAreaChange((_: Area, area: Area) => {
            this.surfaceWidthVp = Number(area.width)
            this.surfaceHeightVp = Number(area.height)
            this.columnsPx = Math.round(this.getUIContext().vp2px(this.surfaceWidthVp))
            this.rowsPx = Math.round(this.getUIContext().vp2px(this.surfaceHeightVp))
            preview.size(this.columnsPx, this.rowsPx)
          })
          .onTouch((e: TouchEvent) => {
            if (this.mode !== 'normal') return
            if (!e.changedTouches.length) return
            const p = e.changedTouches[0]
            preview.touch(
              Math.round(this.getUIContext().vp2px(p.x)),
              Math.round(this.getUIContext().vp2px(p.y)),
              e.type === TouchType.Up || e.type === TouchType.Cancel ? 0 : 1
            )
          })

        if (!this.connected) {
          Column() {
            Text('等待本地应用预览…')
              .fontColor(this.pal().textMuted)
              .fontSize(16)
          }
          .width('100%')
          .height('100%')
          .justifyContent(FlexAlign.Center)
          .hitTestBehavior(HitTestMode.None)
        }

        // Translucent selection gesture layer when user taps "圈选修复".
        if (this.mode === 'selecting') {
          Stack({ alignContent: Alignment.Top }) {
            Text('在应用界面上圈出或框选问题控件（松手后生成可取消预览）')
              .id('text_select_hint')
              .fontSize(12)
              .fontWeight(FontWeight.Medium)
              .fontColor('#FFFFFF')
              .backgroundColor('#CC1E3A8A')
              .padding({ left: 12, right: 12, top: 6, bottom: 6 })
              .borderRadius(14)
              .margin({ top: 10 })
              .hitTestBehavior(HitTestMode.None)
          }
          .id('selection_overlay')
          .width('100%')
          .height('100%')
          .backgroundColor('#142563EB')
          .onTouch((e: TouchEvent) => {
            if (!e.changedTouches.length) return
            const p = e.changedTouches[0]
            const x = Math.max(0, Math.min(this.surfaceWidthVp, p.x))
            const y = Math.max(0, Math.min(this.surfaceHeightVp, p.y))
            if (e.type === TouchType.Down) {
              this.dragActive = true
              this.dragMinX = x
              this.dragMaxX = x
              this.dragMinY = y
              this.dragMaxY = y
              this.selBoxX = x
              this.selBoxY = y
              this.selBoxW = 2
              this.selBoxH = 2
              this.hasBox = true
            } else if (e.type === TouchType.Move && this.dragActive) {
              this.dragMinX = Math.min(this.dragMinX, x)
              this.dragMaxX = Math.max(this.dragMaxX, x)
              this.dragMinY = Math.min(this.dragMinY, y)
              this.dragMaxY = Math.max(this.dragMaxY, y)
              this.selBoxX = this.dragMinX
              this.selBoxY = this.dragMinY
              this.selBoxW = Math.max(4, this.dragMaxX - this.dragMinX)
              this.selBoxH = Math.max(4, this.dragMaxY - this.dragMinY)
            } else if ((e.type === TouchType.Up || e.type === TouchType.Cancel) && this.dragActive) {
              this.dragActive = false
              this.dragMinX = Math.min(this.dragMinX, x)
              this.dragMaxX = Math.max(this.dragMaxX, x)
              this.dragMinY = Math.min(this.dragMinY, y)
              this.dragMaxY = Math.max(this.dragMaxY, y)
              this.selBoxX = this.dragMinX
              this.selBoxY = this.dragMinY
              this.selBoxW = Math.max(6, this.dragMaxX - this.dragMinX)
              this.selBoxH = Math.max(6, this.dragMaxY - this.dragMinY)
              if (e.type === TouchType.Up) {
                this.prepareSelectionFromBox()
              } else {
                this.hasBox = false
              }
            }
          })
        }

        // Highlighted selection rectangle kept visible during drawing & preview/working.
        if (this.hasBox && (this.mode === 'selecting' || this.mode === 'preview' || this.mode === 'working')) {
          Column() {
            Text(this.draft?.has_match && this.draft.matched_control
              ? this.draft.matched_control.id
              : '选区')
              .fontSize(10)
              .fontWeight(FontWeight.Bold)
              .fontColor('#FFFFFF')
              .backgroundColor('#2563EB')
              .padding({ left: 6, right: 6, top: 2, bottom: 2 })
              .borderRadius(4)
          }
          .alignItems(HorizontalAlign.Start)
          .width(Math.max(24, this.selBoxW))
          .height(Math.max(24, this.selBoxH))
          .position({ x: this.selBoxX, y: this.selBoxY })
          .backgroundColor('#262563EB')
          .border({ width: 2.5, color: '#2563EB', style: BorderStyle.Dashed })
          .borderRadius(8)
          .hitTestBehavior(HitTestMode.None)
        }

        // Overlay the cancellable preview sheet at the bottom of the Stack so the XComponent
        // never resizes while reviewing the selection and the highlight box stays pixel-locked.
        if (this.mode === 'preview' && this.draft !== null) {
          Column() {
            Blank()
            this.selectionPreviewSheet()
          }
          .width('100%')
          .height('100%')
          .hitTestBehavior(HitTestMode.Transparent)
        }
      }
      .width('100%')
      .layoutWeight(1)

      this.workingDock()
      this.candidateTrialDock()
    }
    .width('100%')
    .height('100%')
    .backgroundColor(this.pal().bg)
  }
}
