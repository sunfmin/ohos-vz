import captureClient from 'libcaptureclient.so'
import { common } from '@kit.AbilityKit'
import { KeyboardAvoidMode } from '@kit.ArkUI'
import { fileIo as fs } from '@kit.CoreFileKit'
import { image } from '@kit.ImageKit'
import {
  AuthDto,
  CapturePalette,
  CaptureReq,
  CaptureSessionDto,
  CaptureSessionResp,
  DARK_CAPTURE_PAL,
  LIGHT_CAPTURE_PAL,
  ProjectBindingDto,
  RecentActionDto,
  RegionNodeDto,
  TaskDto,
  VoiceResp,
} from './Models'
import { VoiceRecorder } from './VoiceRecorder'

@Entry
@Component
struct Home {
  private filesDir: string = ''
  private pollTimer: number = -1
  private recorder: VoiceRecorder = new VoiceRecorder()
  private dragActive: boolean = false
  private dragMinX: number = 0
  private dragMinY: number = 0
  private dragMaxX: number = 0
  private dragMaxY: number = 0
  private dragModality: string = 'touch'
  private submitIdempotencyKey: string = ''

  @StorageLink('captureSystemDark') private systemDark: boolean = false
  @StorageLink('captureForcedTheme') private forcedTheme: string = ''
  @StorageLink('captureRequestedSessionId') private requestedSessionId: string = ''
  @StorageLink('captureRequestedSource') private requestedSource: string = ''
  @StorageLink('captureWantRevision') @Watch('onWantRevision') private wantRevision: number = 0

  @State private pageW: number = 800
  @State private pageH: number = 600
  @State private canvasW: number = 800
  @State private canvasH: number = 600
  @State private daemonOnline: boolean = false
  @State private systemEntryEnabled: boolean = true
  @State private voiceEnabled: boolean = true
  @State private speechReady: boolean = false
  @State private auth: AuthDto | null = null
  @State private session: CaptureSessionDto | null = null
  @State private task: TaskDto | null = null
  @State private running: boolean = false

  @State private hasBox: boolean = false
  @State private selBoxX: number = 0
  @State private selBoxY: number = 0
  @State private selBoxW: number = 0
  @State private selBoxH: number = 0
  @State private activeModality: string = 'touch'

  @State private selectedMode: string = '' // project | ask_only
  @State private selectedProject: string = ''
  @State private includeRecentActions: boolean = false
  @State private instructionText: string = ''

  @State private voiceRecording: boolean = false
  @State private voiceTranscribing: boolean = false
  @State private voiceBanner: string = ''
  @State private voiceError: string = ''
  @State private noticeBanner: string = ''
  @State private errorBanner: string = ''
  @State private cropPreviewTick: number = 0

  private isDark(): boolean {
    if (this.forcedTheme === 'dark') return true
    if (this.forcedTheme === 'light') return false
    return this.systemDark
  }

  private pal(): CapturePalette {
    return this.isDark() ? DARK_CAPTURE_PAL : LIGHT_CAPTURE_PAL
  }

  private isLandscape(): boolean {
    return this.pageW > this.pageH && this.pageW >= 620
  }

  private ensureFilesDir(): string {
    if (!this.filesDir) {
      this.filesDir = this.getUIContext().getHostContext()!.filesDir
    }
    return this.filesDir
  }

  private toAppPath(hostOrSandboxPath: string): string {
    const hostPrefix = '/data/app/el2/100/base/com.sunfmin.capture/haps/entry/files'
    if (hostOrSandboxPath.startsWith(hostPrefix)) {
      return this.ensureFilesDir() + hostOrSandboxPath.substring(hostPrefix.length)
    }
    return hostOrSandboxPath
  }

  private callAgent(req: CaptureReq): string {
    const sock = this.ensureFilesDir() + '/agent.sock'
    return captureClient.request(sock, JSON.stringify(req))
  }

  private onWantRevision(): void {
    this.hasBox = false
    this.errorBanner = ''
    this.noticeBanner = ''
    this.voiceError = ''
    this.voiceBanner = ''
    this.loadSession(this.requestedSessionId)
  }

  onPageShow(): void {
    this.getUIContext().setKeyboardAvoidMode(KeyboardAvoidMode.RESIZE)
    this.loadSession(this.requestedSessionId)
    if (this.pollTimer < 0) {
      this.pollTimer = setInterval(() => {
        if (this.session && this.session.state === 'submitted' && this.running) {
          this.loadSession(this.session.session_id)
        }
      }, 700)
    }
  }

  onPageHide(): void {
    // Hard invariant: never keep microphone open when page hides!
    if (this.voiceRecording || this.recorder.isRecording()) {
      this.voiceRecording = false
      this.recorder.cancel().catch(() => {})
    }
    if (this.pollTimer >= 0) {
      clearInterval(this.pollTimer)
      this.pollTimer = -1
    }
  }

