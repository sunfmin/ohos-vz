# Coordinate parallel OpenHarmony Agent tasks with isolated copies and validated handoffs

Developers need one Coordinator conversation on OpenHarmony that dispatches same-repo and cross-repo Agent tasks in parallel while letting the user enter any individual Agent to inspect, intervene, run commands, resolve conflicts, and hand off selected evidence without losing uncommitted work or authorization state.

## Decision

- Run one `TaskWorker` per task in `ohagentd` (`Mac/Guest/agent/agent_service.h`, `Mac/Guest/agent/coordinator.h`) with independent process groups and cancellation flags, so multiple real Codex and test tasks execute concurrently and stopping one never disrupts siblings.
- Isolate each dispatched task in its own non-privileged Git copy (`/data/dev/projects/<project>/tasks/<task_id>/workspace`, branch `agent/<task_id>`) and dedicated session directory via `ohdev-enter --task-copy` and `--mount-primary-ro` (`Mac/Guest/devspace/ohdev-enter.c`, `Mac/Guest/devspace/ohdev`). Primary uncommitted edits remain physically untouched.
- Expose a combined Coordinator board and direct Agent takeover UI in `com.sunfmin.agent` (`Mac/Guest/AgentChat/`): surface tasks waiting on human decisions with explicit reasons and one-tap takeover, per-task independent guarded terminals (`task_terminal_exec`), real progress summaries, and a direct return to the Coordinator.
- Prevent silent overwrites via `UnifiedDiff` conflict detection across sibling copies and primary uncommitted files (`integrate_task`, `resolve_conflict`), offering explicit choices with pre-overwrite backups.
- Validate permission, source trusted identity/path safety, and selected scope before delivering screenshots, repro steps, and version metadata (`handoff_evidence`, `resolve_handoff`); cross-project handoffs always require explicit human approval.
- Persist structured recovery briefs (`goal`, `decisions`, `remaining_items`, `evidence_summary`) and idempotency keys (`Mac/Guest/agent/task_store.h`) so long-session compaction preserves remembered rules and pending confirmations, and forced-interrupt recovery reconnects original workspaces with zero replayed commands.
- Provide `ohagent-ctl disable-coordinator` / `set_coordinator_enabled` to disable Coordinator dispatch while keeping all task workspaces and single-session recovery intact.

## Considered Options

- **Coordinator-only chat**: hides per-task terminals, diffs, and direct intervention.
- **Flat peer chats only**: forces manual coordination of parallel tasks, conflicts, and cross-project evidence.
- **Shared working tree across same-repo tasks**: lets concurrent edits corrupt or silently overwrite each other and uncommitted user changes.

## Limits and Measurements

Measured via `factorium worker exclusive` on Apple Silicon using isolated APFS clones of Oniro 7.0 ARM64 (`Linux 6.6.101 aarch64`, 4 vCPU, 4 GiB RAM; VM, not physical hardware):

- `scripts/verify-coordinator-handoff.py` (`160.77s` total): landscape `1280x800` boot `24.61s`, guest install `8.17s`, 2 same-repo parallel real `codex-cli 0.177.4` fixes in `uid=50002` (`zig build test` `exit 1->0` on both while cross-repo task waited) `36.31s`, independent stop of one task while cross-repo task (`uid=50003`) completed `exit 0->0`, touch latency from Coordinator to opening a waiting task `1.64s`, `kill -9` forced recovery (`workspace_reconnected=true`, `replayed_commands=0`), portrait `800x1280` reboot `9.40s`.
- `./Mac/Tests/Guest/run.sh` (`62.24s` under host load): offline C/C++/Zig/Python/sh checks including `coordinator_test.cpp` (`find+open=99ms`).
- `Mac/Guest/AgentChat` `ohpm install` + `hvigorw assembleHap` (`1.7 MiB` HAP): `12.09s` incremental (`4.74s` clean).

## Consequences

Keyboard tiling and power policies can attach to the standalone Coordinator page later without altering the per-task isolation boundary. `ohagent-ctl disable-coordinator` reverts cleanly to standalone single-session task chats.
