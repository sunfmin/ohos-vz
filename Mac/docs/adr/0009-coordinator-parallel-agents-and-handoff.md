# Coordinate parallel OpenHarmony Agent tasks with isolated copies and validated handoffs

Developers need one Coordinator on OpenHarmony to dispatch same-repo and cross-repo Agent tasks in parallel while entering any Agent to intervene, run commands, resolve conflicts, and hand off selected evidence without losing uncommitted edits or authorization state.

## Decision

- Run one `TaskWorker` per task in `ohagentd` (`Mac/Guest/agent/agent_service.h`, `coordinator.h`) with independent process groups and cancel flags so parallel tasks execute concurrently and stopping one leaves siblings running.
- Isolate each task in `/data/dev/projects/<project>/tasks/<task_id>/workspace` (`agent/<task_id>`) and its own session dir via `ohdev-enter --task-copy` and `--mount-primary-ro` (`ohdev-enter.c`, `ohdev`), keeping primary uncommitted edits untouched.
- Ship combined Coordinator and Agent takeover views in `com.sunfmin.agent` (`Mac/Guest/AgentChat/`): surface waiting tasks with reasons and one-tap takeover, per-task terminals (`task_terminal_exec`), live progress, and return to Coordinator.
- Block silent overwrites via `UnifiedDiff` conflict checks across sibling copies and primary uncommitted files (`integrate_task`, `resolve_conflict`) with explicit choices and backups.
- Validate permission, source identity/path safety, and selected scope before delivering screenshots, repro steps, and versions (`handoff_evidence`, `resolve_handoff`); cross-project handoffs require explicit approval.
- Persist recovery briefs (`goal`, `decisions`, `remaining_items`, `evidence_summary`) and idempotency keys (`task_store.h`) so compaction preserves authorization rules and forced recovery reconnects workspaces with zero replayed commands.
- Provide `ohagent-ctl disable-coordinator` to disable dispatch while keeping task workspaces and single-session recovery.

## Considered Options

- **Coordinator-only**: hides per-task terminals, diffs, and direct intervention.
- **Flat peer chats**: lacks unified progress, conflict mediation, and cross-project handoff.
- **Shared working tree**: concurrent edits overwrite each other and uncommitted files.

## Limits and Measurements

Measured via `factorium worker exclusive` on Apple Silicon with isolated Oniro 7.0 ARM64 VM clones (`Linux 6.6.101 aarch64`, 4 vCPU, 4 GiB RAM; VM, not physical hardware):

- `scripts/verify-coordinator-handoff.py` (`160.77s`): landscape boot `24.61s`, install `8.17s`, 2 parallel same-repo `codex-cli 0.177.4` fixes (`uid=50002`, `exit 1->0`) `36.31s`, independent stop while cross-repo task (`uid=50003`) finished `exit 0->0`, touch latency to open waiting task `1.64s`, `kill -9` recovery (`replayed_commands=0`), portrait reboot `9.40s`.
- `./Mac/Tests/Guest/run.sh` (`43.89s`): offline checks including `coordinator_test.cpp` (`find+open=51ms`).
- `Mac/Guest/AgentChat` `hvigorw assembleHap` (`1.7 MiB`): `4.74s` clean.

## Consequences

Keyboard tiling and power policies can attach later. `ohagent-ctl disable-coordinator` reverts to standalone single-session chats.
