import { common } from '@kit.AbilityKit';
import { fileIo as fs } from '@kit.CoreFileKit';
import {
  APP_BADGE,
  APP_BUNDLE,
  APP_HEADLINE,
  APP_SUBTITLE,
  Palette,
  WorkshopState,
  appendWorkshopNote,
  defaultWorkshopState,
  incrementCounter,
  isLandscapeLayout,
  parseWorkshopState,
  resolvePalette,
  serializeWorkshopState
} from '../model/WorkshopModel';

@Entry
@Component
struct Index {
  @State private w: number = 360;
  @State private h: number = 640;
  @State private model: WorkshopState = defaultWorkshopState();
  @State private statusNote: string = '数据持久化已就绪';
  @StorageLink('labSystemDark') private systemDark: boolean = false;
  @StorageLink('labForcedTheme') private forcedTheme: string = '';
  @StorageLink('labTrialBanner') private trialBanner: string = '';
  @StorageLink('labFailureBanner') private failureBanner: string = '';

  private stateFilePath(): string {
    const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
    return context.filesDir + '/workshop_state.json';
  }

  aboutToAppear(): void {
    this.loadState();
  }

  private loadState(): void {
    try {
      const path = this.stateFilePath();
      if (fs.accessSync(path)) {
        const raw = fs.readTextSync(path);
        this.model = parseWorkshopState(raw);
        this.statusNote = '已从应用私有目录恢复数据';
      } else {
        this.saveState(this.model);
      }
    } catch {
      this.statusNote = '使用默认本地状态';
    }
  }

  private saveState(next: WorkshopState): void {
    this.model = next;
    try {
      const path = this.stateFilePath();
      const tmp = path + '.tmp';
      const fd = fs.openSync(tmp, fs.OpenMode.CREATE | fs.OpenMode.TRUNC | fs.OpenMode.WRITE_ONLY);
      fs.writeSync(fd.fd, serializeWorkshopState(next));
      fs.closeSync(fd);
      fs.renameSync(tmp, path);
    } catch {
      this.statusNote = '本地状态写入失败';
    }
  }

  private effectiveDark(): boolean {
    if (this.forcedTheme === 'dark') {
      return true;
    }
    if (this.forcedTheme === 'light') {
      return false;
    }
    if (this.model.themePref === 'dark') {
      return true;
    }
    if (this.model.themePref === 'light') {
      return false;
    }
    return this.systemDark;
  }

  private palette(): Palette {
    return resolvePalette(this.effectiveDark());
  }

  private onIncrement(): void {
    const next = incrementCounter(this.model);
    this.saveState(next);
    this.statusNote = '计数已保存：' + next.counter;
  }

  private onAddNote(): void {
    const seq = this.model.notes.length + 1;
    const next = appendWorkshopNote(this.model, '记录 #' + seq + '（' + APP_BADGE + ' · 计数 ' + this.model.counter + '）');
    this.saveState(next);
    this.statusNote = '已保存第 ' + seq + ' 条记录';
  }

  private onToggleTheme(): void {
    const nextPref = this.effectiveDark() ? 'light' : 'dark';
    this.forcedTheme = '';
    this.saveState({
      counter: this.model.counter,
      notes: this.model.notes.slice(),
      themePref: nextPref
    });
    this.statusNote = nextPref === 'dark' ? '已切换深色外观' : '已切换浅色外观';
  }

