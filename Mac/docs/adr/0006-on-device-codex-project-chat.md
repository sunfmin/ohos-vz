# Run Codex project chat on OpenHarmony in the non-privileged workspace

Developers need a touch-friendly Chinese chat on OpenHarmony bound to one project copy and task, driving real Codex on the device while showing streaming progress, failures, diffs, and test exit codes without running user projects on the Mac.

## Decision

- Ship the UI as a Stage-mode ArkUI app (`Mac/Guest/AgentChat/`, `com.sunfmin.agent`, zero extra permissions) talking to a static ARM64 musl daemon (`ohagentd` in `Mac/Guest/agent/`) over a private Unix socket in the app filesDir.
- Isolate engines behind `EngineAdapter`, starting with `CodexAdapter` running cached ARM64 `codex-cli 0.177.4` (`codex`, `codex-code-mode-host`, `codex-exec-server`, `rg`) under `/data/dev/runtime/codex`. Only model HTTPS leaves the device; files, commands, tests, and processes stay in `ohdev-enter` under UID `50001..59999`.
- Share one policy evaluator (`Mac/Guest/agent/agent_policy.h`) across `ohagentd`, `ohdev-guard`, and offline tests. Default rules allow `read_only` and `local_edit_exec` in the project copy, ask for `git_commit`, and deny `external_write`, `sensitive_resource`, and `system_modify` (including nested shells and symlink escapes).
- Mount policy read-only at `/etc/ohdev/policy.json` and store credentials `0600` in `/data/dev/auth/codex` (mounted ephemeral `0400` at `/run/codex-home`, outside `/workspace`).
- Persist task state and an idempotent side-effect ledger (`Mac/Guest/agent/task_store.h`) with secret redaction (`Mac/Guest/agent/redactor.h`). Disconnect, missing auth, cancel, compaction, restart, and reboot keep completed steps and pending confirmations without replaying side effects.
- Gate offline checks with a `truefit`-verified stand-in (`Mac/Tests/standins/codex-standin`, `Mac/truefit.toml`) and `Mac/Tests/Guest/agent_test.cpp` in `Mac/Tests/Guest/run.sh`.

## Considered Options

- **Multi-engine settings first**: delays the first working local fix; deferred behind `EngineAdapter`.
- **Loopback HTTP daemon**: needs `ohos.permission.INTERNET` and exposes the daemon locally.
- **UI-only policy checks**: bypassable by shells; enforced by `ohdev-guard` and `ohdev-enter`.

## Limits and Measurements

Measured on Apple Silicon (`factorium worker exclusive`) on an APFS clone of Oniro 7.0 ARM64 (`Linux 6.6.101 aarch64`, 4 vCPU, 4 GiB RAM):

- `ohpm install` + `hvigorw assembleHap` (`com.sunfmin.agent`, 1.5 MiB): `6.77s`.
- `devspace` standalone + `agent` bundle builds: `17.56s`.
- Isolated VM live flow (boot `16.74s`, install `4.02s`, real `codex-cli 0.177.4` fix in `uid=50002`, `exit 1 -> 0` with 13-line diff: `24.83s`, portrait reboot `10.60s`, policy/compaction/undo total): `109.86s`.
- `truefit contract --real codex`: 3/3 offline CLI cases agree against `codex-cli 0.177.4`.

## Consequences

Future project-policy features extend `Mac/Guest/agent/agent_policy.h` and `/etc/ohdev/policy.json`. `ohagent-ctl uninstall` removes the chat HAP, runtime, and credentials while keeping `/data/dev/projects` Git edits and Ghostty.
