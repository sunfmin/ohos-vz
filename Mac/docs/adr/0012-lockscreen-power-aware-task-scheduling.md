# Schedule OpenHarmony lock-screen tasks by power state and per-task exceptions

Coordinator and Agent tasks on OpenHarmony must continue on AC power, finish in-flight builds and tests before pausing next rounds on battery lock, support single-task exceptions under real hardware limits, and hide project content by default while locked.

## Decision

- Separate screen lock (`screen_locked`), task pause (`draining_to_pause`, `paused_power`, `paused_suspend`, `paused_manual`), and system suspend (`system_suspended`) in `ohagentd` (`Mac/Guest/agent/power_scheduler.h`, `task_store.h`, `agent_service.h`).
- Probe `/sys/class/power_supply/*`, `/sys/class/thermal/thermal_zone*`, and `/sys/power/state` into `real_hardware`, kept separate from VM `simulated` events; report `background_execution_guaranteed=false` honestly without OS wake-lock guarantees.
- Continue multi-round tasks on AC (`plug_ac`). On battery lock, finish active compile/test (`baseline_test` or turn + `verify_test`), pause next rounds in `paused_power` with `pause_reason`, `resume_hint`, and `idempotency_key` deduplication.
- Scope `set_task_run_to_completion` to one task ID so siblings stay paused; override all tasks on low battery (`<= 15%`), thermal hot/critical, or `system_suspend` (`paused_suspend`), resuming from checkpoints with zero replayed commands.
- Hide project names, branches, prompts, and diffs in `com.sunfmin.agent` (`Home.ets`) when locked, showing anonymous slots, pause reasons, and recovery actions.
- Add `ohagent-ctl disable-background-continue` to disable background continuation while keeping checkpoints and manual resume.

## Considered Options

- **Pause all on lock**: interrupts active builds/tests even on AC.
- **Always continue**: drains battery and ignores thermal or suspend limits.
- **Power-aware with single-task exceptions**: keeps AC continuity, clean battery drain-then-pause, and hardware safety limits.

## Limits and Measurements

Measured via `factorium worker exclusive` on Apple Silicon with isolated APFS-cloned Oniro 7.0 ARM64 VMs (`Linux 6.6.101 aarch64`, 4 vCPU, 4 GiB RAM; VM, not physical battery/thermal hardware):

- Real VM sysfs: `ac(Mains, online=1)`, `usb(USB, online=1)`, `battery(Charging, 100%)`, `thermal_zone0(2.6C)`, `/sys/power/state: freeze mem disk`, `background_execution_guaranteed=false`.
- `scripts/verify-lockscreen-power.py` (`149.07s`; Lightbox batch `78`, 9 renders): boot `32.38s`, install `10.01s`, state sequence with real `codex-cli 0.177.4` & `zig build test` (`uid=50002` `exit 1->0`, `uid=50003` `exit 0->0`, 20 events, `replayed_commands=0`, `NO_SECRETS_FOUND`) `82.72s`, portrait reboot `8.51s`.
- `./Mac/Tests/Guest/run.sh`: offline checks including `power_scheduler_test.cpp`; `AgentChat` `hvigorw assembleHap` (`1.8 MiB`): `8.30s` incremental (`12.27s` clean).

## Consequences

Physical battery discharge, thermal throttling, and real OS Doze/suspend remain unverified until tested on physical OpenHarmony hardware. `ohagent-ctl disable-background-continue` reverts to manual checkpoint resume.
