export interface WorkshopState {
  counter: number;
  notes: string[];
  themePref: string;
}

export interface Palette {
  bg: string;
  card: string;
  cardAlt: string;
  text: string;
  muted: string;
  accent: string;
  accentText: string;
  border: string;
  trialBg: string;
  trialText: string;
  errorBg: string;
  errorText: string;
}

export const APP_HEADLINE: string = '原生工坊 · 本机构建';
export const APP_BADGE: string = 'v1.0.1 · 稳定版';
export const APP_SUBTITLE: string = '在 OpenHarmony ARM64 设备内完成源码构建、签名验证、安装与回退';
export const APP_BUNDLE: string = 'com.sunfmin.ohoslab';

export function defaultWorkshopState(): WorkshopState {
  return {
    counter: 0,
    notes: ['初始记录：设备本地 ArkUI 沙箱就绪'],
    themePref: 'auto'
  };
}

export function parseWorkshopState(raw: string): WorkshopState {
  try {
    const parsed = JSON.parse(raw) as Partial<WorkshopState>;
    const counter = typeof parsed.counter === 'number' && Number.isFinite(parsed.counter) && parsed.counter >= 0
      ? Math.floor(parsed.counter)
      : 0;
    const notes: string[] = [];
    if (Array.isArray(parsed.notes)) {
      for (let i = 0; i < parsed.notes.length && notes.length < 24; i++) {
        const item = parsed.notes[i];
        if (typeof item === 'string' && item.trim().length > 0) {
          notes.push(item.trim().slice(0, 120));
        }
      }
    }
    const themePref = parsed.themePref === 'dark' || parsed.themePref === 'light' ? parsed.themePref : 'auto';
    return {
      counter,
      notes: notes.length > 0 ? notes : defaultWorkshopState().notes,
      themePref
    };
  } catch {
    return defaultWorkshopState();
  }
}

export function serializeWorkshopState(state: WorkshopState): string {
  return JSON.stringify({
    counter: Math.max(0, Math.floor(state.counter)),
    notes: state.notes.slice(0, 24),
    themePref: state.themePref
  });
}

export function incrementCounter(state: WorkshopState): WorkshopState {
  return {
    counter: state.counter + 1,
    notes: state.notes.slice(),
    themePref: state.themePref
  };
}

export function appendWorkshopNote(state: WorkshopState, text: string): WorkshopState {
  const clean = text.trim().slice(0, 120);
  if (clean.length === 0) {
    return state;
  }
  const next = state.notes.slice();
  next.unshift(clean);
  if (next.length > 24) {
    next.length = 24;
  }
  return {
    counter: state.counter,
    notes: next,
    themePref: state.themePref
  };
}

export function resolvePalette(dark: boolean): Palette {
  if (dark) {
    return {
      bg: '#0E1626',
      card: '#172338',
      cardAlt: '#1E2D47',
      text: '#F2F6FF',
      muted: '#9FB3D1',
      accent: '#3B82F6',
      accentText: '#FFFFFF',
      border: '#2B3E5E',
      trialBg: '#1D3557',
      trialText: '#93C5FD',
      errorBg: '#451A1F',
      errorText: '#FCA5A5'
    };
  }
  return {
    bg: '#F4F7FB',
    card: '#FFFFFF',
    cardAlt: '#EBF1FA',
    text: '#10203A',
    muted: '#526582',
    accent: '#1D5FD6',
    accentText: '#FFFFFF',
    border: '#D5E0F0',
    trialBg: '#DBEAFE',
    trialText: '#1E40AF',
    errorBg: '#FEE2E2',
    errorText: '#991B1B'
  };
}

export function isLandscapeLayout(width: number, height: number): boolean {
  return width >= 540 && width > height;
}
