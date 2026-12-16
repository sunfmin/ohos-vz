import preview from 'libpreview.so'

@Entry
@Component
struct Home {
  private surface: XComponentController = new XComponentController()
  private loaded: boolean = false
  private visible: boolean = false
  private timer: number = -1
  private columnsPx: number = 0
  private rowsPx: number = 0
  @State connected: boolean = false

  private start(): void {
    if (!this.visible || !this.loaded || this.timer >= 0) return
    const files = this.getUIContext().getHostContext()!.filesDir
    preview.open(this.surface.getXComponentSurfaceId(), files)
    preview.size(this.columnsPx, this.rowsPx)
    this.timer = setInterval(() => { this.connected = preview.connected() }, 250)
  }

  private stop(): void {
    clearInterval(this.timer)
    this.timer = -1
    preview.close()
    this.connected = false
  }

  onPageShow(): void {
    this.visible = true
    this.start()
  }

  onPageHide(): void {
    this.visible = false
    this.stop()
  }

  build() {
    Stack() {
      XComponent({ id: 'preview', type: XComponentType.SURFACE, controller: this.surface })
        .width('100%').height('100%')
        .onLoad(() => { this.loaded = true; this.start() })
        .onDestroy(() => { this.loaded = false; this.stop() })
        .onAreaChange((_: Area, area: Area) => {
          this.columnsPx = Math.round(this.getUIContext().vp2px(Number(area.width)))
          this.rowsPx = Math.round(this.getUIContext().vp2px(Number(area.height)))
          preview.size(this.columnsPx, this.rowsPx)
        })
        .onTouch((e: TouchEvent) => {
          if (!e.changedTouches.length) return
          const p = e.changedTouches[0]
          preview.touch(
            Math.round(this.getUIContext().vp2px(p.x)),
            Math.round(this.getUIContext().vp2px(p.y)),
            e.type === TouchType.Up || e.type === TouchType.Cancel ? 0 : 1
          )
        })
      if (!this.connected) {
        Text('等待本地应用预览…').fontColor('#5B6982').fontSize(16)
          .hitTestBehavior(HitTestMode.None)
      }
    }.width('100%').height('100%').backgroundColor('#F4F7FB')
  }
}
