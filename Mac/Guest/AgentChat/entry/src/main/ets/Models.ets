export interface AuthInfo {
  configured: boolean
  method: string
  summary: string
  engine: string
  version: string
}

export interface ProjectSummary {
  name: string
  uid: number
  repo_subdir: string
  branch: string
  head_commit: string
  default_test_cmd: string
}

export interface TaskSummary {
  task_id: string
  title: string
  project: string
  repo_name: string
  branch: string
  status: string
  updated_at: number
}

export interface PolicyRules {
  read_only: string
  local_edit_exec: string
  git_commit: string
  external_write: string
  sensitive_resource: string
  system_modify: string
}

export interface PolicyInfo {
  project: string
  task_id: string
  workspace_root: string
  branch: string
  summary_zh: string
  rules: PolicyRules
}

export interface AuditEntry {
  timestamp_ms: number
  project: string
  task_id: string
  category: string
  category_zh: string
  effect: string
  reason: string
  scope: string
  command: string
}

export interface StepInfo {
  step_id: string
  idempotency_key: string
  kind: string
  title: string
  command: string
  status: string
  exit_code: number
  output: string
  raw_error: string
  elapsed_ms: number
  side_effect: boolean
  execution_count: number
}

export interface ChatMessageItem {
  seq: number
  role: string
  title: string
  text: string
  raw_error: string
  exit_code: number
  timestamp_ms: number
}

export interface PendingConfirmationItem {
  id: string
  idempotency_key: string
  category: string
  category_zh: string
  command: string
  reason: string
  status: string
  created_at: number
}

export interface EvidenceInfo {
  test_command: string
  baseline_exit_code: number
  baseline_output: string
  final_exit_code: number
  final_output: string
  git_diff: string
  git_status: string
  device_uid: number
  device_arch: string
  workspace_path: string
  engine_name: string
  engine_version: string
  codex_thread_id: string
  commands_run: number
  elapsed_ms: number
}

export interface SelectionHandoffInfo {
  turn_id: string
  draft_id: string
  instruction: string
  control_id: string
  control_label: string
  source_file: string
  source_line: number
  orientation: string
  viewport_w: number
  viewport_h: number
  sel_x: number
  sel_y: number
  sel_w: number
  sel_h: number
  base_release: string
  base_stable: string
  candidate_release: string
  kept_release: string
  trial_status: string
  error_message: string
  test_exit_code: number
}

export interface TaskDetail {
  task_id: string
  title: string
  project: string
  repo_name: string
  branch: string
  base_commit: string
  status: string
  last_error: string
  last_prompt: string
  compacted_summary: string
  compaction_count: number
  next_seq: number
  completed_steps_count: number
  pending_confirmations_count: number
  policy: PolicyInfo
  evidence: EvidenceInfo
  active_handoff?: SelectionHandoffInfo
  handoff_history?: SelectionHandoffInfo[]
  steps: StepInfo[]
  messages: ChatMessageItem[]
  pending_confirmations: PendingConfirmationItem[]
  audit_log: AuditEntry[]
}

export interface OverviewResponse {
  ok: boolean
  error?: string
  error_code?: string
  auth?: AuthInfo
  active_task_id?: string
  projects?: ProjectSummary[]
  tasks?: TaskSummary[]
}

export interface TaskResponse {
  ok: boolean
  error?: string
  error_code?: string
  running?: boolean
  skipped_duplicate?: boolean
  task?: TaskDetail
  auth?: AuthInfo
  message?: string
}

export interface PolicyRuleDisplay {
  key: string
  label: string
  effect: string
}

export interface DiffLineItem {
  index: number
  text: string
  kind: string
}
