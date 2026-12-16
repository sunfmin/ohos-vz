# End-to-end circle-to-fix handoff and in-place candidate trial on OpenHarmony

Developers need to circle a UI problem directly on a running OpenHarmony app, confirm the local evidence before contacting a model, run real Codex edits and tests inside the non-privileged workspace, and keep or undo the live candidate in place without losing running app state or uncommitted edits.

## Decision

- Extend `com.sunfmin.preview` (`Mac/Guest/Preview/`) with an unobtrusive studio bar, touch selection overlay, pixel-locked highlight box, cancellable local evidence preview sheet (touch plus Chinese text input; voice reuses future system voice without blocking), streaming progress dock, failure banner, and in-place Keep/Undo candidate dock.
- Connect `com.sunfmin.preview` to `ohagentd` over a `0660` app-owned Unix socket (`--preview-socket`) with zero extra HAP permissions, reusing `ohdev-enter`, `codex-cli 0.177.4`, `ohapp`, and `com.sunfmin.agent`.
- Add a shared C++17 selection handoff and workspace rollback module (`Mac/Guest/agent/selection_handoff.h`) tested offline by `Mac/Tests/Guest/selection_handoff_test.cpp`:
  - Map viewport rectangles into live `/app/preview/controls.json` coordinates so portrait and landscape selections resolve to the same control and safe in-repo source snippet; cancelling discards drafts locally without invoking the model.
  - Enforce release-version freshness against `/app/scene.json` before invoking the model and before staging a candidate; reject stale versions, test failures, disconnects, and interrupted trials without replacing stable or replaying completed modifications.
  - Snapshot workspace fingerprints before each AI turn so rolling back a rejected candidate reverts only unmodified files from that turn while preserving prior kept edits, pre-existing uncommitted files, and live `/app/state/state.json`.
- Provide an undo switch (`ohagent-ctl disable-handoff` / `set_handoff_enabled`) that turns off selection handoff while leaving standalone `com.sunfmin.agent` chat and `ohapp` trial/recovery intact.

## Considered Options

- **System launcher integration first**: risks stranding the desktop before the reversible standalone app flow is proven.
- **Hardcoded screen regions or Mac-side builds**: breaks across portrait/landscape layouts and violates on-device execution.
- **Full `git checkout` on rollback**: destroys pre-existing uncommitted edits and prior kept rounds.

## Limits and Measurements

Measured via `factorium worker exclusive` on Apple Silicon with isolated APFS clones of Oniro 7.0 ARM64 (`Linux 6.6.101 aarch64`, 4 vCPU, 4 GiB RAM; VM, not physical hardware; Mac supplies only virtualization, UI input, HTTPS proxy tunnel, and observation):

- `scripts/verify-circle-to-fix.py` full repeatable UI-driven E2E (`211.57s` total): landscape boot `15.91s`, guest install `5.12s`, `focus-timer` cold build/start `18.19s`, Round 1 real Codex (`把这个按钮移到左边，计时别停`) + `zig build test` exit `0` + `ohapp try` `42.54s` (`rel-0001-e4026bb4fc75 -> rel-0002-11a29185fc6c`), in-place Keep `3.33s`, Round 2 real Codex (`把重置按钮文字改成 CLEAR，计时别停`) + trial `41.50s` (`rel-0003-2fa2e275b8d6`), in-place Rollback `3.37s`, portrait reboot `9.04s`.
- `./Mac/Tests/Guest/run.sh` (`19.10s`): compiles and runs `selection_handoff_test.cpp` alongside existing offline guest tests.

## Consequences

Future multi-agent, cross-app, and desktop self-update workflows reuse `selection_handoff.h`, `/app/scene.json`, and `scripts/verify-circle-to-fix.py`. Disabling handoff (`ohagent-ctl disable-handoff`) cleanly restores standalone preview and chat operation.
