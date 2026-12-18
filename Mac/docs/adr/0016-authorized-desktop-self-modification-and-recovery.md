# Authorized Dev Desktop self-modification and auto-recovery

Ordinary HAP installs (`HAP.swift`, `hap_policy.h`) forbid replacing Home, Ghostty, or the Dev Desktop. Self-modifying the owned Dev Desktop needs separate system authorization, a compliant candidate channel, and pre-proven independent recovery.

## Decision

- Isolate owned Dev Desktop edits to `com.sunfmin.agent.candidate` packaged from `Mac/Guest/AgentChat` into `/data/dev/sources/dev-desktop.git` (`Mac/Guest/devspace/prepare_ohsdk.py`), built and signed inside non-privileged `ohdev` (`uid 50001..59999`) with prebuilt `arm64-v8a` `libagentclient.so` and `libc++_shared.so`.
- Preserve ordinary HAP protection: `HAP.swift` and `ohhap-ctl validate-manifest` block `com.sunfmin.desktop`, `com.sunfmin.ghostty`, `com.sunfmin.preview`, `com.sunfmin.agent`, and `com.sunfmin.agent.candidate`; `validate-desktop-candidate-manifest` accepts only `com.sunfmin.agent.candidate`, and `ohdev-guard` blocks `ohdesktop` inside `ohdev`.
- Add `Mac/Guest/agent/desktop_self_update.h`, `Mac/Guest/devspace/ohdesktop`, and same-UI controls in `Mac/Guest/AgentChat/`: circle a control or prompt, run AI + `node --test` inside `ohdev`, show diff/risks, pass `ohdesktop prove-recovery`, and require explicit `system_modify` confirmation (blocking project policy or global recommended bypasses).
- Keep independent stable (`com.sunfmin.agent`) and rescue (`com.sunfmin.desktop` / native Home / `ohdesktop recover`) paths across `desktop.cpp`, `ohdev-bootd`, and `ohagentd` so build failures, crashes, interrupted updates, and hangs auto-recover without entering the bad desktop while keeping `/data/dev/projects` and `/data/dev/auth/codex`.

## Considered Options

- **Overwrite stable desktop**: weakens platform protection and risks stranding daily use.
- **Reuse project allow or global preset**: couples repo edits with system changes.
- **Require candidate UI taps to recover**: fails on crash, hang, or interrupted update.

## Limits and Measurements

Isolated APFS clones of factory Oniro 7.0 ARM64 (`Linux 6.6.101`, 4 vCPU, 4 GiB RAM; VM, not hardware; zero Mac candidate builds) via `factorium worker exclusive`:

- `scripts/verify-desktop-self-update.py --real-model` (`200.58s`): boot `16.3s`, install `8.91s`, real Codex (`DesktopTaskSort.ets`) + `node --test` `43.18s`, ARM64 Hvigor+sign+`bm install` `8.53s` (`rel-0001-75c9bc45b36d`), live sort (`y 469->407`), Keep + portrait reboot `8.95s`, Undo (`1163ms`, `ohdesktop rollback`) + reboot `7.45s`.
- Auto-recoveries (projects/auth intact, `entered_bad_desktop=false`): `build_failed` (`exit 1`), `launch_crash` (`93ms`, `1.0.1->1.0.0`, `ohdesktop recover --reason launch_crash`), `unresponsive` (`132ms`), `update_interrupted` (`90ms`, reboot `7.35s`). Lightbox batch `94` (10 renders); `./Mac/Tests/Guest/run.sh` passes offline.

## Consequences

Physical ARM64 hardware cold-boot recovery remains unverified. `ohdesktop disable-candidate` restores stable `com.sunfmin.agent` while keeping `/data/dev/projects/dev-desktop` edits inspectable.
