import { inputMethod } from '@kit.IMEKit'
import terminal from 'libterminal.so'

// RFB carries X keysyms. The shell owns the line and cursor, so do not
// mirror command history or offer surrounding terminal text to the IME.
class TerminalKeyboard {
  private controller: inputMethod.InputMethodController = inputMethod.getController()
  private attached: boolean = false
  private opening: boolean = false
  private wanted: boolean = false

  private send(sym: number, count: number = 1): void {
    if (!this.wanted || !terminal.connected()) return
    for (let i = 0; i < count; i++) terminal.key(sym, 0)
  }

  private insert(text: string): void {
    for (let i = 0; i < text.length; i++) {
      const cp = text.codePointAt(i) ?? 0
      if (cp > 0xffff) i++
      if (cp === 10 || cp === 13) this.send(0xff0d)
      else if (cp === 9) this.send(0xff09)
      else if (cp >= 32) this.send(cp <= 255 ? cp : 0x01000000 | cp)
    }
  }

  async show(): Promise<void> {
    this.wanted = true
    if (this.opening) return
    this.opening = true
    try {
      if (this.attached) {
        await this.controller.showTextInput()
      } else {
        const config: inputMethod.TextConfig = {
          inputAttribute: {
            textInputType: inputMethod.TextInputType.TEXT,
            enterKeyType: inputMethod.EnterKeyType.NEWLINE
          }
        }
        await this.controller.attach(true, config)
        this.attached = true
        if (!this.wanted) return
        this.controller.on('insertText', (text: string) => this.insert(text))
        this.controller.on('deleteLeft', (length: number) => this.send(0xff08, length))
        this.controller.on('deleteRight', (length: number) => this.send(0xffff, length))
        this.controller.on('sendFunctionKey', () => this.send(0xff0d))
        this.controller.on('moveCursor', (direction: inputMethod.Direction) => {
          switch (direction) {
            case inputMethod.Direction.CURSOR_LEFT: this.send(0xff51); break
            case inputMethod.Direction.CURSOR_UP: this.send(0xff52); break
            case inputMethod.Direction.CURSOR_RIGHT: this.send(0xff53); break
            case inputMethod.Direction.CURSOR_DOWN: this.send(0xff54); break
          }
        })
      }
    } catch {
      console.warn('Terminal keyboard unavailable')
      this.close()
    } finally {
      this.opening = false
      if (!this.wanted) this.close()
    }
  }

  close(): void {
    this.wanted = false
    if (!this.attached) return
    this.attached = false
    this.controller.off('insertText')
    this.controller.off('deleteLeft')
    this.controller.off('deleteRight')
    this.controller.off('sendFunctionKey')
    this.controller.off('moveCursor')
    this.controller.detach().catch(() => {})
  }
}

export default TerminalKeyboard
