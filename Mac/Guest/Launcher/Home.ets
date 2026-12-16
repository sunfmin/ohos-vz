import { common } from '@kit.AbilityKit'
import { fileIo as fs } from '@kit.CoreFileKit'
import { App, apps } from './Catalog'

interface InstalledTile {
  bundle: string
  title: string
  ability: string
  picture?: string
}

@Entry
@Component
struct Home {
  @State w: number = 360
  @State h: number = 600
  @State private tiles: App[] = apps
  @StorageLink('catalogRevision') @Watch('refresh') private revision: number = 0

  aboutToAppear(): void {
    this.refresh()
  }

  private refresh(): void {
    const context = this.getUIContext().getHostContext() as common.UIAbilityContext
    const folder = context.filesDir
    const added: App[] = []
    let files: string[]
    try {
      files = fs.listFileSync(folder).filter((name: string) => name.endsWith('.tile')).sort()
    } catch {
      return
    }
    for (const name of files) {
      try {
        const tile = JSON.parse(fs.readTextSync(folder + '/' + name)) as InstalledTile
        if (!tile.bundle || !tile.title || !tile.ability || name !== tile.bundle + '.tile' ||
          apps.some((app: App) => app.bundle === tile.bundle)) {
          continue
        }
        const image = tile.picture?.startsWith('data:image/png;base64,') ? tile.picture : ''
        added.push({ bundle: tile.bundle, ability: tile.ability, title: tile.title, icon: image,
          front: $r('app.media.desktop'), layered: false, initial: image ? '' : tile.title.substring(0, 1) })
      } catch {
        continue
      }
    }
    this.tiles = apps.slice(0, -4).concat(added, apps.slice(-4))
  }

  private open(app: App): void {
    const context = this.getUIContext().getHostContext() as common.UIAbilityContext
    context.startAbility({ bundleName: app.bundle, abilityName: app.ability }).catch(() => {
      this.getUIContext().getPromptAction().showToast({ message: '无法打开' + app.title })
    })
  }

  private columns(): number {
    return this.w >= 540 || this.h < 400 ? 5 : 4
  }

  private labelSpace(): number {
    return this.h < 400 ? 26 : 38
  }

  private iconSize(): number {
    const rows = Math.ceil((this.tiles.length - 4) / this.columns()) + 1
    return Math.max(36, Math.min(84, Math.floor(this.w / this.columns() * 0.59),
      Math.floor((this.h - 44) / rows) - this.labelSpace()))
  }

  @Builder
  tile(app: App) {
    Column({ space: this.h < 400 ? 3 : 7 }) {
      Stack() {
        if (app.initial) {
          Text(app.initial).fontColor('#234884').fontWeight(FontWeight.Bold).fontSize(this.iconSize() * 0.56)
        } else {
          Image(app.icon).width('100%').height('100%').objectFit(ImageFit.Cover)
        }
        if (app.layered) {
          Image(app.front).width('100%').height('100%').objectFit(ImageFit.Contain)
        }
      }
      .width(this.iconSize()).height(this.iconSize())
      .backgroundColor('#FAFBFF').borderRadius(this.iconSize() * 0.22).clip(true)
      .shadow({ radius: 9, color: '#29041938', offsetY: 3 })
      Text(app.title).fontSize(this.w < 500 ? 12 : 15).minFontSize(10).maxFontSize(this.w < 500 ? 12 : 15).fontColor(Color.White).fontWeight(FontWeight.Medium)
        .maxLines(1).textShadow({ radius: 4, color: '#CC00102A', offsetY: 1 })
    }
    .width('100%').height(this.iconSize() + this.labelSpace()).justifyContent(FlexAlign.Center)
    .accessibilityText(app.title)
    .onClick(() => this.open(app))
    .stateStyles({ pressed: { .opacity(0.68) } })
  }

  build() {
    Stack() {
      Image($r('app.media.desktop')).objectFit(ImageFit.Cover).width('100%').height('100%')
      Column() {
        Scroll() {
          GridRow({ columns: this.columns(), gutter: { x: 0, y: Math.min(56, Math.max(0, (this.h - 490) / 6)) } }) {
            ForEach(this.tiles.slice(0, -4), (app: App) => {
              GridCol() { this.tile(app) }
            }, (app: App) => app.ability + app.bundle + this.revision)
          }
          .width(Math.min(this.w - 12, 1050))
        }
        .layoutWeight(1).width('100%').align(Alignment.Center)
        .scrollBar(BarState.Auto)
        Row() {
          ForEach(apps.slice(-4), (app: App) => {
            Column() { this.tile(app) }.layoutWeight(1)
          }, (app: App) => app.ability + app.bundle)
        }
        .backgroundColor('#36082049').backgroundBlurStyle(BlurStyle.COMPONENT_THIN)
        .border({ width: 0.7, color: '#60FFFFFF' })
        .width(Math.min(580, this.w - 24)).borderRadius(32).padding(6)
      }
      .padding({ top: 10, bottom: Math.min(32, this.h * 0.03) })
      .width('100%').height('100%')
    }
    .width('100%').height('100%').backgroundColor('#293C78')
    .onAreaChange((_: Area, area: Area) => {
      this.w = Number(area.width)
      this.h = Number(area.height)
    })
  }
}
