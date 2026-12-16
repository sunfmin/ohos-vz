# Isolate device development in a non-privileged Linux workspace

Ghostty previously entered `/oh` as `uid=0` with OpenHarmony's rootfs, `/dev/hvc*` serial consoles, and `/data` writable. Running builds, tests, or future local agents there exposes host control ports, system partitions, and unrelated data.

## Decision

- Deliver a reproducible, uninstallable non-privileged Linux workspace under `/data/dev` (`Mac/Guest/devspace/`), separate from the debug root shell (`/root/talk`, `hdc shell`, `hvc0`).
- Isolate each project with static ARM64 musl `ohdev-enter`: private mount namespace (plus PID namespace for non-interactive exec), read-only `tmpfs` rootfs, read-only base userland reused from `/data/tools/ghostty` (or standalone base on bare images), and read-only Git (`/opt/dev`), Zig (`/opt/zig`), and local sources (`/sources`).
- Mount a private `/dev` with `null`, `zero`, `full`, `random`, `urandom`, `tty`, `pts` (`newinstance`), `shm`, and `fd`/`stdin`/`stdout`/`stderr`; omit `hvc*`, `uinput`, `ohvz-*`, `/oh`, `/system`, `/vendor`, and `/data`.
- Give each project a unique UID/GID in `50001..59999` (disjoint from OpenHarmony system and app UIDs), enforce `0700` on `/data/dev/projects/<name>/{workspace,home}`, mount just that project into `/workspace` and `/home/dev`, close FDs `>= 3`, drop capabilities, set `PR_SET_NO_NEW_PRIVS`, and whitelist env vars.
- Route Ghostty via `Mac/Guest/ghostty/session` to `ohdev-enter --host-root /oh --shell` when `/oh/data/dev/runtime/enabled` exists, falling back to `/root/talk`; keep ArkUI, IME keyboard, RFB resize, and minimize/activate unchanged.
- Separate `/data/dev/runtime` from `/data/dev/projects` so `ohdev uninstall` removes the runtime and restores `/root/talk` without deleting repos.

## Considered Options

- **Reuse the Ghostty root shell**: zero setup, but exposes `uid=0`, `/dev/hvc*`, `/oh`, and all projects.
- **Install Git and Zig into `/data/tools/ghostty`**: couples runtime removal to the display userland.
- **Use overlayfs**: absent in the Oniro 6.6.101 kernel (`/proc/filesystems`), so read-only bind mounts on `tmpfs` are used.

## Limits and Measurements

Measured on Apple Silicon with isolated APFS clones of Oniro 7.0 ARM64 images (`Linux 6.6.101 aarch64`, 4 vCPU, 4 GiB RAM) via `factorium worker exclusive`:

- `python3 Mac/Guest/devspace/prepare.py build`: 7.96s (370 MiB padded tar reusing `/data/tools/ghostty`, Git 2.56.1, Zig 0.16.0); `--standalone-base`: 7.42s (389 MiB).
- On-device extract/install from `/dev/block/vde`: 1.72s (boot 2.12s).
- Full offline workflow in `uid=50001` (clone, `zig build test`, break/fail, fix/pass, commit, diff, log): 10.36s; repeatable after reboot (2.29s) with no Mac proxy.
- `./Mac/Tests/Guest/run.sh`: runs `Mac/Tests/Guest/devspace_test.c`, syntax, and packaging checks offline.

## Consequences

Device build, preview, and agent runners use `ohdev exec <project> -- <cmd>` instead of the root shell. `ohdev disable` or `ohdev uninstall` restores `/root/talk` while preserving `/data/dev/projects`.
