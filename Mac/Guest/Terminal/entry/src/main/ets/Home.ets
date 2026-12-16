import terminal from 'libterminal.so'
import { KeyboardAvoidMode } from '@kit.ArkUI'
import TerminalKeyboard from './TerminalKeyboard'

@Entry
@Component
struct Home {
  private surface: XComponentController = new XComponentController()
  private loaded: boolean = false
  private visible: boolean = false
  private timer: number = -1
  private columnsPx: number = 0
  private rowsPx: number = 0
  private keyboard: TerminalKeyboard = new TerminalKeyboard()
  @State connected: boolean = false

  private start(): void {
    if (!this.visible || !this.loaded || this.timer >= 0) return
    const files = this.getUIContext().getHostContext()!.filesDir
    terminal.open(this.surface.getXComponentSurfaceId(), files)
    terminal.size(this.columnsPx, this.rowsPx)
    this.timer = setInterval(() => { this.connected = terminal.connected() }, 350)
  }

  private stop(): void {
    this.keyboard.close()
    clearInterval(this.timer)
    this.timer = -1
    terminal.close()
    this.connected = false
  }

  onPageShow(): void {
    this.visible = true
    this.getUIContext().setKeyboardAvoidMode(KeyboardAvoidMode.RESIZE)
    this.start()
  }
  onPageHide(): void { this.visible = false; this.stop() }

  build() {
    Stack() {
      XComponent({ id: 'terminal', type: XComponentType.SURFACE, controller: this.surface })
        .width('100%').height('100%')
        .onLoad(() => { this.loaded = true; this.start() })
        .onDestroy(() => { this.loaded = false; this.stop() })
        .onAreaChange((_: Area, area: Area) => {
          this.columnsPx = Math.round(this.getUIContext().vp2px(Number(area.width)))
          this.rowsPx = Math.round(this.getUIContext().vp2px(Number(area.height)))
          terminal.size(this.columnsPx, this.rowsPx)
        })
        .onTouch((e: TouchEvent) => {
          if (!e.changedTouches.length) return
          const p = e.changedTouches[0]
          terminal.touch(this.getUIContext().vp2px(p.x), this.getUIContext().vp2px(p.y),
            e.type === TouchType.Up || e.type === TouchType.Cancel ? 0 : 1)
        })
        .parallelGesture(TapGesture({ distanceThreshold: 8 }).onAction(() => {
          if (this.visible) this.keyboard.show()
        }))
      if (!this.connected) {
        Text('正在连接 Ghostty…').fontColor('#C9D2DE').fontSize(16)
          .hitTestBehavior(HitTestMode.None)
      }
    }.width('100%').height('100%').backgroundColor('#151923')
  }
}