  private loadSession(sid: string): void {
    try {
      const req: CaptureReq = { op: 'get_system_capture_session' }
      if (sid && sid.length > 0) req.session_id = sid
      const raw = this.callAgent(req)
      const resp = JSON.parse(raw) as CaptureSessionResp
      if (!resp.ok) {
        this.daemonOnline = false
        this.errorBanner = resp.error || '无法连接设备代理服务'
        return
      }
      this.daemonOnline = true
      this.systemEntryEnabled = resp.system_entry_enabled !== false
      this.voiceEnabled = resp.voice_enabled !== false
      this.speechReady = resp.speech_ready === true
      this.auth = resp.auth ?? null
      this.running = resp.running === true
      this.task = resp.task ?? null

      if (resp.session) {
        const prevId = this.session?.session_id ?? ''
        const prevState = this.session?.state ?? ''
        this.session = resp.session
        if (resp.session.session_id !== prevId || resp.session.state !== prevState) {
          this.activeModality = resp.session.input_modality || this.requestedSource || 'touch'
          if (resp.session.state === 'ready') {
            this.selectedMode = resp.session.selected_mode || ''
            this.selectedProject = resp.session.selected_project || ''
            this.includeRecentActions = false
            this.submitIdempotencyKey = 'syscap-' + resp.session.session_id + '-' + Date.now()
            if (resp.session.instruction && !this.instructionText) {
              this.instructionText = resp.session.instruction
            }
          } else if (resp.session.state === 'selecting') {
            this.hasBox = false
            this.instructionText = ''
            this.selectedMode = ''
            this.selectedProject = ''
            this.includeRecentActions = false
          }
        }
      } else {
        this.session = null
      }
    } catch {
      this.daemonOnline = false
    }
  }

  private toggleTheme(): void {
    const next = this.isDark() ? 'light' : 'dark'
    this.forcedTheme = next
    AppStorage.setOrCreate('captureForcedTheme', next)
  }

  private modalityLabel(m: string): string {
    if (m === 'pen') return '手写笔'
    if (m === 'shortcut') return '设备快捷键'
    if (m === 'launcher') return '系统入口'
    return '触控'
  }

  private async cropSnapshotAndPrepare(): Promise<void> {
    if (!this.session) return
    const sid = this.session.session_id
    const ui = this.getUIContext()
    const vpW = Math.max(1, Math.round(ui.vp2px(this.canvasW)))
    const vpH = Math.max(1, Math.round(ui.vp2px(this.canvasH)))
    const xPx = Math.max(0, Math.round(ui.vp2px(this.selBoxX)))
    const yPx = Math.max(0, Math.round(ui.vp2px(this.selBoxY)))
    const wPx = Math.max(4, Math.round(ui.vp2px(this.selBoxW)))
    const hPx = Math.max(4, Math.round(ui.vp2px(this.selBoxH)))

    let screenW = this.session.source.display_w > 0 ? this.session.source.display_w : vpW
    let screenH = this.session.source.display_h > 0 ? this.session.source.display_h : vpH
    let croppedPath = ''
    let cropW = 0
    let cropH = 0

    // Crop ONLY the explicitly selected sub-region locally via OpenHarmony ImageKit.
    const snap = this.session.snapshot_path ? this.toAppPath(this.session.snapshot_path) : ''
    if (snap && snap.length > 0) {
      try {
        const src = image.createImageSource(snap)
        const info = await src.getImageInfo()
        if (info.size.width > 0 && info.size.height > 0) {
          screenW = info.size.width
          screenH = info.size.height
        }
        const sx = screenW / vpW
        const sy = screenH / vpH
        const cx = Math.max(0, Math.min(screenW - 1, Math.round(xPx * sx)))
        const cy = Math.max(0, Math.min(screenH - 1, Math.round(yPx * sy)))
        const cw = Math.max(12, Math.min(screenW - cx, Math.round(wPx * sx)))
        const ch = Math.max(12, Math.min(screenH - cy, Math.round(hPx * sy)))

        const pm = await src.createPixelMap({ editable: true })
        await pm.crop({ x: cx, y: cy, size: { width: cw, height: ch } })

        const dir = this.ensureFilesDir() + '/capture-tmp'
        try {
          fs.mkdirSync(dir)
        } catch {
          // already exists
        }
        const outPath = dir + '/' + sid + '-crop.png'
        const file = fs.openSync(outPath, fs.OpenMode.CREATE | fs.OpenMode.READ_WRITE | fs.OpenMode.TRUNC)
        const packer = image.createImagePacker()
        try {
          await packer.packToFile(pm, file.fd, { format: 'image/png', quality: 95 })
          croppedPath = outPath
          cropW = cw
          cropH = ch
        } finally {
          packer.release().catch(() => {})
          fs.closeSync(file.fd)
          pm.release().catch(() => {})
          src.release().catch(() => {})
        }
      } catch {
        // Fallback to metadata-verified bounds if snapshot image could not be decoded.
      }
    }

    try {
      const raw = this.callAgent({
        op: 'prepare_system_capture_crop',
        session_id: sid,
        x: xPx,
        y: yPx,
        w: wPx,
        h: hPx,
        viewport_w: vpW,
        viewport_h: vpH,
        screen_w: screenW,
        screen_h: screenH,
        input_modality: this.dragModality,
        cropped_image_path: croppedPath,
        crop_width: cropW,
        crop_height: cropH
      })
      const resp = JSON.parse(raw) as CaptureSessionResp
      if (!resp.ok || !resp.session) {
        this.errorBanner = resp.error || '选区无效，请重新圈选局部区域'
        this.hasBox = false
        return
      }
      this.errorBanner = ''
      this.session = resp.session
      this.selectedMode = resp.session.selected_mode || ''
      this.selectedProject = resp.session.selected_project || ''
      this.includeRecentActions = false
      this.submitIdempotencyKey = 'syscap-' + resp.session.session_id + '-' + Date.now()
      this.cropPreviewTick += 1
    } catch {
      this.errorBanner = '生成局部选区证据失败，请重试'
    }
  }

