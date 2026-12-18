# Conversation-first OpenHarmony Dev Desktop with explicit per-task tiling

Developers need AI conversation as the default on-device home so unplugging a keyboard shows only AI chat and plugging one in does not interrupt thought, while explicit shortcuts or touch controls tile the task's terminal, real file editor, diff, and live preview.

## Decision

- Persist `DesktopState` (`dev_desktop_enabled`, `last_boot_id`, `last_view_mode`, `active_task_id`, `tiled_mode`, `open_panes`, `TaskUiSession`) in `ohagentd` (`Mac/Guest/agent/dev_desktop.h`, `agent_service.h`) and `/data/dev/agent/dev-desktop.mode` (`dev`/`classic`).
- Cold boot (`current_boot_id != last_boot_id`) opens Coordinator conversation (`tiled_mode=false`); same-boot unlock or recovery restores the last conversation, draft, cursor, and task with zero replayed commands.
- Route bottom swipe-up and Home (`H` in `Mac/Guest/desktop.cpp`) to `com.sunfmin.agent` in dev mode and keep `com.sunfmin.desktop` Adaptive Home in non-dev mode; `ohagent-ctl disable-dev-desktop` (or UI Undo) restores classic Home without affecting tasks or projects.
- Detect QWERTY keyboards via `/proc/bus/input/devices` bitmask plus `ohagent-ctl keyboard attach|detach`: attaching leaves the active conversation untouched; detaching collapses tiling to conversation-only while keeping drafts, cursors, terminal PIDs, and live preview alive.
- Ship four task tools in `com.sunfmin.agent` (`Mac/Guest/AgentChat/`): persistent shell, policy-guarded file editor, live `git diff`, and embedded RFB preview (`preview.sock` + `XComponent`), plus Apps drawer, Native Desktop, shortcuts, and Light/Dark focus tokens.
- Forward host `Ctrl`/`Option` chords as framed `echo C <mod> <key> >&4` -> `uinput -K` (`Desktop.swift`, `DesktopController.swift`) so emulator and device keyboards trigger identical ArkUI shortcuts without Mac menus.

## Considered Options

- **Auto-tile on keyboard attach**: jumps away mid-thought on peripheral plug.
- **Mac-menu-only shortcuts**: unusable on standalone OpenHarmony hardware.
- **Ephemeral one-shot shell**: drops PID, `cwd`, and env across rotations and task switches.

## Limits and Measurements

Measured via `factorium worker exclusive` on Apple Silicon with isolated Oniro 7.0 ARM64 VM clones (`Linux 6.6.101 aarch64`, 4 vCPU, 4 GiB RAM; VM, not physical hardware):

- `scripts/verify-dev-desktop.py` (`139.58s`): boot `16.03s`, install `4.27s`, cold-boot empty `4.94s`, `focus-timer` build+start `15.63s`, same-task flow (`Ctrl+T` `uinput -K`, 1-line edit + `git diff`, `zig build test` `1->0`, PID `4109` vs `5960`, preview `3509`, live rotate, detach) `47.26s`.
- Regressions (`19.83s`): dev/classic Home, Undo, `14/14` landscape icons, Memo search, Ghostty keyboard; `kill -9` recovery (`replayed=0`, unlock) `6.96s`; portrait reboot `8.44s`; Lightbox batch `83` (10 renders); `hvigorw` `3.84s`.

## Consequences

Physical ARM64 tablet hotplug and hardware lockscreen remain to be verified on real hardware. `ohagent-ctl disable-dev-desktop` restores Adaptive Home cleanly.
