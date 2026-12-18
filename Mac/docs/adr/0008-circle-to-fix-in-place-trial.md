# Circle-to-fix handoff and in-place candidate trial on OpenHarmony

Developers need to circle a UI problem on a running OpenHarmony app, review local evidence before calling a model, run real Codex edits and tests inside the non-privileged workspace, and keep or undo the live candidate in place without losing timer state or uncommitted edits.

## Decision

- Extend `com.sunfmin.preview` (`Mac/Guest/Preview/`) with a studio bar, touch selection overlay, pixel-locked highlight box, cancellable local evidence sheet (touch + Chinese text; voice reuses future system voice), progress dock, failure banner, and in-place Keep/Undo dock, talking to `ohagentd` over a `0660` `--preview-socket` with zero extra permissions.
- Add shared C++17 `Mac/Guest/agent/selection_handoff.h` (tested offline by `Mac/Tests/Guest/selection_handoff_test.cpp`):
  - Map viewport rectangles into live `/app/preview/controls.json` so portrait and landscape selections resolve to the same control and in-repo source snippet; cancelling discards drafts locally without invoking the model.
  - Enforce `/app/scene.json` version freshness before calling Codex and before staging candidates; stale versions, test failures, disconnects, and interrupted trials never replace stable or replay completed modifications.
  - Snapshot workspace fingerprints per AI turn so candidate rollback reverts only unmodified files from that turn while preserving prior kept edits, pre-existing uncommitted files, and `/app/state/state.json`.
- Provide `ohagent-ctl disable-handoff` / `set_handoff_enabled` to disable selection handoff while keeping standalone `com.sunfmin.agent` chat and `ohapp` trial/recovery intact.

## Considered Options

- **System launcher integration first**: risks stranding the desktop before standalone reversal is proven.
- **Hardcoded regions or Mac-side builds**: breaks across orientations and violates on-device execution.
- **Full `git checkout` on rollback**: destroys pre-existing uncommitted edits and prior kept rounds.

## Limits and Measurements

Measured via `factorium worker exclusive` on Apple Silicon with isolated APFS clones of Oniro 7.0 ARM64 (`Linux 6.6.101 aarch64`, 4 vCPU, 4 GiB RAM; VM, not physical hardware; Mac provides only virtualization, UI input, HTTPS proxy tunnel, and observation):

- `scripts/verify-circle-to-fix.py` (`211.57s`): landscape boot `15.91s`, install `5.12s`, `focus-timer` build/start `18.19s`, Round 1 real Codex (`把这个按钮移到左边，计时别停`) + `zig build test` exit `0` + `ohapp try` `42.54s` (`rel-0001-e4026bb4fc75 -> rel-0002-11a29185fc6c`), Keep `3.33s`, Round 2 (`把重置按钮文字改成 CLEAR，计时别停`) `41.50s` (`rel-0003-2fa2e275b8d6`), Rollback `3.37s`, portrait reboot `9.04s`.
- `./Mac/Tests/Guest/run.sh` (`19.10s`): offline C/C++/Zig/Python/sh checks.

## Consequences

Multi-agent, cross-app, and desktop self-update workflows reuse `selection_handoff.h`, `/app/scene.json`, and `scripts/verify-circle-to-fix.py`. `ohagent-ctl disable-handoff` restores standalone preview and chat.