  private async beginHoldVoice(): Promise<void> {
    if (!this.voiceEnabled) {
      this.voiceError = '语音录音授权已关闭，请直接输入中文文字替代'
      return
    }
    this.voiceError = ''
    this.voiceBanner = '正在请求录音并开始收音…'
    const ctx = this.getUIContext().getHostContext() as common.UIAbilityContext
    const out = await this.recorder.start(ctx)
    if (!out.started) {
      this.voiceRecording = false
      this.voiceBanner = ''
      this.voiceError = out.error
      if (out.permissionDenied) {
        // Record permission refusal cleanly in daemon response path (fallback to text).
        try {
          this.callAgent({
            op: 'transcribe_voice',
            session_id: this.session?.session_id ?? '',
            permission_granted: false
          })
        } catch {
          // ignore
        }
      }
      return
    }
    this.voiceRecording = true
    this.voiceBanner = '正在录音…请说中文，松开即停止并转写（或点击取消录音）'
  }

  private async finishHoldVoice(): Promise<void> {
    if (!this.voiceRecording && !this.recorder.isRecording()) return
    this.voiceRecording = false
    const wavPath = this.ensureFilesDir() + '/voice-' + Date.now() + '.wav'
    const stopped = await this.recorder.stopAndWriteWav(wavPath)
    if (!stopped.ok) {
      this.voiceBanner = ''
      this.voiceError = stopped.error
      captureClient.unlinkFile(wavPath)
      return
    }
    this.voiceTranscribing = true
    this.voiceBanner = '已停止录音，正在本地转写中文…'
    try {
      const raw = this.callAgent({
        op: 'transcribe_voice',
        session_id: this.session?.session_id ?? '',
        wav_path: stopped.wavPath,
        permission_granted: true
      })
      const resp = JSON.parse(raw) as VoiceResp
      this.voiceTranscribing = false
      if (!resp.ok) {
        this.voiceBanner = ''
        this.voiceError = resp.error || '语音识别失败，请直接输入中文文字'
        return
      }
      const text = (resp.transcript || '').trim()
      if (text.length > 0) {
        this.instructionText = this.instructionText.trim().length > 0
          ? (this.instructionText.trim() + ' ' + text)
          : text
        this.voiceError = ''
        this.voiceBanner = '中文转写完成（可在下方自由编辑，确认后才会发送）'
      } else {
        this.voiceBanner = ''
        this.voiceError = '未识别到有效语音，请重试或直接输入文字'
      }
    } catch {
      this.voiceTranscribing = false
      this.voiceBanner = ''
      this.voiceError = '本地语音识别调用失败，请直接输入中文文字'
      captureClient.unlinkFile(wavPath)
    }
  }

  private async cancelVoiceNow(): Promise<void> {
    this.voiceRecording = false
    this.voiceTranscribing = false
    await this.recorder.cancel()
    try {
      this.callAgent({ op: 'cancel_voice', session_id: this.session?.session_id ?? '' })
    } catch {
      // ignore
    }
    this.voiceBanner = '已立即停止录音并清除临时音频，未外发'
    this.voiceError = ''
  }

  private canSubmit(): boolean {
    if (!this.session || this.session.state !== 'ready') return false
    if (this.instructionText.trim().length === 0) return false
    if (this.selectedMode === 'ask_only') return true
    if (this.selectedMode === 'project' && this.selectedProject.length > 0) return true
    return false
  }

  private submitConfirmedHandoff(): void {
    if (!this.session) return
    if (this.instructionText.trim().length === 0) {
      this.errorBanner = '请先按住说中文或输入文字说明问题'
      return
    }
    if (!this.canSubmit()) {
      this.errorBanner = '存在跨项目歧义或未选收件目标，请先明确选择项目或「只提问」'
      return
    }
    this.errorBanner = ''
    const confirmedActs: string[] = []
    if (this.includeRecentActions && this.session.available_recent_actions) {
      for (let i = 0; i < this.session.available_recent_actions.length; i++) {
        confirmedActs.push(this.session.available_recent_actions[i].description)
      }
    }
    try {
      const raw = this.callAgent({
        op: 'submit_system_capture',
        session_id: this.session.session_id,
        instruction: this.instructionText.trim(),
        mode: this.selectedMode,
        target_project: this.selectedProject,
        include_recent_actions: this.includeRecentActions,
        confirmed_recent_actions: confirmedActs,
        idempotency_key: this.submitIdempotencyKey
      })
      const resp = JSON.parse(raw) as CaptureSessionResp
      if (!resp.ok) {
        this.errorBanner = resp.error || '交接发送失败，可重试或取消'
        return
      }
      if (resp.session) this.session = resp.session
      if (resp.task) this.task = resp.task
      this.running = resp.running === true
      this.noticeBanner = this.selectedMode === 'ask_only'
        ? '已按「只提问」模式提交裁剪证据，未修改任何项目源码'
        : ('已交接给项目「' + this.selectedProject + '」，正在设备隔离工作区处理')
    } catch {
      this.errorBanner = '发送请求失败，请检查代理服务后重试'
    }
  }

