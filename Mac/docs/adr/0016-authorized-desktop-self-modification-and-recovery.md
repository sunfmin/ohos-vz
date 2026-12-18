# Authorized Dev Desktop self-modification via isolated candidate channel and auto-recovery

Ordinary HAP installation (`HAP.swift`, `hap_policy.h`) forbids replacing Home, Ghostty, or the Dev Desktop. Allowing AI to modify the owned Dev Desktop requires separate system-level authorization, a compliant candidate channel, and independent pre-proven recovery so broken builds never strand the user.

## Decision

- Isolate owned Dev Desktop self-modification to a dedicated candidate bundle (`com.sunfmin.agent.candidate`) packaged from `Mac/Guest/AgentChat` into `/data/dev/sources/dev-desktop.git` (`Mac/Guest/devspace/prepare_ohsdk.py`), built and signed strictly inside non-privileged `ohdev` (`uid 50001..59999`) with prebuilt `arm64-v8a` `libagentclient.so` + `libc++_shared.so`.
- Keep ordinary HAP protection intact: `HAP.swift` and `ohhap-ctl validate-manifest` still block `com.sunfmin.desktop`, `com.sunfmin.ghostty`, `com.sunfmin.preview`, `com.sunfmin.agent`, and `com.sunfmin.agent.candidate`; `ohhap-ctl validate-desktop-candidate-manifest` accepts only `com.sunfmin.agent.candidate`, and `ohdev-guard` blocks `ohdesktop` and self-update state inside the sandbox.
- Add `Mac/Guest/agent/desktop_self_update.h`, `ohdesktop`, and same-UI controls in `Mac/Guest/AgentChat/` (`DesktopTaskSort.ets`, `Home.ets`, `EntryAbility.ets`, `tests/desktop_model.test.mjs`): circle a desktop control or prompt, run AI + `node --test` regression inside `ohdev`, show unified diff and risks, run mandatory recoverability preflight proof (`ohdesktop prove-recovery`), and enforce explicit `system_modify` confirmation that rejects ordinary project policies or global recommended settings.
- Preserve independent stable (`com.sunfmin.agent`) and rescue (`com.sunfmin.desktop` / native Home / `ohdesktop recover`) paths across `desktop.cpp`, `ohdev-bootd`, and `ohagentd`'s startup/heartbeat watchdog so build failures, launch crashes, interrupted updates, and unresponsive hangs automatically recover without entering the bad desktop while preserving `/data/dev/projects` and `/data/dev/auth/codex`.

## Considered Options

- **Overwrite `com.sunfmin.agent` or `com.sunfmin.desktop` via general installer**: weakens platform protection and risks stranding the daily desktop.
- **Reuse project-level allow or global recommended settings**: couples ordinary repo edits with system-surface changes.
- **Require tapping inside candidate UI to recover**: fails on launch crash, hang, or interrupted update.

## Limits and Measurements

Measured via `factorium worker exclusive` on Apple Silicon with isolated APFS clones of factory Oniro 7.0 ARM64 (`Linux 6.6.101`, 4 vCPU, 4 GiB RAM; VM, not physical hardware; zero Mac candidate builds):

- `scripts/verify-desktop-self-update.py --real-model` (`200.58s`): landscape boot `16.3s`, install+init `8.91s`, real Codex edit (`DesktopTaskSort.ets`) + `node --test` (`exit 0`) `43.18s`, on-device ARM64 Hvigor+sign+`bm install` `8.53s` (`rel-0001-75c9bc45b36d`), live `btn_confirm_sort_tasks` reorder (`y 469->407`), Keep + portrait reboot `8.95s`, Manual Undo (`1163ms`, `/data/tools/ohdesktop rollback`) + reboot `7.45s`.
- Auto-recoveries without entering bad desktop (projects & auth intact): `build_failed` (`test_exit_code=1`, blocked before switch), `launch_crash` (`93ms`, `1.0.1 -> 1.0.0`, `/data/tools/ohdesktop recover --reason launch_crash`), `unresponsive` (`132ms`, `/data/tools/ohdesktop recover --reason unresponsive`), `update_interrupted` (`90ms` post-reboot `7.35s`, `/data/tools/ohdesktop recover --reason update_interrupted`).
- Lightbox batch `94` (10 VM renders: landscape/portrait, light/dark, circle-select, separate-auth diff, trial-sorted, kept, failure auto-recovery). `./Mac/Tests/Guest/run.sh` passes offline.

## Consequences

Physical ARM64 hardware cold-boot recovery and multi-display touch remain unverified until hardware testing. `ohdesktop disable-candidate` disables candidate activation and restores verified stable `com.sunfmin.agent` while keeping `/data/dev/projects/dev-desktop` edits inspectable.