  @Builder
  headerSection() {
    Column({ space: 6 }) {
      Row({ space: 10 }) {
        Column({ space: 4 }) {
          Text(APP_HEADLINE)
            .id('lab_title')
            .fontSize(22)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.palette().text)
          Text(APP_SUBTITLE)
            .id('lab_subtitle')
            .fontSize(13)
            .fontColor(this.palette().muted)
            .maxLines(2)
        }
        .alignItems(HorizontalAlign.Start)
        .layoutWeight(1)

        Text(APP_BADGE)
          .id('lab_badge')
          .fontSize(12)
          .fontWeight(FontWeight.Medium)
          .fontColor(this.palette().accentText)
          .backgroundColor(this.palette().accent)
          .padding({ left: 10, right: 10, top: 6, bottom: 6 })
          .borderRadius(14)
      }
      .width('100%')
      .alignItems(VerticalAlign.Center)

      Text(APP_BUNDLE + ' · ' + this.statusNote)
        .id('lab_status')
        .fontSize(12)
        .fontColor(this.palette().muted)
        .width('100%')
    }
    .width('100%')
    .padding(14)
    .backgroundColor(this.palette().card)
    .borderRadius(16)
    .border({ width: 1, color: this.palette().border })
  }

  @Builder
  bannerSection() {
    if (this.failureBanner.length > 0) {
      Row({ space: 8 }) {
        Text('拦截保护 · ' + this.failureBanner)
          .id('lab_failure_banner')
          .fontSize(13)
          .fontWeight(FontWeight.Medium)
          .fontColor(this.palette().errorText)
          .layoutWeight(1)
      }
      .width('100%')
      .padding(12)
      .backgroundColor(this.palette().errorBg)
      .borderRadius(12)
    }
    if (this.trialBanner.length > 0) {
      Row({ space: 8 }) {
        Text('候选试用 · ' + this.trialBanner)
          .id('lab_trial_banner')
          .fontSize(13)
          .fontWeight(FontWeight.Medium)
          .fontColor(this.palette().trialText)
          .layoutWeight(1)
      }
      .width('100%')
      .padding(12)
      .backgroundColor(this.palette().trialBg)
      .borderRadius(12)
    }
  }

  @Builder
  controlsCard() {
    Column({ space: 12 }) {
      Text('持久化验证计数器')
        .fontSize(14)
        .fontWeight(FontWeight.Medium)
        .fontColor(this.palette().muted)
        .width('100%')
      Text(String(this.model.counter))
        .id('counter_value')
        .fontSize(44)
        .fontWeight(FontWeight.Bold)
        .fontColor(this.palette().text)
      Row({ space: 10 }) {
        Button('+1 计数')
          .id('btn_increment')
          .backgroundColor(this.palette().accent)
          .fontColor(this.palette().accentText)
          .height(42)
          .layoutWeight(1)
          .onClick(() => this.onIncrement())
        Button('记一条笔记')
          .id('btn_add_note')
          .backgroundColor(this.palette().cardAlt)
          .fontColor(this.palette().text)
          .height(42)
          .layoutWeight(1)
          .onClick(() => this.onAddNote())
      }
      .width('100%')

      Button(this.effectiveDark() ? '切换浅色模式' : '切换深色模式')
        .id('btn_theme')
        .backgroundColor(this.palette().cardAlt)
        .fontColor(this.palette().text)
        .width('100%')
        .height(40)
        .onClick(() => this.onToggleTheme())
    }
    .width('100%')
    .padding(16)
    .backgroundColor(this.palette().card)
    .borderRadius(16)
    .border({ width: 1, color: this.palette().border })
  }

  @Builder
  notesCard() {
    Column({ space: 8 }) {
      Text('本地持久化记录（' + this.model.notes.length + ' 条）')
        .id('notes_heading')
        .fontSize(14)
        .fontWeight(FontWeight.Medium)
        .fontColor(this.palette().muted)
        .width('100%')
      ForEach(this.model.notes, (note: string, idx: number) => {
        Text(note)
          .id('note_item_' + idx)
          .fontSize(13)
          .fontColor(this.palette().text)
          .width('100%')
          .padding({ left: 10, right: 10, top: 8, bottom: 8 })
          .backgroundColor(this.palette().cardAlt)
          .borderRadius(10)
      }, (note: string, idx: number) => idx + ':' + note)
    }
    .width('100%')
    .padding(16)
    .backgroundColor(this.palette().card)
    .borderRadius(16)
    .border({ width: 1, color: this.palette().border })
  }

  build() {
    Column({ space: 12 }) {
      this.headerSection()
      this.bannerSection()
      if (isLandscapeLayout(this.w, this.h)) {
        Row({ space: 12 }) {
          Column() {
            this.controlsCard()
          }
          .layoutWeight(1)
          Scroll() {
            this.notesCard()
          }
          .align(Alignment.Top)
          .layoutWeight(1)
          .height('100%')
        }
        .width('100%')
        .layoutWeight(1)
        .alignItems(VerticalAlign.Top)
      } else {
        Scroll() {
          Column({ space: 12 }) {
            this.controlsCard()
            this.notesCard()
          }
          .width('100%')
        }
        .align(Alignment.Top)
        .width('100%')
        .layoutWeight(1)
      }
    }
    .width('100%')
    .height('100%')
    .padding(16)
    .backgroundColor(this.palette().bg)
    .onAreaChange((_: Area, area: Area) => {
      this.w = Number(area.width);
      this.h = Number(area.height);
    })
  }
}
