import { fileIo as fs } from '@kit.CoreFileKit';
import { image } from '@kit.ImageKit';

@Entry
@Component
struct Home {
  @State frame: image.PixelMap | undefined = undefined
  @State text: string = ''
  private dir: string = ''
  private last: string = ''
  private timer: number = -1
  private pulse: number = 0

  private write(name: string, data: string): void {
    const fd = fs.openSync(this.dir + name, fs.OpenMode.WRITE_ONLY | fs.OpenMode.CREATE | fs.OpenMode.TRUNC)
    try {
      fs.writeSync(fd.fd, data)
    } finally {
      fs.closeSync(fd)
    }
  }

  private tick(): void {
    try {
      if (Date.now() - this.pulse > 900) {
        this.write('visible','1')
        this.pulse = Date.now()
      }
      const path = this.dir + 'frame.png'
      if (!fs.accessSync(path)) return
      const stamp = fs.statSync(path).ino.toString()
      if (this.last === stamp) return
      const file = fs.openSync(path, fs.OpenMode.READ_ONLY)
      try {
        const source = image.createImageSource(file.fd)
        this.frame = source.createPixelMapSync()
        this.last = stamp
        source.release()
      } finally {
        fs.closeSync(file)
      }
    } catch (_) {}
  }

  onPageShow(): void {
    this.dir = this.getUIContext().getHostContext()!.filesDir + '/'
    this.tick()
    this.timer = setInterval(() => { this.tick() }, 125)
  }

  onPageHide(): void {
    clearInterval(this.timer)
  }

  private command(msg: string): void {
    this.write('pending',msg)
    fs.renameSync(this.dir + 'pending',this.dir + 'key')
  }

  private submit(): void {
    this.command(this.text.length ? ':' + this.text : 'Return')
    this.text = ''
  }

  @Builder
  shortcut(label: string, code: string) {
    Button(label).layoutWeight(1).height(38).fontSize(14).borderRadius(10)
      .backgroundColor('#303742').onClick(() => {this.command(code)})
  }

  build() {
    Column({space: 10}) {
      Row() {
        Text('Ghostty').fontSize(18).fontWeight(FontWeight.Bold).fontColor('#FFFFFF')
        Blank()
        Text(this.frame ? 'OpenHarmony   /   arm64' : '正在连接…').fontColor('#92E4C5').fontSize(13)
      }.width('100%').height(38)
      Stack() {
        if (this.frame) {
          Image(this.frame).width('100%').height('100%').objectFit(ImageFit.Contain)
        } else {
          LoadingProgress().width(38).height(38).color('#92E4C5')
        }
      }.width('100%').layoutWeight(1).backgroundColor('#282C34').borderRadius(12).clip(true)
      Row({space: 6}) {
        this.shortcut('Esc','Escape')
        this.shortcut('Tab','Tab')
        this.shortcut('↑','Up')
        this.shortcut('↓','Down')
        this.shortcut('⌃C','ctrl+c')
        this.shortcut('⌫','BackSpace')
      }.width('100%')
      Row({space: 8}) {
        TextInput({text:this.text, placeholder:'输入命令'}).layoutWeight(1).height(48)
          .fontColor('#FFFFFF').backgroundColor('#252B35').borderRadius(12)
          .onChange((value: string) => { this.text = value })
          .onSubmit(() => { this.submit() })
        Button('发送').height(48).fontSize(16).borderRadius(12).backgroundColor('#92E4C5').fontColor('#142B24')
          .onClick(() => { this.submit() })
      }.width('100%')
    }.padding({top:32,bottom:24,left:12,right:12}).width('100%').height('100%').backgroundColor('#151923')
  }
}