  private async cancelAndReturn(): Promise<void> {
    await this.recorder.cancel()
    this.voiceRecording = false
    const bundle = this.session?.source.bundle_name ?? ''
    const ability = this.session?.source.ability_name ?? 'EntryAbility'
    try {
      this.callAgent({
        op: 'cancel_system_capture',
        session_id: this.session?.session_id ?? ''
      })
    } catch {
      // ignore
    }
    this.returnToOrigin(bundle, ability)
  }

  private returnToOrigin(bundleOverride?: string, abilityOverride?: string): void {
    const bundle = bundleOverride || this.session?.source.bundle_name || ''
    const ability = abilityOverride || this.session?.source.ability_name || 'EntryAbility'
    if (bundle && bundle !== 'com.sunfmin.capture') {
      const ctx = this.getUIContext().getHostContext() as common.UIAbilityContext
      ctx.startAbility({ bundleName: bundle, abilityName: ability }).catch(() => {
        try {
          this.callAgent({
            op: 'return_to_source_app',
            session_id: this.session?.session_id ?? '',
            bundle_name: bundle,
            ability_name: ability
          })
        } catch {
          // ignore
        }
      })
      return
    }
    try {
      this.callAgent({
        op: 'return_to_source_app',
        session_id: this.session?.session_id ?? ''
      })
    } catch {
      // ignore
    }
  }

  private openAgentChat(): void {
    const ctx = this.getUIContext().getHostContext() as common.UIAbilityContext
    const tid = this.session?.submitted_task_id || this.task?.task_id || ''
    ctx.startAbility({
      bundleName: 'com.sunfmin.agent',
      abilityName: 'EntryAbility',
      parameters: { taskId: tid }
    }).catch(() => {})
  }

  @Builder
  topPillBar() {
    Row({ space: 8 }) {
      Text('系统圈选')
        .fontSize(13)
        .fontWeight(FontWeight.Bold)
        .fontColor(Color.White)
        .padding({ left: 10, right: 10, top: 5, bottom: 5 })
        .backgroundColor(this.pal().accent)
        .borderRadius(12)

      Text(this.session ? ((this.session.source.app_name || this.session.source.bundle_name || '当前界面') +
        (this.session.source.app_version ? (' · ' + this.session.source.app_version) : '')) : '等待触发')
        .id('text_source_app')
        .fontSize(12)
        .fontWeight(FontWeight.Medium)
        .fontColor(this.pal().text)
        .maxLines(1)
        .textOverflow({ overflow: TextOverflow.Ellipsis })
        .layoutWeight(1)

      Text(this.modalityLabel(this.activeModality))
        .id('badge_modality')
        .fontSize(11)
        .fontColor(this.pal().accent)
        .padding({ left: 8, right: 8, top: 4, bottom: 4 })
        .backgroundColor(this.pal().accentBg)
        .borderRadius(10)

      Button(this.isDark() ? '浅色' : '深色')
        .id('btn_capture_theme')
        .fontSize(12)
        .height(30)
        .backgroundColor(this.pal().surfaceAlt)
        .fontColor(this.pal().text)
        .borderRadius(8)
        .onClick(() => this.toggleTheme())

      Button('取消并返回')
        .id('btn_top_cancel')
        .fontSize(12)
        .height(30)
        .backgroundColor(this.pal().dangerBg)
        .fontColor(this.pal().danger)
        .borderRadius(8)
        .onClick(() => {
          this.cancelAndReturn()
        })
    }
    .width('100%')
    .padding({ left: 12, right: 12, top: 8, bottom: 8 })
    .backgroundColor(this.pal().surface)
    .border({ width: { bottom: 1 }, color: this.pal().border })
  }

