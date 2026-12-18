import { abilityAccessCtrl, bundleManager, common, Permissions } from '@kit.AbilityKit'
import { audio } from '@kit.AudioKit'
import captureClient from 'libcaptureclient.so'

export interface VoiceStartOutcome {
  started: boolean
  permissionDenied: boolean
  error: string
}

export interface VoiceStopOutcome {
  ok: boolean
  wavPath: string
  bytesRecorded: number
  error: string
}

// Strict hold-to-speak OpenHarmony AudioCapturer wrapper:
// - Checks & requests ohos.permission.MICROPHONE (preserving dual authorization with Mac host switch).
// - Opens AudioCapturer ONLY while pressed; stops & releases immediately on release, cancel, or page hide.
// - Never runs in background or persists audio after transcription/cancel.
export class VoiceRecorder {
  private capturer: audio.AudioCapturer | null = null
  private recording: boolean = false
  private chunks: Uint8Array[] = []
  private totalBytes: number = 0
  private readonly maxBytes: number = 44100 * 2 * 2 * 18 // 18 seconds cap @ 44.1kHz stereo PCM16
  private readonly sampleRate: number = 44100
  private readonly channels: number = 2

  public isRecording(): boolean {
    return this.recording
  }

  public async ensureMicrophonePermission(context: common.UIAbilityContext): Promise<boolean> {
    try {
      const perm: Permissions = 'ohos.permission.MICROPHONE'
      const atManager = abilityAccessCtrl.createAtManager()
      const bundleFlags = bundleManager.BundleFlag.GET_BUNDLE_INFO_WITH_APPLICATION
      const bundleInfo = bundleManager.getBundleInfoForSelfSync(bundleFlags)
      const tokenId = bundleInfo.appInfo.accessTokenId
      const status = atManager.checkAccessTokenSync(tokenId, perm)
      if (status === abilityAccessCtrl.GrantStatus.PERMISSION_GRANTED) {
        return true
      }
      const req = await atManager.requestPermissionsFromUser(context, [perm])
      return req.authResults.length > 0 && req.authResults[0] === 0
    } catch {
      return false
    }
  }

  public async start(context: common.UIAbilityContext): Promise<VoiceStartOutcome> {
    if (this.recording) {
      return { started: true, permissionDenied: false, error: '' }
    }
    const granted = await this.ensureMicrophonePermission(context)
    if (!granted) {
      return {
        started: false,
        permissionDenied: true,
        error: '录音权限未授予或已撤销（保留双重授权），可直接输入中文文字替代'
      }
    }

    this.chunks = []
    this.totalBytes = 0
    try {
      const streamInfo: audio.AudioStreamInfo = {
        samplingRate: audio.AudioSamplingRate.SAMPLE_RATE_44100,
        channels: audio.AudioChannel.CHANNEL_2,
        sampleFormat: audio.AudioSampleFormat.SAMPLE_FORMAT_S16LE,
        encodingType: audio.AudioEncodingType.ENCODING_TYPE_RAW
      }
      const capturerInfo: audio.AudioCapturerInfo = {
        source: audio.SourceType.SOURCE_TYPE_MIC,
        capturerFlags: 0
      }
      const options: audio.AudioCapturerOptions = {
        streamInfo: streamInfo,
        capturerInfo: capturerInfo
      }
      const cap = await audio.createAudioCapturer(options)
      this.capturer = cap
      cap.on('readData', (buf: ArrayBuffer) => {
        if (!this.recording || this.totalBytes >= this.maxBytes) return
        const copy = new Uint8Array(buf.byteLength)
        copy.set(new Uint8Array(buf))
        this.chunks.push(copy)
        this.totalBytes += copy.byteLength
      })
      await cap.start()
      this.recording = true
      return { started: true, permissionDenied: false, error: '' }
    } catch {
      await this.releaseInternal()
      return {
        started: false,
        permissionDenied: false,
        error: '无法打开设备麦克风采集，请检查麦克风开关或直接输入文字'
      }
    }
  }

  public async stopAndWriteWav(outPath: string): Promise<VoiceStopOutcome> {
    const wasRecording = this.recording
    this.recording = false
    await this.releaseInternal()
    if (!wasRecording || this.totalBytes === 0) {
      this.chunks = []
      this.totalBytes = 0
      return { ok: false, wavPath: '', bytesRecorded: 0, error: '未采集到录音数据，请按住重试或直接输入文字' }
    }

    const merged = new Uint8Array(this.totalBytes)
    let offset = 0
    for (let i = 0; i < this.chunks.length; i++) {
      merged.set(this.chunks[i], offset)
      offset += this.chunks[i].byteLength
    }
    const recorded = this.totalBytes
    this.chunks = []
    this.totalBytes = 0

    const written = captureClient.writePcmWav(outPath, merged.buffer, this.sampleRate, this.channels)
    if (!written) {
      return { ok: false, wavPath: '', bytesRecorded: recorded, error: '写入临时录音失败，请直接输入文字' }
    }
    return { ok: true, wavPath: outPath, bytesRecorded: recorded, error: '' }
  }

  public async cancel(): Promise<void> {
    this.recording = false
    this.chunks = []
    this.totalBytes = 0
    await this.releaseInternal()
  }

  private async releaseInternal(): Promise<void> {
    const cap = this.capturer
    this.capturer = null
    if (!cap) return
    try {
      cap.off('readData')
    } catch {
      // ignore
    }
    try {
      await cap.stop()
    } catch {
      // ignore
    }
    try {
      await cap.release()
    } catch {
      // ignore
    }
  }
}
