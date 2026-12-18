# Schedule OpenHarmony lock-screen tasks by power state and per-task exceptions

Developers need Coordinator and Agent tasks on OpenHarmony to continue on AC power, finish in-flight builds and tests before pausing next rounds on battery lock, support single-task run-to-completion under real hardware limits, and hide project content by default while locked.

## Decision

- Separate **screen lock** (`screen_locked`), **task pause** (`draining_to_pause`, `paused_power`, `paused_suspend`, `paused_manual`), and **system suspend** (`system_suspended`) in `ohagentd` (`Mac/Guest/agent/power_scheduler.h`, `task_store.h`, `agent_service.h`) for every running task.
- Probe `/sys/class/power_supply/*`, `/sys/class/thermal/thermal_zone*`, and `/sys/power/state` into `real_hardware`, kept strictly separate from VM `simulated` events; report `background_execution_guaranteed = false` honestly whenever hardware or OS wake-lock guarantees are absent.
- Continue multi-round tasks when plugged into AC (`plug_ac`). On battery + screen lock, drain the active compile/test (`baseline_test` or current round + `verify_test`) and pause next queued rounds in `paused_power` with explicit `pause_reason`, `resume_hint`, and `idempotency_key` deduplication.
- Scope single-task『跑到完成』(`set_task_run_to_completion`) strictly to one task ID so sibling tasks remain paused on battery lock; override all tasks including『跑到完成』on low battery (`<= 15%`), thermal hot/critical, or forced `system_suspend` (`paused_suspend`), recovering from checkpoints with zero replayed commands.
- Hide project names, branches, prompts, and diffs by default in `com.sunfmin.agent` (`Mac/Guest/AgentChat/entry/src/main/ets/Home.ets`) when `screen_locked && lock_screen_hide_content`, displaying anonymous slots (`任务 #1`), pause reasons, and recovery actions.
- Provide `ohagent-ctl disable-background-continue` (`set_background_continue(false)`) to disable background continuation while preserving checkpoints and manual resume.

## Considered Options

- **Pause everything on screen lock**: interrupts active builds/tests even on AC power.
- **Always continue in background**: drains battery silently and ignores thermal or suspend limits.
- **Power-aware scheduling with single-task exceptions**: balances continuity on AC, clean drain-then-pause on battery, and strict hardware safety limits.

## Limits and Measurements

Measured via `factorium worker exclusive` on Apple Silicon with isolated APFS-cloned Oniro 7.0 ARM64 VMs (`Linux 6.6.101 aarch64`, 4 vCPU, 4 GiB RAM; VM, not physical battery/thermal hardware):

- Real VM sysfs probe: `ac(Mains, online=1)`, `usb(USB, online=1)`, `battery(Charging, 100%)`, `thermal_zone0(2.6C)`, `/sys/power/state: freeze mem disk`, `background_execution_guaranteed=false`.
- `scripts/verify-lockscreen-power.py` (`149.07s` total; Lightbox batch `78`, 9 landscape/portrait light/dark/privacy/limit renders): landscape boot `32.38s`, install `10.01s`, full state sequence with real `codex-cli 0.177.4` & `zig build test` (`uid=50002` `exit 1->0`, `uid=50003` `exit 0->0`, 20 recorded power/lock/suspend/Undo events, `replayed_commands=0`, `NO_SECRETS_FOUND`) `82.72s`, portrait reboot `8.51s`.
- `./Mac/Tests/Guest/run.sh`: offline checks including `power_scheduler_test.cpp` (real vs simulated sysfs, AC/battery lock drain, single-task exception isolation, low-battery/thermal/suspend override, cancel, deduplication, Undo restart persistence).
- `Mac/Guest/AgentChat` `hvigorw assembleHap` (`1.8 MiB`): `8.30s` incremental (`12.27s` clean).

## Consequences

Physical phone/tablet battery discharge, thermal throttling, and real OS Doze/suspend longevity remain unverified on real hardware until tested on a physical OpenHarmony device. `ohagent-ctl disable-background-continue` reverts to checkpoint-preserving manual resume.
