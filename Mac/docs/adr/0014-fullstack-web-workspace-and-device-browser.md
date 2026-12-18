# Multi-toolchain workspace, loopback services, and device Web browser

Developers need to import existing CLI and full-stack Web repos onto OpenHarmony without Pad porting, resolve per-project toolchains under non-root UIDs, run loopback-only services with port conflict resolution, view live pages on device, and work offline.

## Decision

- Bundle multi-version ARM64 musl toolchains via `Mac/Guest/devspace/prepare-toolchains.py` (Node 22.24.0/26.15.0 with local node-gyp headers, Go 1.24.13/1.27.5, Python 3.12.16, gcc 15.2/g++/make/sqlite3, Zig 0.16.0) read-only at `/opt/toolchains`.
- Inspect repo version files and lockfiles in `Mac/Guest/devspace/ohdev-toolchain.cpp` (`Mac/Guest/devspace/toolchain_policy.h`), emitting per-project env config, Chinese missing-dependency hints, and `ohdev toolchain <project> set <lang>=<ver>`.
- Add loopback supervisor `Mac/Guest/devspace/ohsvc-run.c` and `Mac/Guest/devspace/ohsvc` (`Mac/Guest/devspace/service_policy.h`): run inside `ohdev-enter --netns-loopback` (`CLONE_NEWPID` + `CLONE_NEWNET`), bind 127.0.0.1, resolve port conflicts (3000 to 3001), keep `/app/state`, and reap PID namespaces for zero orphans.
- Extend `Mac/Guest/agent/ohagentd.cpp` (`Mac/Guest/agent/web_service.h`), `Mac/Guest/AgentChat/`, and `Mac/Guest/Preview/` (`mode=web` ArkWeb) for service status/logs, browser jump, DOM circle-to-fix with Codex, tests, restart, and rollback.
- Provide `ohdev remove-config <project>` to undo run config while keeping Git history, lockfiles, and `/app/state/todo.db`.

## Considered Options

- **Host-side builds or single toolchain**: breaks multi-version repos and violates on-device execution.
- **Direct 0.0.0.0 binds**: exposes dev servers on eth0 and leaves port collisions unresolved.
- **External browser-only preview**: lacks DOM circle-to-fix and inline Keep/Rerun/Rollback.

## Limits and Measurements

Measured via `factorium worker exclusive` on Apple Silicon with isolated APFS clones of Oniro 7.0 ARM64 (Linux 6.6.101 aarch64, 4 vCPU, 4 GiB RAM; VM, not physical hardware):

- `scripts/verify-fullstack.py` (239.70s): boot 16.24s, install 12.80s; unmodified junegunn/fzf (d6d20a38, MIT, uid 50002, Go 1.27.5 to 1.24.13) 17.83s; unmodified docker/getting-started-todo-app (55680777, Apache-2.0, uid 50003, Node v22.24.0, Vite/React + Express + sqlite3 + Jest) 72.35s.
- Port conflict (3000 to 3001), eth0 unreachable, 0 orphans; Codex Web circle-to-fix 42.61s, rollback 3.27s; offline portrait reboot 8.83s (SQLite persisted, Go/Jest offline); `ohdev remove-config` kept repo, lockfiles, and todo.db.
- Verified: Node 22/26, Go 1.24/1.27, Python 3.12 + SQLite 3.49, native sqlite3, Vite/React musl, Zig 0.16. Unsupported: Docker builds, glibc-only prebuilds, Rust/Cargo and Node 18 (missing-toolchain hints).

## Consequences

Existing CLI and full-stack Web repos run unmodified under non-root UIDs and survive offline reboots. `ohdev remove-config <project>` cleanly undoes run config without losing code or persisted data.