  @Builder
  selectingView() {
    Stack({ alignContent: Alignment.TopStart }) {
      if (this.session && this.session.snapshot_path && !this.session.full_snapshot_deleted) {
        Image('file://' + this.toAppPath(this.session.snapshot_path))
          .width('100%')
          .height('100%')
          .objectFit(ImageFit.Fill)
      } else {
        Column() {
          Text('请在下方拖动触控或手写笔圈选局部区域')
            .fontSize(14)
            .fontColor(this.pal().textMuted)
        }
        .width('100%')
        .height('100%')
        .justifyContent(FlexAlign.Center)
        .backgroundColor(this.pal().bg)
      }

      // Translucent dim veil so the user clearly sees selection mode is active.
      Column()
        .width('100%')
        .height('100%')
        .backgroundColor('#440B1220')

      if (this.hasBox && this.selBoxW > 2 && this.selBoxH > 2) {
        Column() {
          Text(Math.round(this.selBoxW) + '×' + Math.round(this.selBoxH) + ' · ' + this.modalityLabel(this.dragModality))
            .fontSize(11)
            .fontWeight(FontWeight.Bold)
            .fontColor(Color.White)
            .padding({ left: 6, right: 6, top: 2, bottom: 2 })
            .backgroundColor(this.pal().accent)
            .borderRadius(6)
        }
        .id('selection_box_live')
        .position({ x: this.selBoxX, y: this.selBoxY })
        .width(this.selBoxW)
        .height(this.selBoxH)
        .border({ width: 3, color: '#38BDF8' })
        .backgroundColor('#2238BDF8')
        .borderRadius(6)
        .alignItems(HorizontalAlign.Start)
      }

      Column({ space: 6 }) {
        Text('触控或手写笔拖动圈选局部区域（不会默认上传全屏）')
          .id('text_select_hint')
          .fontSize(13)
          .fontWeight(FontWeight.Medium)
          .fontColor(Color.White)
          .padding({ left: 12, right: 12, top: 6, bottom: 6 })
          .backgroundColor('#CC0F172A')
          .borderRadius(12)
        if (this.errorBanner.length > 0) {
          Text(this.errorBanner)
            .id('text_select_error')
            .fontSize(12)
            .fontColor(Color.White)
            .padding({ left: 12, right: 12, top: 6, bottom: 6 })
            .backgroundColor('#DDDC2626')
            .borderRadius(10)
        }
      }
      .position({ x: 16, y: 60 })
    }
    .id('capture_canvas')
    .width('100%')
    .layoutWeight(1)
    .onAreaChange((_: Area, area: Area) => {
      this.canvasW = Math.max(1, Number(area.width))
      this.canvasH = Math.max(1, Number(area.height))
    })
    .onTouch((ev: TouchEvent) => {
      if (!ev.touches || ev.touches.length === 0) return
      const t = ev.touches[0]
      const px = Math.max(0, Math.min(this.canvasW, t.x))
      const py = Math.max(0, Math.min(this.canvasH, t.y))
      const isPen = (ev.sourceTool === SourceTool.Pen)
      if (ev.type === TouchType.Down) {
        this.dragActive = true
        this.dragModality = isPen ? 'pen' : 'touch'
        this.activeModality = this.dragModality
        this.dragMinX = px
        this.dragMaxX = px
        this.dragMinY = py
        this.dragMaxY = py
        this.selBoxX = px
        this.selBoxY = py
        this.selBoxW = 2
        this.selBoxH = 2
        this.hasBox = true
        this.errorBanner = ''
      } else if (ev.type === TouchType.Move && this.dragActive) {
        if (px < this.dragMinX) this.dragMinX = px
        if (px > this.dragMaxX) this.dragMaxX = px
        if (py < this.dragMinY) this.dragMinY = py
        if (py > this.dragMaxY) this.dragMaxY = py
        this.selBoxX = this.dragMinX
        this.selBoxY = this.dragMinY
        this.selBoxW = Math.max(4, this.dragMaxX - this.dragMinX)
        this.selBoxH = Math.max(4, this.dragMaxY - this.dragMinY)
      } else if (ev.type === TouchType.Up && this.dragActive) {
        this.dragActive = false
        if (px < this.dragMinX) this.dragMinX = px
        if (px > this.dragMaxX) this.dragMaxX = px
        if (py < this.dragMinY) this.dragMinY = py
        if (py > this.dragMaxY) this.dragMaxY = py
        this.selBoxX = this.dragMinX
        this.selBoxY = this.dragMinY
        this.selBoxW = Math.max(4, this.dragMaxX - this.dragMinX)
        this.selBoxH = Math.max(4, this.dragMaxY - this.dragMinY)
        this.cropSnapshotAndPrepare()
      } else if (ev.type === TouchType.Cancel) {
        this.dragActive = false
        this.hasBox = false
      }
    })
  }

