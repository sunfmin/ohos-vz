import { SortableTaskItem } from './DesktopTaskSort'

export interface AuthInfo {
  configured: boolean
  method: string
  summary: string
  engine: string
  version: string
}

export interface NetworkInfo {
  online: boolean
  mode: string
  interface: string
  gateway: string
  dns_configured: boolean
  proxy_present: boolean
  summary_zh: string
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
  task_branch?: string
  isolated_workspace?: boolean
  coordinator_managed?: boolean
  status: string
  running?: boolean
  needs_human?: boolean
  waiting_reason?: string
  run_to_completion?: boolean
  draining_to_pause?: boolean
  schedule_state?: string
  pause_reason_code?: string
  pause_reason?: string
  resume_hint?: string
  queued_rounds_count?: number
  updated_at: number
}

export interface RealHardwarePowerInfo {
  available: boolean
  source: string
  power_source: string
  battery_percent: number
  charging_status: string
  thermal_available: boolean
  thermal_celsius: number
  thermal_level: string
  suspend_supported: boolean
  suspend_modes: string
  wake_lock_active: boolean
  background_execution_guaranteed: boolean
  guarantee_note: string
  raw_nodes: string[]
  probed_at: number
}

export interface SimulatedPowerInfo {
  active: boolean
  has_power_source: boolean
  power_source: string
  has_battery_percent: boolean
  battery_percent: number
  has_low_battery_override: boolean
  low_battery_override: boolean
  has_thermal: boolean
  thermal_level: string
  thermal_celsius: number
  screen_locked: boolean
  system_suspended: boolean
  last_event_note: string
  updated_at: number
}

export interface EffectivePowerInfo {
  telemetry_origin: string
  screen_locked: boolean
  system_suspended: boolean
  power_source: string
  battery_percent: number
  low_battery: boolean
  thermal_level: string
  thermal_celsius: number
  thermal_limited: boolean
  background_execution_guaranteed: boolean
  guarantee_note: string
  summary_zh: string
}

export interface PowerPolicyInfo {
  background_continue_enabled: boolean
  low_battery_threshold: number
  thermal_pause_level: string
  lock_screen_hide_content: boolean
}

export interface PowerEventItem {
  seq: number
  timestamp_ms: number
  origin: string
  event_type: string
  summary: string
  power_source: string
  battery_percent: number
  thermal_level: string
  screen_locked: boolean
  system_suspended: boolean
  affected_tasks: string[]
  elapsed_ms: number
}

export interface LockScreenTaskSlot {
  slot_index: number
  slot_label: string
  status: string
  running: boolean
  schedule_state: string
  active_phase: string
  draining_to_pause: boolean
  run_to_completion: boolean
  pause_reason_code: string
  pause_reason: string
  resume_hint: string
  completed_steps_count: number
  queued_rounds_count: number
  elapsed_ms: number
  content_redacted: boolean
  task_id?: string
  title?: string
  project?: string
}

export interface LockScreenSummaryInfo {
  privacy_hidden: boolean
  screen_locked: boolean
  lock_screen_hide_content: boolean
  header: string
  power_summary: string
  telemetry_origin: string
  background_execution_guaranteed: boolean
  guarantee_note: string
  slots: LockScreenTaskSlot[]
}

export interface PowerTaskCounts {
  running: number
  draining_to_pause: number
  paused_power: number
  paused_suspend: number
  paused_manual: number
  run_to_completion_count: number
  queued_rounds_total: number
}

export interface PowerStatusInfo {
  real_hardware: RealHardwarePowerInfo
  simulated: SimulatedPowerInfo
  effective: EffectivePowerInfo
  policy: PowerPolicyInfo
  events: PowerEventItem[]
  lock_screen_summary: LockScreenSummaryInfo
  task_counts?: PowerTaskCounts
}

export interface TerminalEntryItem {
  seq: number
  command: string
  cwd: string
  exit_code: number
  output: string
  elapsed_ms: number
  timestamp_ms: number
  policy_blocked: boolean
}

