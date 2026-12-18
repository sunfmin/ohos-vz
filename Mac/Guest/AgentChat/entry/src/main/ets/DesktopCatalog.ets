import { DiffLineItem, QuickAppEntry, ShortcutHintItem } from './Models'

export const QUICK_APPS: QuickAppEntry[] = [
  {
    id: 'launcher',
    title: '应用桌面（自适应 Home）',
    subtitle: '打开原有自适应图标桌面，查看全部系统与应用图标',
    bundle: 'com.sunfmin.desktop',
    ability: 'EntryAbility',
  },
  {
    id: 'ghostty',
    title: 'Ghostty 终端',
    subtitle: '设备端全功能终端与软键盘调试入口',
    bundle: 'com.sunfmin.ghostty',
    ability: 'EntryAbility',
  },
  {
    id: 'note',
    title: '备忘录',
    subtitle: '系统备忘录与搜索',
    bundle: 'com.ohos.note',
    ability: 'MainAbility',
  },
  {
    id: 'preview',
    title: '独立应用预览',
    subtitle: '打开独立实时预览与圈选修复窗口',
    bundle: 'com.sunfmin.preview',
    ability: 'EntryAbility',
  },
  {
    id: 'calculator',
    title: '计算器',
    subtitle: '系统计算器',
    bundle: 'com.ohos.calculator',
    ability: 'CalculatorAbility',
  },
  {
    id: 'files',
    title: '文件',
    subtitle: '系统文件管理器',
    bundle: 'com.ohos.filemanager',
    ability: 'MainAbility',
  },
  {
    id: 'settings',
    title: '设置',
    subtitle: '系统设置与网络、显示配置',
    bundle: 'com.ohos.settings',
    ability: 'com.ohos.settings.MainAbility',
  },
]

export const SHORTCUT_HINTS: ShortcutHintItem[] = [
  {
    keys: 'Ctrl + T',
    title: '展开 / 收起平铺工具',
    desc: '按需平铺当前任务的终端、编辑器、Diff 与运行预览（插键盘不自动跳走）',
    action: 'toggle_tiling',
  },
  {
    keys: 'Ctrl + 1',
    title: '平铺 / 聚焦 持久终端',
    desc: '展开并聚焦当前任务的持久终端进程（切换任务不串输入）',
    action: 'pane_terminal',
  },
  {
    keys: 'Ctrl + 2',
    title: '平铺 / 聚焦 文件编辑器',
    desc: '展开并聚焦当前任务工作区的真实文件编辑器',
    action: 'pane_editor',
  },
  {
    keys: 'Ctrl + 3',
    title: '平铺 / 聚焦 Git Diff',
    desc: '展开并查看当前任务实时 unified diff 与测试退出码',
    action: 'pane_diff',
  },
  {
    keys: 'Ctrl + 4',
    title: '平铺 / 聚焦 运行预览',
    desc: '展开并交互查看当前项目的设备端实时运行预览',
    action: 'pane_preview',
  },
  {
    keys: 'Ctrl + 0',
    title: '聚焦 AI 对话',
    desc: '将键盘焦点切回当前总管或任务对话输入框',
    action: 'focus_chat',
  },
  {
    keys: 'Ctrl + S',
    title: '保存当前编辑文件',
    desc: '原子写入当前任务工作区并即时刷新 Git Diff',
    action: 'save_editor',
  },
  {
    keys: 'Ctrl + R',
    title: '在当前任务终端跑测试',
    desc: '在当前任务持久终端内运行项目测试（如 zig build test）',
    action: 'run_tests',
  },
  {
    keys: 'Ctrl + K',
    title: '切换项目与任务工作区',
    desc: '打开任务切换器，保留原草稿、光标、终端进程与预览不串输入',
    action: 'open_switcher',
  },
  {
    keys: 'Ctrl + G',
    title: '应用入口与原桌面',
    desc: '打开应用抽屉、自适应 Home、Ghostty、备忘录或系统原桌面',
    action: 'open_apps',
  },
  {
    keys: 'Ctrl + /',
    title: '显示 / 隐藏快捷键速查',
    desc: '随时查看全部快捷键，可直接点击执行',
    action: 'toggle_shortcuts',
  },
  {
    keys: 'Esc',
    title: '关闭浮层 / 收起平铺',
    desc: '关闭当前弹窗或收起平铺回到纯 AI 对话',
    action: 'escape',
  },
]

export function mapKeyCodeToShortcutAction(keyCode: number, hasCtrl: boolean, hasAlt: boolean): string {
  if (keyCode === 2070) {
    return 'escape'
  }
  if (!hasCtrl && !hasAlt) return ''
  switch (keyCode) {
    case 2036: return 'toggle_tiling'    // T
    case 2000: return 'focus_chat'       // 0
    case 2001: return 'pane_terminal'    // 1
    case 2002: return 'pane_editor'      // 2
    case 2003: return 'pane_diff'        // 3
    case 2004: return 'pane_preview'     // 4
    case 2035: return 'save_editor'      // S
    case 2034: return 'run_tests'        // R
    case 2027: return 'open_switcher'    // K
    case 2023: return 'open_apps'        // G
    case 2064: return 'toggle_shortcuts' // /
    default: return ''
  }
}

export function parseUnifiedDiff(diff: string, maxLines: number): DiffLineItem[] {
  if (!diff) return []
  const raw = diff.split('\n')
  const out: DiffLineItem[] = []
  for (let i = 0; i < raw.length && i < maxLines; i++) {
    const line = raw[i]
    let kind = 'ctx'
    if (line.startsWith('+++') || line.startsWith('---') || line.startsWith('diff ')) kind = 'meta'
    else if (line.startsWith('@@')) kind = 'hunk'
    else if (line.startsWith('+')) kind = 'add'
    else if (line.startsWith('-')) kind = 'del'
    out.push({ index: i, text: line, kind: kind })
  }
  return out
}

export function paneDisplayName(pane: string): string {
  switch (pane) {
    case 'terminal': return '终端'
    case 'editor': return '编辑器'
    case 'diff': return 'Diff'
    case 'preview': return '运行预览'
    default: return '对话'
  }
}

export function paneShortcutHint(pane: string): string {
  switch (pane) {
    case 'terminal': return 'Ctrl+1'
    case 'editor': return 'Ctrl+2'
    case 'diff': return 'Ctrl+3'
    case 'preview': return 'Ctrl+4'
    default: return 'Ctrl+0'
  }
}