  @Builder
  evidenceCard() {
    Column({ space: 10 }) {
      Row({ space: 8 }) {
        Text('裁剪证据预览')
          .fontSize(14)
          .fontWeight(FontWeight.Bold)
          .fontColor(this.pal().text)
        Blank()
        Text('仅选区 · 无全屏')
          .fontSize(11)
          .fontWeight(FontWeight.Medium)
          .fontColor(this.pal().ok)
          .padding({ left: 8, right: 8, top: 3, bottom: 3 })
          .backgroundColor(this.pal().okBg)
          .borderRadius(8)
      }
      .width('100%')

      if (this.session && this.session.cropped_image_path) {
        Image('file://' + this.toAppPath(this.session.cropped_image_path) + '?v=' + this.cropPreviewTick)
          .id('img_cropped_preview')
          .width('100%')
          .height(this.isLandscape() ? 150 : 130)
          .objectFit(ImageFit.Contain)
          .backgroundColor(this.pal().codeBg)
          .borderRadius(10)
          .border({ width: 1, color: this.pal().border })
      }

      if (this.session) {
        Text(this.session.evidence_summary_zh)
          .id('text_evidence_summary')
          .fontSize(12)
          .fontColor(this.pal().text)
          .width('100%')

        Text('应用: ' + (this.session.source.app_name || this.session.source.bundle_name) +
          ' (' + this.session.source.bundle_name + ')' +
          (this.session.source.app_version ? (' · 版本 ' + this.session.source.app_version) : ''))
          .fontSize(11)
          .fontColor(this.pal().textMuted)
          .width('100%')

        if (this.session.terminal_history_excluded) {
          Text('隐私保护：终端窗口已自动排除终端历史、滚动缓冲与输入法上下文')
            .id('badge_terminal_excluded')
            .fontSize(11)
            .fontColor(this.pal().warn)
            .padding(8)
            .width('100%')
            .backgroundColor(this.pal().warnBg)
            .borderRadius(8)
        }

        if (this.session.region_nodes && this.session.region_nodes.length > 0) {
          Column({ space: 4 }) {
            Text('选区内可见文字（已排除区域外文字）:')
              .fontSize(11)
              .fontWeight(FontWeight.Medium)
              .fontColor(this.pal().textMuted)
            ForEach(this.session.region_nodes.slice(0, 4), (n: RegionNodeDto) => {
              Text('• ' + n.text + (n.id ? (' [#' + n.id + ']') : ''))
                .fontSize(11)
                .fontColor(this.pal().text)
                .maxLines(1)
                .textOverflow({ overflow: TextOverflow.Ellipsis })
            }, (n: RegionNodeDto) => n.id + n.text + n.bounds.x)
          }
          .id('region_nodes_box')
          .width('100%')
          .padding(8)
          .backgroundColor(this.pal().codeBg)
          .borderRadius(8)
          .alignItems(HorizontalAlign.Start)
        }

        if (this.session.available_recent_actions && this.session.available_recent_actions.length > 0) {
          Column({ space: 6 }) {
            Row({ space: 8 }) {
              Checkbox({ name: 'recent_actions' })
                .id('chk_recent_actions')
                .select(this.includeRecentActions)
                .onChange((v: boolean) => {
                  this.includeRecentActions = v
                })
              Text('附带经确认的最近操作 (' + this.session.available_recent_actions.length + ' 项)')
                .fontSize(12)
                .fontWeight(FontWeight.Medium)
                .fontColor(this.pal().text)
                .layoutWeight(1)
            }
            .width('100%')

            ForEach(this.session.available_recent_actions.slice(-3), (a: RecentActionDto) => {
              Text('  - ' + a.description)
                .fontSize(11)
                .fontColor(this.pal().textMuted)
                .maxLines(1)
                .textOverflow({ overflow: TextOverflow.Ellipsis })
            }, (a: RecentActionDto) => a.id)
          }
          .width('100%')
          .padding(8)
          .backgroundColor(this.pal().surfaceAlt)
          .borderRadius(8)
          .alignItems(HorizontalAlign.Start)
        }
      }
    }
    .id('evidence_card')
    .width('100%')
    .padding(12)
    .backgroundColor(this.pal().surface)
    .borderRadius(14)
    .border({ width: 1, color: this.pal().border })
  }

