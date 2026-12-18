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
  repo_name?: string
  project_identity?: string
  branch: string
  head_commit: string
  default_test_cmd: string
  kind?: string
  has_web_service?: boolean
  service_status?: string
  service_url?: string
  remembered_rules_count?: number
  repo_policy_active?: boolean
}

export interface ToolchainItem {
  lang: string
  spec: string
  source_file: string
  resolved: string
  satisfied: boolean
  diagnostic_zh?: string
  remediation?: string
}

export interface ProjectProfileInfo {
  project: string
  kind: string
  stack_summary: string
  package_manager: string
  lockfiles: string[]
  toolchains: ToolchainItem[]
  missing_deps: string[]
  test_command: string
  start_command: string
  default_port: number
  has_web_service: boolean
  ready: boolean
}

export interface WebServiceInfo {
  project: string
  status: string
  url: string
  bind_host: string
  exposed_externally: boolean
  preferred_port: number
  assigned_port: number
  internal_port?: number
  port_conflict_resolved: boolean
  conflict_owner?: string
  supervisor_pid?: number
  child_pid?: number
  command?: string
  exit_code?: number
  last_error?: string
}

export interface WebServiceResponse {
  ok: boolean
  error?: string
  error_code?: string
  project?: string
  running_turn?: boolean
  service?: WebServiceInfo
  profile?: ProjectProfileInfo
  logs_tail?: string
  task?: TaskDetail
}

export interface TaskSummary {
  task_id: string
  title: string
  project: string
  project_identity?: string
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

export interface RememberedRuleItem {
  rule_id: string
  project_identity: string
  project_name: string
  category: string
  category_zh: string
  effect: string
  scope_branch: string
  scope_target: string
  scope_workspace: string
  label_zh: string
  created_at: number
  revoked: boolean
  revoked_at: number
}

export interface RepoOverlayInfo {
  found: boolean
  source_path: string
  protected_branches: string[]
  blocked_paths: string[]
  blocked_commands: string[]
  escalation_warnings: string[]
}

export interface PolicyInfo {
  project: string
  project_identity?: string
  repo_name?: string
  task_id: string
  workspace_root: string
  branch: string
  summary_zh: string
  rules: PolicyRules
  remembered_rules?: RememberedRuleItem[]
  repo_overlay?: RepoOverlayInfo
}

export interface AuditEntry {
  timestamp_ms: number
  project: string
  project_identity?: string
  task_id: string
  action_type?: string
  category: string
  category_zh: string
  effect: string
  rule_source?: string
  matched_rule_id?: string
  scope_branch?: string
  scope_target?: string
  reason: string
  scope: string
  command: string
  repo_escalation_blocked?: boolean
  scope_revalidated_mismatch?: boolean
}

export interface SystemChangeItem {
  change_id: string
  action_kind: string
  title: string
  description: string
  scope: string
  target_key: string
  desired_value: string
  previous_value: string
  previous_existed: boolean
  rollback_plan: string
  status: string
  reason: string
  created_at: number
  expires_at: number
  applied_at: number
  rolled_back_at: number
  rollback_available: boolean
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
  project?: string
  project_identity?: string
  task_id?: string
  category: string
  category_zh: string
  command: string
  scope?: string
  scope_branch?: string
  scope_target?: string
  scope_workspace?: string
  reason: string
  rememberable?: boolean
  status: string
  created_at: number
  expires_at?: number
  resolved_at?: number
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
  system_changes?: SystemChangeItem[]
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
  system_changes?: SystemChangeItem[]
}

export interface PolicyRuleDisplay {
  key: string
  label: string
  effect: string
  configurable: boolean
}

export interface DiffLineItem {
  index: number
  text: string
  kind: string
}
