export interface Palette {
  bg: string
  surface: string
  surfaceAlt: string
  border: string
  text: string
  textMuted: string
  accent: string
  accentBg: string
  accentText: string
  focusRing: string
  focusBg: string
  kbdBg: string
  kbdBorder: string
  kbdText: string
  ok: string
  okBg: string
  warn: string
  warnBg: string
  danger: string
  dangerBg: string
  userBubble: string
  userText: string
  codeBg: string
  diffAddBg: string
  diffDelBg: string
  diffHunkBg: string
}

export const MONO_FONT: string = 'monospace'

export const LIGHT_PALETTE: Palette = {
  bg: '#F3F5F9',
  surface: '#FFFFFF',
  surfaceAlt: '#EEF2F8',
  border: '#D6DFEC',
  text: '#131C2E',
  textMuted: '#53627C',
  accent: '#1C5ED6',
  accentBg: '#E6F0FF',
  accentText: '#1447A6',
  focusRing: '#1C5ED6',
  focusBg: '#F0F6FF',
  kbdBg: '#E8EEF8',
  kbdBorder: '#C3D0E5',
  kbdText: '#2A3A55',
  ok: '#127A43',
  okBg: '#E5F7EC',
  warn: '#9A5B00',
  warnBg: '#FFF4DF',
  danger: '#B42318',
  dangerBg: '#FEECEB',
  userBubble: '#1C5ED6',
  userText: '#FFFFFF',
  codeBg: '#F6F8FC',
  diffAddBg: '#E6F7EC',
  diffDelBg: '#FDECEC',
  diffHunkBg: '#EAF1FF',
}

export const DARK_PALETTE: Palette = {
  bg: '#0E131D',
  surface: '#161D2C',
  surfaceAlt: '#1E273A',
  border: '#2B3750',
  text: '#EDF2FA',
  textMuted: '#99A8C2',
  accent: '#4E8CFF',
  accentBg: '#192E54',
  accentText: '#9AC0FF',
  focusRing: '#69A0FF',
  focusBg: '#172540',
  kbdBg: '#232F46',
  kbdBorder: '#3C4D6E',
  kbdText: '#CFD9EC',
  ok: '#3DD68C',
  okBg: '#123325',
  warn: '#F5B841',
  warnBg: '#3A2B12',
  danger: '#FF6B6B',
  dangerBg: '#3D191B',
  userBubble: '#255EC9',
  userText: '#FFFFFF',
  codeBg: '#111827',
  diffAddBg: '#133124',
  diffDelBg: '#3A191D',
  diffHunkBg: '#192A47',
}
