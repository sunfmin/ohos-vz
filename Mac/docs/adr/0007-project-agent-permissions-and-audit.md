# Enforce trusted per-project Agent permissions, audit, and separate system rollback

Developers need each OpenHarmony project to define what the Agent can do autonomously while stopping out-of-scope edits, unauthorized pushes, cross-task reads, rule tampering, and system modifications at the real execution layer.

## Decision

- Bind persistent project policies to a root-computed trusted project identity (`project_identity` in `Mac/Guest/agent/project_policy_store.h`, hashed from project name, UID, canonical workspace/repo paths, and directory inodes) outside `/workspace`, so two same-named repositories never share remembered rules and project files or Agent output cannot escalate privileges.
- Extend `Mac/Guest/agent/agent_policy.h` across `read_only`, `local_edit_exec`, `git_commit`, `external_write`, `sensitive_resource`, and `system_modify`. Support one-time approval, scoped project remember (`project_identity` + live Git branch + remote/target), reject, cancel, expiry timeout (never auto-executed later), and immediate revoke/reset to conservative defaults.
- Merge repo-local `.ohdev/policy.json` monotonically stricter-only (`allow -> ask -> deny`, protected branches, blocked paths/commands), logging and ignoring any attempt to loosen rules.
- Mount per-task live policy read-only at `/etc/ohdev` via `ohdev-enter --policy-dir` and keep sandbox wrappers in `/opt/agent/guard-bin` separate from host tools in `/data/dev/runtime/agent/bin`. Revoking a rule atomically rewrites `policy.json` and applies to the very next command.
- Keep `system_modify` locked out of project policies. Manage system changes through independent approval, timeout, pre-change snapshots, and deterministic rollback (`SystemChangeManager`), while scrubbing secrets via `Mac/Guest/agent/redactor.h` in all audit logs.

## Considered Options

- **Prompt every action**: breaks autonomous coding inside the project copy.
- **Project-wide blanket allow**: couples ordinary coding with external writes and system updates.
- **UI-only confirmation**: bypassable by nested shells (`sh -c`, backticks, `env`, `eval`) or symlinks.

## Limits and Measurements

Measured on Apple Silicon (`factorium worker exclusive`) with an isolated APFS clone of Oniro 7.0 ARM64 (`4 vCPU`, `4 GiB RAM`):

- `Mac/Guest/AgentChat` `ohpm install` + `hvigorw assembleHap` (1.5 MiB HAP): `4.93s`.
- `devspace-standalone.tar` (389 MiB) + `agent-bundle.tar` (421 MiB) builds: `25.41s`.
- Offline guest test suite (`./Mac/Tests/Guest/run.sh`, including real `ohdev-guard` binary execution tests): `18.37s`.
- Isolated OpenHarmony VM dual-boot verification (landscape `1280x800` boot `14.75s`, install `9.68s`, portrait `800x1280` reboot `6.50s`, isolated local bare remote push/block/revoke, 5 execution-layer blocks, stricter repo policy, system rollback, 10 `snapshot_display` captures): `72.08s`.

## Consequences

Ordinary project rules can be revoked individually or reset to conservative defaults at any time. Future package-signing or multi-task UI features build on `ProjectPolicyStore` and `SystemChangeManager` without altering the read-only `/etc/ohdev` enforcement boundary.
