# Boot OpenHarmony dev environment autonomously without Mac control channels

`Mac/Apps/macOS/Machine.swift` and `Mac/Packages/OpenHarmonyKit/Sources/OpenHarmonyKit/Desktop.swift` booted guest services over `/dev/hvc0`, TCP HDC, `/dev/hvc1`, and a host proxy, conflating host helpers with device behavior.

## Decision

- Start dev services from OpenHarmony PID 1 via `/vendor/etc/init/ohdev_boot.cfg` and static ARM64 `/vendor/bin/ohdev-boot` (`Mac/Guest/boot/`) on `bootevent.boot.completed=true` with `sandbox: 0`, `once: 1`, `ohdev-enter` caps, and `START_ABILITIES_FROM_BACKGROUND`.
- Supervise recovery in `ohdev-bootd`: disable `hdcd` in `autonomous.mode`, sync gateway DNS to `/data/dev/runtime/resolv.conf`, clear stale pidfiles via `/proc/<pid>/comm`, start `ohagentd`, recover `ohapp` `tx.state` on cold boot only, start preview and Ghostty, and launch Home or AgentChat.
- Decouple `Mac/Guest/Terminal` and `Mac/Guest/ghostty/launch` from `/dev/hvc1`: make `events.sock` optional, add ArkUI `onKeyEvent` and touch keys, and keep `TerminalPort` when `autonomous.mode` is off.
- Add `Mac/Guest/agent/network_probe.h` and offline-first ops (`select_project`, `refresh_git`, `run_local_test`, `app_action`, `get_device_health`) with persisted `last_turn_key`: offline diffs, edits, builds, and cached tests pass; model turns return `offline` and resume once on reconnect without replay.
- Ship `Mac/Guest/boot/prepare_vendor.py`, `Mac/Guest/boot/ohdev-doctor.c` (simulator-vs-hardware check), and `ohvz --no-net --no-console-input` while preserving Mac VM mode, Home, IME, and `vendor-audio.img`.

## Board Support Boundary

- **VZ test host**: `virtio_blk`, `virtio_net` NAT, `virtio_gpu`, `virtio_rng`, read-only `hvc0`; `hdcd`, host proxy, `ohvz-desktop`, `hvc0` input, `hvc1` bridge, `revtun`, and Mac menus stay off.
- **ARM64 BSP**: provides DRM/GPU, evdev touch/HID, Wi-Fi/Ethernet, audio HAL, and `/data`; reuses `ohdev_boot.cfg`, `ohdev-bootd`, `ohdev`, `ohapp`, `ohagentd`, HAPs, and `ohdev-doctor`.

## Limits and Measurements

Isolated APFS clones of factory Oniro 7.0 ARM64 (`Linux 6.6.101`, 4 vCPU, 4 GiB RAM; simulator only, hardware untested) via `factorium worker exclusive`:

- `scripts/verify-autonomous-boot.py --real-model` (`334.6s`): `vendor-autonomous.img` (`3s`), provision (`74.74s`), `ohvz --no-console-input` cold boot (`6.84s` / `6290ms`, `hdcd=0`), workflow (`20.95s`, `rel-0001`->`rel-0002`->rollback), reboot (`6.0s`), offline `--no-net` (`29.08s`, diff/edit/`zig build test` pass, model `offline`), undo (`4.6s`).
- Direct HTTPS to `api.openai.com` without proxy timed out on this host ISP (`network.mode=direct`, `baseline_test` `execution_count=1` not replayed); offline-to-online completion and duplicate skip pass in `./Mac/Tests/Guest/run.sh`.
- `./Mac/gate.sh` and `Mac/Tests/Audio/replay.sh` pass (`vendor-audio.img` layers via `--base-vendor`).

## Consequences

Undo runs `ohdev-bootd disable-autonomous` and boots stock `vendor.img` or `vendor-audio.img`, keeping `/data/dev/projects` and HAPs.
