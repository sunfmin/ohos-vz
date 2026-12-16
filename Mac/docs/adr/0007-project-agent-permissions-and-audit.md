# Enforce trusted per-project Agent permissions, audit, and separate system rollback

Developers need each OpenHarmony project to define what the Agent can do autonomously while stopping unauthorized pushes, path escapes, cross-task reads, rule tampering, and system modifications at the execution layer.

## Decision

- Bind persistent project policies to a root-computed trusted identity (`project_identity` in `Mac/Guest/agent/project_policy_store.h`, hashed from project name, UID, canonical workspace/repo paths, and inodes) outside `/workspace`, so same-named repos never share rules and workspace files or Agent output cannot escalate privileges.
- Extend `Mac/Guest/agent/agent_policy.h` across `read_only`, `local_edit_exec`, `git_commit`, `external_write`, `sensitive_resource`, and `system_modify`, supporting one-time allow, scoped project remember (identity + live Git branch + remote/target), reject, cancel, timeout (never auto-executed), and immediate revoke/reset to conservative defaults.
- Merge repo-local .ohdev/policy.json monotonically stricter-only (allow -> ask -> deny, protected branches, blocked paths/commands), logging and ignoring any attempt to loosen rules.
- Mount per-task live policy read-only at `/etc/ohdev` via `ohdev-enter --policy-dir` and separate sandbox wrappers in `/opt/agent/guard-bin` from host tools in `/data/dev/runtime/agent/bin`. Revoking a rule atomically rewrites the live policy file for the very next command.
- Lock `system_modify` out of project policies. Handle system changes via independent approval, timeout, pre-change snapshots, and deterministic rollback (`SystemChangeManager`), scrubbing secrets with `Mac/Guest/agent/redactor.h` in all audit logs.

## Considered Options

- **Prompt every action**: breaks autonomous coding inside the project copy.
- **Project-wide blanket allow**: couples ordinary edits with external writes and system updates.
- **UI-only confirmation**: bypassable by nested shells (`sh -c`, backticks, `env`, `eval`) or symlinks.

## Limits and Measurements

Measured on Apple Silicon (`factorium worker exclusive`) on an isolated APFS clone of Oniro 7.0 ARM64 (`4 vCPU`, `4 GiB RAM`):

- `Mac/Guest/AgentChat` `ohpm install` + `hvigorw assembleHap` (1.5 MiB HAP): `4.93s`.
- `devspace-standalone.tar` (389 MiB) + `agent-bundle.tar` (421 MiB) builds: `25.41s`.
- Offline guest tests (`Mac/Tests/Guest/run.sh`, using real `ohdev-guard` binary): `18.37s`.
- Isolated VM dual-boot flow (landscape `1280x800` boot `14.75s`, install `9.68s`, portrait `800x1280` reboot `6.50s`, isolated local bare remote push/block/revoke, 5 execution blocks, stricter repo policy, system rollback, 10 `snapshot_display` captures): `72.08s`.

## Consequences

Project rules revoke individually or reset to conservative defaults immediately. Future package-signing or multi-task UI builds on `ProjectPolicyStore` and `SystemChangeManager` without weakening the read-only `/etc/ohdev` boundary.