  @Builder
  routingCard() {
    Column({ space: 8 }) {
      Row({ space: 8 }) {
        Text('收件项目与交接方式')
          .fontSize(14)
          .fontWeight(FontWeight.Bold)
          .fontColor(this.pal().text)
        Blank()
        if (this.session) {
          Text(this.session.routing.status === 'matched' ? '已自动匹配'
            : this.session.routing.status === 'ambiguous' ? '存在歧义·请确认' : '未匹配源码')
            .id('badge_routing_status')
            .fontSize(11)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.session.routing.status === 'matched' ? this.pal().ok
              : this.session.routing.status === 'ambiguous' ? this.pal().warn : this.pal().accent)
            .padding({ left: 8, right: 8, top: 3, bottom: 3 })
            .backgroundColor(this.session.routing.status === 'matched' ? this.pal().okBg
              : this.session.routing.status === 'ambiguous' ? this.pal().warnBg : this.pal().accentBg)
            .borderRadius(8)
        }
      }
      .width('100%')

      if (this.session) {
        Text(this.session.routing.summary_zh)
          .id('text_routing_summary')
          .fontSize(12)
          .fontColor(this.session.routing.status === 'ambiguous' ? this.pal().warn : this.pal().textMuted)
          .width('100%')

        // Candidate projects (or all available projects when unmapped)
        Flex({ wrap: FlexWrap.Wrap }) {
          ForEach(
            this.session.routing.candidates.length > 0
              ? this.session.routing.candidates
              : this.session.routing.all_projects,
            (p: ProjectBindingDto) => {
              Button(p.project + ' (' + p.branch + ')')
                .id('btn_pick_project_' + p.project)
                .fontSize(12)
                .height(34)
                .margin({ right: 8, bottom: 8 })
                .backgroundColor(this.selectedMode === 'project' && this.selectedProject === p.project
                  ? this.pal().accent : this.pal().surfaceAlt)
                .fontColor(this.selectedMode === 'project' && this.selectedProject === p.project
                  ? Color.White : this.pal().text)
                .borderRadius(10)
                .onClick(() => {
                  this.selectedMode = 'project'
                  this.selectedProject = p.project
                  this.errorBanner = ''
                })
            },
            (p: ProjectBindingDto) => p.project + p.project_identity
          )

          Button('只提问（不绑定源码）')
            .id('btn_pick_ask_only')
            .fontSize(12)
            .height(34)
            .margin({ right: 8, bottom: 8 })
            .backgroundColor(this.selectedMode === 'ask_only' ? this.pal().ok : this.pal().surfaceAlt)
            .fontColor(this.selectedMode === 'ask_only' ? Color.White : this.pal().text)
            .borderRadius(10)
            .onClick(() => {
              this.selectedMode = 'ask_only'
              this.selectedProject = ''
              this.errorBanner = ''
            })
        }
        .width('100%')
      }
    }
    .id('project_router_card')
    .width('100%')
    .padding(12)
    .backgroundColor(this.pal().surface)
    .borderRadius(14)
    .border({ width: 1, color: this.pal().border })
  }

  @Builder
  voiceAndTextCard() {
    Column({ space: 8 }) {
      Row({ space: 8 }) {
        Text('按住说中文 / 编辑问题描述')
          .fontSize(14)
          .fontWeight(FontWeight.Bold)
          .fontColor(this.pal().text)
        Blank()
        Text(this.voiceEnabled ? (this.speechReady ? '本地中文转写就绪' : '语音可用·支持文字') : '语音已关闭·纯文字')
          .fontSize(11)
          .fontColor(this.pal().textMuted)
      }
      .width('100%')

      Row({ space: 8 }) {
        Button(this.voiceRecording ? '正在录音…松开停止转写'
          : this.voiceTranscribing ? '正在本地转写中文…' : '按住说中文')
          .id('btn_hold_voice')
          .fontSize(13)
          .fontWeight(FontWeight.Bold)
          .height(42)
          .layoutWeight(1)
          .backgroundColor(this.voiceRecording ? this.pal().danger : this.pal().accent)
          .fontColor(Color.White)
          .borderRadius(10)
          .onTouch((ev: TouchEvent) => {
            if (ev.type === TouchType.Down) {
              this.beginHoldVoice()
            } else if (ev.type === TouchType.Up) {
              this.finishHoldVoice()
            } else if (ev.type === TouchType.Cancel) {
              this.cancelVoiceNow()
            }
          })

        if (this.voiceRecording || this.voiceTranscribing) {
          Button('取消录音')
            .id('btn_cancel_voice')
            .fontSize(12)
            .height(42)
            .backgroundColor(this.pal().dangerBg)
            .fontColor(this.pal().danger)
            .borderRadius(10)
            .onClick(() => {
              this.cancelVoiceNow()
            })
        }
      }
      .width('100%')

      if (this.voiceBanner.length > 0) {
        Text(this.voiceBanner)
          .id('text_voice_status')
          .fontSize(11)
          .fontColor(this.pal().ok)
          .width('100%')
      }

      if (this.voiceError.length > 0) {
        Text(this.voiceError)
          .id('text_voice_error')
          .fontSize(11)
          .fontColor(this.pal().warn)
          .padding(8)
          .width('100%')
          .backgroundColor(this.pal().warnBg)
          .borderRadius(8)
      }

      TextArea({
        placeholder: '可按住上方说中文，或直接在此输入/编辑问题描述（确认前不会发送）…',
        text: this.instructionText
      })
        .id('input_instruction')
        .width('100%')
        .height(this.isLandscape() ? 86 : 96)
        .fontSize(13)
        .fontColor(this.pal().text)
        .placeholderColor(this.pal().textMuted)
        .backgroundColor(this.pal().codeBg)
        .borderRadius(10)
        .onChange((v: string) => {
          this.instructionText = v
        })

      if (this.errorBanner.length > 0) {
        Text(this.errorBanner)
          .id('text_submit_error')
          .fontSize(12)
          .fontColor(this.pal().danger)
          .padding(8)
          .width('100%')
          .backgroundColor(this.pal().dangerBg)
          .borderRadius(8)
      }

      Row({ space: 8 }) {
        Button('取消并返回')
          .id('btn_cancel_return')
          .fontSize(13)
          .height(40)
          .backgroundColor(this.pal().surfaceAlt)
          .fontColor(this.pal().text)
          .borderRadius(10)
          .onClick(() => {
            this.cancelAndReturn()
          })

        Button('确认发送')
          .id('btn_confirm_send')
          .fontSize(13)
          .fontWeight(FontWeight.Bold)
          .height(40)
          .layoutWeight(1)
          .backgroundColor(this.canSubmit() ? this.pal().accent : this.pal().border)
          .fontColor(Color.White)
          .borderRadius(10)
          .onClick(() => {
            this.submitConfirmedHandoff()
          })
      }
      .width('100%')
    }
    .id('voice_input_card')
    .width('100%')
    .padding(12)
    .backgroundColor(this.pal().surface)
    .borderRadius(14)
    .border({ width: 1, color: this.pal().border })
  }

  @Builder
  confirmView() {
    Scroll() {
      if (this.isLandscape()) {
        Row({ space: 12 }) {
          Column({ space: 10 }) {
            this.evidenceCard()
          }
          .layoutWeight(1)

          Column({ space: 10 }) {
            this.routingCard()
            this.voiceAndTextCard()
          }
          .layoutWeight(1)
        }
        .width('100%')
        .alignItems(VerticalAlign.Top)
        .padding(12)
      } else {
        Column({ space: 10 }) {
          this.evidenceCard()
          this.routingCard()
          this.voiceAndTextCard()
        }
        .width('100%')
        .padding(12)
      }
    }
    .width('100%')
    .layoutWeight(1)
    .backgroundColor(this.pal().bg)
  }

  @Builder
  blockedView() {
    Column({ space: 14 }) {
      Text('已阻止画面采集')
        .id('text_blocked_title')
        .fontSize(20)
        .fontWeight(FontWeight.Bold)
        .fontColor(this.pal().danger)

      Text(this.session?.privacy.reason_zh || this.errorBanner || '当前界面受隐私或权限保护，无法采集。')
        .id('text_blocked_reason')
        .fontSize(14)
        .fontColor(this.pal().text)
        .textAlign(TextAlign.Center)
        .width('100%')

      Text('安全保证：未截屏、未读取窗口内容、未调用模型、未绕过系统限制。')
        .fontSize(12)
        .fontColor(this.pal().textMuted)
        .padding(10)
        .backgroundColor(this.pal().surfaceAlt)
        .borderRadius(10)

      Button('返回原应用')
        .id('btn_blocked_return')
        .fontSize(14)
        .fontWeight(FontWeight.Bold)
        .height(42)
        .padding({ left: 24, right: 24 })
        .backgroundColor(this.pal().accent)
        .fontColor(Color.White)
        .borderRadius(12)
        .onClick(() => {
          this.returnToOrigin()
        })
    }
    .width('100%')
    .layoutWeight(1)
    .padding(24)
    .justifyContent(FlexAlign.Center)
    .backgroundColor(this.pal().bg)
  }

  @Builder
  submittedView() {
    Scroll() {
      Column({ space: 12 }) {
        Row({ space: 8 }) {
          Text(this.running ? '正在交接执行中…' : (this.task?.status === 'failed' || this.task?.status === 'disconnected'
            ? '交接执行遇到问题' : '已确认交接完成'))
            .id('text_submitted_title')
            .fontSize(18)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.task?.status === 'failed' || this.task?.status === 'disconnected'
              ? this.pal().danger : this.pal().ok)
          Blank()
          if (this.session) {
            Text(this.session.selected_mode === 'ask_only' ? '只提问' : ('项目: ' + this.session.selected_project))
              .fontSize(12)
              .fontColor(this.pal().accent)
              .padding({ left: 8, right: 8, top: 4, bottom: 4 })
              .backgroundColor(this.pal().accentBg)
              .borderRadius(8)
          }
        }
        .width('100%')

        if (this.noticeBanner.length > 0) {
          Text(this.noticeBanner)
            .fontSize(13)
            .fontColor(this.pal().text)
            .width('100%')
        }

        if (this.task) {
          Column({ space: 6 }) {
            Text('任务 ID: ' + this.task.task_id + ' · 状态: ' + this.task.status)
              .id('text_submitted_task')
              .fontSize(12)
              .fontColor(this.pal().textMuted)
            if (this.task.last_error) {
              Text(this.task.last_error)
                .fontSize(12)
                .fontColor(this.pal().danger)
            }
            if (this.task.messages && this.task.messages.length > 0) {
              Text(this.task.messages[this.task.messages.length - 1].title + ': ' +
                this.task.messages[this.task.messages.length - 1].text)
                .id('text_submitted_latest')
                .fontSize(13)
                .fontColor(this.pal().text)
                .maxLines(6)
            }
          }
          .width('100%')
          .padding(12)
          .backgroundColor(this.pal().surface)
          .borderRadius(12)
          .border({ width: 1, color: this.pal().border })
          .alignItems(HorizontalAlign.Start)
        }

        Row({ space: 10 }) {
          Button('返回原应用（回到原位置）')
            .id('btn_return_origin')
            .fontSize(13)
            .fontWeight(FontWeight.Bold)
            .height(42)
            .layoutWeight(1)
            .backgroundColor(this.pal().accent)
            .fontColor(Color.White)
            .borderRadius(10)
            .onClick(() => {
              this.returnToOrigin()
            })

          Button('在项目对话查看')
            .id('btn_open_chat')
            .fontSize(13)
            .height(42)
            .backgroundColor(this.pal().surfaceAlt)
            .fontColor(this.pal().text)
            .borderRadius(10)
            .onClick(() => {
              this.openAgentChat()
            })
        }
        .width('100%')
      }
      .width('100%')
      .padding(16)
    }
    .width('100%')
    .layoutWeight(1)
    .backgroundColor(this.pal().bg)
  }

  build() {
    Stack({ alignContent: Alignment.TopStart }) {
      if (!this.systemEntryEnabled || (this.session && this.session.state === 'blocked')) {
        Column() {
          this.topPillBar()
          this.blockedView()
        }
        .width('100%')
        .height('100%')
      } else if (this.session && this.session.state === 'ready') {
        Column() {
          this.topPillBar()
          this.confirmView()
        }
        .width('100%')
        .height('100%')
      } else if (this.session && this.session.state === 'submitted') {
        Column() {
          this.topPillBar()
          this.submittedView()
        }
        .width('100%')
        .height('100%')
      } else {
        // Full-bleed 1:1 canvas so touch/pen coordinates match the underlying app pixel-for-pixel.
        Column() {
          this.selectingView()
        }
        .width('100%')
        .height('100%')
        this.topPillBar()
      }
    }
    .width('100%')
    .height('100%')
    .backgroundColor(this.pal().bg)
    .onAreaChange((_: Area, area: Area) => {
      this.pageW = Math.max(1, Number(area.width))
      this.pageH = Math.max(1, Number(area.height))
    })
    .onKeyEvent((ev: KeyEvent) => {
      if (ev.type === KeyType.Down && ev.keyCode === 2070) { // Escape key cancels immediately
        this.cancelAndReturn()
      }
    })
  }
}
