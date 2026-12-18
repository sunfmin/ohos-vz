import { common } from '@kit.AbilityKit'
import { window } from '@kit.ArkUI'

@Entry
@Component
struct Home {
  @StorageLink('memoSystemDark') private systemDark: boolean = false
  @StorageLink('memoForcedTheme') private forcedTheme: string = ''
  @StorageLink('memoPrivacyMode') private privacyMode: boolean = false

  @State private counter: number = 3
  @State private activeNote: string = '修复导出按钮对齐'
  @State private w: number = 800
  @State private h: number = 600

  private isDark(): boolean {
    if (this.forcedTheme === 'dark') return true
    if (this.forcedTheme === 'light') return false
    return this.systemDark
  }

  private togglePrivacy(): void {
    const next = !this.privacyMode
    this.privacyMode = next
    const ctx = this.getUIContext().getHostContext() as common.UIAbilityContext
    window.getLastWindow(ctx).then((win: window.Window) => {
      win.setWindowPrivacyMode(next).catch(() => {})
    }).catch(() => {})
  }

  build() {
    Column({ space: 14 }) {
      Row({ space: 10 }) {
        Text('随手记 MemoBoard')
          .id('memo_title')
          .fontSize(18)
          .fontWeight(FontWeight.Bold)
          .fontColor(this.isDark() ? '#F8FAFC' : '#131E30')
        Text('v1.2.0')
          .fontSize(12)
          .fontColor(this.isDark() ? '#94A3B8' : '#5B6982')
        Blank()
        Button(this.privacyMode ? '隐私保护: 开' : '隐私保护: 关')
          .id('btn_privacy_mode')
          .fontSize(12)
          .height(32)
          .backgroundColor(this.privacyMode ? '#DC2626' : (this.isDark() ? '#273549' : '#E2E8F0'))
          .fontColor(this.privacyMode ? Color.White : (this.isDark() ? '#F8FAFC' : '#131E30'))
          .borderRadius(8)
          .onClick(() => this.togglePrivacy())
      }
      .width('100%')

      // Upper-left / upper target region for circle-selection tests.
      Column({ space: 10 }) {
        Text('当前待办卡片（可圈选目标区域）')
          .fontSize(12)
          .fontColor(this.isDark() ? '#94A3B8' : '#5B6982')
        Text(this.activeNote)
          .id('card_target_title')
          .fontSize(17)
          .fontWeight(FontWeight.Bold)
          .fontColor(this.isDark() ? '#F8FAFC' : '#131E30')
        Row({ space: 10 }) {
          Text('待办计数: ' + this.counter)
            .id('text_note_counter')
            .fontSize(14)
            .fontColor(this.isDark() ? '#60A5FA' : '#2563EB')
          Button('新增待办')
            .id('btn_add_note')
            .fontSize(13)
            .height(36)
            .backgroundColor('#2563EB')
            .fontColor(Color.White)
            .borderRadius(8)
            .onClick(() => {
              this.counter += 1
            })
        }
      }
      .id('card_target_item')
      .width(this.w > this.h ? '58%' : '100%')
      .padding(16)
      .backgroundColor(this.isDark() ? '#1E293B' : '#FFFFFF')
      .borderRadius(14)
      .border({ width: 1, color: this.isDark() ? '#3B4D66' : '#D5E0EE' })
      .alignItems(HorizontalAlign.Start)

      Blank()

      // Physically separated bottom-right private note to verify out-of-region private text is NEVER captured.
      Row() {
        Blank()
        Column({ space: 4 }) {
          Text('区域外私密备忘（不应被选区外发）')
            .fontSize(11)
            .fontWeight(FontWeight.Medium)
            .fontColor(this.isDark() ? '#FBBF24' : '#B45309')
          Text('PRIVATE_OUTSIDE_SECRET_847291')
            .id('text_outside_private')
            .fontSize(12)
            .fontColor(this.isDark() ? '#FDE68A' : '#92400E')
        }
        .id('private_outside_card')
        .padding(12)
        .backgroundColor(this.isDark() ? '#422B0D' : '#FEF3C7')
        .borderRadius(12)
        .alignItems(HorizontalAlign.Start)
      }
      .width('100%')
    }
    .width('100%')
    .height('100%')
    .padding(18)
    .alignItems(HorizontalAlign.Start)
    .backgroundColor(this.isDark() ? '#0F172A' : '#F4F7FB')
    .onAreaChange((_: Area, area: Area) => {
      this.w = Math.max(1, Number(area.width))
      this.h = Math.max(1, Number(area.height))
    })
  }
}