export interface ScreenshotRefItem {
  path: string
  caption: string
  sha256: string
  selected: boolean
}

export interface HandoffVersionItem {
  branch: string
  commit: string
  release: string
  artifact_sha256: string
}

export interface HandoffChecksItem {
  permission_ok: boolean
  permission_note: string
  source_ok: boolean
  source_note: string
  scope_ok: boolean
  scope_note: string
}

export interface EvidenceHandoffItem {
  handoff_id: string
  source_project: string
  source_project_identity: string
  source_task_id: string
  target_project: string
  target_project_identity: string
  target_task_id: string
  cross_project: boolean
  screenshots: ScreenshotRefItem[]
  repro_steps: string[]
  version: HandoffVersionItem
  summary: string
  checks: HandoffChecksItem
  status: string
  reason: string
  created_at: number
  resolved_at: number
}

export interface FileConflictItem {
  conflict_id: string
  project: string
  project_identity: string
  repo_name: string
  file_path: string
  task_a_id: string
  task_a_title: string
  task_a_branch: string
  task_b_id: string
  task_b_title: string
  task_b_branch: string
  diff_a: string
  diff_b: string
  compare_diff: string
  status: string
  resolution_note: string
  backup_path: string
  created_at: number
  resolved_at: number
}

export interface CoordinatorMessageItem {
  seq: number
  role: string
  title: string
  text: string
  related_task_id: string
  timestamp_ms: number
}

export interface RecoveryBriefItem {
  goal: string
  decisions: string[]
  remaining_items: string[]
  evidence_summary: string
  workspace_copy_dir: string
  task_branch: string
  workspace_reconnected: boolean
  auth_state_preserved: boolean
  policy_summary: string
  remembered_rules_count: number
  pending_confirmations_count: number
  completed_steps_count: number
  replayed_commands_on_recovery: number
}

export interface CoordinatorCounts {
  total: number
  running: number
  waiting_human: number
  completed: number
  failed: number
  cancelled: number
  unresolved_conflicts: number
  pending_handoffs: number
}

export interface CoordinatorTaskCard extends SortableTaskItem {
  task_id: string
  title: string
  goal: string
  project: string
  project_identity: string
  repo_name: string
  branch: string
  task_branch: string
  isolated_workspace: boolean
  workspace_copy_dir: string
  workspace_path: string
  workspace_reconnected: boolean
  terminal_id: string
  terminal_cwd: string
  terminal_commands_count: number
  status: string
  running: boolean
  needs_human: boolean
  waiting_reason: string
  run_to_completion?: boolean
  draining_to_pause?: boolean
  schedule_state?: string
  active_phase?: string
  pause_reason_code?: string
  pause_reason?: string
  resume_hint?: string
  queued_rounds_count?: number
  resumed_count?: number
  resumed_by?: string
  elapsed_ms?: number
  baseline_exit_code: number
  final_exit_code: number
  commands_run: number
  completed_steps_count: number
  pending_confirmations_count: number
  attached_evidence_count: number
  decisions_count: number
  same_repo_peers: number
  dispatch_kind: string
  unresolved_conflicts_count: number
  pending_handoffs_count: number
  modified_files: string[]
  real_progress_summary: string
  recovery_brief: RecoveryBriefItem
  updated_at: number
}

