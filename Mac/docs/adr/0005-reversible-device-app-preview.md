# Reversible on-device app preview with candidate trial and rollback

Editing the system launcher directly risks stranding the desktop on broken code. A standalone focus timer with owned source delivers the first reversible on-device build, trial, and rollback loop before dialogue and screen selection attach to it.

## Decision

- Ship an owned pure-Zig focus timer (`Mac/Guest/devspace/focus-timer/`, packaged as read-only `/sources/focus-timer.git`) with unit/layout tests, monotonic-anchored countdown persistence, PNG rendering, and an RFB 3.8 server on a project-private Unix socket.
- Extend `ohdev-enter` to mount each project's verified `0700` `app/` directory at `/app` while keeping `uid=50001..59999`, zero capabilities, `NoNewPrivs`, and no `/oh`, `/system`, `/data`, or `/dev/hvc*`.
- Add `ohapp`, static ARM64 `ohapp-ctl` (`Mac/Guest/devspace/release_policy.h`), and `ohpreview-relay` to run `zig build test` and `zig build` inside `ohdev`, store content-addressed releases (`rel-<seq>-<sha12>`), separate timer state (`/app/state/state.json`) from workspace edits (`/workspace`), and support atomic `try`, `keep`, `rollback`, and crash `recover` via `/app/tx.state` and SHA-256 verification.
- Provide a generic ArkUI `XComponent` RFB 3.8 viewer (`Mac/Guest/Preview`, `com.sunfmin.preview`, reusing `rfb.h`) bridged by `ohpreview-relay` over a `0600` app-owned socket and nonce-validated `keep`/`rollback` taps; editing the Zig app never rebuilds a HAP or invokes Mac builds.
- Persist provenance at `/app/scene.json` and `/app/preview/controls.json` (project, UID, repo, git HEAD/dirty, release IDs, SHA-256, and live control rectangles/source locations).

## Considered Options

- **Edit the system Home launcher directly**: breaks the desktop on regressions and requires a full HAP rebuild per edit.
- **Render in Ghostty's X11 server**: leaks `DISPLAY`/`XAUTHORITY` into the sandbox and competes with the terminal.
- **Use a remote or Mac preview service**: violates on-device execution and fails offline.

## Limits and Measurements

Measured on Apple Silicon with isolated APFS clones of Oniro 7.0 ARM64 images (`Linux 6.6.101 aarch64`, 4 vCPU, 4 GiB RAM) via `factorium worker exclusive`:

- `prepare.py build`: 12.34s (370 MiB); `--standalone-base`: 8.59s (389 MiB); one-time `com.sunfmin.preview` HAP: 3.62s (1.3 MiB).
- On-device cold `ohapp build focus-timer` (`uid=50002`): 17s (`rel-0001-b96e46f26504`); incremental `ohapp try`: 10s (`rel-0002-980ae7ee61e3`).
- Full isolated VM suite (Ghostty clone boot 2.53s, reboot 2.45s, RFB resize, touch actions, build-fail retention, tx recovery, sample removal; factory clone boot 3.21s): 97.28s.
- `./Mac/Tests/Guest/run.sh`: runs `Mac/Tests/Guest/app_release_test.c`, `focus-timer` `zig build test`, `sh -n`, and packaging checks offline.

## Consequences

Dialogue and selection workflows bind to `/app/scene.json`, `/app/preview/controls.json`, and `ohapp`. `ohapp remove-sample focus-timer` removes the sample without touching Home, Ghostty, or preinstalled apps.
