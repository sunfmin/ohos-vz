import terminal from 'libterminal.so'
import { KeyboardAvoidMode } from '@kit.ArkUI'
import { KeyCode } from '@kit.InputKit'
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
  @State ctrlSticky: boolean = false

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

  private sendKey(sym: number, mods: number = 0): void {
    if (!terminal.connected()) return
    let m = mods
    if (this.ctrlSticky) {
      m = m | 1
      this.ctrlSticky = false
    }
    terminal.key(sym, m)
  }

  private mapHardwareKey(event: KeyEvent): boolean {
    if (event.type !== KeyType.Down || !terminal.connected()) return false
    const code = event.keyCode
    const ctrl = event.getModifierKeyState ? (event.getModifierKeyState(['Ctrl']) ? 1 : 0) : 0
    const shift = event.getModifierKeyState ? (event.getModifierKeyState(['Shift']) ? 2 : 0) : 0
    const alt = event.getModifierKeyState ? (event.getModifierKeyState(['Alt']) ? 4 : 0) : 0
    const mods = ctrl | shift | alt | (this.ctrlSticky ? 1 : 0)

    let sym = 0
    if (code === KeyCode.KEYCODE_ENTER || code === KeyCode.KEYCODE_NUMPAD_ENTER) sym = 0xff0d
    else if (code === KeyCode.KEYCODE_DEL) sym = 0xff08
    else if (code === KeyCode.KEYCODE_FORWARD_DEL) sym = 0xffff
    else if (code === KeyCode.KEYCODE_TAB) sym = 0xff09
    else if (code === KeyCode.KEYCODE_ESCAPE) sym = 0xff1b
    else if (code === KeyCode.KEYCODE_DPAD_LEFT) sym = 0xff51
    else if (code === KeyCode.KEYCODE_DPAD_UP) sym = 0xff52
    else if (code === KeyCode.KEYCODE_DPAD_RIGHT) sym = 0xff53
    else if (code === KeyCode.KEYCODE_DPAD_DOWN) sym = 0xff54
    else if (code === KeyCode.KEYCODE_MOVE_HOME) sym = 0xff50
    else if (code === KeyCode.KEYCODE_MOVE_END) sym = 0xff57
    else if (code === KeyCode.KEYCODE_PAGE_UP) sym = 0xff55
    else if (code === KeyCode.KEYCODE_PAGE_DOWN) sym = 0xff56
    else if (code === KeyCode.KEYCODE_SPACE) sym = 32
    else if (code >= KeyCode.KEYCODE_A && code <= KeyCode.KEYCODE_Z) {
      sym = (shift !== 0 ? 65 : 97) + (code - KeyCode.KEYCODE_A)
    } else if (code >= KeyCode.KEYCODE_0 && code <= KeyCode.KEYCODE_9) {
      const shifted = ')!@#$%^&*('
      const idx = code - KeyCode.KEYCODE_0
      sym = shift !== 0 ? shifted.charCodeAt(idx) : (48 + idx)
    } else if (code === KeyCode.KEYCODE_MINUS) sym = shift !== 0 ? 95 : 45
    else if (code === KeyCode.KEYCODE_EQUALS) sym = shift !== 0 ? 43 : 61
    else if (code === KeyCode.KEYCODE_LEFT_BRACKET) sym = shift !== 0 ? 123 : 91
    else if (code === KeyCode.KEYCODE_RIGHT_BRACKET) sym = shift !== 0 ? 125 : 93
    else if (code === KeyCode.KEYCODE_BACKSLASH) sym = shift !== 0 ? 124 : 92
    else if (code === KeyCode.KEYCODE_SEMICOLON) sym = shift !== 0 ? 58 : 59
    else if (code === KeyCode.KEYCODE_APOSTROPHE) sym = shift !== 0 ? 34 : 39
    else if (code === KeyCode.KEYCODE_COMMA) sym = shift !== 0 ? 60 : 44
    else if (code === KeyCode.KEYCODE_PERIOD) sym = shift !== 0 ? 62 : 46
    else if (code === KeyCode.KEYCODE_SLASH) sym = shift !== 0 ? 63 : 47
    else if (code === KeyCode.KEYCODE_GRAVE) sym = shift !== 0 ? 126 : 96

    if (sym === 0) return false
    this.ctrlSticky = false
    terminal.key(sym, mods)
    return true
  }

  onPageShow(): void {
    this.visible = true
    this.getUIContext().setKeyboardAvoidMode(KeyboardAvoidMode.RESIZE)
    this.start()
  }
  onPageHide(): void { this.visible = false; this.stop() }

  @Builder
  keyBtn(label: string, onTap: () => void, active: boolean = false) {
    Button(label)
      .fontSize(12)
      .height(28)
      .padding({ left: 8, right: 8 })
      .backgroundColor(active ? '#2563EB' : '#23293A')
      .fontColor('#E5ECF6')
      .borderRadius(6)
      .onClick(() => onTap())
  }

  build() {
    Column() {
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
      }
      .layoutWeight(1)
      .width('100%')

      // On-device terminal accessory bar: provides Esc/Tab/Ctrl/arrows/zoom/IME without Mac menu shortcuts.
      Row({ space: 6 }) {
        this.keyBtn('Esc', () => this.sendKey(0xff1b))
        this.keyBtn('Tab', () => this.sendKey(0xff09))
        this.keyBtn('Ctrl', () => { this.ctrlSticky = !this.ctrlSticky }, this.ctrlSticky)
        this.keyBtn('^C', () => terminal.key(99, 1))
        this.keyBtn('↑', () => this.sendKey(0xff52))
        this.keyBtn('↓', () => this.sendKey(0xff54))
        this.keyBtn('←', () => this.sendKey(0xff51))
        this.keyBtn('→', () => this.sendKey(0xff53))
        Blank()
        this.keyBtn('A-', () => terminal.key(45, 1))
        this.keyBtn('A+', () => terminal.key(61, 1))
        this.keyBtn('键盘', () => { if (this.visible) this.keyboard.show() })
      }
      .width('100%')
      .height(36)
      .padding({ left: 8, right: 8 })
      .backgroundColor('#111520')
      .border({ width: { top: 1 }, color: '#252D3F' })
    }
    .width('100%').height('100%').backgroundColor('#151923')
    .focusable(true)
    .onKeyEvent((event: KeyEvent) => {
      this.mapHardwareKey(event)
    })
  }
}