export interface CoordinatorResponse {
  ok: boolean
  error?: string
  error_code?: string
  coordinator_enabled?: boolean
  active_task_id?: string
  auth?: AuthInfo
  counts?: CoordinatorCounts
  needs_human_tasks?: CoordinatorTaskCard[]
  tasks?: CoordinatorTaskCard[]
  messages?: CoordinatorMessageItem[]
  handoffs?: EvidenceHandoffItem[]
  conflicts?: FileConflictItem[]
  projects?: ProjectSummary[]
  system_changes?: SystemChangeItem[]
  power?: PowerStatusInfo
  dispatched_task_ids?: string[]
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
  run_to_completion?: boolean
  draining_to_pause?: boolean
  schedule_state?: string
  active_phase?: string
  pause_reason_code?: string
  pause_reason?: string
  resume_hint?: string
  queued_rounds_count?: number
  resumed_count?: number
  resumed_by?: string
  coordinator_managed?: boolean
  isolated_workspace?: boolean
  task_copy_id?: string
  workspace_copy_dir?: string
  task_branch?: string
  goal?: string
  decisions?: string[]
  remaining_items?: string[]
  waiting_reason?: string
  needs_human?: boolean
  terminal_id?: string
  terminal_cwd?: string
  terminal_history?: TerminalEntryItem[]
  attached_evidence?: EvidenceHandoffItem[]
  modified_files?: string[]
  workspace_reconnected?: boolean
  replayed_commands_on_recovery?: number
  recovery_brief?: RecoveryBriefItem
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
  coordinator_enabled?: boolean
  auth?: AuthInfo
  network?: NetworkInfo
  active_task_id?: string
  projects?: ProjectSummary[]
  tasks?: TaskSummary[]
  system_changes?: SystemChangeItem[]
  power?: PowerStatusInfo
}

