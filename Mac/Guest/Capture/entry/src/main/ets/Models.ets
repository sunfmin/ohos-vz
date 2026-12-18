export interface RectDto {
  x: number
  y: number
  w: number
  h: number
}

export interface WindowContextDto {
  bundle_name: string
  ability_name: string
  window_name: string
  window_id: string
  app_name: string
  app_version: string
  display_w: number
  display_h: number
  orientation: string
  is_privacy_mode: boolean
  is_protected: boolean
  is_terminal: boolean
  capture_permission_denied: boolean
  trigger_source: string
}

export interface PrivacyDecisionDto {
  allowed: boolean
  error_code: string
  reason_zh: string
}

export interface ProjectBindingDto {
  project: string
  project_identity: string
  repo_path: string
  branch: string
  matched_bundle: string
  match_reason: string
}

export interface ProjectRoutingDto {
  status: string // matched | ambiguous | unmapped
  recommended_project: string
  recommended_mode: string
  summary_zh: string
  candidates: ProjectBindingDto[]
  all_projects: ProjectBindingDto[]
}

export interface RegionNodeDto {
  id: string
  type: string
  text: string
  bounds: RectDto
}

export interface RecentActionDto {
  id: string
  bundle_name: string
  description: string
  timestamp_ms: number
}

export interface ControlMatchDto {
  id: string
  label: string
  action: string
  source_file: string
  source_line: number
  rect: RectDto
}

export interface CaptureSessionDto {
  session_id: string
  state: string // selecting | ready | blocked | submitted | cancelled
  source: WindowContextDto
  privacy: PrivacyDecisionDto
  snapshot_path: string
  full_snapshot_deleted: boolean
  cropped_image_path: string
  crop_width: number
  crop_height: number
  viewport_rect: RectDto
  viewport_w: number
  viewport_h: number
  screen_crop_rect: RectDto
  input_modality: string
  terminal_history_excluded: boolean
  has_control_match: boolean
  matched_control?: ControlMatchDto
  source_snippet: string
  base_release: string
  base_stable: string
  region_nodes: RegionNodeDto[]
  available_recent_actions: RecentActionDto[]
  confirmed_recent_actions: string[]
  routing: ProjectRoutingDto
  voice_transcript: string
  instruction: string
  selected_mode: string
  selected_project: string
  evidence_summary_zh: string
  submitted_task_id: string
  created_at: number
}

export interface ChatMsgDto {
  seq: number
  role: string
  title: string
  text: string
  raw_error: string
  exit_code: number
}

export interface TaskDto {
  task_id: string
  title: string
  project: string
  branch: string
  status: string
  last_error: string
  messages?: ChatMsgDto[]
}

export interface AuthDto {
  configured: boolean
  summary: string
  version: string
}

export interface CaptureSessionResp {
  ok: boolean
  error?: string
  error_code?: string
  system_entry_enabled?: boolean
  voice_enabled?: boolean
  speech_ready?: boolean
  running?: boolean
  auth?: AuthDto
  session?: CaptureSessionDto
  task?: TaskDto
  task_id?: string
}

export interface VoiceResp {
  ok: boolean
  cancelled?: boolean
  fallback_to_text?: boolean
  audio_deleted?: boolean
  error_code?: string
  error?: string
  transcript?: string
  engine?: string
  duration_ms?: number
  elapsed_ms?: number
}

export interface CaptureReq {
  op: string
  session_id?: string
  source?: string
  x?: number
  y?: number
  w?: number
  h?: number
  viewport_w?: number
  viewport_h?: number
  screen_w?: number
  screen_h?: number
  input_modality?: string
  cropped_image_path?: string
  crop_width?: number
  crop_height?: number
  wav_path?: string
  permission_granted?: boolean
  instruction?: string
  mode?: string
  target_project?: string
  include_recent_actions?: boolean
  confirmed_recent_actions?: string[]
  idempotency_key?: string
  bundle_name?: string
  ability_name?: string
}

export interface CapturePalette {
  bg: string
  surface: string
  surfaceAlt: string
  border: string
  text: string
  textMuted: string
  accent: string
  accentBg: string
  ok: string
  okBg: string
  warn: string
  warnBg: string
  danger: string
  dangerBg: string
  codeBg: string
}

export const LIGHT_CAPTURE_PAL: CapturePalette = {
  bg: '#F4F7FB',
  surface: '#FFFFFF',
  surfaceAlt: '#EEF3FA',
  border: '#D5E0EE',
  text: '#131E30',
  textMuted: '#5B6982',
  accent: '#2563EB',
  accentBg: '#E6F0FF',
  ok: '#059669',
  okBg: '#E7F8F1',
  warn: '#B45309',
  warnBg: '#FEF3C7',
  danger: '#DC2626',
  dangerBg: '#FEE2E2',
  codeBg: '#F1F5F9',
}

export const DARK_CAPTURE_PAL: CapturePalette = {
  bg: '#0F172A',
  surface: '#1E293B',
  surfaceAlt: '#273549',
  border: '#3B4D66',
  text: '#F8FAFC',
  textMuted: '#94A3B8',
  accent: '#3B82F6',
  accentBg: '#1E3A5F',
  ok: '#10B981',
  okBg: '#123A2E',
  warn: '#F59E0B',
  warnBg: '#422B0D',
  danger: '#F87171',
  dangerBg: '#451A1A',
  codeBg: '#0B1220',
}