export interface TaskResponse {
  ok: boolean
  error?: string
  error_code?: string
  running?: boolean
  coordinator_enabled?: boolean
  skipped_duplicate?: boolean
  deferred_by_power?: boolean
  pause_reason_code?: string
  pause_reason?: string
  resume_hint?: string
  task?: TaskDetail
  auth?: AuthInfo
  power?: PowerStatusInfo
  network?: NetworkInfo
  message?: string
  output?: string
  exit_code?: number
  workspace_reconnected?: boolean
  replayed_commands?: number
  auth_state_preserved?: boolean
  recovery_brief?: RecoveryBriefItem
  conflicts?: FileConflictItem[]
  conflict?: FileConflictItem
  handoff?: EvidenceHandoffItem
  entry?: TerminalEntryItem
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

export interface TaskUiSessionItem {
  task_id: string
  draft_text: string
  draft_cursor: number
  editor_file: string
  editor_buffer: string
  editor_dirty: boolean
  editor_cursor: number
  terminal_input: string
  terminal_cursor: number
  active_panel: string
  updated_at?: number
}

export interface DesktopStateItem {
  dev_desktop_enabled: boolean
  last_boot_id: string
  current_boot_id: string
  cold_boot: boolean
  entry_view_mode: string
  last_view_mode: string
  active_task_id: string
  keyboard_override: string
  keyboard_connected: boolean
  keyboard_source: string
  network_offline: boolean
  tiled_mode: boolean
  open_panes: string[]
  saved_panes: string[]
  focused_pane: string
  preview_project: string
  task_sessions?: Record<string, TaskUiSessionItem>
  updated_at: number
}

export interface ActivePtyInfo {
  task_id: string
  alive: boolean
  pid: number
  last_exit_code: number
}

export interface PreviewInfoItem {
  project: string
  supported: boolean
  running: boolean
  pid: number
  socket_ready: boolean
  active_role: string
  active_release: string
  stable_release: string
  candidate_release: string
  clock: string
  timer_status: string
}

export interface DesktopStateResponse {
  ok: boolean
  error?: string
  message?: string
  desktop?: DesktopStateItem
  dev_desktop_enabled?: boolean
  cold_boot?: boolean
  entry_view_mode?: string
  keyboard_connected?: boolean
  keyboard_source?: string
  network_offline?: boolean
  active_pty?: ActivePtyInfo
  preview?: PreviewInfoItem
  desktop_self_update?: DesktopSelfUpdateStateItem
  desktop_controls?: DesktopControlTargetItem[]
}

export interface WorkspaceFileItem {
  path: string
  size: number
  modified: boolean
}

export interface FileListResponse {
  ok: boolean
  error?: string
  task_id?: string
  project?: string
  files?: WorkspaceFileItem[]
}

export interface FileReadResponse {
  ok: boolean
  error?: string
  task_id?: string
  project?: string
  path?: string
  content?: string
  size?: number
}

export interface FileWriteResponse {
  ok: boolean
  error?: string
  error_code?: string
  task_id?: string
  path?: string
  size?: number
  git_diff?: string
  git_status?: string
  task?: TaskDetail
}

export interface PtyStatusResponse {
  ok: boolean
  error?: string
  error_code?: string
  task_id?: string
  alive?: boolean
  pid?: number
  output?: string
  output_seq?: number
  last_exit_code?: number
  exit_code?: number
  finished?: boolean
  command_output?: string
  elapsed_ms?: number
  blocked?: boolean
  needs_confirmation?: boolean
  task?: TaskDetail
}

export interface PreviewInfoResponse {
  ok: boolean
  error?: string
  task_id?: string
  preview?: PreviewInfoItem
}

export interface QuickAppEntry {
  id: string
  title: string
  subtitle: string
  bundle: string
  ability: string
}

export interface ShortcutHintItem {
  keys: string
  title: string
  desc: string
  action: string
}

export interface DesktopNormRect {
  nx: number
  ny: number
  nw: number
  nh: number
}

export interface DesktopControlTargetItem {
  id: string
  label: string
  description: string
  source_file: string
  source_line: number
  norm_rect: DesktopNormRect
}

export interface DesktopRecoverabilityProofItem {
  proved: boolean
  stable_ok: boolean
  stable_bundle: string
  stable_version: string
  rescue_ok: boolean
  rescue_entry: string
  cli_ok: boolean
  snapshot_ok: boolean
  recovery_command: string
  checked_at: number
}

export interface DesktopRecoveryEventItem {
  event_id: string
  reason: string
  from_bundle: string
  from_version: string
  to_bundle: string
  to_version: string
  recovery_command: string
  duration_ms: number
  entered_bad_desktop: boolean
  projects_intact: boolean
  auth_intact: boolean
  timestamp_ms: number
}

export interface DesktopUpdateProposalItem {
  proposal_id: string
  status: string
  trigger_source: string
  prompt: string
  control_id: string
  control_label: string
  source_file: string
  source_line: number
  selection_summary: string
  diff_text: string
  diff_sha256: string
  changed_files: string[]
  risks: string[]
  test_passed: boolean
  test_exit_code: number
  test_summary: string
  proof: DesktopRecoverabilityProofItem
  auth_request_id: string
  auth_status: string
  auth_expires_at: number
  auth_reason: string
  candidate_release: string
  candidate_version: string
  candidate_sha256: string
  trial_nonce: string
  model_summary: string
  created_at: number
  updated_at: number
}

export interface DesktopSelfUpdateStateItem {
  active_channel: string
  active_bundle: string
  stable_bundle: string
  stable_version: string
  candidate_bundle: string
  candidate_release: string
  candidate_version: string
  kept_release: string
  candidate_disabled: boolean
  trial_pending: boolean
  first_frame_ok: boolean
  last_error: string
  last_proof: DesktopRecoverabilityProofItem
  proposal: DesktopUpdateProposalItem
  last_recovery: DesktopRecoveryEventItem
  recovery_history: DesktopRecoveryEventItem[]
  updated_at: number
}

export interface DesktopSelfUpdateResponse {
  ok: boolean
  error?: string
  error_code?: string
  desktop_self_update?: DesktopSelfUpdateStateItem
  controls?: DesktopControlTargetItem[]
  proposal?: DesktopUpdateProposalItem
  proof?: DesktopRecoverabilityProofItem
  recovery?: DesktopRecoveryEventItem
  projects_intact?: boolean
  auth_intact?: boolean
  release_id?: string
  version_name?: string
  accepted?: boolean
  triggered?: boolean
  trigger_reason?: string
}
